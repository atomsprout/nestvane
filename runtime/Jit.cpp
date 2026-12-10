#include "Jit.hpp"
#include "GuestSpace.hpp"
#include "JitTranslate.hpp"
#include "NativeCode.hpp"

#include <algorithm>
#include <atomic>
#include <climits>
#include <csetjmp>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mutex>
#include <sstream>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

extern "C" int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);

namespace nestvane::jit {

static_assert(windowLow == native::foreignLow && windowHigh == native::foreignEnd);
static_assert(windowLow == GuestSpace::jitLow && windowHigh == GuestSpace::jitHigh);

namespace {

constexpr uint32_t csDebugged = 0x10000000;  // CS_DEBUGGED: a debugger attached, and the app may make code
constexpr uint64_t hostPage = 16384;
constexpr uint64_t unitInstructions = unitBytes / 4;
constexpr uint64_t windowUnits = (windowHigh - windowLow) / unitBytes;
constexpr uint8_t candidate = 4;   // Space::state: code that may be translated, not asked for yet
constexpr uint8_t waitingBit = 8;  // Space::state: asked for while there was no view (Space::waiting)

// --- the executable memory

enum class Mode { none, toggle, txm };
struct Region {
    Mode mode = Mode::none;
    uint8_t* rx = nullptr;  // where the code runs
    uint8_t* rw = nullptr;  // where it is written: the same memory, another mapping on iOS 26 and later
    uint64_t size = 0, used = 0;
} region;

bool traced() {
    int name[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    kinfo_proc info{};
    size_t size = sizeof(info);
    return sysctl(name, 4, &info, &size, nullptr, 0) == 0 && (info.kp_proc.p_flag & P_TRACED);
}

uint32_t signingFlags() {
    uint32_t flags = 0;
    csops(getpid(), 0, &flags, sizeof(flags));
    return flags;
}

int systemMajor() {
    char version[32] = {};
    size_t size = sizeof(version) - 1;
    if (sysctlbyname("kern.osproductversion", version, &size, nullptr, 0) != 0) return 0;
    return std::atoi(version);
}

// The request StikDebug's script (and experiments/jit-probe/serve.py) answers: brk #0xf00d with the
// request in x16. 1: make [x0, x0 + x1) executable, answered with the address in x0; 0: detach.
uint64_t debuggerRequest(uint64_t kind, uint64_t address, uint64_t length) {
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = address;
    register uint64_t x1 __asm__("x1") = length;
    register uint64_t x16 __asm__("x16") = kind;
    __asm__ volatile("brk #0xf00d" : "+r"(x0) : "r"(x1), "r"(x16) : "memory");
    return x0;
#else
    (void)kind; (void)length;
    return address;
#endif
}

sigjmp_buf probeJump;
void onProbeFault(int) { siglongjmp(probeJump, 1); }

// Whether code written at the start of `rw` runs at `rx`: a function that returns 42.
bool runs(uint8_t* rx, uint8_t* rw, bool toggle) {
    const uint32_t code[2] = {0xD2800540, 0xD65F03C0};  // mov x0, #42; ret
    std::memcpy(rw, code, sizeof(code));
    if (toggle && mprotect(rx, hostPage, PROT_READ | PROT_EXEC) != 0) return false;
    sys_icache_invalidate(rx, sizeof(code));
    struct sigaction action{}, before[3]{};
    action.sa_handler = onProbeFault;
    const int numbers[3] = {SIGBUS, SIGSEGV, SIGILL};
    for (int i = 0; i < 3; ++i) sigaction(numbers[i], &action, &before[i]);
    bool ok = false;
    if (!sigsetjmp(probeJump, 1)) ok = reinterpret_cast<uint64_t (*)()>(rx)() == 42;
    for (int i = 0; i < 3; ++i) sigaction(numbers[i], &before[i], nullptr);
    return ok;
}

std::string prepared;

// Takes `bytes` of the region; where to write them is *writable. Null when it is full.
uint8_t* allocate(uint64_t bytes, uint8_t** writable) {
    const uint64_t alignment = region.mode == Mode::toggle ? hostPage : 16;
    const uint64_t at = (region.used + alignment - 1) & ~(alignment - 1);
    const uint64_t length = (bytes + alignment - 1) & ~(alignment - 1);
    if (at + length > region.size) return nullptr;
    region.used = at + length;
    *writable = region.rw + at;
    return region.rx + at;
}

// Written code becomes executable: on iOS before 26 by its protection, which it keeps from then on.
bool seal(uint8_t* code, uint64_t bytes) {
    if (region.mode == Mode::toggle && mprotect(code, (bytes + hostPage - 1) & ~(hostPage - 1), PROT_READ | PROT_EXEC) != 0)
        return false;
    sys_icache_invalidate(code, bytes);
    return true;
}

// --- translations, shared by all spaces

struct Unit {
    uint64_t guest = 0, hash = 0, host = 0;
    uint32_t hostBytes = 0, tail = 0;  // tail: where the jump to the next unit begins, in bytes
    std::vector<uint32_t> starts;      // per guest instruction, from host, in host instructions
    unsigned interpreted = 0;
};
// The units in the order of their host addresses, which is the order they are made in: read by the
// signal handler, so only ever appended to.
constexpr size_t maxUnits = 1 << 17;
Unit* units[maxUnits];
std::atomic<size_t> unitCount{0};
std::mutex mutex;  // the cache and the statistics
std::unordered_multimap<uint64_t, Unit*> cache;  // by guest address

TableInfo tableInfo;

struct Counters {
    uint64_t made = 0, reused = 0, refused = 0, full = 0, retranslated = 0, invalidated = 0, viewFaults = 0, views = 0,
             viewsRefused = 0, viewsTaken = 0, viewsForRoom = 0, fresh = 0, guestBytes = 0, hostBytes = 0, interpreted = 0, translateTime = 0;
    uint64_t refusedBy[6] = {}, refusedPc = 0;
} counters;

uint64_t contentHash(const uint32_t* words, size_t count, uint64_t seed) {
    uint64_t hash = 1469598103934665603ULL ^ seed;
    const auto* wide = reinterpret_cast<const uint64_t*>(words);
    for (size_t i = 0; i < count / 2; ++i) {
        hash ^= wide[i];
        hash *= 1099511628211ULL;
        hash ^= hash >> 29;
    }
    return hash;
}

} // namespace

// --- per space

struct Space {
    GuestSpace* owner = nullptr;
    std::vector<std::pair<uint64_t, uint64_t>> allowed;  // [start, end) of code that may be translated
    uint8_t* view = nullptr;
    uint64_t viewBytes = 0;
    // Per unit of the window: bit n for its nth 4 KiB that has a translation; bit 2 while it is code that
    // may be translated and has not been asked for (the interpreter asks when it gets there).
    std::vector<uint8_t> state;
    std::unordered_map<uint32_t, const Unit*> made;
    // No view could be made when views had been given back this many times, at this mach_absolute_time:
    // asked again after the next, or 50 ms later (a holder may have gone idle meanwhile).
    uint64_t refusedAt = ~uint64_t{0}, refusedTime = 0;
    std::vector<uint32_t> waiting;  // units asked for while there was no view: asked for again with one
    uint32_t asked = 0;             // times a translation was asked for that there could be
    mutable std::atomic<uint64_t> lastUse{0};  // mach_absolute_time of the last entry into native code with the view
};

namespace {

std::atomic<unsigned> viewCount{0};
std::atomic<uint64_t> allowedCount{0};
std::atomic<uint64_t> viewsGivenBack{0};
std::mutex viewsMutex;            // for viewedSpaces: a space may end on a worker
std::vector<Space*> viewedSpaces;
int (*importanceOf)(const GuestSpace&) = nullptr;
bool (*runningNatively)(const GuestSpace&) = nullptr;  // on a worker now (native::runningOnWorker)

// The last view events, for the report: 'm' made, 'r' refused, 't' taken away; the process's
// oom_score_adj and how many times it had asked.
struct ViewEvent { char kind; int importance; uint32_t asked; };
ViewEvent viewEvents[12];
unsigned viewEventCount = 0;
void noteView(char kind, const Space& space) {
    viewEvents[viewEventCount++ % 12] = {kind, importanceOf ? importanceOf(*space.owner) : 0, space.asked};
}

// A process gets a view only once it has asked for translations this many times (each time its code
// went from translated code into code that may be translated, or the interpreter got to a unit of it
// first): one that only runs a library's initialisation (a shell's parent of the program that does the
// work) leaves the view to one that works.
unsigned asksBeforeView() {
    static const unsigned value = [] {
        const char* text = std::getenv("NESTVANE_JIT_ASKS_BEFORE_VIEW");
        return unsigned(std::clamp(text ? std::atoi(text) : 256, 1, 1 << 20));
    }();
    return value;
}

unsigned maxViews() {
    static const unsigned value = [] {
        const char* text = std::getenv("NESTVANE_JIT_PROCESSES");
        const int count = text ? std::atoi(text) : 6;
        return unsigned(std::clamp(count, 1, 16));
    }();
    return value;
}

// Each view takes some 10 GiB of addresses, of which an app has 53 GiB on an iPhone 14 and 64 GiB on an
// iPad Air, and Android's processes most of them. A view is made only when this many are left after it,
// for the guest's processes to grow into.
constexpr uint64_t addressReserve = uint64_t{8} << 30;

// Whether that many contiguous addresses can be reserved now. TASK_VM_INFO's count (virtual size against
// the address range) is no guide: on a 6 GB iPhone it says none are left.
bool reservable(uint64_t bytes) {
    void* probe = mmap(nullptr, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (probe == MAP_FAILED) return false;
    munmap(probe, bytes);
    return true;
}
// Whether a view of that size fits with addressReserve left over, in pieces of 1 GiB anywhere.
bool fitsWithReserve(uint64_t bytes) {
    void* view = mmap(nullptr, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (view == MAP_FAILED) return false;
    constexpr uint64_t piece = uint64_t{1} << 30;
    void* held[addressReserve / piece] = {};
    size_t got = 0;
    for (; got < std::size(held); ++got)
        if ((held[got] = mmap(nullptr, piece, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0)) == MAP_FAILED) break;
    for (size_t index = 0; index < got; ++index) munmap(held[index], piece);
    munmap(view, bytes);
    return got == std::size(held);
}
// The largest block of addresses that can be reserved now, in GiB, for the statistics.
uint64_t largestReservableGiB() {
    uint64_t low = 0, high = 128;
    while (low < high) {
        const uint64_t middle = (low + high + 1) / 2;
        if (reservable(middle << 30)) low = middle; else high = middle - 1;
    }
    return low;
}

// The view of the table: the common table's file, with memory of its own for the window. Its pages of
// the common table are readable once made, those already made now, and the rest when first faulted on.
uint64_t machSecond() {
    static const uint64_t value = [] {
        mach_timebase_info_data_t base{};
        mach_timebase_info(&base);
        return base.numer ? uint64_t{1'000'000'000} * base.denom / base.numer : uint64_t{24'000'000};
    }();
    return value;
}

// Takes the view away from a space whose process matters less than the one asking, or as much but has
// not entered native code for 100 ms (a parent waiting for its child, an app in the background), and
// that runs no native code on a worker now (none of the main loop's either: the main loop is here). Its
// translations are asked for again when its code is next run, and it gets a view again when one is free.
// Without a space asking, the view of the process that matters least goes, for the guest's addresses.
bool takeView(const Space* asking, bool flushing = false) {
    std::lock_guard views(viewsMutex);
    const int wanted = !asking ? INT_MIN : importanceOf ? importanceOf(*asking->owner) : 0;
    const uint64_t second = machSecond();
    const uint64_t now = mach_absolute_time();
    Space* victim = nullptr;
    int least = INT_MIN;
    for (Space* space : viewedSpaces) {
        const int importance = importanceOf ? importanceOf(*space->owner) : 0;
        const bool idle = now - space->lastUse.load(std::memory_order_relaxed) > second / 10;
        if ((importance > wanted || (importance == wanted && idle)) && importance > least && runningNatively && !runningNatively(*space->owner)) {
            victim = space;
            least = importance;
        }
    }
    if (!victim) return false;
    noteView('t', *victim);
    munmap(victim->view, victim->viewBytes);
    victim->view = nullptr;
    victim->viewBytes = 0;
    for (const auto& [index, unit] : victim->made) victim->state[index] = candidate;
    victim->made.clear();
    viewedSpaces.erase(std::find(viewedSpaces.begin(), viewedSpaces.end(), victim));
    --viewCount;
    ++viewsGivenBack;
    std::lock_guard lock(mutex);
    if (asking) ++counters.viewsTaken;
    else if (!flushing) ++counters.viewsForRoom;
    return true;
}

// When the region is full: the views go back (while one of their processes runs native code, on a later
// ask), and once none is left no code of the region can be running or be reached, so it starts afresh
// and is filled again with what is asked for from then on. Not under `mutex`.
void startAfresh() {
    while (takeView(nullptr, true)) {}
    if (viewCount.load()) return;
    std::lock_guard lock(mutex);
    if (region.used <= hostPage) return;
    // The first page holds the function that proved the region (prepare); the rest is written again.
    if (region.mode == Mode::toggle && mprotect(region.rx + hostPage, region.used - hostPage, PROT_READ | PROT_WRITE) != 0) return;
    const size_t count = unitCount.load(std::memory_order_relaxed);
    unitCount.store(0, std::memory_order_release);
    for (size_t index = 0; index < count; ++index) delete units[index];
    cache.clear();
    region.used = hostPage;
    ++counters.fresh;
}

bool makeView(Space& space) {
    if (space.view) return true;
    if (tableInfo.file < 0 || space.asked < asksBeforeView()) return false;
    if (space.refusedAt == viewsGivenBack.load() && mach_absolute_time() - space.refusedTime < machSecond() / 20) return false;
    const uint64_t bytes = (tableInfo.covered - tableInfo.low) * 2;
    const auto refuse = [&] {
        space.refusedAt = viewsGivenBack.load();
        space.refusedTime = mach_absolute_time();
        ++counters.viewsRefused;
        noteView('r', space);
        return false;
    };
    const auto room = [&] { return viewCount.load() < maxViews() && fitsWithReserve(bytes); };
    while (!room())
        if (!takeView(&space)) return refuse();
    void* mapped = mmap(nullptr, bytes, PROT_NONE, MAP_SHARED, tableInfo.file, 0);
    if (mapped == MAP_FAILED) return refuse();
    auto* view = static_cast<uint8_t*>(mapped);
    const uint64_t from = (windowLow - tableInfo.low) * 2, to = std::min(bytes, (windowHigh - tableInfo.low) * 2);
    if (mmap(view + from, to - from, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) {
        munmap(view, bytes);
        return refuse();
    }
    // The page of the signal return trampoline's entries is memory of the common mapping, not of the file.
    if (tableInfo.signalPage >= tableInfo.low && tableInfo.signalPage < tableInfo.covered) {
        const uint64_t offset = ((tableInfo.signalPage - tableInfo.low) * 2) & ~(hostPage - 1);
        if (mmap(view + offset, hostPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != MAP_FAILED) {
            std::memcpy(view + offset, reinterpret_cast<const uint8_t*>(tableInfo.common) + offset, hostPage);
            mprotect(view + offset, hostPage, PROT_READ);
        }
    }
    const size_t signalIndex = tableInfo.signalPage >= tableInfo.low ? (tableInfo.signalPage - tableInfo.low) * 2 / hostPage : SIZE_MAX;
    for (size_t page = 0; page < tableInfo.pages;) {
        const auto readable = [&](size_t index) {
            return index * hostPage < from || index * hostPage >= to ? index != signalIndex && tableInfo.made[index].load(std::memory_order_acquire)
                                                                     : false;
        };
        if (!readable(page)) { ++page; continue; }
        size_t last = page + 1;
        while (last < tableInfo.pages && readable(last)) ++last;
        mprotect(view + page * hostPage, (last - page) * hostPage, PROT_READ);
        page = last;
    }
    space.view = view;
    space.viewBytes = bytes;
    // What was asked for while there was no view is asked for again.
    for (const uint32_t index : space.waiting) space.state[index] = uint8_t((space.state[index] & ~waitingBit) | candidate);
    space.waiting.clear();
    space.waiting.shrink_to_fit();
    space.lastUse.store(mach_absolute_time(), std::memory_order_relaxed);
    {
        std::lock_guard views(viewsMutex);
        viewedSpaces.push_back(&space);
    }
    noteView('m', space);
    ++viewCount;
    ++counters.views;
    return true;
}

// Code left to the interpreter (excludeRange): to find, by halves, which translated code an app goes wrong in.
std::vector<std::pair<uint64_t, uint64_t>> excludedRanges;

bool allowedRange(const Space& space, uint64_t start, uint64_t end) {
    for (const auto& [from, to] : excludedRanges)
        if (start < to && from < end) return false;
    for (const auto& [from, to] : space.allowed)
        if (from <= start && end <= to) return true;
    return false;
}

Space* newSpace(GuestSpace& owner) {
    Space* space = new Space;
    space->owner = &owner;
    space->state.assign(windowUnits, 0);
    owner.setJitSpace(space, space->state.data());
    return space;
}

// The interpreter asks for a translation of a unit of the range when it first gets there (GuestSpace::hasCode).
void markCandidates(Space& space, const std::pair<uint64_t, uint64_t>& range) {
    if (range.second <= range.first) return;
    for (uint64_t index = (range.first - windowLow) / unitBytes; index <= (range.second - 1 - windowLow) / unitBytes; ++index)
        if (!(space.state[index] & 3)) space.state[index] |= candidate;
}

} // namespace

std::string prepare() {
    if (!prepared.empty()) return prepared;
    const char* wanted = std::getenv("NESTVANE_JIT");
    if (!wanted || std::string_view(wanted) != "1") return prepared = "JIT: off";
    const char* megabytes = std::getenv("NESTVANE_JIT_MEGABYTES");
    const uint64_t size = uint64_t(std::clamp(megabytes ? std::atoi(megabytes) : 64, 16, 512)) << 20;
    // A debugger that attaches to the app once it runs (StikDebug, given its process) may come a moment
    // after it started: up to NESTVANE_JIT_WAIT seconds (5) for it, before Android starts.
    const char* waitText = std::getenv("NESTVANE_JIT_WAIT");
    const int waitMs = std::clamp(waitText ? std::atoi(waitText) : 5, 0, 60) * 1000;
    for (int waited = 0; waited < waitMs && !(signingFlags() & csDebugged); waited += 50) usleep(50'000);
    const uint32_t flags = signingFlags();
    if (!(flags & csDebugged))
        return prepared = "JIT: no debugger has attached to the app since it started (StikDebug, or Xcode on iOS 17.0-17.3); interpreting";
    const int major = systemMajor();
    std::ostringstream line;
    if (major >= 26) {
        // TXM: memory the debugger has written once is executable, through any mapping that may execute.
        if (!traced()) return prepared = "JIT: iOS 26 or later needs the debugger still attached when the app starts; interpreting";
        // StikDebug 3.2.2 (universal script, iOS 27.2.1, iPhone 17 Pro) made a region at 0x11dae8000 or
        // 0x16f6a8000 executable, but not one at 0x701c794000 or 0x701f298000. So each region is tried
        // while the debugger is still attached; one that does not run is kept aside (so that the next is
        // somewhere else) and given back at the end. The last try lets the debugger choose the memory.
        // Its script reads x0 and x1 as 40-bit numbers, so an answer cut to 40 bits is no region.
        constexpr uint64_t below = 1ull << 40;
        constexpr int tries = 4;
        std::vector<std::pair<vm_address_t, vm_size_t>> aside;
        const auto works = [&](uint8_t* x, uint8_t* w) {
            return runs(x, w, false) && runs(x + size - hostPage, w + size - hostPage, false);
        };
        vm_address_t rx = 0, rw = 0;
        bool own = false;
        std::ostringstream tried;
        for (int attempt = 0; attempt < tries && !rx; ++attempt) {
            vm_address_t at = 0;
            const bool debuggers = attempt == tries - 1;
            if (!debuggers && (vm_allocate(mach_task_self(), &at, size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
                               vm_protect(mach_task_self(), at, size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS))
                break;
            const uint64_t answered = debuggerRequest(1, at, size);
            vm_address_t got = at;
            if (answered && answered != at) {
                if (debuggers || answered != (at & (below - 1))) got = vm_address_t(answered);
                else got = 0;  // cut to 40 bits
            }
            if (debuggers && !answered) got = 0;
            vm_address_t view = 0;
            vm_prot_t current = 0, maximum = 0;
            const bool ok = got && vm_remap(mach_task_self(), &view, size, 0, VM_FLAGS_ANYWHERE, mach_task_self(), got, FALSE,
                                            &current, &maximum, VM_INHERIT_NONE) == KERN_SUCCESS &&
                            vm_protect(mach_task_self(), view, size, FALSE, VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS &&
                            works(reinterpret_cast<uint8_t*>(got), reinterpret_cast<uint8_t*>(view));
            if (ok) {
                rx = got, rw = view, own = got != at;
                if (got != at && at) vm_deallocate(mach_task_self(), at, size);
                break;
            }
            tried << (tried.tellp() ? ", " : "") << "0x" << std::hex << (got ? got : at) << std::dec;
            if (view) vm_deallocate(mach_task_self(), view, size);
            if (at) aside.emplace_back(at, size);
        }
        debuggerRequest(0, 0, 0);
        for (const auto& [at, length] : aside) vm_deallocate(mach_task_self(), at, length);
        if (!rx) return prepared = "JIT: iOS " + std::to_string(major) + ", the debugger made no region executable (tried " +
                                   tried.str() + "); interpreting";
        region = {Mode::txm, reinterpret_cast<uint8_t*>(rx), reinterpret_cast<uint8_t*>(rw), size, 0};
        line << "JIT: iOS " << major << ", " << (size >> 20) << " MiB at 0x" << std::hex << uint64_t(rx) << std::dec
             << (own ? " (the debugger's own)" : "") << " made executable by the debugger, which then detached";
        if (tried.tellp()) line << " (after regions that did not run: " << tried.str() << ")";
    } else {
        // The debugger only has to have attached once; it detaches by itself (StikDebug) or by hand
        // (lldb's detach). Android must not start before: every fault would stop in the debugger.
        for (int waited = 0; waited < 10'000 && traced(); waited += 50) usleep(50'000);
        if (traced())
            return prepared = "JIT: a debugger is still attached; detach it before Android starts (every fault would stop in it); interpreting";
        void* memory = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (memory == MAP_FAILED) return prepared = "JIT: no memory for the region; interpreting";
        region = {Mode::toggle, static_cast<uint8_t*>(memory), static_cast<uint8_t*>(memory), size, 0};
        line << "JIT: iOS " << major << ", " << (size >> 20) << " MiB written and then made executable a piece at a time";
    }
    // The first piece proves it: a function that returns 42.
    uint8_t* writable = nullptr;
    uint8_t* code = allocate(hostPage, &writable);
    if (!code || !runs(code, writable, region.mode == Mode::toggle)) {
        region.mode = Mode::none;
        return prepared = line.str() + ", but code written there does not run; interpreting";
    }
    if (region.mode == Mode::txm) {
        // And at the region's last page.
        uint8_t* last = region.rx + region.size - hostPage;
        if (!runs(last, region.rw + region.size - hostPage, false)) {
            region.mode = Mode::none;
            return prepared = line.str() + ", but its last page does not run (prepared in part?); interpreting";
        }
    }
    return prepared = line.str();
}

bool active() { return region.mode != Mode::none; }
bool giveBackView() { return active() && takeView(nullptr); }
bool roomless() {
    std::lock_guard lock(mutex);
    return active() && !counters.views && counters.viewsRefused >= 100;
}

void setTable(const TableInfo& info) { tableInfo = info; }

void excludeRange(uint64_t start, uint64_t end) {
    std::lock_guard lock(mutex);
    excludedRanges.emplace_back(start, end);
}

void allow(GuestSpace& owner, uint64_t start, uint64_t end) {
    if (!active() || start >= windowHigh || end <= windowLow) return;
    Space* space = owner.jitSpace();
    if (!space) space = newSpace(owner);
    space->allowed.emplace_back(std::max(start, windowLow), std::min(end, windowHigh));
    markCandidates(*space, space->allowed.back());
    ++allowedCount;
}

void inherit(const GuestSpace& parent, GuestSpace& child) {
    const Space* from = parent.jitSpace();
    if (!from || from->allowed.empty()) return;
    Space* space = newSpace(child);
    space->allowed = from->allowed;
    for (const auto& range : space->allowed) markCandidates(*space, range);
    allowedCount += space->allowed.size();
}

uint64_t tableBase(const GuestSpace& owner) {
    const Space* space = owner.jitSpace();
    if (!space || !space->view) return 0;
    space->lastUse.store(mach_absolute_time(), std::memory_order_relaxed);
    return reinterpret_cast<uint64_t>(space->view) - tableInfo.low * 2;
}

bool translated(const GuestSpace& owner, uint64_t pc, uint64_t* host) {
    const Space* space = owner.jitSpace();
    if (!space || !space->view || pc - windowLow >= windowHigh - windowLow) return false;
    const uint8_t state = space->state[(pc - windowLow) / unitBytes];
    if (!(state >> ((pc >> 12) & 1) & 1)) return false;
    if (host) *host = reinterpret_cast<const uint64_t*>(space->view)[(pc - tableInfo.low) / 4];
    return true;
}

bool make(GuestSpace& owner, uint64_t pc) {
    Space* space = owner.jitSpace();
    if (!active() || !space || pc - windowLow >= windowHigh - windowLow || pc % 4) return false;
    const uint64_t unit = pc & ~(unitBytes - 1);
    const size_t index = (unit - windowLow) / unitBytes;
    space->state[index] &= uint8_t(~candidate);
    // Which of the two 4 KiB halves may be translated: code of a file, mapped executable and not writable (the
    // ranges allowed, which a change of protection to writable takes back), mapped and readable here.
    unsigned halves = 0, why = 0;
    for (unsigned half = 0; half < 2; ++half) {
        const uint64_t at = unit + half * 4096;
        const unsigned reason = !allowedRange(*space, at, at + 4096) ? 1 : !owner.mapped(at) ? 2 : !owner.backed(at) ? 3
                              : !(owner.protection(at) & GuestSpace::read) ? 4 : 0;
        if (!reason) halves |= 1u << half;
        else if (half == ((pc >> 12) & 1)) why = reason;
    }
    if (!(halves >> ((pc >> 12) & 1) & 1)) {
        std::lock_guard lock(mutex);
        ++counters.refused;
        ++counters.refusedBy[why];
        if (!counters.refusedPc) counters.refusedPc = pc;
        return false;
    }
    ++space->asked;
    if (!makeView(*space)) {
        if (!(space->state[index] & waitingBit)) {
            space->state[index] |= waitingBit;
            space->waiting.push_back(uint32_t(index));
        }
        return false;
    }
    if ((space->state[index] & halves) == halves) return true;
    uint32_t words[unitInstructions] = {};
    for (unsigned half = 0; half < 2; ++half)
        if (halves >> half & 1) std::memcpy(words + half * 1024, owner.host(unit + half * 4096), 4096);
    // What is not to be translated stays 0, udf: native code that comes there traps, and is interpreted.
    const uint64_t hash = contentHash(words, unitInstructions, unit * 0x9E3779B97F4A7C15ULL + halves);
    const Unit* found = nullptr;
    {
        std::lock_guard lock(mutex);
        for (auto [at, end] = cache.equal_range(unit); at != end; ++at)
            if (at->second->hash == hash) { found = at->second; break; }
        if (found) ++counters.reused;
    }
    if (!found) {
        const uint64_t began = mach_absolute_time();
        Translation translation;
        if (!translate(unit, words, unitInstructions, translation) && !translate(unit, words, unitInstructions, translation, true))
            return false;
        const uint64_t bytes = translation.code.size() * 4;
        std::unique_lock lock(mutex);
        uint8_t* writable = nullptr;
        uint8_t* code = unitCount.load(std::memory_order_relaxed) < maxUnits ? allocate(bytes, &writable) : nullptr;
        if (!code) {
            ++counters.full;
            lock.unlock();
            // Asked for again when the interpreter next gets here, in the region started afresh.
            space->state[index] |= candidate;
            startAfresh();
            return false;
        }
        std::memcpy(writable, translation.code.data(), bytes);
        if (!seal(code, bytes)) return false;
        auto* made = new Unit;
        made->guest = unit;
        made->hash = hash;
        made->host = reinterpret_cast<uint64_t>(code);
        made->hostBytes = uint32_t(bytes);
        made->tail = uint32_t(translation.tail * 4);
        made->starts = std::move(translation.starts);
        made->interpreted = translation.interpreted;
        const size_t count = unitCount.load(std::memory_order_relaxed);
        units[count] = made;
        unitCount.store(count + 1, std::memory_order_release);
        cache.emplace(unit, made);
        ++counters.made;
        counters.guestBytes += unitBytes;
        counters.hostBytes += bytes;
        counters.interpreted += made->interpreted;
        counters.translateTime += mach_absolute_time() - began;
        found = made;
    }
    // The unit's entries fill one page of the view.
    uint8_t* page = space->view + (unit - tableInfo.low) * 2;
    if (mprotect(page, hostPage, PROT_READ | PROT_WRITE) != 0) return false;
    auto* entries = reinterpret_cast<uint64_t*>(page);
    for (size_t i = 0; i < unitInstructions; ++i) entries[i] = found->host + uint64_t{found->starts[i]} * 4;
    std::atomic_thread_fence(std::memory_order_release);
    space->made[uint32_t(index)] = found;
    space->state[index] = uint8_t(halves);
    return true;
}

bool inView(const GuestSpace& owner, uint64_t address, uint64_t& pc) {
    const Space* space = owner.jitSpace();
    if (!space || !space->view) return false;
    const uint64_t offset = address - reinterpret_cast<uint64_t>(space->view);
    if (offset >= space->viewBytes) return false;
    pc = tableInfo.low + offset / 2;
    return true;
}

bool viewFault(GuestSpace& owner, uint64_t address, bool (*makeCommon)(uint64_t pc)) {
    uint64_t pc = 0;
    if (!inView(owner, address, pc) || pc - windowLow < windowHigh - windowLow) return false;
    Space* space = owner.jitSpace();
    const size_t page = (pc - tableInfo.low) * 2 / hostPage;
    if (!tableInfo.made[page].load(std::memory_order_acquire) && !makeCommon(pc)) return false;
    if (mprotect(space->view + page * hostPage, hostPage, PROT_READ) != 0) return false;
    std::lock_guard lock(mutex);
    ++counters.viewFaults;
    return true;
}

void invalidate(GuestSpace& owner, uint64_t start, uint64_t end, bool unmapped) {
    Space* space = owner.jitSpace();
    if (!space || start >= windowHigh || end <= windowLow) return;
    // The ranges that may be translated lose what was unmapped. A change of protection keeps them: whether
    // code may be translated is asked again when it is (writable code is not).
    if (unmapped) {
        std::vector<std::pair<uint64_t, uint64_t>> kept;
        for (const auto& [from, to] : space->allowed) {
            if (to <= start || from >= end) { kept.emplace_back(from, to); continue; }
            if (from < start) kept.emplace_back(from, start);
            if (to > end) kept.emplace_back(end, to);
        }
        space->allowed.swap(kept);
    }
    const uint64_t first = (std::max(start, windowLow) - windowLow) / unitBytes;
    const uint64_t last = (std::min(end, windowHigh) - windowLow + unitBytes - 1) / unitBytes;
    unsigned dropped = 0;
    for (uint64_t index = first; index < last; ++index) {
        const uint64_t unit = windowLow + index * unitBytes;
        const bool had = space->state[index] & 3;
        // Code still allowed is asked for again when the interpreter gets there.
        space->state[index] = allowedRange(*space, unit, unit + 4096) || allowedRange(*space, unit + 4096, unit + unitBytes) ? candidate : 0;
        if (!had || !space->view) continue;
        space->made.erase(uint32_t(index));
        // Native code that looks an address of it up faults from now on, and comes here to be made again.
        mprotect(space->view + (unit - tableInfo.low) * 2, hostPage, PROT_NONE);
        ++dropped;
    }
    if (dropped) {
        std::lock_guard lock(mutex);
        counters.invalidated += dropped;
    }
}

void release(Space* space) {
    if (!space) return;
    if (space->view) {
        munmap(space->view, space->viewBytes);
        {
            std::lock_guard views(viewsMutex);
            viewedSpaces.erase(std::find(viewedSpaces.begin(), viewedSpaces.end(), space));
        }
        --viewCount;
        ++viewsGivenBack;
    }
    delete space;
}

void setImportance(int (*importance)(const GuestSpace&)) { importanceOf = importance; }
void setRunning(bool (*running)(const GuestSpace&)) { runningNatively = running; }

bool viewed(const GuestSpace& owner) {
    const Space* space = owner.jitSpace();
    return space && space->view;
}

bool inCode(uint64_t hostPc) {
    return region.mode != Mode::none && hostPc - reinterpret_cast<uint64_t>(region.rx) < region.size;
}

bool guestCode(uint64_t hostPc, uint64_t& guestPc, bool& atStart) {
    if (!inCode(hostPc)) return false;
    const size_t count = unitCount.load(std::memory_order_acquire);
    size_t low = 0, high = count;
    while (low < high) {
        const size_t middle = (low + high) / 2;
        if (units[middle]->host <= hostPc) low = middle + 1; else high = middle;
    }
    if (!low) return false;
    const Unit& unit = *units[low - 1];
    const uint64_t offset = hostPc - unit.host;
    if (offset >= unit.hostBytes) return false;
    if (offset >= unit.tail) {
        // The jump to the next unit: it is the next instruction's to look up.
        guestPc = unit.guest + unitBytes;
        atStart = offset == unit.tail;
        return true;
    }
    const uint32_t instruction = uint32_t(offset / 4);
    const auto next = std::upper_bound(unit.starts.begin(), unit.starts.end(), instruction);
    const size_t index = size_t(next - unit.starts.begin()) - 1;
    guestPc = unit.guest + index * 4;
    atStart = unit.starts[index] == instruction;
    return true;
}

std::string statistics() {
    if (!active()) return prepared.empty() ? std::string() : "  " + prepared + "\n";
    std::lock_guard lock(mutex);
    static const mach_timebase_info_data_t base = [] { mach_timebase_info_data_t value; mach_timebase_info(&value); return value; }();
    std::ostringstream out;
    out << "  " << prepared << "\n  JIT: " << counters.made << " pieces of 8 KiB translated (" << (counters.guestBytes >> 10)
        << " KiB of guest code into " << (counters.hostBytes >> 10) << " KiB, " << (region.used >> 10) << " of "
        << (region.size >> 10) << " KiB of the region used) in " << counters.translateTime * base.numer / base.denom / 1'000'000
        << " ms, " << counters.reused << " taken from another process, " << counters.interpreted
        << " instructions left to the interpreter in them; refused " << counters.refused << " (not code that may be translated: not of a file "
        << counters.refusedBy[1] << ", not mapped " << counters.refusedBy[2] << ", no memory " << counters.refusedBy[3] << ", not readable "
        << counters.refusedBy[4] << ", writable " << counters.refusedBy[5] << ", first at 0x" << std::hex << counters.refusedPc << std::dec
        << "; allowed ranges " << allowedCount.load() << "), "
        << counters.full << " (region full; started afresh " << counters.fresh << " times); " << counters.views << " views of the table of "
        << ((tableInfo.covered - tableInfo.low) * 2 >> 20) << " MiB of addresses each (" << counters.viewsRefused
        << " refused, " << counters.viewsTaken << " taken from a process that mattered less, " << counters.viewsForRoom << " given back for the guest's addresses; " << viewCount.load() << " now, " << largestReservableGiB() << " GiB of contiguous addresses left), " << counters.viewFaults << " of their pages made readable on a fault, " << counters.invalidated
        << " pieces dropped when their mapping changed; last views (made, refused, taken: adj/asks):";
    for (unsigned i = viewEventCount > 12 ? viewEventCount - 12 : 0; i < viewEventCount; ++i)
        out << " " << viewEvents[i % 12].kind << viewEvents[i % 12].importance << "/" << viewEvents[i % 12].asked;
    out << "\n";
    return out.str();
}

} // namespace nestvane::jit
