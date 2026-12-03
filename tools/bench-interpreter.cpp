// How fast the interpreter runs ordinary compiled code, the way it runs an app's library that has no
// translation: tools/interpreter-bench.c on this Mac's processor, then the same bytes in the
// interpreter with the loop the runtime uses for such code (runtime/DynamicProbe.cpp). The results
// have to agree. Prints the time of each and the interpreter's instructions a second.
//
//   tools/bench-interpreter.sh [scale] [add | mix]
//
// With `add` or `mix`, one of the two loops of tools/interpreter-loops.S instead (scale times 100 000
// rounds), and how many of the processor's cycles an instruction took: a cycle is taken from the
// additions run natively, which need one each.
#include "AArch64.hpp"
#include "FastPath.hpp"
#include "GuestSpace.hpp"
#include "Runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace nestvane;

extern "C" int64_t interpreter_bench(uint8_t* buffer, int64_t scale);
extern "C" int64_t interpreter_loop_add(uint8_t* buffer, int64_t rounds);
extern "C" int64_t interpreter_loop_mix(uint8_t* buffer, int64_t rounds);
extern const uint8_t benchStart __asm("section$start$__TEXT$__bench");
extern const uint8_t benchEnd __asm("section$end$__TEXT$__bench");

int main(int argc, char** argv) {
    const std::string which = argc > 2 ? argv[2] : "";
    const bool loop = which == "add" || which == "mix";
    const auto interpreter_bench = which == "add" ? interpreter_loop_add : which == "mix" ? interpreter_loop_mix : ::interpreter_bench;
    const int64_t scale = (argc > 1 ? std::atoll(argv[1]) : 20) * (loop ? 100000 : 1);
    // A cycle of this processor: sixteen additions that each need the one before take sixteen.
    double cycle = 0;
    if (loop) {
        std::vector<uint8_t> unused(1 << 16);
        constexpr int64_t rounds = 20'000'000;
        for (int i = 0; i < 3; ++i) {
            const auto from = std::chrono::steady_clock::now();
            interpreter_loop_add(unused.data(), rounds);
            const double each = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count() / (16.0 * rounds);
            if (!cycle || each < cycle) cycle = each;
        }
    }
    constexpr uint64_t bufferAddress = 0x1000'0000, bufferSize = 1 << 20, returnAddress = 0xdead'0000;
    constexpr unsigned execute = 1, write = 2, read = 4;

    std::vector<uint8_t> buffer(bufferSize);
    auto started = std::chrono::steady_clock::now();
    const auto expected = interpreter_bench(buffer.data(), scale);
    const auto nativeTime = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    // The code at the address it has in this process, so that its branches land where they should.
    const auto codeStart = reinterpret_cast<uint64_t>(&benchStart) & ~(pageSize - 1);
    const auto codeEnd = (reinterpret_cast<uint64_t>(&benchEnd) + pageSize - 1) & ~(pageSize - 1);
    std::vector<uint8_t> code(codeEnd - codeStart);
    std::memcpy(code.data() + (reinterpret_cast<uint64_t>(&benchStart) - codeStart), &benchStart,
                size_t(&benchEnd - &benchStart));
    Image image{codeStart, {}, {}};
    image.segments.push_back(Segment{codeStart, DenseBytes(std::move(code)), read | execute});
    Machine machine(image);
    // The buffer as an app's memory is on a device: anonymous pages of a guest address space.
    // NESTVANE_BENCH_PLAIN_MEMORY=1: plain bytes.
    const bool plainMemory = std::getenv("NESTVANE_BENCH_PLAIN_MEMORY");
    const auto machineSpace = std::make_shared<GuestSpace>();
    if (plainMemory) {
        machine.insertSegment(Segment{bufferAddress, DenseBytes(std::vector<uint8_t>(bufferSize)), read | write});
    } else {
        Segment memory{bufferAddress, {}, read | write, bufferSize, false, {}, 0, true};
        memory.anonymousPages = AnonymousPages::allocateIn(machineSpace, bufferAddress, bufferSize);
        if (!memory.anonymousPages) { std::printf("FAIL: no guest memory\n"); return 1; }
        machine.insertSegment(std::move(memory));
    }
    auto& cpu = machine.cpu;
    cpu.pc = reinterpret_cast<uint64_t>(interpreter_bench);
    cpu.x[0] = bufferAddress;
    cpu.x[1] = uint64_t(scale);
    cpu.x[30] = returnAddress;
    cpu.sp = 0x8000'0000;

    // The runtime's loop for code without a translation (DynamicProbe.cpp): the common instructions
    // from their decoded form, everything else through the full interpreter. NESTVANE_BENCH_SLOW=1
    // leaves the decoded form out, for comparison.
    const bool slow = std::getenv("NESTVANE_BENCH_SLOW");
    struct FastWord { uint64_t word = UINT64_MAX; FastInstruction instruction; };
    std::vector<FastWord> fastWords(8192);
    started = std::chrono::steady_clock::now();
    uint64_t windowStart = 0, windowEnd = 0;
    const uint8_t* window = nullptr;
    const bool noWindows = std::getenv("NESTVANE_BENCH_NO_WINDOWS");
    const bool oneByOne = std::getenv("NESTVANE_BENCH_ONE_BY_ONE");
    MemoryWindows dataWindows;  // as the runtime's loop has them between two system calls
    while (cpu.pc != returnAddress) {
        const uint8_t* bytes;
        if (cpu.pc - windowStart < windowEnd - windowStart && !(cpu.pc & 3)) bytes = window + (cpu.pc - windowStart);
        else if (!slow && machine.codeWindow(cpu.pc, windowStart, windowEnd, window)) bytes = window + (cpu.pc - windowStart);
        else { windowStart = windowEnd = 0; bytes = machine.readInstruction(cpu.pc); }
        if (!bytes) { std::printf("FAIL: no instruction at 0x%llx\n", (unsigned long long)cpu.pc); return 1; }
        // Stretches of decoded instructions in one go, as the runtime's loop runs them.
        if (!slow && !noWindows && !oneByOne && window && executeFastRun(machine, dataWindows, windowStart, windowEnd, window, 4096)) {
            if (cpu.stop != Stop::running) {
                std::printf("FAIL: stopped at 0x%llx, fault address 0x%llx\n", (unsigned long long)cpu.pc, (unsigned long long)cpu.faultAddress);
                return 1;
            }
            continue;
        }
        uint32_t word;
        std::memcpy(&word, bytes, sizeof(word));
        auto& entry = fastWords[((word ^ (word >> 16)) * 0x9e3779b9U) >> 19];
        if (entry.word != word) {
            entry.word = word;
            entry.instruction = slow ? FastInstruction{} : decodeFast(word);
        }
        if (entry.instruction.kind != FastInstruction::none) {
            executeFast(machine, entry.instruction, slow || noWindows ? nullptr : &dataWindows);
        } else if (!executeStartupInstruction(machine, word)) {
            std::printf("FAIL: the interpreter does not have %08x at 0x%llx\n", word, (unsigned long long)cpu.pc);
            return 1;
        }
        if (cpu.stop != Stop::running) {
            std::printf("FAIL: stopped at 0x%llx, fault address 0x%llx\n", (unsigned long long)cpu.pc,
                        (unsigned long long)cpu.faultAddress);
            return 1;
        }
    }
    const auto interpretedTime = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const auto result = int64_t(cpu.x[0]);
    std::printf("native %.3f s, interpreted %.3f s (%.0fx), %llu instructions, %.1f million a second\n",
                nativeTime, interpretedTime, interpretedTime / nativeTime, (unsigned long long)cpu.retired,
                double(cpu.retired) / interpretedTime / 1e6);
    if (loop)
        std::printf("  %.1f%% of native, %.2f cycles an instruction (natively %.2f; a cycle is %.3f ns)\n", 100 * nativeTime / interpretedTime,
                    interpretedTime / double(cpu.retired) / cycle, nativeTime / double(cpu.retired) / cycle, cycle * 1e9);
    if (result != expected) {
        std::printf("FAIL: result %lld, expected %lld\n", (long long)result, (long long)expected);
        return 1;
    }
    std::printf("results agree\n");

    // The same as a worker runs it (interpretInSpace): memory only through a guest address space.
    GuestSpace space;
    constexpr uint64_t guestBuffer = 0x4000'0000, guestStack = 0x5000'0000, stackSize = 0x10000;
    if (!space.mapAnonymous(guestBuffer, bufferSize, GuestSpace::read | GuestSpace::write, true) ||
        !space.mapAnonymous(guestStack - stackSize, stackSize, GuestSpace::read | GuestSpace::write, true)) {
        std::printf("FAIL: no guest address space\n");
        return 1;
    }
    CPU worker;
    worker.pc = reinterpret_cast<uint64_t>(interpreter_bench);
    worker.x[0] = guestBuffer;
    worker.x[1] = uint64_t(scale);
    worker.x[30] = returnAddress;
    worker.sp = guestStack;
    // The code too, at the address it has here, fetched through the space as a worker fetches a library's.
    const uint64_t spaceCodeStart = reinterpret_cast<uint64_t>(&benchStart) & ~(GuestSpace::page - 1);
    const uint64_t spaceCodeEnd = (reinterpret_cast<uint64_t>(&benchEnd) + GuestSpace::page - 1) & ~(GuestSpace::page - 1);
    if (!space.mapAnonymous(spaceCodeStart, spaceCodeEnd - spaceCodeStart, GuestSpace::read | GuestSpace::write, true) ||
        !space.copyIn(reinterpret_cast<uint64_t>(&benchStart), &benchStart, size_t(&benchEnd - &benchStart))) {
        std::printf("FAIL: no code in the guest address space\n");
        return 1;
    }
    space.protect(spaceCodeStart, spaceCodeEnd - spaceCodeStart, GuestSpace::read);
    const SpaceCode workerCode{reinterpret_cast<uint64_t>(&benchStart), reinterpret_cast<uint64_t>(&benchEnd), nullptr};
    std::atomic<bool> stop{false};
    uint64_t ran = 0;
    started = std::chrono::steady_clock::now();
    while (worker.pc != returnAddress) {
        const auto count = interpretInSpace(worker, space, workerCode, UINT64_MAX, stop);
        ran += count;
        if (worker.pc != returnAddress) {
            uint32_t word = 0;
            std::memcpy(&word, reinterpret_cast<const void*>(worker.pc), sizeof(word));
            std::printf("FAIL: a worker stops at 0x%llx (%08x) after %llu instructions\n", (unsigned long long)worker.pc,
                        word, (unsigned long long)ran);
            return 1;
        }
    }
    const auto workerTime = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("on a worker's terms %.3f s, %llu instructions, %.1f million a second\n", workerTime,
                (unsigned long long)ran, double(ran) / workerTime / 1e6);
    if (loop)
        std::printf("  %.1f%% of native, %.2f cycles an instruction\n", 100 * nativeTime / workerTime, workerTime / double(ran) / cycle);
    if (int64_t(worker.x[0]) != expected) {
        std::printf("FAIL: worker result %lld, expected %lld\n", (long long)worker.x[0], (long long)expected);
        return 1;
    }
    std::printf("worker results agree\n");
    return 0;
}
