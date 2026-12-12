#include "StallWatch.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mutex>
#include <pthread.h>
#include <sstream>
#include <thread>
#include <unistd.h>
#include <vector>

namespace nestvane::stall {

Beat beat;

namespace {
std::string reportDirectory, reportHead;
std::atomic_bool guestWanted{false};
std::mutex quietMutex;
std::string quietFile;

constexpr unsigned maxThreads = 96, maxFrames = 40;

struct Captured {
    thread_t port = MACH_PORT_NULL;
    unsigned frames = 0;
    std::array<uint64_t, maxFrames> pc{};
    uint64_t sp = 0;
    integer_t runState = 0, flags = 0;
    int64_t userMicroseconds = 0, systemMicroseconds = 0;
};

uint64_t stripped(uint64_t address) { return address & 0x0000'007f'ffff'ffffULL; }

// Reads another thread's memory without a fault when the address is bad.
bool peek(uint64_t address, uint64_t (&pair)[2]) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), vm_address_t(address), sizeof(pair), vm_address_t(pair), &got) == KERN_SUCCESS &&
           got == sizeof(pair);
}

// One thread's stack by its frame pointers. The thread is suspended meanwhile, and nothing here
// allocates: the thread may hold the allocator's lock.
void capture(Captured& out) {
    if (thread_suspend(out.port) != KERN_SUCCESS) return;
#if defined(__arm64__)
    arm_thread_state64_t registers{};
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(out.port, ARM_THREAD_STATE64, thread_state_t(&registers), &count) == KERN_SUCCESS) {
        uint64_t pc = stripped(arm_thread_state64_get_pc(registers));
        uint64_t lr = stripped(arm_thread_state64_get_lr(registers));
        uint64_t fp = stripped(arm_thread_state64_get_fp(registers));
        out.sp = arm_thread_state64_get_sp(registers);
        out.pc[out.frames++] = pc;
        // The link register is the caller only in a leaf; it is shown as a frame of its own, marked.
        out.pc[out.frames++] = lr;
        while (out.frames < maxFrames && fp && !(fp & 7)) {
            uint64_t pair[2];
            if (!peek(fp, pair)) break;
            const uint64_t next = stripped(pair[0]), from = stripped(pair[1]);
            if (!from) break;
            out.pc[out.frames++] = from;
            if (next <= fp) break;
            fp = next;
        }
    }
#endif
    thread_resume(out.port);
}

void describe(std::ostream& text, uint64_t address) {
    char line[160];
    Dl_info info{};
    if (address && dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname) {
        const char* image = std::strrchr(info.dli_fname, '/');
        image = image ? image + 1 : info.dli_fname;
        std::snprintf(line, sizeof(line), "0x%llx %s + 0x%llx", static_cast<unsigned long long>(address), image,
                      static_cast<unsigned long long>(address - reinterpret_cast<uint64_t>(info.dli_fbase)));
        text << line;
        if (info.dli_sname)
            text << " (" << info.dli_sname << " + " << address - reinterpret_cast<uint64_t>(info.dli_saddr) << ")";
    } else {
        // Translated code of the guest, a JIT region, or nothing at all.
        std::snprintf(line, sizeof(line), "0x%llx (no image)", static_cast<unsigned long long>(address));
        text << line;
    }
}

// The images and where they are loaded: what `atos -o <dSYM> -l <address>` needs afterwards.
void describeImages(std::ostream& text) {
    text << "== Images (name, load address, UUID)\n";
    const uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const char* name = _dyld_get_image_name(i);
        const auto* header = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i));
        if (!name || !header) continue;
        // The system's own libraries are the same on every device of one iOS: only ours are listed.
        if (std::strstr(name, "/System/") || std::strstr(name, "/usr/lib/")) continue;
        const char* shortName = std::strrchr(name, '/');
        char line[200];
        std::snprintf(line, sizeof(line), "  %s 0x%llx ", shortName ? shortName + 1 : name,
                      static_cast<unsigned long long>(reinterpret_cast<uint64_t>(header)));
        text << line;
        const auto* command = reinterpret_cast<const load_command*>(header + 1);
        for (uint32_t c = 0; c < header->ncmds; ++c) {
            if (command->cmd == LC_UUID) {
                const auto* uuid = reinterpret_cast<const uuid_command*>(command);
                for (unsigned b = 0; b < 16; ++b) {
                    std::snprintf(line, sizeof(line), "%02X", uuid->uuid[b]);
                    text << line;
                }
                break;
            }
            command = reinterpret_cast<const load_command*>(reinterpret_cast<const uint8_t*>(command) + command->cmdsize);
        }
        text << '\n';
    }
}

std::string timeStamp(const char* format) {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
    localtime_r(&now, &parts);
    char text[64];
    std::strftime(text, sizeof(text), format, &parts);
    return text;
}

