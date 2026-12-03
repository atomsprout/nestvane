#pragma once

#include "Runtime.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace nestvane {

// The instructions ordinary compiled code is mostly made of, decoded once into a form that runs
// without looking at the encoding again: integer arithmetic and logic, moves, bitfields, selects,
// multiply and divide, branches, and loads and stores of general registers. The interpreter
// (AArch64.cpp) decodes every instruction from its bits each time it runs; an app's library that
// has no translation spent about a third of its time there. Anything not here, and every encoding
// whose result the architecture leaves open, is left to the interpreter (kind none).
struct FastInstruction {
    enum Kind : uint8_t {
        none,
        addImmediate, addShifted, addExtended, // with op set: subtraction
        logicImmediate, logicShifted,
        moveWide, address, bitfield, select, multiplyAdd, multiplyLong, divide, shiftVariable,
        branch, branchCondition, compareBranch, testBranch, branchRegister,
        loadStore, loadStorePair, loadLiteral,
        hint, barrier, threadPointer, conditionalCompare, singleSource,
        vectorLoadStore, vectorPair,
        floatArithmetic, // scalar FADD, FSUB, FMUL, FDIV, the fused forms, FCMP: op says which, size 4 or 8
        registers, // any other instruction that changes only registers: run by the interpreter's own code (registerInstruction)
    };
    Kind kind = none;
    uint8_t rd = 0, rn = 0, rm = 0, ra = 0; // ra: the third source, or the second register of a pair
    uint8_t bits = 64;                      // operand width: 32 or 64
    uint8_t op = 0;                         // which operation of the kind
    uint8_t setFlags = 0;
    uint8_t shift = 0, amount = 0;          // a shift's type and amount; an extend's option and amount
    uint8_t size = 0;                       // bytes a load or store moves
    uint8_t writeback = 0;                  // 0 none, 1 after the access (post-index), 2 before (pre-index)
    uint8_t sign = 0;                       // a load that extends the sign, to `bits`
    int64_t immediate = 0;
    uint64_t mask = 0, mask2 = 0;           // a logical immediate, or a bitfield's two masks
};

// Host memory that loads and stores go to directly (Machine::dataWindow), for a run of instructions
// in which the mappings do not change: no system call between. One entry for each of a few guest
// pages, found by the page's number, for reading and for writing; the address is looked up with its
// top byte taken off where the process has it ignored, as Android's heap pointers need (up to 2.0
// such an address never had a window, and every access through one searched the segments).
struct MemoryWindows {
    static constexpr unsigned pageShift = 14, entries = 256;
    struct Page {
        uint64_t page = UINT64_MAX; // the guest address of the page, shifted
        uint8_t* base = nullptr;    // host memory of the page's first byte
    };
    std::array<Page, entries> read{}, write{};
    // Which entries are in use, so that starting anew costs what was used: the runtime's loop starts
    // anew after every system call and fault, mostly with a handful of entries. Bit 15: for writing.
    std::array<uint16_t, 48> used{};
    unsigned usedCount = 0;
    // GuestSpace::generation when the entries were found. Host memory moves when a shared chunk gets a
    // copy of its own at the first write (the process's, or another thread's of it on a worker): an
    // entry from before would go on reading what the memory held then.
    uint64_t generation = 0;
    void set(bool forWrite, uint64_t page, uint8_t* base) {
        const unsigned index = page & (entries - 1);
        auto& entry = (forWrite ? write : read)[index];
        if (entry.page == UINT64_MAX && usedCount <= used.size()) {
            if (usedCount < used.size()) used[usedCount] = uint16_t(index | (forWrite ? 0x8000 : 0));
            ++usedCount; // one past the list's size: no longer known, everything is cleared
        }
        entry = {page, base};
    }
    void clear() {
        if (usedCount > used.size()) {
            read = {};
            write = {};
        } else {
            for (unsigned i = 0; i < usedCount; ++i) ((used[i] & 0x8000) ? write : read)[used[i] & 0x7fff] = {};
        }
        usedCount = 0;
    }
};

class GuestSpace;

// Code a worker thread may interpret: immutable instructions from `start` to `end`, at `base` in host
// memory, or, with no base, in the guest address space, fetched through its tables.
struct SpaceCode {
    uint64_t start = 0, end = 0;
    const uint8_t* base = nullptr;
};
// Interprets the decoded instructions on a worker thread, beside the main loop, with memory reached
// only through the tables of the guest address space: from cpu.pc for up to `budget` instructions,
// until an instruction that is not one of them, memory the space cannot give directly, code outside
// `code`, or `stop`. Returns how many ran; cpu.pc is at the first one that did not. A host fault in
// memory unmapped meanwhile by another thread ends the run before the instruction it happened in.
uint64_t interpretInSpace(CPU& cpu, const GuestSpace& space, const SpaceCode& code, uint64_t budget,
                          const std::atomic<bool>& stop);
// For the handler of a fault signal (SIGSEGV, SIGBUS), with its third argument: when the thread is in
// interpretInSpace, makes the thread go on, once the handler has returned, at the place that ends
// the run before the instruction the fault happened in, and returns true. The handler has to return:
// jumping out of it would leave the thread with its signals blocked and on the handler's stack for
// good, and the next fault on it would never be handled.
bool interpreterFaultRedirect(void* context);
// Why runs of interpretInSpace ended, for the statistics: counts by reason and the commonest words
// that were not decoded instructions.
std::string interpreterStops();

FastInstruction decodeFast(uint32_t word);
// Runs a decoded instruction (kind is not none) as the interpreter would: the registers, the flags,
// memory, pc and the count of retired instructions; a fault as Machine::fault leaves it. With
// windows, memory in them is reached directly, and windows are added as they are found.
void executeFast(Machine& machine, const FastInstruction& instruction, MemoryWindows* windows = nullptr);
// Runs the decoded instructions from cpu.pc on, as executeFast runs one, for as long as pc stays within
// `start` to `end` (immutable code at `base` in host memory), at most `budget` of them. Ends before
// an instruction that has no decoded form and after one that stops the CPU (a fault). Returns how
// many ran. The loop the runtime has for code without a translation calls this for the stretches
// where nothing else has to be looked at between two instructions.
uint64_t executeFastRun(Machine& machine, MemoryWindows& windows, uint64_t start, uint64_t end, const uint8_t* base, uint64_t budget);

} // namespace nestvane
