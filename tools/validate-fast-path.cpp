// The pre-decoded instructions (runtime/FastPath.cpp) against the interpreter (runtime/AArch64.cpp):
// random encodings of every kind the fast path takes, each run both ways on the same random
// registers, flags and memory, with base registers that point into memory, near its end, or
// nowhere. Registers, flags, pc, the retired count, a fault and memory must all come out the same.
// Each is also run as a row of threaded code (executeFastRun) and compared with the pre-decoded run.
#include "AArch64.hpp"
#include "FastPath.hpp"
#include "GuestSpace.hpp"
#include "Runtime.hpp"

#include <atomic>
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#include <array>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

using namespace nestvane;

namespace {

constexpr uint64_t codeAddress = 0x10000, codeSize = 0x20000, wordAddress = 0x20000;
constexpr uint64_t dataAddress = 0x200000, dataSize = 0x10000;

struct Template { uint32_t mask, value; const char* name; };
constexpr Template templates[] = {
    {0x1f800000, 0x11000000, "add/sub immediate"},  {0x1f200000, 0x0b000000, "add/sub shifted"},
    {0x1fe00000, 0x0b200000, "add/sub extended"},   {0x1f000000, 0x0a000000, "logic shifted"},
    {0x1f800000, 0x12000000, "logic immediate"},    {0x1f800000, 0x12800000, "move wide"},
    {0x1f000000, 0x10000000, "adr/adrp"},           {0x1f800000, 0x13000000, "bitfield"},
    {0x3fe00000, 0x1a800000, "conditional select"}, {0x7fe00000, 0x1b000000, "multiply-add"},
    {0x7fe00000, 0x1ac00000, "divide/shift"},       {0xff000000, 0x9b000000, "multiply long/high"},       {0x7c000000, 0x14000000, "b/bl"},
    {0xff000010, 0x54000000, "b.cond"},             {0x7e000000, 0x34000000, "cbz/cbnz"},
    {0x7e000000, 0x36000000, "tbz/tbnz"},           {0xfffffc1f, 0xd61f0000, "br"},
    {0xfffffc1f, 0xd63f0000, "blr"},                {0xfffffc1f, 0xd65f0000, "ret"},
    {0x3a000000, 0x38000000, "load/store"},         {0x3a000000, 0x28000000, "load/store pair"},
    {0x3b000000, 0x18000000, "load literal"},
    {0xfffff01f, 0xd503201f, "hint"},               {0xfffff01f, 0xd503301f, "barrier"},
    {0xffdfffe0, 0xd51bd040, "tpidr_el0"},          {0x3fe00410, 0x3a400000, "ccmp/ccmn"},
    {0x7fff0000, 0x5ac00000, "one source"},         {0x3e000000, 0x3c000000, "vector load/store"},
    {0x3e000000, 0x2c000000, "vector pair"},
    {0x0e000000, 0x0e000000, "simd/fp data"},       {0x1f800000, 0x13800000, "extract"},
    {0x0e000000, 0x0a000000, "register data"},       {0x1c000000, 0x10000000, "immediate data"},
    {0xff200c00, 0x1e200800, "fp two source s"},     {0xff200c00, 0x1e600800, "fp two source d"},
    {0xff207c00, 0x1e204000, "fp one source"},       {0x7f3ffc00, 0x1e220000, "fp from integer"},
    {0x7f3ffc00, 0x1e380000, "fp to integer"},       {0xff203c1f, 0x1e202000, "fcmp"},
    {0xbf200400, 0x0e200400, "simd three same"},     {0x9ff80400, 0x0f000400, "simd modified immediate"},
    {0x9f800400, 0x0f000400, "simd shift immediate"}, {0x9fe08400, 0x0e000400, "simd copy"},
};

// With a space, the data is anonymous pages of a guest address space, as an app's memory is on a
// device: the memory that has windows (MemoryWindows).
Machine makeMachine(uint32_t word, const std::vector<uint8_t>& code, const std::vector<uint8_t>& data,
                    const std::shared_ptr<GuestSpace>& space = nullptr) {
    constexpr unsigned execute = 1, write = 2, read = 4;
    std::vector<uint8_t> codeBytes = code;
    std::memcpy(codeBytes.data() + (wordAddress - codeAddress), &word, sizeof(word));
    Image image{wordAddress, {}, {}};
    image.segments.push_back(Segment{codeAddress, DenseBytes(std::move(codeBytes)), read | execute});
    if (!space) {
        image.segments.push_back(Segment{dataAddress, DenseBytes(std::vector<uint8_t>(data)), read | write});
        return Machine(image);
    }
    Machine machine(image);
    Segment memory{dataAddress, {}, read | write, dataSize, false, {}, 0, true};
    memory.anonymousPages = AnonymousPages::allocateIn(space, dataAddress, dataSize);
    if (!memory.anonymousPages) { std::printf("FAIL: no guest memory\n"); std::exit(1); }
    machine.insertSegment(std::move(memory));
    if (!machine.write(dataAddress, {data.data(), data.size()})) { std::printf("FAIL: guest memory not writable\n"); std::exit(1); }
    return machine;
}

} // namespace