bool append(const std::string& path, const std::string& text) {
    const int file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (file < 0) return false;
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t wrote = ::write(file, text.data() + done, text.size() - done);
        if (wrote <= 0) break;
        done += size_t(wrote);
    }
    ::fsync(file);
    ::close(file);
    return done == text.size();
}
} // namespace

void setDirectory(std::string directory) { reportDirectory = std::move(directory); }
const std::string& directory() { return reportDirectory; }
bool guestStateWanted() { return guestWanted.load(std::memory_order_relaxed) && guestWanted.exchange(false); }
void deliverGuestState(const std::string& text) {
    std::string file;
    {
        std::lock_guard lock(quietMutex);
        file = quietFile;
    }
    if (!file.empty()) append(file, "\n== Guest threads (written by the main loop)\n" + text + "\n== End of the guest threads\n");
}
void note(const std::string& text) {
    if (!reportDirectory.empty()) append(reportDirectory + "/" + stateFile, timeStamp("%H:%M:%S ") + text + "\n");
}
void setHead(std::string head) { reportHead = std::move(head); }
const std::string& head() { return reportHead; }

std::string hostThreads(uint64_t mainLoopThread) {
    static std::array<Captured, maxThreads> captured;
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return "  (the threads could not be listed)\n";
    const thread_t self = mach_thread_self();
    unsigned kept = 0;
    for (mach_msg_type_number_t i = 0; i < count && kept < maxThreads; ++i) {
        if (threads[i] == self) continue;
        captured[kept] = {};
        captured[kept].port = threads[i];
        thread_basic_info_data_t basic{};
        mach_msg_type_number_t size = THREAD_BASIC_INFO_COUNT;
        if (thread_info(threads[i], THREAD_BASIC_INFO, thread_info_t(&basic), &size) == KERN_SUCCESS) {
            captured[kept].runState = basic.run_state;
            captured[kept].flags = basic.flags;
            captured[kept].userMicroseconds = int64_t(basic.user_time.seconds) * 1'000'000 + basic.user_time.microseconds;
            captured[kept].systemMicroseconds = int64_t(basic.system_time.seconds) * 1'000'000 + basic.system_time.microseconds;
        }
        ++kept;
    }
    // Suspended one at a time, each for the few microseconds its stack takes.
    for (unsigned i = 0; i < kept; ++i) capture(captured[i]);

    std::ostringstream text;
    static const char* const runStates[] = {"?", "running", "stopped", "waiting", "uninterruptible", "halted"};
    for (unsigned i = 0; i < kept; ++i) {
        const auto& thread = captured[i];
        char name[64] = "";
        uint64_t id = 0;
        if (const pthread_t handle = pthread_from_mach_thread_np(thread.port)) {
            pthread_getname_np(handle, name, sizeof(name));
            pthread_threadid_np(handle, &id);
        }
        text << "-- thread " << id << (name[0] ? " \"" : "") << name << (name[0] ? "\"" : "")
             << (mainLoopThread && id == mainLoopThread ? " [the main loop]" : "") << ", "
             << (thread.runState >= 1 && thread.runState <= 5 ? runStates[thread.runState] : "?")
             << (thread.flags & TH_FLAGS_SWAPPED ? ", swapped" : "") << (thread.flags & TH_FLAGS_IDLE ? ", idle" : "")
             << ", user " << thread.userMicroseconds / 1000 << " ms, system " << thread.systemMicroseconds / 1000 << " ms\n";
        for (unsigned f = 0; f < thread.frames; ++f) {
            text << (f == 1 ? "   lr " : "      ");
            describe(text, thread.pc[f]);
            text << '\n';
        }
    }
    for (mach_msg_type_number_t i = 0; i < count; ++i) mach_port_deallocate(mach_task_self(), threads[i]);
    mach_port_deallocate(mach_task_self(), self);
    vm_deallocate(mach_task_self(), vm_address_t(threads), count * sizeof(thread_t));
    return text.str();
}

struct Watch::State {
    Options options;
    uint64_t mainLoop = 0;
    std::thread thread;
    mutable std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::string last;

    std::string lastCall() const {
        const uint64_t call = beat.call.load(std::memory_order_relaxed);
        const uint64_t at = beat.callTurn.load(std::memory_order_relaxed), now = beat.turns.load(std::memory_order_relaxed);
        std::ostringstream text;
        text << "The system call last begun: number " << (call >> 48) << " by process " << ((call >> 24) & 0xffffff)
             << ", thread " << (call & 0xffffff) << ", " << now - at << " turns of the main loop ago"
             << (now == at ? " (the loop has not finished a turn since: it is in this call or right after it)" : "") << "\n";
        return text.str();
    }

