#pragma once
#include <cstdint>
#include <vector>

// The optional JIT's translator: guest AArch64 code into host code that runs natively, by the rules of
// experiments/g0/e3/rewrite.py with --table --chunk-shift 20 (the form of the translations linked into
// the app, without --reuse and --split-index). The ahead-of-time translator writes assembly for whole
// files; this one writes machine code for a range of guest code at a time, a page, in memory.
//
// Registers, as in rewritten code: x25 the context, x26 the table of host code per guest instruction
// (the entry for guest pc at x26 + 2 * pc), x27 the address space's per-megabyte offsets from guest to
// host addresses, x28 scratch; sp holds a host address, x30 the guest's return address. A branch out
// of the range goes through the table, like a return or an indirect branch.
namespace nestvane::jit {

// Offsets into the context (NativeContext in NativeCode.cpp), as rewrite.py has them.
inline constexpr unsigned contextTpidr = 784, contextBase = 800, contextMemoryTable = 824, contextSpare = 848,
                          contextSvcEntry = 864, contextTrapEntry = 872, contextBorrowed = 904, contextLent = 912;

struct Translation {
    std::vector<uint32_t> code;      // host instructions, position-independent within themselves
    std::vector<uint32_t> starts;    // per guest instruction, where its translation starts, in host instructions
    unsigned interpreted = 0;        // instructions that leave native code for the interpreter
    unsigned guestInstructions = 0;
    size_t tail = 0;                 // where the jump to the instruction after the range begins
};

// Translates the guest instructions `words` at guest address `start` (a multiple of 4) to `count`
// instructions. False if a branch inside the translation does not reach (a translation with every
// branch in its long form always does). `allFar` forces the long forms.
bool translate(uint64_t start, const uint32_t* words, size_t count, Translation& out, bool allFar = false);

} // namespace nestvane::jit