int main(int argc, char** argv) {
    setenv("NESTVANE_ROW_WARM", "1", 1); // rows at once: each instruction is come to only twice here
    const unsigned rounds = argc > 1 ? unsigned(std::atoi(argv[1])) : 4000;
    std::mt19937_64 random(20261124);
    std::vector<uint8_t> code(codeSize), data(dataSize);
    unsigned tested = 0, failures = 0;
    const auto space = std::make_shared<GuestSpace>();
    for (const auto& form : templates) {
        unsigned decoded = 0, formFailures = 0;
        for (unsigned round = 0; round < rounds && formFailures < 5; ++round) {
            const uint32_t word = (uint32_t(random()) & ~form.mask) | form.value;
            const auto fast = decodeFast(word);
            if (fast.kind == FastInstruction::none) continue;
            ++decoded;
            for (auto& byte : code) byte = uint8_t(random());
            for (auto& byte : data) byte = uint8_t(random());
            CPU state;
            for (auto& value : state.x) {
                switch (random() % 6) {
                    case 0: value = random(); break;
                    case 1: value = random() & 0xff; break;
                    case 2: value = uint64_t(-int64_t(random() & 0xff)); break;
                    case 3: value = dataAddress + dataSize - (random() & 0x3f); break; // near the end
                    default: value = dataAddress + (random() % dataSize); break;
                }
            }
            for (auto& vector : state.v) {
                switch (random() % 4) {
                    case 0: for (auto& byte : vector) byte = uint8_t(random()); break;
                    case 1: { // doubles, small and of either sign
                        const double values[2] = {double(int64_t(random() % 2001) - 1000) / 8, double(random() % 100000) * 1e-3};
                        std::memcpy(vector.data(), values, 16);
                        break;
                    }
                    case 2: { // floats
                        float values[4];
                        for (auto& value : values) value = float(int64_t(random() % 2001) - 1000) / 4;
                        std::memcpy(vector.data(), values, 16);
                        break;
                    }
                    default: break; // zero
                }
            }
            state.sp = dataAddress + ((random() % dataSize) & ~uint64_t{15});
            state.nzcv = uint8_t(random() & 15);
            state.pc = wordAddress;
            auto interpreted = makeMachine(word, code, data);
            auto pre = makeMachine(word, code, data);
            interpreted.cpu = state;
            pre.cpu = state;
            if (!executeStartupInstruction(interpreted, word)) {
                std::printf("FAIL %s %08x: the fast path takes an instruction the interpreter does not have\n", form.name, word);
                ++formFailures;
                continue;
            }
            executeFast(pre, fast);
            const auto* a = interpreted.read(dataAddress, dataSize, 4);
            const auto* b = pre.read(dataAddress, dataSize, 4);
            const bool sameMemory = a && b && std::memcmp(a, b, dataSize) == 0;
            // The same instruction as a row of threaded code of its own (executeFastRun), against the above.
            auto row = makeMachine(word, code, data, space);
            row.cpu = state;
            MemoryWindows windows;
            const uint64_t ran = executeFastRun(row, windows, wordAddress, wordAddress + 4, reinterpret_cast<const uint8_t*>(&word), 1);
            // And once more from the same state with the memory windows the first run left: the handlers
            // that read and write through a window directly.
            bool again = row.write(dataAddress, {data.data(), data.size()});
            row.cpu = state;
            again = again && executeFastRun(row, windows, wordAddress, wordAddress + 4, reinterpret_cast<const uint8_t*>(&word), 1) == 1;
            const auto* c = row.read(dataAddress, dataSize, 4);
            if (!again || ran != 1 || !(row.cpu == pre.cpu) || !b || !c || std::memcmp(b, c, dataSize) != 0) {
                ++formFailures;
                std::printf("FAIL %s %08x: threaded differs from one by one (ran %llu, pc %llx / %llx, retired %llu / %llu, stop %d / %d)\n",
                            form.name, word, (unsigned long long)ran, (unsigned long long)row.cpu.pc, (unsigned long long)pre.cpu.pc,
                            (unsigned long long)row.cpu.retired, (unsigned long long)pre.cpu.retired, int(row.cpu.stop), int(pre.cpu.stop));
                continue;
            }
            if (interpreted.cpu == pre.cpu && sameMemory) continue;
            ++formFailures;
            std::printf("FAIL %s %08x:%s\n", form.name, word, sameMemory ? "" : " memory differs");
            const auto& x = interpreted.cpu;
            const auto& y = pre.cpu;
            for (unsigned i = 0; i < 31; ++i)
                if (x.x[i] != y.x[i]) std::printf("  x%u interpreter %016llx fast %016llx (was %016llx)\n", i,
                                                  (unsigned long long)x.x[i], (unsigned long long)y.x[i], (unsigned long long)state.x[i]);
            if (x.sp != y.sp) std::printf("  sp %llx / %llx\n", (unsigned long long)x.sp, (unsigned long long)y.sp);
            if (x.pc != y.pc) std::printf("  pc %llx / %llx\n", (unsigned long long)x.pc, (unsigned long long)y.pc);
            if (x.nzcv != y.nzcv) std::printf("  nzcv %x / %x (was %x)\n", x.nzcv, y.nzcv, state.nzcv);
            if (x.retired != y.retired) std::printf("  retired %llu / %llu\n", (unsigned long long)x.retired, (unsigned long long)y.retired);
            if (x.stop != y.stop || x.faultAddress != y.faultAddress)
                std::printf("  stop %d / %d, fault %llx / %llx\n", int(x.stop), int(y.stop),
                            (unsigned long long)x.faultAddress, (unsigned long long)y.faultAddress);
            if (!(x == y) && x.x == y.x && x.sp == y.sp && x.pc == y.pc && x.nzcv == y.nzcv) std::printf("  other state differs\n");
        }
        std::printf("%-20s %5u decoded, %u failures\n", form.name, decoded, formFailures);
        tested += decoded;
        failures += formFailures;
    }
    // Small programs of register instructions and branches, with loops: rows that go on to one another,
    // a compare and the conditional branch after it done as one, and budgets that end in the middle,
    // against the same instructions one by one.
    {
        unsigned programs = 0, programFailures = 0;
        const auto filler = [&] {
            for (;;) {
                uint32_t word = uint32_t(random());
                switch (random() % 3) {
                    case 0: word = (word & 0xe0c0ffff) | 0x0b000000 | (random() % 3 ? 0 : word & 0x00007c00) | (word & 0x001f0000); break; // add, sub: registers
                    case 1: word = (word & 0xe07fffff) | 0x11000000; break;                                                       // add, sub: a constant
                    default: word = (word & 0xe0e0ffff) | 0x0a000000 | (word & 0x001f0000); break;                                // and, orr, eor
                }
                if (random() % 4 == 0) word &= ~uint32_t{0xfc00}; // no shift
                const auto f = decodeFast(word);
                if (f.kind == FastInstruction::addImmediate || f.kind == FastInstruction::addShifted || f.kind == FastInstruction::logicShifted) return word;
            }
        };
        const auto compare = [&] {
            for (;;) {
                uint32_t word = uint32_t(random());
                word = random() % 2 ? (word & 0x807fffff) | 0x71000000 : (word & 0x801f03ff) | 0x6b000000; // subs: a constant, registers
                if (random() % 2) word |= 31; // cmp
                if (decodeFast(word).kind != FastInstruction::none) return word;
            }
        };
        const auto offset19 = [](int words) { return (uint32_t(words) & 0x7ffff) << 5; };
        for (unsigned round = 0; round < rounds * 5 && programFailures < 5; ++round) {
            std::array<uint32_t, 12> words{};
            for (auto& word : words) word = filler();
            words[1] = compare();
            words[2] = 0x54000000 | offset19(2) | uint32_t(random() % 16);
            words[4] = random() % 2 ? (uint32_t(random()) & 0x8100001f) | 0x34000000 | offset19(2)          // cbz, cbnz
                                    : (uint32_t(random()) & 0x81f8001f) | 0x36000000 | ((2 & 0x3fff) << 5); // tbz, tbnz
            words[6] = compare();
            static constexpr int back[] = {1, 2, -2, -6};
            words[7] = 0x54000000 | offset19(back[random() % 4]) | uint32_t(random() % 16);
            words[8] = (random() % 2 ? 0x94000000 : 0x14000000) | 2; // bl, b
            const uint64_t budget = std::array<uint64_t, 5>{2, 3, 7, 40, 300}[random() % 5];
            CPU state;
            for (auto& value : state.x) value = random() % 3 ? random() % 5 : random();
            state.sp = dataAddress;
            state.nzcv = uint8_t(random() & 15);
            state.pc = wordAddress;
            const uint64_t end = wordAddress + words.size() * 4;
            auto one = makeMachine(words[0], code, data);
            auto row = makeMachine(words[0], code, data, space);
            one.cpu = state;
            row.cpu = state;
            uint64_t steps = 0;
            while (steps < budget && one.cpu.pc - wordAddress < end - wordAddress) {
                executeFast(one, decodeFast(words[(one.cpu.pc - wordAddress) / 4]));
                ++steps;
            }
            MemoryWindows windows;
            const uint64_t ran = executeFastRun(row, windows, wordAddress, end, reinterpret_cast<const uint8_t*>(words.data()), budget);
            ++programs;
            if (ran == steps && row.cpu == one.cpu) continue;
            ++programFailures;
            std::printf("FAIL program (budget %llu): ran %llu / %llu, pc %llx / %llx, nzcv %x / %x, retired %llu / %llu\n  words:",
                        (unsigned long long)budget, (unsigned long long)ran, (unsigned long long)steps, (unsigned long long)row.cpu.pc,
                        (unsigned long long)one.cpu.pc, row.cpu.nzcv, one.cpu.nzcv, (unsigned long long)row.cpu.retired,
                        (unsigned long long)one.cpu.retired);
            for (const auto word : words) std::printf(" %08x", word);
            std::printf("\n");
            for (unsigned i = 0; i < 31; ++i)
                if (row.cpu.x[i] != one.cpu.x[i]) std::printf("  x%u rows %016llx one by one %016llx (was %016llx)\n", i,
                                                              (unsigned long long)row.cpu.x[i], (unsigned long long)one.cpu.x[i], (unsigned long long)state.x[i]);
        }
        std::printf("%-20s %5u run, %u failures\n", "programs in rows", programs, programFailures);
        tested += programs;
        failures += programFailures;
    }
    // On a worker's terms (interpretInSpace), memory the page does not allow: the access is a host
    // fault, the run ends before that instruction with nothing of it done, and the thread can take
    // the next fault too (the handler returns; it does not jump out).
    {
        unsigned faultFailures = 0;
        struct sigaction action{};
        action.sa_sigaction = [](int, siginfo_t*, void* context) {
            if (!interpreterFaultRedirect(context)) _exit(3);
        };
        action.sa_flags = SA_SIGINFO;
        sigfillset(&action.sa_mask);
        sigaction(SIGSEGV, &action, nullptr);
        sigaction(SIGBUS, &action, nullptr);
        GuestSpace memory;
        constexpr uint64_t guest = 0x4000'0000, codeAt = 0x7000'0000;
        if (!memory.mapAnonymous(guest, GuestSpace::page, GuestSpace::read | GuestSpace::write, true)) {
            std::printf("FAIL: no guest address space\n");
            return 1;
        }
        // add x3, x3, #1; str x1, [x0]; add x3, x3, #1; ldp x4, x5, [x0]; add x3, x3, #1; ldr x2, [x0, #8]; add x3, x3, #1
        const std::array<uint32_t, 7> words{0x91000463, 0xf9000001, 0x91000463, 0xa9401404, 0x91000463, 0xf9400402, 0x91000463};
        const SpaceCode spaceCode{codeAt, codeAt + words.size() * 4, reinterpret_cast<const uint8_t*>(words.data())};
        std::atomic<bool> stop{false};
        const auto expect = [&](const char* what, bool ok) {
            if (ok) return;
            ++faultFailures;
            std::printf("FAIL worker fault: %s\n", what);
        };
        for (unsigned round = 0; round < 3; ++round) {
            CPU worker;
            worker.pc = codeAt;
            worker.x[0] = guest;
            worker.x[1] = 0x1234 + round;
            worker.x[4] = worker.x[5] = 77;
            memory.protect(guest, GuestSpace::page, GuestSpace::read);
            uint64_t ran = interpretInSpace(worker, memory, spaceCode, 100, stop);
            expect("a store to a page that is read-only ends the run before it", ran == 1 && worker.pc == codeAt + 4 && worker.x[3] == 1);
            memory.protect(guest, GuestSpace::page, 0);
            ran = interpretInSpace(worker, memory, spaceCode, 100, stop);
            expect("and again, on the same thread, for a page with no access", ran == 0 && worker.pc == codeAt + 4);
            memory.protect(guest, GuestSpace::page, GuestSpace::write);
            // (the host gives reading with writing; the pair then loads what the store wrote)
            memory.protect(guest, GuestSpace::page, GuestSpace::read | GuestSpace::write);
            ran = interpretInSpace(worker, memory, spaceCode, 100, stop);
            expect("with the page allowed it runs to the end", ran == 6 && worker.pc == codeAt + 28 && worker.x[3] == 4 &&
                                                                  worker.x[4] == 0x1234 + round && worker.x[2] == worker.x[5]);
            sigset_t now;
            pthread_sigmask(SIG_SETMASK, nullptr, &now);
            expect("no signal is left blocked", !sigismember(&now, SIGSEGV) && !sigismember(&now, SIGBUS) && !sigismember(&now, SIGUSR1));
        }
        expect("each of the six was a host fault", interpreterStops().find("host fault 6,") != std::string::npos);
        std::printf("%-20s %5u run, %u failures\n", "worker faults", 3u, faultFailures);
        tested += 3;
        failures += faultFailures;
    }
    std::printf("fast path: %u instructions compared, %u failures\n", tested, failures);
    return failures ? 1 : 0;
}