    void run() {
        pthread_setname_np("nestvane.stall-watch");
        using namespace std::chrono;
        uint64_t seen = beat.turns.load(std::memory_order_relaxed);
        uint64_t seenCall = beat.callTurn.load(std::memory_order_relaxed);
        unsigned quiet = 0;
        unsigned still = 0;
        std::string file;
        auto before = steady_clock::now();
        std::unique_lock lock(mutex);
        while (!stopping) {
            wake.wait_for(lock, seconds(1));
            if (stopping) break;
            const auto now = steady_clock::now();
            // A second that took three: this thread stood still too (the app was suspended, or a
            // debugger held it). Nothing is known about the main loop in that time.
            const bool gap = now - before > seconds(3);
            if (gap) {
                note("the whole process stood still for about " +
                     std::to_string(duration_cast<seconds>(now - before).count() - 1) +
                     " s until now (suspended by iOS, or held by a debugger)");
            }
            before = now;
            const uint64_t turns = beat.turns.load(std::memory_order_relaxed);
            if (turns != seen || gap) {
                if (!file.empty() && turns != seen) {
                    append(file, "\n== The main loop moved again after about " + std::to_string(still) + " s, at " +
                                     timeStamp("%H:%M:%S") + "\n");
                }
                file.clear();
                seen = turns;
                still = 0;
                // The loop turns. Has any guest thread begun a system call?
                const uint64_t callTurn = beat.callTurn.load(std::memory_order_relaxed);
                if (callTurn != seenCall || gap) {
                    seenCall = callTurn;
                    quiet = 0;
                } else if (++quiet == options.lasting && !reportDirectory.empty()) {
                    lock.unlock();
                    std::ostringstream text;
                    text << "Nestvane stall report, " << timeStamp("%Y-%m-%d %H:%M:%S %z") << "\n" << options.head
                         << lastingMark << ": the main loop turns (turn " << turns << "), but no guest thread has begun a system call for "
                         << options.lasting << " s.\n" << lastCall() << "\n== Host threads\n" << hostThreads(mainLoop) << "\n";
                    describeImages(text);
                    const std::string path = reportDirectory + "/stall-" + timeStamp("%Y%m%d-%H%M%S") + ".txt";
                    if (append(path, text.str())) {
                        {
                            std::lock_guard keep(quietMutex);
                            quietFile = path;
                        }
                        guestWanted.store(true);
                        std::lock_guard keep(mutex);
                        last = path;
                    }
                    lock.lock();
                }
                continue;
            }
            ++still;
            if (still == options.first) {
                lock.unlock();
                // Once more a little later: both threads may just have come back from a suspension.
                std::this_thread::sleep_for(milliseconds(200));
                if (beat.turns.load(std::memory_order_relaxed) == seen && !reportDirectory.empty()) {
                    std::ostringstream text;
                    text << "Nestvane stall report, " << timeStamp("%Y-%m-%d %H:%M:%S %z") << "\n" << options.head
                         << "The main loop has not finished a turn for " << options.first << " s (turn " << seen << ").\n"
                         << lastCall() << "\n== Host threads\n" << hostThreads(mainLoop) << "\n";
                    describeImages(text);
                    const std::string path = reportDirectory + "/stall-" + timeStamp("%Y%m%d-%H%M%S") + ".txt";
                    if (append(path, text.str())) {
                        file = path;
                        std::lock_guard keep(mutex);
                        last = path;
                    }
                }
                lock.lock();
            } else if (still == options.lasting && !file.empty()) {
                lock.unlock();
                // The stacks again first: they are safe to take. Then the guest's threads, which are read
                // from the main loop's own data while it is not looked after: that can fail, and what was
                // written before it stays.
                append(file, std::string("\n") + lastingMark + " after " + std::to_string(options.lasting) + " s, at " +
                                 timeStamp("%H:%M:%S") + "\n" + lastCall() + "\n== Host threads\n" + hostThreads(mainLoop) +
                                 "\n== Guest threads (read without the main loop; if nothing follows, reading them failed)\n");
                if (options.guestState) append(file, options.guestState() + "\n== End of the guest threads\n");
                lock.lock();
            }
        }
    }
};

Watch::Watch(Options options) : state(std::make_unique<State>()) {
    state->options = std::move(options);
    pthread_threadid_np(pthread_self(), &state->mainLoop);
    if (!reportDirectory.empty()) {
        ::unlink((reportDirectory + "/" + stateFile).c_str());
        note("Android starts, " + timeStamp("%Y-%m-%d"));
    }
    state->thread = std::thread([state = state.get()] { state->run(); });
}

Watch::~Watch() {
    {
        std::lock_guard lock(state->mutex);
        state->stopping = true;
    }
    state->wake.notify_all();
    state->thread.join();
}

std::string Watch::lastReport() const {
    std::lock_guard lock(state->mutex);
    return state->last;
}

} // namespace nestvane::stall
