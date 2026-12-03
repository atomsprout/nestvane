#include "FastPath.hpp"
#include "AArch64.hpp"
#include "GuestSpace.hpp"

#include <csetjmp>
#include <csignal>
#include <sys/ucontext.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <bit>
#include <cmath>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>
#include <type_traits>

namespace nestvane {
namespace {

constexpr uint64_t ones(unsigned bits) { return bits >= 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1; }

constexpr uint64_t signExtend(uint64_t value, unsigned bits) {
    const uint64_t sign = uint64_t{1} << (bits - 1);
    return ((value & ones(bits)) ^ sign) - sign;
}

constexpr uint64_t rotateRight(uint64_t value, unsigned amount, unsigned bits) {
    value &= ones(bits);
    amount %= bits;
    return amount ? ((value >> amount) | (value << (bits - amount))) & ones(bits) : value;
}

// The architecture's DecodeBitMasks: the masks of a logical immediate or of a bitfield move.
bool bitMasks(unsigned n, unsigned imms, unsigned immr, bool immediate, unsigned bits, uint64_t& wmask, uint64_t& tmask) {
    const unsigned combined = (n << 6) | (~imms & 63);
    if (!combined) return false;
    unsigned length = 31 - unsigned(__builtin_clz(combined));
    if (length < 1) return false;
    const unsigned levels = (1U << length) - 1;
    if (immediate && (imms & levels) == levels) return false;
    const unsigned s = imms & levels, r = immr & levels, element = 1U << length;
    if (element > bits) return false;
    const unsigned difference = (s - r) & levels;
    const uint64_t welem = ones(s + 1), telem = ones(difference + 1);
    uint64_t w = rotateRight(welem, r, element), t = telem;
    for (unsigned at = element; at < bits; at *= 2) {
        w |= w << at;
        t |= t << at;
    }
    wmask = w & ones(bits);
    tmask = t & ones(bits);
    return true;
}

inline uint64_t shifted(uint64_t value, unsigned type, unsigned amount, unsigned bits) {
    value &= ones(bits);
    switch (type) {
        case 0: return (value << amount) & ones(bits);
        case 1: return value >> amount;
        case 2: return uint64_t(int64_t(signExtend(value, bits)) >> amount) & ones(bits);
        default: return rotateRight(value, amount, bits);
    }
}

inline uint64_t extended(uint64_t value, unsigned option, unsigned amount, unsigned bits) {
    switch (option) {
        case 0: value &= 0xff; break;
        case 1: value &= 0xffff; break;
        case 2: value &= 0xffffffff; break;
        case 4: value = signExtend(value, 8); break;
        case 5: value = signExtend(value, 16); break;
        case 6: value = signExtend(value, 32); break;
        default: break;
    }
    return (value << amount) & ones(bits);
}

[[clang::always_inline]] inline bool condition(uint8_t nzcv, unsigned code) {
    const bool n = nzcv & 8, z = nzcv & 4, c = nzcv & 2, v = nzcv & 1;
    bool match = true;
    switch (code >> 1) {
        case 0: match = z; break;
        case 1: match = c; break;
        case 2: match = n; break;
        case 3: match = v; break;
        case 4: match = c && !z; break;
        case 5: match = n == v; break;
        case 6: match = n == v && !z; break;
        case 7: return true;
    }
    return code & 1 ? !match : match;
}

// The architecture's AddWithCarry, for additions and (with the second operand inverted and a carry
// of one) subtractions. Sets the flags when asked.
[[clang::always_inline]] inline uint64_t addWithCarry(CPU& cpu, uint64_t a, uint64_t b, bool carry, unsigned bits, bool setFlags) {
#if defined(__aarch64__)
    // The host is the same architecture: its ADDS and SUBS leave the flags the guest's would, and
    // a + b + 1 is a - ~b. Read at once, in the same statement, before anything else changes them.
    if (setFlags && (bits == 64 || bits == 32)) {
        uint64_t result, flags;
        if (bits == 64) {
            if (carry) __asm__("subs %0, %2, %3\n\tmrs %1, nzcv" : "=&r"(result), "=&r"(flags) : "r"(a), "r"(~b) : "cc");
            else __asm__("adds %0, %2, %3\n\tmrs %1, nzcv" : "=&r"(result), "=&r"(flags) : "r"(a), "r"(b) : "cc");
        } else {
            if (carry) __asm__("subs %w0, %w2, %w3\n\tmrs %1, nzcv" : "=&r"(result), "=&r"(flags) : "r"(a), "r"(~b) : "cc");
            else __asm__("adds %w0, %w2, %w3\n\tmrs %1, nzcv" : "=&r"(result), "=&r"(flags) : "r"(a), "r"(b) : "cc");
        }
        cpu.nzcv = uint8_t(flags >> 28);
        return result;
    }
#endif
    a &= ones(bits);
    b &= ones(bits);
    const unsigned __int128 sum = (unsigned __int128)a + b + carry;
    const uint64_t result = uint64_t(sum) & ones(bits);
    if (setFlags) {
        const bool carryOut = bits == 64 ? bool(sum >> 64) : bool(uint64_t(sum) >> bits);
        const uint64_t sign = uint64_t{1} << (bits - 1);
        const bool overflow = (~(a ^ b) & (a ^ result) & sign) != 0;
        cpu.nzcv = ((result & sign) ? 8 : 0) | (result == 0 ? 4 : 0) | (carryOut ? 2 : 0) | (overflow ? 1 : 0);
    }
    return result;
}

inline uint64_t readZero(const CPU& cpu, unsigned n) { return n < 31 ? cpu.x[n] : 0; }
inline uint64_t readStack(const CPU& cpu, unsigned n) { return n < 31 ? cpu.x[n] : cpu.sp; }
inline void writeZero(CPU& cpu, unsigned n, uint64_t value, unsigned bits) {
    if (n < 31) cpu.x[n] = value & ones(bits);
}
inline void writeStack(CPU& cpu, unsigned n, uint64_t value, unsigned bits) {
    if (n < 31) cpu.x[n] = value & ones(bits);
    else cpu.sp = value & ones(bits);
}

// Entries from before host memory of the address space last moved are dropped.
inline void refresh(const Machine& machine, MemoryWindows& windows) {
    const uint64_t now = machine.space ? machine.space->generation() : 0;
    if (windows.generation != now) [[unlikely]] {
        windows.clear();
        windows.generation = now;
    }
}

// The page of a window that a successful access of `address` was in, for the next ones.
void remember(const Machine& machine, MemoryWindows& windows, uint64_t address, bool forWrite) {
    constexpr uint64_t size = uint64_t{1} << MemoryWindows::pageShift;
    uint64_t start = 0, end = 0;
    uint8_t* base = nullptr;
    if (!machine.dataWindow(address, forWrite, start, end, base)) return;
    refresh(machine, windows); // finding a window for writing gives shared memory a copy of its own
    const uint64_t page = address & ~(size - 1);
    if (page < start || end - page < size) return;
    windows.set(forWrite, address >> MemoryWindows::pageShift, base + (page - start));
}

// A load or a store of up to 8 bytes, through a window when there is one.
inline bool load(Machine& machine, MemoryWindows* windows, uint64_t address, unsigned size, uint64_t& value) {
    constexpr uint64_t mask = (uint64_t{1} << MemoryWindows::pageShift) - 1;
    if (windows) {
        refresh(machine, *windows);
        const uint64_t plain = machine.dataAddress(address);
        const auto& entry = windows->read[(plain >> MemoryWindows::pageShift) & (MemoryWindows::entries - 1)];
        if (entry.page == plain >> MemoryWindows::pageShift && (plain & mask) + size <= mask + 1) [[likely]] {
            std::memcpy(&value, entry.base + (plain & mask), size);
            return true;
        }
    }
    if (!machine.readInto(address, {reinterpret_cast<uint8_t*>(&value), size})) return false;
    if (windows) {
        refresh(machine, *windows); // the access itself may have given the memory host pages
        remember(machine, *windows, machine.dataAddress(address), false);
    }
    return true;
}

inline bool store(Machine& machine, MemoryWindows* windows, uint64_t address, unsigned size, uint64_t value) {
    constexpr uint64_t mask = (uint64_t{1} << MemoryWindows::pageShift) - 1;
    if (windows) {
        refresh(machine, *windows);
        const uint64_t plain = machine.dataAddress(address);
        const auto& entry = windows->write[(plain >> MemoryWindows::pageShift) & (MemoryWindows::entries - 1)];
        if (entry.page == plain >> MemoryWindows::pageShift && (plain & mask) + size <= mask + 1) [[likely]] {
            std::memcpy(entry.base + (plain & mask), &value, size);
            return true;
        }
    }
    if (!machine.write(address, {reinterpret_cast<const uint8_t*>(&value), size})) return false;
    if (windows) remember(machine, *windows, machine.dataAddress(address), true);
    if (windows) refresh(machine, *windows);
    return true;
}

// Loads and stores of one SIMD and floating-point register: B, H, S, D or Q. A load writes the whole
// register, zeros above what it loads.
FastInstruction decodeVectorLoadStore(uint32_t word) {
    FastInstruction f;
    const unsigned size = word >> 30, opc = (word >> 22) & 3;
    if (opc >= 2 && size) return f;              // only Q has the high bit of opc
    f.size = uint8_t(opc >= 2 ? 16 : 1U << size);
    f.op = opc & 1;                               // 1: load
    f.rd = word & 31;
    f.rn = (word >> 5) & 31;
    const unsigned scale = f.size == 16 ? 4 : size;
    if ((word & 0x3b000000) == 0x39000000) {
        f.immediate = int64_t(((word >> 10) & 0xfff) << scale);
    } else if ((word & 0x3b200000) == 0x38000000) {
        f.immediate = int64_t(signExtend((word >> 12) & 0x1ff, 9));
        const unsigned mode = (word >> 10) & 3;
        if (mode == 2) return {};
        f.writeback = mode == 1 ? 1 : mode == 3 ? 2 : 0;
    } else if ((word & 0x3b200c00) == 0x38200800) {
        const unsigned option = (word >> 13) & 7;
        if (option != 2 && option != 3 && option != 6 && option != 7) return {};
        f.rm = (word >> 16) & 31;
        f.shift = uint8_t(option);
        f.amount = ((word >> 12) & 1) ? uint8_t(scale) : 0;
        f.op |= 2;
    } else {
        return {};
    }
    f.kind = FastInstruction::vectorLoadStore;
    return f;
}

FastInstruction decodeVectorPair(uint32_t word) {
    FastInstruction f;
    const unsigned opc = word >> 30, mode = (word >> 23) & 3;
    if (opc == 3 || mode == 0) return f;          // non-temporal pairs: left to the interpreter
    f.size = uint8_t(4U << opc);
    f.op = (word >> 22) & 1;
    f.rd = word & 31;
    f.ra = (word >> 10) & 31;
    f.rn = (word >> 5) & 31;
    f.immediate = int64_t(signExtend((word >> 15) & 0x7f, 7)) * f.size;
    f.writeback = mode == 1 ? 1 : mode == 3 ? 2 : 0;
    if (f.op && f.rd == f.ra) return {};
    f.kind = FastInstruction::vectorPair;
    return f;
}

FastInstruction decodeLoadStore(uint32_t word) {
    FastInstruction f;
    if ((word >> 26) & 1) return f; // SIMD and floating-point registers
    const unsigned size = word >> 30, opc = (word >> 22) & 3;
    f.rd = word & 31;
    f.rn = (word >> 5) & 31;
    f.size = uint8_t(1U << size);
    if (opc == 0) {
        f.op = 0; // store
    } else if (opc == 1) {
        f.op = 1;
        f.bits = size == 3 ? 64 : 32;
    } else if (opc == 2) {
        if (size == 3) return {}; // prefetch
        f.op = 1;
        f.sign = 1;
        f.bits = 64;
    } else {
        if (size >= 2) return {};
        f.op = 1;
        f.sign = 1;
        f.bits = 32;
    }
    if ((word & 0x3b000000) == 0x39000000) { // unsigned offset
        f.immediate = int64_t(((word >> 10) & 0xfff) << size);
    } else if ((word & 0x3b200000) == 0x38000000) { // 9-bit offset: unscaled, unprivileged, post- or pre-index
        f.immediate = int64_t(signExtend((word >> 12) & 0x1ff, 9));
        const unsigned mode = (word >> 10) & 3;
        if (mode == 2) return {}; // LDTR, STTR: the interpreter's, which does not have them
        f.writeback = mode == 1 ? 1 : mode == 3 ? 2 : 0;
        if (f.writeback && f.rn == f.rd && f.rn != 31) return {};
    } else if ((word & 0x3b200c00) == 0x38200800) { // register offset
        const unsigned option = (word >> 13) & 7;
        if (option != 2 && option != 3 && option != 6 && option != 7) return {};
        f.rm = (word >> 16) & 31;
        f.shift = uint8_t(option);
        f.amount = ((word >> 12) & 1) ? uint8_t(size) : 0;
        f.op |= 2; // the offset is in rm
    } else {
        return {};
    }
    f.kind = FastInstruction::loadStore;
    return f;
}

FastInstruction decodePair(uint32_t word) {
    FastInstruction f;
    if ((word >> 26) & 1) return f;
    const unsigned opc = word >> 30, mode = (word >> 23) & 3;
    const bool load = (word >> 22) & 1;
    if (opc == 3 || (opc == 1 && (!load || mode == 0))) return f;
    f.size = opc == 2 ? 8 : 4;
    f.sign = opc == 1;
    f.bits = opc == 0 ? 32 : 64;
    f.op = load;
    f.rd = word & 31;
    f.ra = (word >> 10) & 31;
    f.rn = (word >> 5) & 31;
    f.immediate = int64_t(signExtend((word >> 15) & 0x7f, 7)) * f.size;
    f.writeback = mode == 1 ? 1 : mode == 3 ? 2 : 0;
    if (load && f.rd == f.ra) return {};
    if (f.writeback && f.rn != 31 && (f.rn == f.rd || f.rn == f.ra)) return {};
    f.kind = FastInstruction::loadStorePair;
    return f;
}

} // namespace

FastInstruction decodeFast(uint32_t word) {
    FastInstruction f;
    const bool wide = word >> 31;
    f.bits = wide ? 64 : 32;
    f.rd = word & 31;
    f.rn = (word >> 5) & 31;
    f.rm = (word >> 16) & 31;
    if ((word & 0x1f800000) == 0x11000000) { // ADD, SUB (immediate), with flags or not
        f.kind = FastInstruction::addImmediate;
        f.op = (word >> 30) & 1;
        f.setFlags = (word >> 29) & 1;
        f.immediate = int64_t(((word >> 10) & 0xfff) << (((word >> 22) & 1) * 12));
        return f;
    }
    if ((word & 0x1f200000) == 0x0b000000) { // ADD, SUB (shifted register)
        const unsigned type = (word >> 22) & 3, amount = (word >> 10) & 63;
        if (type == 3 || (!wide && amount >= 32)) return {};
        f.kind = FastInstruction::addShifted;
        f.op = (word >> 30) & 1;
        f.setFlags = (word >> 29) & 1;
        f.shift = uint8_t(type);
        f.amount = uint8_t(amount);
        return f;
    }
    if ((word & 0x1fe00000) == 0x0b200000) { // ADD, SUB (extended register)
        const unsigned amount = (word >> 10) & 7;
        if (amount > 4) return {};
        f.kind = FastInstruction::addExtended;
        f.op = (word >> 30) & 1;
        f.setFlags = (word >> 29) & 1;
        f.shift = uint8_t((word >> 13) & 7);
        f.amount = uint8_t(amount);
        return f;
    }
    if ((word & 0x1f000000) == 0x0a000000) { // AND, ORR, EOR, ANDS and their inverted forms (shifted register)
        const unsigned amount = (word >> 10) & 63;
        if (!wide && amount >= 32) return {};
        f.kind = FastInstruction::logicShifted;
        f.op = uint8_t(((word >> 29) & 3) | (((word >> 21) & 1) << 2));
        f.shift = uint8_t((word >> 22) & 3);
        f.amount = uint8_t(amount);
        return f;
    }
    if ((word & 0x1f800000) == 0x12000000) { // AND, ORR, EOR, ANDS (immediate)
        const unsigned n = (word >> 22) & 1;
        if (!wide && n) return {};
        uint64_t unused;
        if (!bitMasks(n, (word >> 10) & 63, (word >> 16) & 63, true, f.bits, f.mask, unused)) return {};
        f.kind = FastInstruction::logicImmediate;
        f.op = (word >> 29) & 3;
        return f;
    }
    if ((word & 0x1f800000) == 0x12800000) { // MOVN, MOVZ, MOVK
        const unsigned opc = (word >> 29) & 3, hw = (word >> 21) & 3;
        if (opc == 1 || (!wide && hw > 1)) return {};
        f.kind = FastInstruction::moveWide;
        f.op = uint8_t(opc);
        f.amount = uint8_t(hw * 16);
        f.immediate = int64_t((word >> 5) & 0xffff);
        return f;
    }
    if ((word & 0x1f000000) == 0x10000000) { // ADR, ADRP
        f.kind = FastInstruction::address;
        f.op = word >> 31;
        f.bits = 64;
        f.immediate = int64_t(signExtend((((word >> 5) & 0x7ffff) << 2) | ((word >> 29) & 3), 21));
        return f;
    }
    if ((word & 0x1f800000) == 0x13000000) { // SBFM, BFM, UBFM: shifts, extensions and bitfield moves
        const unsigned opc = (word >> 29) & 3, n = (word >> 22) & 1, immr = (word >> 16) & 63, imms = (word >> 10) & 63;
        if (opc == 3 || n != unsigned(wide) || (!wide && (immr >= 32 || imms >= 32))) return {};
        if (!bitMasks(n, imms, immr, false, f.bits, f.mask, f.mask2)) return {};
        f.kind = FastInstruction::bitfield;
        f.op = uint8_t(opc);
        f.shift = uint8_t(immr);
        f.amount = uint8_t(imms);
        return f;
    }
    if ((word & 0x3fe00000) == 0x1a800000) { // CSEL, CSINC, CSINV, CSNEG
        const unsigned op2 = (word >> 10) & 3;
        if (op2 > 1) return {};
        f.kind = FastInstruction::select;
        f.op = uint8_t((((word >> 30) & 1) << 1) | op2);
        f.shift = uint8_t((word >> 12) & 15);
        return f;
    }
    if ((word & 0xff000000) == 0x9b000000 && ((word >> 21) & 7) != 0) { // SMADDL, SMSUBL, SMULH, UMADDL, UMSUBL, UMULH
        const unsigned op31 = (word >> 21) & 7, o0 = (word >> 15) & 1;
        if (op31 != 1 && op31 != 2 && op31 != 5 && op31 != 6) return {};
        if ((op31 == 2 || op31 == 6) && (o0 || ((word >> 10) & 31) != 31)) return {};
        f.kind = FastInstruction::multiplyLong;
        f.op = uint8_t(op31);
        f.sign = o0; // subtract, for the long forms
        f.ra = (word >> 10) & 31;
        return f;
    }
    if ((word & 0x7fe00000) == 0x1b000000) { // MADD, MSUB
        f.kind = FastInstruction::multiplyAdd;
        f.op = (word >> 15) & 1;
        f.ra = (word >> 10) & 31;
        return f;
    }
    if ((word & 0x7fe00000) == 0x1ac00000) { // UDIV, SDIV, LSLV, LSRV, ASRV, RORV
        const unsigned opcode = (word >> 10) & 63;
        if (opcode == 2 || opcode == 3) {
            f.kind = FastInstruction::divide;
            f.op = uint8_t(opcode & 1);
        } else if (opcode >= 8 && opcode <= 11) {
            f.kind = FastInstruction::shiftVariable;
            f.op = uint8_t(opcode - 8);
        }
        return f.kind == FastInstruction::none ? FastInstruction{} : f;
    }
    if ((word & 0x7c000000) == 0x14000000) { // B, BL
        f.kind = FastInstruction::branch;
        f.op = word >> 31;
        f.immediate = int64_t(signExtend(word & 0x3ffffff, 26)) * 4;
        return f;
    }
    if ((word & 0xff000010) == 0x54000000) { // B.cond
        f.kind = FastInstruction::branchCondition;
        f.shift = uint8_t(word & 15);
        f.immediate = int64_t(signExtend((word >> 5) & 0x7ffff, 19)) * 4;
        return f;
    }
    if ((word & 0x7e000000) == 0x34000000) { // CBZ, CBNZ
        f.kind = FastInstruction::compareBranch;
        f.op = (word >> 24) & 1;
        f.immediate = int64_t(signExtend((word >> 5) & 0x7ffff, 19)) * 4;
        return f;
    }
    if ((word & 0x7e000000) == 0x36000000) { // TBZ, TBNZ
        f.kind = FastInstruction::testBranch;
        f.op = (word >> 24) & 1;
        f.amount = uint8_t(((word >> 26) & 32) | ((word >> 19) & 31));
        f.immediate = int64_t(signExtend((word >> 5) & 0x3fff, 14)) * 4;
        return f;
    }
    if (const uint32_t form = word & 0xfffffc1f; form == 0xd61f0000 || form == 0xd63f0000 || form == 0xd65f0000) {
        f.kind = FastInstruction::branchRegister; // BR, BLR, RET
        f.op = form == 0xd63f0000;
        return f;
    }
    if ((word & 0xfffff01f) == 0xd503201f) { // every hint: NOP, YIELD, BTI, the PAC hints
        f.kind = FastInstruction::hint;
        return f;
    }
    if ((word & 0xfffff01f) == 0xd503301f && ((word >> 5) & 7) >= 4 && ((word >> 5) & 7) <= 6) { // DSB, DMB, ISB
        f.kind = FastInstruction::barrier;
        return f;
    }
    if ((word & 0xffffffe0) == 0xd53bd040 || (word & 0xffffffe0) == 0xd51bd040) { // MRS, MSR TPIDR_EL0
        f.kind = FastInstruction::threadPointer;
        f.op = (word >> 21) & 1; // 1: read
        return f;
    }
    if ((word & 0x3fe00410) == 0x3a400000) { // CCMN, CCMP (register or immediate)
        f.kind = FastInstruction::conditionalCompare;
        f.op = (word >> 30) & 1; // 1: CCMP
        f.shift = uint8_t((word >> 12) & 15);
        f.amount = uint8_t(word & 15);
        f.setFlags = (word >> 11) & 1; // 1: the immediate form
        return f;
    }
    if ((word & 0x7fff0000) == 0x5ac00000) { // RBIT, REV16, REV32, REV, CLZ, CLS
        const unsigned opcode = (word >> 10) & 63;
        if (opcode > 5 || (!wide && opcode == 3)) return {};
        f.kind = FastInstruction::singleSource;
        f.op = uint8_t(opcode);
        return f;
    }
    if ((word & 0x3a000000) == 0x38000000 && ((word >> 26) & 1)) return decodeVectorLoadStore(word);
    if ((word & 0x3a000000) == 0x28000000 && ((word >> 26) & 1)) return decodeVectorPair(word);
    if ((word & 0x3a000000) == 0x38000000) return decodeLoadStore(word);
    if ((word & 0x3a000000) == 0x28000000) return decodePair(word);
    if ((word & 0x3b000000) == 0x18000000) { // LDR (literal), LDRSW (literal)
        const unsigned opc = word >> 30;
        if (opc == 3 || ((word >> 26) & 1)) return {};
        f.kind = FastInstruction::loadLiteral;
        f.size = opc == 1 ? 8 : 4;
        f.sign = opc == 2;
        f.bits = opc == 0 ? 32 : 64;
        f.immediate = int64_t(signExtend((word >> 5) & 0x7ffff, 19)) * 4;
        return f;
    }
    // Scalar floating point, as the interpreter does it (AArch64.cpp, floatInstruction): the host's
    // arithmetic, rounding to nearest, no status flags.
    if ((word & 0xffa00c00) == 0x1e200800 && ((word >> 12) & 15) < 4) { // FMUL, FDIV, FADD, FSUB
        f.kind = FastInstruction::floatArithmetic;
        f.op = uint8_t((word >> 12) & 3);
        f.size = (word & 0x400000) ? 8 : 4;
        return f;
    }
    if ((word & 0xff800000) == 0x1f000000) { // FMADD, FMSUB, FNMADD, FNMSUB
        f.kind = FastInstruction::floatArithmetic;
        f.op = uint8_t(4 + (((word >> 21) & 1) << 1) + ((word >> 15) & 1));
        f.ra = uint8_t((word >> 10) & 31);
        f.size = (word & 0x400000) ? 8 : 4;
        return f;
    }
    if ((word & 0xff20fc07) == 0x1e202000 && !(word & 0x800000)) { // FCMP, FCMPE, with a register or with zero
        f.kind = FastInstruction::floatArithmetic;
        f.op = (word & 8) ? 9 : 8;
        f.size = (word & 0x400000) ? 8 : 4;
        return f;
    }
    // The rest of data processing, of the general registers and of the SIMD and floating-point ones
    // (EXTR, FMOV, the arithmetic of both kinds of register): the interpreter's own code runs it. It is
    // taken only when that code has the encoding, which does not depend on the registers' values.
    switch ((word >> 25) & 15) {
        case 5: case 7: case 8: case 9: case 13: case 15: {
            static const bool off = std::getenv("NESTVANE_NO_FAST_REGISTERS");
            if (off) return {};
            CPU scratch;
            if (!registerInstruction(scratch, word)) return {};
            f.kind = FastInstruction::registers;
            f.immediate = word;
            return f;
        }
        default:
            return {};
    }
}

namespace {

// Memory as the interpreter's Machine has it, with windows for what can be reached directly.
struct MachineMemory {
    Machine& machine;
    MemoryWindows* windows;
    bool load(uint64_t address, unsigned size, uint64_t& value) { return nestvane::load(machine, windows, address, size, value); }
    bool store(uint64_t address, unsigned size, uint64_t value) { return nestvane::store(machine, windows, address, size, value); }
    bool loadBytes(uint64_t address, unsigned size, uint8_t* bytes) { return machine.readInto(address, {bytes, size}); }
    bool storeBytes(uint64_t address, unsigned size, const uint8_t* bytes) { return machine.write(address, {bytes, size}); }
    void fault(uint64_t pc, uint64_t address) { machine.fault(pc, address); }
};

template <class Float, class UInt>
void floatOp(CPU& cpu, const FastInstruction& f) {
    const auto get = [&](unsigned index) {
        UInt bits;
        std::memcpy(&bits, cpu.v[index].data(), sizeof(UInt));
        return std::bit_cast<Float>(bits);
    };
    const auto store = [&](Float value) {
        cpu.v[f.rd].fill(0);
        const UInt bits = std::bit_cast<UInt>(value);
        std::memcpy(cpu.v[f.rd].data(), &bits, sizeof(UInt));
    };
    switch (f.op) {
        case 0: store(get(f.rn) * get(f.rm)); break;
        case 1: store(get(f.rn) / get(f.rm)); break;
        case 2: store(get(f.rn) + get(f.rm)); break;
        case 3: store(get(f.rn) - get(f.rm)); break;
        case 8: case 9: { // FCMP
            const Float a = get(f.rn), b = f.op == 9 ? Float(0) : get(f.rm);
            cpu.nzcv = std::isunordered(a, b) ? 3 : a < b ? 8 : a == b ? 6 : 2;
            break;
        }
        default: { // the fused forms: bit 1 of op - 4 negates, bit 0 subtracts
            const bool negate = (f.op - 4) & 2, subtract = (f.op - 4) & 1;
            const Float left = get(f.rn), addend = get(f.ra);
            store(std::fma(negate != subtract ? -left : left, get(f.rm), negate ? -addend : addend));
            break;
        }
    }
}

// Returns whether the instruction was done (the caller counts it as retired). `pc` is where it is; cpu.pc is
// written only with `setsPc` (a caller that knows where each instruction is leaves it out). `kind` and `bits` are f's: apart, so that a caller that knows them (a handler of the threaded code)
// gets only its own case of the switch, with the width folded in.
template <class Memory>
[[clang::always_inline]] inline bool runFastAs(CPU& cpu, Memory& memory, const FastInstruction& f, FastInstruction::Kind kind, unsigned bits,
                                                uint64_t pc, bool setsPc) {
    uint64_t next = pc + 4;
    switch (kind) {
        case FastInstruction::none:
            return false;
        case FastInstruction::addImmediate: {
            const uint64_t a = readStack(cpu, f.rn);
            const uint64_t result = f.op ? addWithCarry(cpu, a, ~uint64_t(f.immediate), true, bits, f.setFlags)
                                         : addWithCarry(cpu, a, uint64_t(f.immediate), false, bits, f.setFlags);
            if (f.setFlags) writeZero(cpu, f.rd, result, bits);
            else writeStack(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::addShifted: {
            const uint64_t a = readZero(cpu, f.rn), b = shifted(readZero(cpu, f.rm), f.shift, f.amount, bits);
            const uint64_t result = f.op ? addWithCarry(cpu, a, ~b, true, bits, f.setFlags)
                                         : addWithCarry(cpu, a, b, false, bits, f.setFlags);
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::addExtended: {
            const uint64_t a = readStack(cpu, f.rn), b = extended(readZero(cpu, f.rm), f.shift, f.amount, bits);
            const uint64_t result = f.op ? addWithCarry(cpu, a, ~b, true, bits, f.setFlags)
                                         : addWithCarry(cpu, a, b, false, bits, f.setFlags);
            if (f.setFlags) writeZero(cpu, f.rd, result, bits);
            else writeStack(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::logicShifted: {
            const uint64_t a = readZero(cpu, f.rn) & ones(bits);
            uint64_t b = shifted(readZero(cpu, f.rm), f.shift, f.amount, bits);
            if (f.op & 4) b = ~b & ones(bits);
            uint64_t result;
            switch (f.op & 3) {
                case 0: result = a & b; break;
                case 1: result = a | b; break;
                case 2: result = a ^ b; break;
                default:
                    result = a & b;
                    cpu.nzcv = ((result >> (bits - 1)) & 1 ? 8 : 0) | (result == 0 ? 4 : 0);
                    break;
            }
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::logicImmediate: {
            const uint64_t a = readZero(cpu, f.rn) & ones(bits);
            uint64_t result;
            switch (f.op) {
                case 0: result = a & f.mask; break;
                case 1: result = a | f.mask; break;
                case 2: result = a ^ f.mask; break;
                default:
                    result = a & f.mask;
                    cpu.nzcv = ((result >> (bits - 1)) & 1 ? 8 : 0) | (result == 0 ? 4 : 0);
                    writeZero(cpu, f.rd, result, bits);
                    if (setsPc) cpu.pc = next;
                    return true;
            }
            writeStack(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::moveWide: {
            const uint64_t part = uint64_t(f.immediate) << f.amount;
            if (f.op == 0) writeZero(cpu, f.rd, ~part, bits);
            else if (f.op == 2) writeZero(cpu, f.rd, part, bits);
            else writeZero(cpu, f.rd, (readZero(cpu, f.rd) & ~(uint64_t{0xffff} << f.amount)) | part, bits);
            break;
        }
        case FastInstruction::address:
            writeZero(cpu, f.rd, f.op ? (pc & ~uint64_t{0xfff}) + (uint64_t(f.immediate) << 12)
                                      : pc + uint64_t(f.immediate), 64);
            break;
        case FastInstruction::bitfield: {
            const uint64_t source = readZero(cpu, f.rn) & ones(bits);
            const uint64_t rotated = rotateRight(source, f.shift, bits);
            uint64_t result;
            if (f.op == 2) {
                result = rotated & f.mask & f.mask2;
            } else if (f.op == 0) {
                const uint64_t top = (source >> f.amount) & 1 ? ones(bits) : 0;
                result = (top & ~f.mask2) | (rotated & f.mask & f.mask2);
            } else {
                const uint64_t destination = readZero(cpu, f.rd) & ones(bits);
                const uint64_t bottom = (destination & ~f.mask) | (rotated & f.mask);
                result = (destination & ~f.mask2) | (bottom & f.mask2);
            }
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::select: {
            uint64_t result;
            if (condition(cpu.nzcv, f.shift)) {
                result = readZero(cpu, f.rn);
            } else {
                const uint64_t value = readZero(cpu, f.rm);
                switch (f.op) {
                    case 0: result = value; break;
                    case 1: result = value + 1; break;
                    case 2: result = ~value; break;
                    default: result = uint64_t(0) - value; break;
                }
            }
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::multiplyAdd: {
            const uint64_t product = readZero(cpu, f.rn) * readZero(cpu, f.rm);
            writeZero(cpu, f.rd, f.op ? readZero(cpu, f.ra) - product : readZero(cpu, f.ra) + product, bits);
            break;
        }
        case FastInstruction::multiplyLong: {
            const uint64_t a = readZero(cpu, f.rn), b = readZero(cpu, f.rm);
            uint64_t result;
            switch (f.op) {
                case 1: { // SMADDL, SMSUBL
                    const uint64_t product = uint64_t(int64_t(int32_t(a)) * int64_t(int32_t(b)));
                    result = f.sign ? readZero(cpu, f.ra) - product : readZero(cpu, f.ra) + product;
                    break;
                }
                case 5: { // UMADDL, UMSUBL
                    const uint64_t product = uint64_t(uint32_t(a)) * uint64_t(uint32_t(b));
                    result = f.sign ? readZero(cpu, f.ra) - product : readZero(cpu, f.ra) + product;
                    break;
                }
                case 2: result = uint64_t((__int128)int64_t(a) * (__int128)int64_t(b) >> 64); break; // SMULH
                default: result = uint64_t((unsigned __int128)a * b >> 64); break;                   // UMULH
            }
            writeZero(cpu, f.rd, result, 64);
            break;
        }
        case FastInstruction::divide: {
            const uint64_t a = readZero(cpu, f.rn) & ones(bits), b = readZero(cpu, f.rm) & ones(bits);
            uint64_t result = 0;
            if (b) {
                if (f.op) {
                    const int64_t sa = int64_t(signExtend(a, bits)), sb = int64_t(signExtend(b, bits));
                    result = (sb == -1) ? uint64_t(0) - uint64_t(sa) : uint64_t(sa / sb);
                } else {
                    result = a / b;
                }
            }
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::shiftVariable:
            writeZero(cpu, f.rd, shifted(readZero(cpu, f.rn), f.op, unsigned(readZero(cpu, f.rm) % bits), bits), bits);
            break;
        case FastInstruction::branch:
            if (f.op) cpu.x[30] = next;
            next = pc + uint64_t(f.immediate);
            break;
        case FastInstruction::branchCondition:
            if (condition(cpu.nzcv, f.shift)) next = pc + uint64_t(f.immediate);
            break;
        case FastInstruction::compareBranch:
            if (bool(readZero(cpu, f.rd) & ones(bits)) == bool(f.op)) next = pc + uint64_t(f.immediate);
            break;
        case FastInstruction::testBranch:
            if (bool((readZero(cpu, f.rd) >> f.amount) & 1) == bool(f.op)) next = pc + uint64_t(f.immediate);
            break;
        case FastInstruction::branchRegister: {
            const uint64_t target = branchTarget(cpu, readZero(cpu, f.rn));
            if (f.op) cpu.x[30] = next;
            next = target;
            break;
        }
        case FastInstruction::loadStore: {
            const uint64_t base = readStack(cpu, f.rn);
            const uint64_t offset = (f.op & 2) ? extended(readZero(cpu, f.rm), f.shift, f.amount, 64) : uint64_t(f.immediate);
            const uint64_t address = f.writeback == 1 ? base : base + offset;
            if (f.op & 1) {
                uint64_t value = 0;
                if (!memory.load(address, f.size, value)) {
                    memory.fault(pc, address);
                    return false;
                }
                if (f.writeback) writeStack(cpu, f.rn, base + offset, 64);
                writeZero(cpu, f.rd, f.sign ? signExtend(value, f.size * 8) : value, bits);
            } else {
                const uint64_t value = readZero(cpu, f.rd);
                if (!memory.store(address, f.size, value)) {
                    memory.fault(pc, address);
                    return false;
                }
                if (f.writeback) writeStack(cpu, f.rn, base + offset, 64);
            }
            break;
        }
        case FastInstruction::loadStorePair: {
            // Two accesses one after the other, as the interpreter makes them: when the second faults,
            // the first has happened.
            const uint64_t base = readStack(cpu, f.rn);
            const uint64_t address = f.writeback == 1 ? base : base + uint64_t(f.immediate);
            const unsigned registers[2] = {f.rd, f.ra};
            for (unsigned i = 0; i < 2; ++i) {
                const uint64_t at = address + i * f.size;
                if (f.op) {
                    uint64_t value = 0;
                    if (!memory.load(at, f.size, value)) {
                        memory.fault(pc, at);
                        return false;
                    }
                    writeZero(cpu, registers[i], f.sign ? signExtend(value, 32) : value, bits);
                } else {
                    const uint64_t value = readZero(cpu, registers[i]);
                    if (!memory.store(at, f.size, value)) {
                        memory.fault(pc, at);
                        return false;
                    }
                }
            }
            if (f.writeback) writeStack(cpu, f.rn, base + uint64_t(f.immediate), 64);
            break;
        }
        case FastInstruction::hint:
            break;
        case FastInstruction::barrier:
            std::atomic_thread_fence(std::memory_order_seq_cst);
            break;
        case FastInstruction::threadPointer:
            if (f.op) writeZero(cpu, f.rd, cpu.threadPointer, 64);
            else cpu.threadPointer = readZero(cpu, f.rd);
            break;
        case FastInstruction::conditionalCompare:
            if (condition(cpu.nzcv, f.shift)) {
                const uint64_t a = readZero(cpu, f.rn), b = f.setFlags ? f.rm : readZero(cpu, f.rm);
                if (f.op) addWithCarry(cpu, a, ~b, true, bits, true);
                else addWithCarry(cpu, a, b, false, bits, true);
            } else {
                cpu.nzcv = f.amount;
            }
            break;
        case FastInstruction::singleSource: {
            const uint64_t value = readZero(cpu, f.rn) & ones(bits);
            uint64_t result = 0;
            switch (f.op) {
                case 0: // RBIT
                    for (unsigned bit = 0; bit < bits; ++bit) result |= ((value >> bit) & 1) << (bits - 1 - bit);
                    break;
                case 1: // REV16
                    result = ((value & 0x00ff00ff00ff00ffULL) << 8) | ((value >> 8) & 0x00ff00ff00ff00ffULL);
                    break;
                case 2: // REV32 of a 64-bit register, REV of a 32-bit one
                    result = bits == 64 ? (uint64_t(__builtin_bswap32(uint32_t(value >> 32))) << 32) | __builtin_bswap32(uint32_t(value))
                                        : __builtin_bswap32(uint32_t(value));
                    break;
                case 3: result = __builtin_bswap64(value); break;
                case 4: result = value ? unsigned(__builtin_clzll(value)) - (64 - bits) : bits; break;
                default: { // CLS: the bits after the top one that are the same as it
                    // Bit i of `changes` (i >= 1) says whether bits i and i - 1 differ.
                    const uint64_t changes = (value ^ (value << 1)) & ones(bits) & ~uint64_t{1};
                    result = changes ? unsigned(__builtin_clzll(changes)) - (64 - bits) : bits - 1;
                    break;
                }
            }
            writeZero(cpu, f.rd, result, bits);
            break;
        }
        case FastInstruction::vectorLoadStore: {
            const uint64_t base = readStack(cpu, f.rn);
            const uint64_t offset = (f.op & 2) ? extended(readZero(cpu, f.rm), f.shift, f.amount, 64) : uint64_t(f.immediate);
            const uint64_t address = f.writeback == 1 ? base : base + offset;
            if (f.op & 1) {
                std::array<uint8_t, 16> bytes{};
                if (!memory.loadBytes(address, f.size, bytes.data())) {
                    memory.fault(pc, address);
                    return false;
                }
                if (f.writeback) writeStack(cpu, f.rn, base + offset, 64);
                cpu.v[f.rd] = bytes;
            } else {
                const auto bytes = cpu.v[f.rd];
                if (!memory.storeBytes(address, f.size, bytes.data())) {
                    memory.fault(pc, address);
                    return false;
                }
                if (f.writeback) writeStack(cpu, f.rn, base + offset, 64);
            }
            break;
        }
        case FastInstruction::vectorPair: {
            const uint64_t base = readStack(cpu, f.rn);
            const uint64_t address = f.writeback == 1 ? base : base + uint64_t(f.immediate);
            const unsigned registers[2] = {f.rd, f.ra};
            for (unsigned i = 0; i < 2; ++i) {
                const uint64_t at = address + i * f.size;
                if (f.op) {
                    std::array<uint8_t, 16> bytes{};
                    if (!memory.loadBytes(at, f.size, bytes.data())) {
                        memory.fault(pc, at);
                        return false;
                    }
                    cpu.v[registers[i]] = bytes;
                } else {
                    const auto bytes = cpu.v[registers[i]];
                    if (!memory.storeBytes(at, f.size, bytes.data())) {
                        memory.fault(pc, at);
                        return false;
                    }
                }
            }
            if (f.writeback) writeStack(cpu, f.rn, base + uint64_t(f.immediate), 64);
            break;
        }
        case FastInstruction::floatArithmetic:
            if (f.size == 8) floatOp<double, uint64_t>(cpu, f);
            else floatOp<float, uint32_t>(cpu, f);
            break;
        case FastInstruction::registers:
            // The interpreter would not have it either, and the app would get SIGILL there.
            if (!registerInstruction(cpu, uint32_t(f.immediate))) {
                memory.fault(pc, pc);
                return false;
            }
            break;
        case FastInstruction::loadLiteral: {
            const uint64_t address = pc + uint64_t(f.immediate);
            uint64_t value = 0;
            if (!memory.load(address, f.size, value)) {
                memory.fault(pc, address);
                return false;
            }
            writeZero(cpu, f.rd, f.sign ? signExtend(value, 32) : value, bits);
            break;
        }
    }
    if (setsPc) cpu.pc = next;
    return true;
}

template <class Memory>
void runFast(CPU& cpu, Memory& memory, const FastInstruction& f) {
    if (runFastAs(cpu, memory, f, f.kind, f.bits, cpu.pc, true)) ++cpu.retired;
}

// Memory through the guest address space's tables alone, for a worker thread: only an access within
// one page that is mapped with the permission it needs and has host memory. Anything else makes the
// instruction stop the run, with nothing of it done.
struct SpaceMemory {
    const GuestSpace& space;
    bool failed = false;
    uint8_t* at(uint64_t address, unsigned size, int access) const {
        address &= 0x00ff'ffff'ffff'ffffULL; // top byte ignored, as Android's tagged pointers have it
        if (address >= GuestSpace::size || size > GuestSpace::page - (address & (GuestSpace::page - 1))) return nullptr;
        if (!space.mapped(address) || !(space.protection(address) & access) || !space.backed(address)) return nullptr;
        // Memory shared with another process is not written here: giving this one its own copy changes
        // the space, which only the main loop does.
        if ((access & GuestSpace::write) && space.shared(address)) return nullptr;
        return space.host(address);
    }
    // Host memory of an access within one page of a megabyte that has any, with nothing else asked:
    // the host's pages have the guest's protection (none where nothing is mapped, read-only where the
    // memory is shared with another process: GuestSpace::applyProtection), as the translated code
    // beside this relies on, and an access they refuse is a host fault, which ends the run before
    // the instruction. For the handlers that do nothing else before the access.
    uint8_t* direct(uint64_t address, unsigned size) const {
        address &= 0x00ff'ffff'ffff'ffffULL;
        if (address >= GuestSpace::size || size > GuestSpace::page - (address & (GuestSpace::page - 1))) return nullptr;
        if (!space.backed(address)) return nullptr;
        return space.host(address);
    }
    bool load(uint64_t address, unsigned size, uint64_t& value) {
        const auto* bytes = at(address, size, GuestSpace::read);
        if (!bytes) return !(failed = true);
        std::memcpy(&value, bytes, size);
        return true;
    }
    bool store(uint64_t address, unsigned size, uint64_t value) {
        auto* bytes = at(address, size, GuestSpace::write);
        if (!bytes) return !(failed = true);
        std::memcpy(bytes, &value, size);
        return true;
    }
    bool loadBytes(uint64_t address, unsigned size, uint8_t* bytes) {
        const auto* source = at(address, size, GuestSpace::read);
        if (!source) return !(failed = true);
        std::memcpy(bytes, source, size);
        return true;
    }
    bool storeBytes(uint64_t address, unsigned size, const uint8_t* bytes) {
        auto* target = at(address, size, GuestSpace::write);
        if (!target) return !(failed = true);
        std::memcpy(target, bytes, size);
        return true;
    }
    void fault(uint64_t, uint64_t) { failed = true; }
};

// Threaded code: a stretch of instructions up to a branch, decoded once into a row of handlers, each
// with its instruction beside it. A handler does its one kind of instruction at its width and calls
// the next in the row directly: no fetch, no look in a cache and no switch between two instructions.
struct ThreadedOp;
struct ThreadedRun {
    // The instruction a row stopped at; and, set before anything that reaches memory, the one a host
    // fault happened in (interpretInSpace).
    const ThreadedOp* last = nullptr;
    unsigned undone = 0; // 1: the last one faulted and was not done
    bool pair = false;   // it was a pair whose two halves were not both there
    // What a host fault in the middle of a pair's load has to put back.
    unsigned first = 32, second = 32;
    uint64_t firstValue = 0, secondValue = 0;
    // Rows that follow one another without going back to the loop that looks them up: the row that is
    // how many instructions may still run, and what a row has to have been checked at to be gone to
    // (ThreadedRows::epoch).
    // (`left` goes down by a row's instructions when the row is left for the next: what ran is what
    // it went down by and the place in its row of the instruction stopped at.)
    int64_t left = 0;
    uint64_t epoch = 0;
    struct ThreadedRows* table = nullptr;
};
// The memory is a MachineMemory or a SpaceMemory: each handler is made for one of them.
using ThreadedHandler = __attribute__((preserve_none)) void (*)(const ThreadedOp*, CPU*, void*, ThreadedRun*);
struct ThreadedOp {
    ThreadedHandler handler;
    uint64_t pc; // of the instruction; of the end, where the row leaves off
    FastInstruction f;
    uint32_t word; // the instruction's bits, which the row is good for; of the end of an empty row, the word that is not decoded
    uint32_t index; // its place in the row
};
constexpr unsigned threadedMost = 24; // instructions in a row

// Beside the end of a row, in the pool (two after its last instruction): the rows it went on to, where
// the next instruction follows (0) and where a branch went (1), each good for one pc and for the
// epoch it was found in.
struct ThreadedLinks {
    const ThreadedOp* to[2] = {nullptr, nullptr};
    uint64_t pc[2] = {UINT64_MAX, UINT64_MAX};
    uint64_t epoch[2] = {0, 0};
};
static_assert(sizeof(ThreadedLinks) <= sizeof(ThreadedOp) && alignof(ThreadedLinks) <= alignof(ThreadedOp));
// The row that begins at cpu.pc is looked up, kept beside the end and gone to; or the run stops.
template <unsigned slot>
__attribute__((preserve_none)) void threadedSeek(const ThreadedOp* last, CPU* cpu, void* raw, ThreadedRun* run);
// From the last instruction of a row on to the row at `to`: the one kept, when it is of this epoch
// (and, where a branch may go to more than one place, for that place) and what may still run has room
// for a row. cpu.pc is not written on the way.
#define NESTVANE_GO(lastOp, to_, slot, fixed) \
    do { \
        const ThreadedOp* const last_ = (lastOp); \
        const int64_t left_ = run->left - int64_t(last_->index + 1); \
        const auto* const links_ = reinterpret_cast<const ThreadedLinks*>(last_ + 2); \
        if (left_ >= int64_t(threadedMost) && links_->epoch[slot] == run->epoch && ((fixed) || links_->pc[slot] == (to_))) [[likely]] { \
            const ThreadedOp* const next_ = links_->to[slot]; \
            run->left = left_; \
            [[clang::musttail]] return next_->handler(next_, cpu, raw, run); \
        } \
        cpu->pc = (to_); \
        [[clang::musttail]] return threadedSeek<slot>(last_, cpu, raw, run); \
    } while (0)

bool endsRow(FastInstruction::Kind kind) {
    return kind == FastInstruction::branch || kind == FastInstruction::branchCondition || kind == FastInstruction::compareBranch ||
           kind == FastInstruction::testBranch || kind == FastInstruction::branchRegister;
}

// cpu.pc is not kept between the instructions of a row: a branch writes it, the end of a row does,
// and a kind that reaches memory or the interpreter has it set before (a fault is reported there).
// `variant`: for the kinds that have them, whether flags are set (bit 0) and the operation; 255, not known.
// `stops`: the kind reaches memory or the interpreter and may fault or stop the CPU.
// `registers`: bit 0, rn is register 31 (the stack pointer or zero); bit 1, rd is.
template <class Memory, FastInstruction::Kind kind, unsigned bits, unsigned variant, bool stops, unsigned registers>
__attribute__((preserve_none)) void threadedStep(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    Memory* const memory = static_cast<Memory*>(raw);
    const auto& f = op->f;
    if (variant != 255) {
        __builtin_assume(f.setFlags == (variant & 1));
        __builtin_assume(f.op == (variant >> 1));
    }
    if (registers & 1) __builtin_assume(f.rn == 31); else __builtin_assume(f.rn < 31);
    if (registers & 2) __builtin_assume(f.rd == 31); else __builtin_assume(f.rd < 31);
    if (stops) {
        cpu->pc = op->pc;
        run->last = op;
    }
    const bool done = runFastAs(*cpu, *memory, f, kind, bits, op->pc, endsRow(kind));
    if (stops) {
        if constexpr (std::is_same_v<Memory, MachineMemory>) refresh(memory->machine, *memory->windows);
        if (!done) [[unlikely]] { run->last = op; run->undone = 1; return; }
        if (cpu->stop != Stop::running) [[unlikely]] { cpu->pc = op->pc + 4; run->last = op; return; }
    }
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
template <class Memory>
__attribute__((preserve_none)) void threadedAny(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    Memory* const memory = static_cast<Memory*>(raw);
    cpu->pc = op->pc;
    run->last = op;
    const bool done = runFastAs(*cpu, *memory, op->f, op->f.kind, op->f.bits, op->pc, true);
    if constexpr (std::is_same_v<Memory, MachineMemory>) refresh(memory->machine, *memory->windows);
    if (!done) [[unlikely]] { run->last = op; run->undone = 1; return; }
    if (cpu->stop != Stop::running) [[unlikely]] { run->last = op; return; }
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// On a worker: a pair, both of whose halves have to be there before either is done (one that stopped
// half way would run again whole on the main loop); and what a load of two registers changes is kept,
// for a host fault in the middle of it.
template <FastInstruction::Kind kind>
__attribute__((preserve_none)) void threadedSpacePair(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    SpaceMemory* const memory = static_cast<SpaceMemory*>(raw);
    const auto& f = op->f;
    cpu->pc = op->pc;
    run->last = op;
    const uint64_t base = f.rn < 31 ? cpu->x[f.rn] : cpu->sp;
    const uint64_t address = f.writeback == 1 ? base : base + uint64_t(f.immediate);
    const int access = f.op ? GuestSpace::read : GuestSpace::write;
    if (!memory->at(address, f.size, access) || !memory->at(address + f.size, f.size, access)) [[unlikely]] {
        run->undone = 1;
        run->pair = true;
        return;
    }
    if (f.op && kind == FastInstruction::loadStorePair) {
        run->firstValue = f.rd < 31 ? cpu->x[f.rd] : 0;
        run->secondValue = f.ra < 31 ? cpu->x[f.ra] : 0;
        run->first = f.rd;
        run->second = f.ra;
    }
    const bool done = runFastAs(*cpu, *memory, f, kind, unsigned(f.bits), op->pc, false);
    run->first = run->second = 32;
    if (!done) [[unlikely]] { run->undone = 1; return; }
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// A load or a store at a register plus a constant, and a pair of them, when a window has the memory:
// nothing is called, so the handler needs no frame. Anything else goes to the handler for all cases.
// The windows are not compared with the address space here: host memory of a space moves only on the
// main loop, in what the handlers for all cases call, and those bring the windows up to date before
// the next handler runs (as the loop does before a row).
// `mode`: 0, a constant offset; 1, with the base written back; 2, the offset is a register, shifted left.
[[clang::always_inline]] inline uint8_t* windowIfFresh(const Machine& machine, MemoryWindows& windows, uint64_t address, unsigned size, bool forWrite) {
    constexpr uint64_t mask = (uint64_t{1} << MemoryWindows::pageShift) - 1;
    const uint64_t plain = machine.dataAddress(address);
    const auto& entry = (forWrite ? windows.write : windows.read)[(plain >> MemoryWindows::pageShift) & (MemoryWindows::entries - 1)];
    if (entry.page == plain >> MemoryWindows::pageShift && (plain & mask) + size <= mask + 1) [[likely]] return entry.base + (plain & mask);
    return nullptr;
}
template <class Memory, bool isLoad, unsigned size, unsigned bits, unsigned registers, unsigned mode>
__attribute__((preserve_none)) void threadedAccess(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    Memory* const memory = static_cast<Memory*>(raw);
    const auto& f = op->f;
    const unsigned rn = f.rn, rd = f.rd, writeback = f.writeback;
    const bool sign = f.sign;
    if (registers & 1) __builtin_assume(rn == 31); else __builtin_assume(rn < 31);
    if (registers & 2) __builtin_assume(rd == 31); else __builtin_assume(rd < 31);
    if (mode != 1) __builtin_assume(writeback == 0);
    const uint64_t base = readStack(*cpu, rn);
    const uint64_t moved = base + (mode == 2 ? readZero(*cpu, f.rm) << f.amount : uint64_t(f.immediate));
    const uint64_t address = writeback == 1 ? base : moved;
    uint8_t* at;
    if constexpr (std::is_same_v<Memory, MachineMemory>) {
        at = windowIfFresh(memory->machine, *memory->windows, address, size, !isLoad);
    } else {
        at = memory->direct(address, size);
        // The page may not allow the access, or another thread may take the memory away meanwhile:
        // the host fault is reported here.
        cpu->pc = op->pc;
        run->last = op;
    }
    if (!at) [[unlikely]] {
        [[clang::musttail]] return threadedStep<Memory, FastInstruction::loadStore, bits, 255, true, registers>(op, cpu, raw, run);
    }
    if (isLoad) {
        uint64_t value = 0;
        std::memcpy(&value, at, size);
        if (writeback) writeStack(*cpu, rn, moved, 64);
        writeZero(*cpu, rd, sign ? signExtend(value, size * 8) : value, bits);
    } else {
        const uint64_t value = readZero(*cpu, rd);
        std::memcpy(at, &value, size);
        if (writeback) writeStack(*cpu, rn, moved, 64);
    }
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// MOV of one register to another.
template <unsigned bits>
__attribute__((preserve_none)) void threadedMove(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const auto& f = op->f;
    __builtin_assume(f.rd < 31);
    __builtin_assume(f.rm < 31);
    cpu->x[f.rd] = bits == 64 ? cpu->x[f.rm] : uint32_t(cpu->x[f.rm]);
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// ADD, SUB and the ones that set flags, of two registers with no shift; `variant` as above, `writes`:
// there is a register for the result (CMP has none).
template <unsigned bits, unsigned variant, bool writes>
__attribute__((preserve_none)) void threadedAddRegisters(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const auto& f = op->f;
    const unsigned rn = f.rn, rm = f.rm, rd = f.rd;
    __builtin_assume(rn < 31);
    __builtin_assume(rm < 31);
    __builtin_assume(rd < 31);
    const uint64_t a = cpu->x[rn], b = cpu->x[rm];
    const uint64_t result = (variant & 2) ? addWithCarry(*cpu, a, ~b, true, bits, variant & 1) : addWithCarry(*cpu, a, b, false, bits, variant & 1);
    if (writes) cpu->x[rd] = result & ones(bits);
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// AND, ORR, EOR, ANDS and the forms with the second inverted (`operation`, as decoded), of two registers
// with no shift.
template <unsigned bits, unsigned operation, bool writes>
__attribute__((preserve_none)) void threadedLogicRegisters(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const auto& f = op->f;
    const unsigned rn = f.rn, rm = f.rm, rd = f.rd;
    __builtin_assume(rn < 31);
    __builtin_assume(rm < 31);
    __builtin_assume(rd < 31);
    const uint64_t a = cpu->x[rn] & ones(bits);
    uint64_t b = cpu->x[rm] & ones(bits);
    if (operation & 4) b = ~b & ones(bits);
    uint64_t result;
    switch (operation & 3) {
        case 0: result = a & b; break;
        case 1: result = a | b; break;
        case 2: result = a ^ b; break;
        default:
            result = a & b;
            cpu->nzcv = ((result >> (bits - 1)) & 1 ? 8 : 0) | (result == 0 ? 4 : 0);
            break;
    }
    if (writes) cpu->x[rd] = result;
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}
// A pair of registers loaded or stored. On a worker both halves are in one page, or the handler above
// has it; and a load has both before it writes either register, so a host fault leaves nothing half done.
template <class Memory, bool isLoad, unsigned size, unsigned registers>
__attribute__((preserve_none)) void threadedPair(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    Memory* const memory = static_cast<Memory*>(raw);
    const auto& f = op->f;
    const unsigned rn = f.rn, rd = f.rd, ra = f.ra, writeback = f.writeback;
    if (registers & 1) __builtin_assume(rn == 31); else __builtin_assume(rn < 31);
    if (registers & 2) __builtin_assume(rd == 31); else __builtin_assume(rd < 31);
    const unsigned bits = size * 8;
    const uint64_t base = readStack(*cpu, rn);
    const uint64_t moved = base + uint64_t(f.immediate);
    uint8_t* at;
    if constexpr (std::is_same_v<Memory, MachineMemory>) {
        at = windowIfFresh(memory->machine, *memory->windows, writeback == 1 ? base : moved, size * 2, !isLoad);
        if (!at) [[unlikely]] {
            [[clang::musttail]] return threadedStep<MachineMemory, FastInstruction::loadStorePair, bits, 255, true, registers>(op, cpu, raw, run);
        }
    } else {
        at = memory->direct(writeback == 1 ? base : moved, size * 2);
        cpu->pc = op->pc;
        run->last = op;
        if (!at) [[unlikely]] {
            [[clang::musttail]] return threadedSpacePair<FastInstruction::loadStorePair>(op, cpu, raw, run);
        }
    }
    if (isLoad) {
        uint64_t first = 0, second = 0;
        std::memcpy(&first, at, size);
        std::memcpy(&second, at + size, size);
        writeZero(*cpu, rd, first, bits);
        writeZero(*cpu, ra, second, bits);
    } else {
        const uint64_t first = readZero(*cpu, rd), second = readZero(*cpu, ra);
        std::memcpy(at, &first, size);
        std::memcpy(at + size, &second, size);
    }
    if (writeback) writeStack(*cpu, rn, moved, 64);
    [[clang::musttail]] return op[1].handler(op + 1, cpu, raw, run);
}

// The branches that say where they go are the last of their row and go on to the next row themselves.
// B.cond for one condition; B and BL; CBZ and CBNZ; TBZ and TBNZ.
template <unsigned code>
__attribute__((preserve_none)) void threadedCondition(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    if (condition(cpu->nzcv, code)) NESTVANE_GO(op, op->pc + uint64_t(op->f.immediate), 1, true);
    NESTVANE_GO(op, op->pc + 4, 0, true);
}
template <bool link>
__attribute__((preserve_none)) void threadedBranch(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    if (link) cpu->x[30] = op->pc + 4;
    NESTVANE_GO(op, op->pc + uint64_t(op->f.immediate), 1, true);
}
template <unsigned bits, bool nonZero>
__attribute__((preserve_none)) void threadedCompareBranch(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const unsigned rd = op->f.rd;
    __builtin_assume(rd < 31);
    const uint64_t value = bits == 64 ? cpu->x[rd] : uint32_t(cpu->x[rd]);
    if ((value != 0) == nonZero) NESTVANE_GO(op, op->pc + uint64_t(op->f.immediate), 1, true);
    NESTVANE_GO(op, op->pc + 4, 0, true);
}
template <bool set>
__attribute__((preserve_none)) void threadedTestBranch(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const unsigned rd = op->f.rd;
    __builtin_assume(rd < 31);
    if (bool((cpu->x[rd] >> op->f.amount) & 1) == set) NESTVANE_GO(op, op->pc + uint64_t(op->f.immediate), 1, true);
    NESTVANE_GO(op, op->pc + 4, 0, true);
}
// CMP or SUBS, of a register and a constant or of two registers, and the B.cond after it, as one: the
// flags are kept as ever, and the branch is decided from the two numbers.
template <bool immediate, unsigned bits, unsigned code, bool writes>
__attribute__((preserve_none)) void threadedCompareCondition(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    const auto& f = op->f;
    const unsigned rn = f.rn, rm = f.rm, rd = f.rd;
    __builtin_assume(rn < 31);
    __builtin_assume(rm < 31);
    __builtin_assume(rd < 31);
    const uint64_t a = bits == 64 ? cpu->x[rn] : uint32_t(cpu->x[rn]);
    const uint64_t b = (immediate ? uint64_t(f.immediate) : cpu->x[rm]) & ones(bits);
    const uint64_t result = addWithCarry(*cpu, a, ~b, true, bits, true);
    if (writes) cpu->x[rd] = result & ones(bits);
    const int64_t sa = bits == 64 ? int64_t(a) : int64_t(int32_t(a)), sb = bits == 64 ? int64_t(b) : int64_t(int32_t(b));
    bool match;
    switch (code >> 1) {
        case 0: match = a == b; break;
        case 1: match = a >= b; break;
        case 2: match = (result >> (bits - 1)) & 1; break;
        case 3: match = cpu->nzcv & 1; break;
        case 4: match = a > b; break;
        case 5: match = sa >= sb; break;
        default: match = sa > sb; break;
    }
    const ThreadedOp* const last = op + 1;
    if (match != bool(code & 1)) NESTVANE_GO(last, last->pc + uint64_t(last->f.immediate), 1, true);
    NESTVANE_GO(last, last->pc + 4, 0, true);
}

// After the last instruction of a row that is not one of those: where the next instruction is, or
// where a branch through a register went.
template <bool branched>
__attribute__((preserve_none)) void threadedEnd(const ThreadedOp* op, CPU* cpu, void* raw, ThreadedRun* run) {
    if (!branched) NESTVANE_GO(op - 1, op->pc, 0, true);
    const uint64_t pc = cpu->pc;
    NESTVANE_GO(op - 1, pc, 1, false);
}

template <class Memory>
ThreadedHandler threadedHandler(const FastInstruction& f) {
    constexpr bool windows = std::is_same_v<Memory, MachineMemory>;
#define NESTVANE_PAIR(load, size) \
    switch (registers) { \
        case 0: return threadedPair<Memory, load, size, 0>; case 1: return threadedPair<Memory, load, size, 1>; \
        case 2: return threadedPair<Memory, load, size, 2>; default: return threadedPair<Memory, load, size, 3>; \
    }
    const unsigned registers = (f.rn == 31 ? 1 : 0) | (f.rd == 31 ? 2 : 0);
    if (f.kind == FastInstruction::loadStorePair && !f.sign && f.size * 8 == f.bits && f.ra < 32 && f.rn < 32 && f.rd < 32) {
        if (f.op) {
            if (f.size == 8) { NESTVANE_PAIR(true, 8) } else if (f.size == 4) { NESTVANE_PAIR(true, 4) }
        } else {
            if (f.size == 8) { NESTVANE_PAIR(false, 8) } else if (f.size == 4) { NESTVANE_PAIR(false, 4) }
        }
    }
#undef NESTVANE_PAIR
    if (!windows && (f.kind == FastInstruction::loadStorePair || f.kind == FastInstruction::vectorPair))
        return f.kind == FastInstruction::loadStorePair ? threadedSpacePair<FastInstruction::loadStorePair> : threadedSpacePair<FastInstruction::vectorPair>;
    if (f.bits != 32 && f.bits != 64) return threadedAny<Memory>;
    const bool wide = f.bits == 64;
    if (f.rn > 31 || f.rd > 31) return threadedAny<Memory>;
#define NESTVANE_PICK(name, v, stops) \
    switch (registers) { \
        case 0: return wide ? threadedStep<Memory, FastInstruction::name, 64, v, stops, 0> : threadedStep<Memory, FastInstruction::name, 32, v, stops, 0>; \
        case 1: return wide ? threadedStep<Memory, FastInstruction::name, 64, v, stops, 1> : threadedStep<Memory, FastInstruction::name, 32, v, stops, 1>; \
        case 2: return wide ? threadedStep<Memory, FastInstruction::name, 64, v, stops, 2> : threadedStep<Memory, FastInstruction::name, 32, v, stops, 2>; \
        default: return wide ? threadedStep<Memory, FastInstruction::name, 64, v, stops, 3> : threadedStep<Memory, FastInstruction::name, 32, v, stops, 3>; \
    }
#define NESTVANE_KIND(name, stops) case FastInstruction::name: NESTVANE_PICK(name, 255, stops)
#define NESTVANE_ADD(name) case FastInstruction::name: \
        if (f.setFlags > 1 || f.op > 1) return threadedAny<Memory>; \
        switch (f.setFlags | f.op << 1) { \
            case 0: NESTVANE_PICK(name, 0, false) \
            case 1: NESTVANE_PICK(name, 1, false) \
            case 2: NESTVANE_PICK(name, 2, false) \
            default: NESTVANE_PICK(name, 3, false) \
        }
#define NESTVANE_ACCESS(load, size, mode) \
    switch (registers) { \
        case 0: return wide ? threadedAccess<Memory, load, size, 64, 0, mode> : threadedAccess<Memory, load, size, 32, 0, mode>; \
        case 1: return wide ? threadedAccess<Memory, load, size, 64, 1, mode> : threadedAccess<Memory, load, size, 32, 1, mode>; \
        case 2: return wide ? threadedAccess<Memory, load, size, 64, 2, mode> : threadedAccess<Memory, load, size, 32, 2, mode>; \
        default: return wide ? threadedAccess<Memory, load, size, 64, 3, mode> : threadedAccess<Memory, load, size, 32, 3, mode>; \
    }
#define NESTVANE_SIZES(load, mode) \
    switch (f.size) { \
        case 1: NESTVANE_ACCESS(load, 1, mode) case 2: NESTVANE_ACCESS(load, 2, mode) \
        case 4: NESTVANE_ACCESS(load, 4, mode) case 8: NESTVANE_ACCESS(load, 8, mode) \
    }
    if (f.kind == FastInstruction::loadStore && !(f.op & 2) && !f.writeback) {
        if (f.op & 1) { NESTVANE_SIZES(true, 0) } else { NESTVANE_SIZES(false, 0) }
    }
    if (f.kind == FastInstruction::loadStore && !(f.op & 2)) {
        if (f.op & 1) { NESTVANE_SIZES(true, 1) } else { NESTVANE_SIZES(false, 1) }
    }
    if (f.kind == FastInstruction::loadStore && (f.op & 2) && f.shift == 3 && !f.writeback && f.rm < 31) {
        if (f.op & 1) { NESTVANE_SIZES(true, 2) } else { NESTVANE_SIZES(false, 2) }
    }
    if (f.kind == FastInstruction::branch) return f.op ? threadedBranch<true> : threadedBranch<false>;
    if (f.kind == FastInstruction::compareBranch && f.rd < 31)
        return wide ? (f.op ? threadedCompareBranch<64, true> : threadedCompareBranch<64, false>)
                    : (f.op ? threadedCompareBranch<32, true> : threadedCompareBranch<32, false>);
    if (f.kind == FastInstruction::testBranch && f.rd < 31) return f.op ? threadedTestBranch<true> : threadedTestBranch<false>;
    if (f.kind == FastInstruction::branchCondition && f.shift < 16) {
        switch (f.shift) {
#define NESTVANE_CONDITION(code) case code: return threadedCondition<code>;
            NESTVANE_CONDITION(0) NESTVANE_CONDITION(1) NESTVANE_CONDITION(2) NESTVANE_CONDITION(3)
            NESTVANE_CONDITION(4) NESTVANE_CONDITION(5) NESTVANE_CONDITION(6) NESTVANE_CONDITION(7)
            NESTVANE_CONDITION(8) NESTVANE_CONDITION(9) NESTVANE_CONDITION(10) NESTVANE_CONDITION(11)
            NESTVANE_CONDITION(12) NESTVANE_CONDITION(13) NESTVANE_CONDITION(14) NESTVANE_CONDITION(15)
#undef NESTVANE_CONDITION
        }
    }
    // ORR rd, zr, rm: a register moved.
    if (f.kind == FastInstruction::logicShifted && f.op == 1 && f.rn == 31 && !f.amount && f.rd < 31 && f.rm < 31)
        return wide ? threadedMove<64> : threadedMove<32>;
    // Two registers and no shift.
    if (f.kind == FastInstruction::addShifted && !f.amount && f.rn < 31 && f.rm < 31 && f.setFlags < 2 && f.op < 2) {
#define NESTVANE_BOTH(bits, v) return f.rd < 31 ? threadedAddRegisters<bits, v, true> : threadedAddRegisters<bits, v, false>;
#define NESTVANE_VARIANTS(bits) \
        switch (f.setFlags | f.op << 1) { \
            case 0: NESTVANE_BOTH(bits, 0) case 1: NESTVANE_BOTH(bits, 1) case 2: NESTVANE_BOTH(bits, 2) default: NESTVANE_BOTH(bits, 3) \
        }
        if (wide) { NESTVANE_VARIANTS(64) } else { NESTVANE_VARIANTS(32) }
#undef NESTVANE_VARIANTS
#undef NESTVANE_BOTH
    }
    if (f.kind == FastInstruction::logicShifted && !f.amount && f.rn < 31 && f.rm < 31 && f.op < 8) {
#define NESTVANE_BOTH(bits, v) case v: return f.rd < 31 ? threadedLogicRegisters<bits, v, true> : threadedLogicRegisters<bits, v, false>;
#define NESTVANE_VARIANTS(bits) \
        switch (f.op) { \
            NESTVANE_BOTH(bits, 0) NESTVANE_BOTH(bits, 1) NESTVANE_BOTH(bits, 2) NESTVANE_BOTH(bits, 3) \
            NESTVANE_BOTH(bits, 4) NESTVANE_BOTH(bits, 5) NESTVANE_BOTH(bits, 6) NESTVANE_BOTH(bits, 7) \
        }
        if (wide) { NESTVANE_VARIANTS(64) } else { NESTVANE_VARIANTS(32) }
#undef NESTVANE_VARIANTS
#undef NESTVANE_BOTH
    }
#undef NESTVANE_ACCESS
#undef NESTVANE_SIZES
    switch (f.kind) {
        NESTVANE_ADD(addImmediate) NESTVANE_ADD(addShifted) NESTVANE_ADD(addExtended)
        NESTVANE_KIND(logicImmediate, false) NESTVANE_KIND(logicShifted, false)
        NESTVANE_KIND(moveWide, false) NESTVANE_KIND(address, false) NESTVANE_KIND(bitfield, false) NESTVANE_KIND(select, false)
        NESTVANE_KIND(multiplyAdd, false) NESTVANE_KIND(multiplyLong, false) NESTVANE_KIND(divide, false)
        NESTVANE_KIND(shiftVariable, false)
        NESTVANE_KIND(branch, false) NESTVANE_KIND(branchCondition, false) NESTVANE_KIND(compareBranch, false)
        NESTVANE_KIND(testBranch, false) NESTVANE_KIND(branchRegister, false)
        NESTVANE_KIND(loadStore, true) NESTVANE_KIND(loadStorePair, true) NESTVANE_KIND(loadLiteral, true)
        NESTVANE_KIND(conditionalCompare, false) NESTVANE_KIND(singleSource, false)
        default: return threadedAny<Memory>;
    }
#undef NESTVANE_KIND
#undef NESTVANE_PICK
#undef NESTVANE_ADD
}

// The handler that does a CMP or SUBS and the B.cond after it, when they are ones it has.
ThreadedHandler threadedFused(const FastInstruction& f, const FastInstruction& branch) {
    if (branch.kind != FastInstruction::branchCondition || branch.shift >= 14) return nullptr;
    const bool immediate = f.kind == FastInstruction::addImmediate;
    if (!immediate && !(f.kind == FastInstruction::addShifted && !f.amount && f.rm < 31)) return nullptr;
    if (f.op != 1 || f.setFlags != 1 || f.rn >= 31 || f.rd > 31 || (f.bits != 32 && f.bits != 64)) return nullptr;
    const bool wide = f.bits == 64, writes = f.rd < 31;
#define NESTVANE_FUSED(code) case code: \
        if (immediate) return wide ? (writes ? threadedCompareCondition<true, 64, code, true> : threadedCompareCondition<true, 64, code, false>) \
                                   : (writes ? threadedCompareCondition<true, 32, code, true> : threadedCompareCondition<true, 32, code, false>); \
        return wide ? (writes ? threadedCompareCondition<false, 64, code, true> : threadedCompareCondition<false, 64, code, false>) \
                    : (writes ? threadedCompareCondition<false, 32, code, true> : threadedCompareCondition<false, 32, code, false>);
    switch (branch.shift) {
        NESTVANE_FUSED(0) NESTVANE_FUSED(1) NESTVANE_FUSED(2) NESTVANE_FUSED(3) NESTVANE_FUSED(4) NESTVANE_FUSED(5) NESTVANE_FUSED(6)
        NESTVANE_FUSED(7) NESTVANE_FUSED(8) NESTVANE_FUSED(9) NESTVANE_FUSED(10) NESTVANE_FUSED(11) NESTVANE_FUSED(12) NESTVANE_FUSED(13)
    }
#undef NESTVANE_FUSED
    return nullptr;
}

// For the statistics: rows made, rows run, instructions run in rows, calls that ran none, calls that
// went on one instruction at a time because the budget was less than a row, and instructions run one
// at a time where no row was made yet.
std::array<std::atomic<uint64_t>, 6> threadedCounts{};
inline void countThreaded(unsigned which, uint64_t by = 1) {
    threadedCounts[which].store(threadedCounts[which].load(std::memory_order_relaxed) + by, std::memory_order_relaxed);
}

// Rows by where they begin: a small entry for each, and the handlers of all of them one after another
// in a pool that is filled as rows are made and started anew when it is full (memory is touched as it
// is used: a table of whole rows was 7.7 MiB, and 170 000 rows were made anew in 25 s of a start
// because 4096 of them shared the code of every process). Decoded forms are kept by the word.
struct ThreadedRows {
    static constexpr unsigned most = threadedMost;
    // One cache line for a place in the code: the row that begins there, and (for the main loop, which
    // runs code one instruction at a time until it has been come to often enough) the decoded form of
    // the instruction that is there, good for the word it was made from whatever the row is for. A call
    // that finds nothing to run has looked at this one line, as before there were rows.
    struct alignas(64) Row {
        uint64_t pc = UINT64_MAX;
        uint32_t first = 0;
        uint16_t count = 0;   // no row has been made yet: 0
        uint16_t arrived = 0; // times the place was come to before a row was made of it; `made` after
        uint32_t checked = 0; // the epoch (its low half) in which the words were last compared
        uint32_t word = 0;    // the word `instruction` is the decoded form of (0 is no instruction, as is none)
        FastInstruction instruction;
        static constexpr uint16_t made = UINT16_MAX;
        void forget(uint64_t at) { pc = at; first = 0; count = 0; arrived = 0; checked = 0; }
    };
    static_assert(sizeof(Row) == 64);
    // Goes up when what was checked no longer holds: for every call on the main loop (other code may
    // be at the addresses), every so many instructions on a worker, and when the pool starts anew.
    uint64_t epoch = 0;
    void advance() {
        if (uint32_t(++epoch)) return;
        for (auto& each : rows) each.checked = 0; // the low half has come round
        ++epoch;
    }
    struct Decoded { uint64_t word = UINT64_MAX; FastInstruction instruction; };
    std::vector<Row> rows;
    std::unique_ptr<ThreadedOp[]> pool; // not initialized: no page of it is touched before it is used
    size_t poolSize;
    std::vector<Decoded> decoded;
    size_t used = 0;
    ThreadedRows(size_t rowCount, size_t opCount)
        : rows(rowCount), pool(new ThreadedOp[opCount]), poolSize(opCount), decoded(rowCount ? 4096 : 0) {}
    Row& at(uint64_t pc) { return rows[(pc >> 2) & (rows.size() - 1)]; }
    ThreadedOp* ops(const Row& row) { return pool.get() + row.first; }
    // Whether the row is for these bytes.
    bool same(const Row& row, const uint8_t* bytes) const {
        const ThreadedOp* op = pool.get() + row.first;
        for (unsigned i = 0; i < std::max<unsigned>(row.count, 1); ++i) {
            uint32_t word;
            std::memcpy(&word, bytes + i * 4, sizeof(word));
            if (word != op[i].word) return false;
        }
        return true;
    }
    template <class Memory>
    void make(Row& row, uint64_t pc, const uint8_t* bytes, size_t room) {
        if (used + most + 2 > poolSize) {
            for (auto& each : rows) each.forget(UINT64_MAX);
            used = 0;
            advance();
        }
        row.pc = pc;
        row.first = uint32_t(used);
        row.count = 0;
        row.arrived = Row::made;
        ThreadedOp* const op = pool.get() + used;
        uint32_t word = 0;
        bool branched = false;
        while (row.count < room) {
            std::memcpy(&word, bytes + row.count * 4, sizeof(word));
            auto& entry = decoded[((word ^ (word >> 16)) * 0x9e3779b9U) >> 20];
            if (entry.word != word) entry = {word, decodeFast(word)};
            const auto& instruction = entry.instruction;
            if (instruction.kind == FastInstruction::none) break;
            op[row.count] = {threadedHandler<Memory>(instruction), pc + row.count * 4, instruction, word, uint32_t(row.count)};
            ++row.count;
            word = 0;
            if (endsRow(instruction.kind)) { branched = true; break; }
        }
        op[row.count] = {branched ? threadedEnd<true> : threadedEnd<false>, pc + row.count * 4, {}, row.count ? 0 : word, uint32_t(row.count)};
        new (static_cast<void*>(op + row.count + 1)) ThreadedLinks;
        if (branched && row.count >= 2) {
            if (const auto fused = threadedFused(op[row.count - 2].f, op[row.count - 1].f)) op[row.count - 2].handler = fused;
        }
        used += row.count + 2;
    }
};

template <unsigned slot>
__attribute__((preserve_none)) void threadedSeek(const ThreadedOp* last, CPU* cpu, void* raw, ThreadedRun* run) {
    const uint64_t pc = cpu->pc;
    const int64_t left = run->left - int64_t(last->index + 1);
    if (left >= int64_t(threadedMost)) {
        const auto& row = run->table->at(pc);
        if (row.pc == pc && row.checked == uint32_t(run->epoch) && row.count) {
            const ThreadedOp* const next = run->table->ops(row);
            auto* const links = reinterpret_cast<ThreadedLinks*>(const_cast<ThreadedOp*>(last + 2));
            links->to[slot] = next;
            links->pc[slot] = pc;
            links->epoch[slot] = run->epoch;
            run->left = left;
            [[clang::musttail]] return next->handler(next, cpu, raw, run);
        }
    }
    run->last = last;
}

// A row is made of a place the third time it is come to (NESTVANE_ROW_WARM: another number; 1, at once).
unsigned rowWarm() {
    const char* const text = std::getenv("NESTVANE_ROW_WARM");
    return text && std::atoi(text) > 0 ? unsigned(std::atoi(text)) : 3U;
}

} // namespace

void executeFast(Machine& machine, const FastInstruction& instruction, MemoryWindows* windows) {
    MachineMemory memory{machine, windows};
    runFast(machine.cpu, memory, instruction);
}

uint64_t executeFastRun(Machine& machine, MemoryWindows& windows, uint64_t start, uint64_t end, const uint8_t* base, uint64_t budget) {
    MachineMemory memory{machine, &windows};
    auto& cpu = machine.cpu;
    uint64_t ran = 0;
    // By where an instruction is: its decoded form, good for the word it was made from (code that
    // changed, or other code at an address that shares the entry, is decoded again), and the row of
    // threaded code that begins there, good for the words it was made from.
    // NESTVANE_NO_THREADED=1: no rows, one instruction at a time, as before.
    static const bool threaded = !std::getenv("NESTVANE_NO_THREADED");
    static ThreadedRows table(1 << 14, threaded ? 1 << 17 : 0);
    static const unsigned warm = rowWarm();
    // The decoded form of the instruction at a place, or none.
    const auto decoded = [&](ThreadedRows::Row& entry, uint64_t at) -> const FastInstruction& {
        uint32_t word;
        std::memcpy(&word, base + (at - start), sizeof(word));
        if (entry.word != word) [[unlikely]] {
            entry.word = word;
            entry.instruction = decodeFast(word);
        }
        return entry.instruction;
    };
    table.advance();
    while (threaded && ran < budget) {
        const uint64_t pc = cpu.pc;
        if (pc - start >= end - start || (pc & 3)) return ran;
        auto& row = table.at(pc);
        if (row.pc == pc && row.checked == uint32_t(table.epoch)) [[likely]] {
        } else {
            // Nothing to run here (a system call, mostly: every one from translated code passes
            // through this) is known from this one entry.
            if (decoded(row, pc).kind == FastInstruction::none) {
                if (!ran) countThreaded(3);
                return ran;
            }
            if (row.pc != pc) row.forget(pc);
            if (row.arrived != ThreadedRows::Row::made && ++row.arrived < warm) {
                // Not come to often enough to be worth a row (making one costs what running it some
                // dozens of times does, and most code of a start runs once or twice): one at a time,
                // to past the next branch.
                uint64_t stretch = 0;
                while (ran < budget && stretch < ThreadedRows::most) {
                    const uint64_t at = cpu.pc;
                    if (at - start >= end - start || (at & 3)) break;
                    const auto& instruction = decoded(table.at(at), at);
                    if (instruction.kind == FastInstruction::none) break;
                    const bool last = endsRow(instruction.kind);
                    runFast(cpu, memory, instruction);
                    ++ran;
                    ++stretch;
                    if (cpu.stop != Stop::running) return ran;
                    if (last) break;
                }
                countThreaded(5, stretch);
                continue;
            }
            const uint8_t* const code = base + (pc - start);
            const size_t room = std::min<uint64_t>((end - pc) / 4, ThreadedRows::most);
            if (row.arrived != ThreadedRows::Row::made || row.count > room || !table.same(row, code)) {
                table.make<MachineMemory>(row, pc, code, room);
                countThreaded(0);
            }
            row.checked = uint32_t(table.epoch);
        }
        if (budget - ran < row.count) { countThreaded(4); break; } // the rest one at a time, below
        const ThreadedOp* const ops = table.ops(row);
        ThreadedRun run;
        const int64_t left = int64_t(budget - ran);
        run.left = left;
        run.epoch = table.epoch;
        run.table = &table;
        refresh(machine, windows);
        ops[0].handler(ops, &cpu, &memory, &run);
        const uint64_t went = uint64_t(left - run.left) + run.last->index + 1;
        ran += went;
        countThreaded(1);
        countThreaded(2, went);
        cpu.retired += went - run.undone;
        if (cpu.stop != Stop::running) return ran;
    }
    while (ran < budget) {
        const uint64_t pc = cpu.pc;
        if (pc - start >= end - start || (pc & 3)) break;
        const auto& instruction = decoded(table.at(pc), pc);
        if (instruction.kind == FastInstruction::none) break;
        runFast(cpu, memory, instruction);
        ++ran;
        if (cpu.stop != Stop::running) break;
    }
    return ran;
}

namespace {

thread_local sigjmp_buf* faultJump = nullptr;

// Why runs ended: outside the code, a word that is no decoded instruction, memory, a pair, the budget
// or a stop, a host fault. And a small table of the words, by their top 12 bits (the encoding group).
std::array<std::atomic<uint64_t>, 6> stopReasons{};
std::array<std::atomic<uint64_t>, 4096> stopWords{};

struct CachedWord {
    uint64_t word = UINT64_MAX;
    FastInstruction instruction;
};

} // namespace

namespace {
[[noreturn]] void faultLanding(sigjmp_buf* jump) { siglongjmp(*jump, 1); }
} // namespace

bool interpreterFaultRedirect(void* context) {
    if (!faultJump) return false;
    auto* const user = static_cast<ucontext_t*>(context);
    user->uc_mcontext->__ss.__x[0] = reinterpret_cast<uint64_t>(faultJump);
    user->uc_mcontext->__ss.__pc = reinterpret_cast<uint64_t>(&faultLanding);
    return true;
}

std::string interpreterStops() {
    static constexpr const char* names[] = {"left the code", "not decoded", "memory", "pair", "budget or stop", "host fault"};
    std::string out = "  interpreter runs on workers ended:";
    for (size_t i = 0; i < stopReasons.size(); ++i)
        out += std::string(" ") + names[i] + " " + std::to_string(stopReasons[i].load(std::memory_order_relaxed)) + ",";
    std::array<std::pair<uint64_t, unsigned>, 4096> words{};
    for (unsigned i = 0; i < words.size(); ++i) words[i] = {stopWords[i].load(std::memory_order_relaxed), i};
    std::partial_sort(words.begin(), words.begin() + 10, words.end(), [](auto a, auto b) { return a.first > b.first; });
    out += " threaded code on the main loop: rows made " + std::to_string(threadedCounts[0].load(std::memory_order_relaxed)) +
           ", run " + std::to_string(threadedCounts[1].load(std::memory_order_relaxed)) + ", instructions in them " +
           std::to_string(threadedCounts[2].load(std::memory_order_relaxed)) + ", calls with none " +
           std::to_string(threadedCounts[3].load(std::memory_order_relaxed)) + ", budget under a row " +
           std::to_string(threadedCounts[4].load(std::memory_order_relaxed)) + ", instructions before a row " +
           std::to_string(threadedCounts[5].load(std::memory_order_relaxed)) + ";";
    out += " commonest words not decoded (top 12 bits):";
    char buffer[32];
    for (unsigned i = 0; i < 10 && words[i].first; ++i) {
        std::snprintf(buffer, sizeof(buffer), " %03xxxxxx:%llu", words[i].second, (unsigned long long)words[i].first);
        out += buffer;
    }
    return out + "\n";
}

uint64_t interpretInSpace(CPU& cpu, const GuestSpace& space, const SpaceCode& code, uint64_t budget,
                          const std::atomic<bool>& stop) {
    thread_local std::vector<CachedWord> cache(4096);
    SpaceMemory memory{space};
    // What a fault in the middle of an instruction has to undo: the registers a pair loads into.
    struct State {
        uint64_t ran = 0;
        unsigned first = 32, second = 32;
        uint64_t firstValue = 0, secondValue = 0;
        // A row of threaded code that is running: its first instruction, and how far it has come.
        const ThreadedOp* row = nullptr;
        ThreadedRun run;
        int64_t left = 0; // what the run had when it began
    };
    static thread_local State state;
    state = {};
    sigjmp_buf jump;
    if (sigsetjmp(jump, 0)) {
        faultJump = nullptr;
        stopReasons[5].fetch_add(1, std::memory_order_relaxed);
        if (state.row) {
            // The instructions of the row before the one the fault was in are done; that one has pc.
            const uint64_t went = uint64_t(state.left - state.run.left) + state.run.last->index;
            state.ran += went;
            cpu.retired += went;
            if (state.run.first < 31) cpu.x[state.run.first] = state.run.firstValue;
            if (state.run.second < 31) cpu.x[state.run.second] = state.run.secondValue;
            return state.ran;
        }
        if (state.first < 31) cpu.x[state.first] = state.firstValue;
        if (state.second < 31) cpu.x[state.second] = state.secondValue;
        return state.ran;
    }
    faultJump = &jump;
    unsigned reason = 4;
    // Without a base, instructions come from the page of the address space pc is in.
    uint64_t pageStart = 0, pageEnd = 0;
    const uint8_t* pageBytes = nullptr;
    // Rows of threaded code, this thread's own, by where they begin and good for the words they were
    // made from. A row stays within 4 KiB: that is how finely code is the JIT's, and a page's bytes are
    // what was fetched. NESTVANE_NO_THREADED=1: one instruction at a time, as before.
    static const bool threaded = !std::getenv("NESTVANE_NO_THREADED");
    thread_local ThreadedRows table(threaded ? 1 << 12 : 0, threaded ? 1 << 15 : 0);
    static const unsigned warm = rowWarm();
    uint64_t stopCheck = 0;
    unsigned checks = 0;
    bool ended = false;
    // One instruction of the code, one at a time; false where the run ends (`reason` says why).
    const auto one = [&](bool& branched) -> bool {
        const uint64_t pc = cpu.pc;
        if (pc - code.start >= code.end - code.start || (pc & 3)) { reason = 0; return false; }
        // Code the JIT translated (or may) runs natively: the main loop takes the thread back for it.
        if (space.jitCode(pc)) { reason = 0; return false; }
        uint32_t word;
        if (code.base) {
            std::memcpy(&word, code.base + (pc - code.start), sizeof(word));
        } else {
            if (pc - pageStart >= pageEnd - pageStart) {
                const auto* bytes = memory.at(pc, sizeof(word), GuestSpace::read);
                if (!bytes) { reason = 2; return false; }
                pageStart = pc & ~(GuestSpace::page - 1);
                pageEnd = pageStart + GuestSpace::page;
                pageBytes = bytes - (pc - pageStart);
            }
            std::memcpy(&word, pageBytes + (pc - pageStart), sizeof(word));
        }
        auto& entry = cache[((word ^ (word >> 16)) * 0x9e3779b9U) >> 20];
        if (entry.word != word) {
            entry.word = word;
            entry.instruction = decodeFast(word);
        }
        const auto& f = entry.instruction;
        if (f.kind == FastInstruction::none) {
            reason = 1;
            stopWords[word >> 20].fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        state.first = state.second = 32;
        if (f.kind == FastInstruction::loadStorePair || f.kind == FastInstruction::vectorPair) {
            // Both halves have to be there before either is done: a pair that stopped half way would
            // run again whole on the main loop.
            const uint64_t base = f.rn < 31 ? cpu.x[f.rn] : cpu.sp;
            const uint64_t address = f.writeback == 1 ? base : base + uint64_t(f.immediate);
            const int access = f.op ? GuestSpace::read : GuestSpace::write;
            if (!memory.at(address, f.size, access) || !memory.at(address + f.size, f.size, access)) { reason = 3; return false; }
            if (f.op && f.kind == FastInstruction::loadStorePair) {
                state.first = f.rd;
                state.firstValue = f.rd < 31 ? cpu.x[f.rd] : 0;
                state.second = f.ra;
                state.secondValue = f.ra < 31 ? cpu.x[f.ra] : 0;
            }
        }
        runFast(cpu, memory, f);
        if (memory.failed) { reason = 2; return false; }
        ++state.ran;
        branched = endsRow(f.kind);
        return true;
    };
    while (threaded && state.ran < budget) {
        if (state.ran >= stopCheck) {
            if (stop.load(std::memory_order_relaxed)) { ended = true; break; }
            stopCheck = state.ran + 1024;
            // What rows were checked against may have changed: they are compared again every 16 384.
            if (!(checks++ & 15)) table.advance();
        }
        const uint64_t pc = cpu.pc;
        if (pc - code.start >= code.end - code.start || (pc & 3) || space.jitCode(pc)) { reason = 0; ended = true; break; }
        const uint8_t* bytes;
        if (code.base) {
            bytes = code.base + (pc - code.start);
        } else {
            if (pc - pageStart >= pageEnd - pageStart) {
                const auto* found = memory.at(pc, sizeof(uint32_t), GuestSpace::read);
                if (!found) { reason = 2; ended = true; break; }
                pageStart = pc & ~(GuestSpace::page - 1);
                pageEnd = pageStart + GuestSpace::page;
                pageBytes = found - (pc - pageStart);
            }
            bytes = pageBytes + (pc - pageStart);
        }
        auto& row = table.at(pc);
        const size_t room = std::min<uint64_t>({(code.end - pc) / 4, (4096 - (pc & 4095)) / 4, ThreadedRows::most});
        if (row.pc != pc || row.checked != uint32_t(table.epoch)) {
            if (row.pc != pc) row.forget(pc);
            if (row.arrived != ThreadedRows::Row::made && ++row.arrived < warm) {
                // Not come to often enough for a row: one at a time, to past the next branch.
                bool branched = false, went = true;
                for (unsigned stretch = 0; state.ran < budget && stretch < ThreadedRows::most && !branched; ++stretch)
                    if (!(went = one(branched))) break;
                if (!went) { ended = true; break; }
                continue;
            }
            if (row.arrived != ThreadedRows::Row::made || row.count > room || !table.same(row, bytes)) table.make<SpaceMemory>(row, pc, bytes, room);
            row.checked = uint32_t(table.epoch);
        }
        const ThreadedOp* const ops = table.ops(row);
        if (!row.count) {
            reason = 1;
            stopWords[ops[0].word >> 20].fetch_add(1, std::memory_order_relaxed);
            ended = true;
            break;
        }
        if (budget - state.ran < row.count) break; // the rest one at a time, below
        state.run = {};
        state.run.last = ops;
        state.left = state.run.left = int64_t(std::min(budget, stopCheck) - state.ran);
        state.run.epoch = table.epoch;
        state.run.table = &table;
        state.row = ops;
        ops[0].handler(ops, &cpu, &memory, &state.run);
        state.row = nullptr;
        const uint64_t went = uint64_t(state.left - state.run.left) + state.run.last->index + 1 - state.run.undone;
        state.ran += went;
        cpu.retired += went;
        if (state.run.undone) { reason = state.run.pair ? 3 : 2; ended = true; break; }
    }
    while (!ended && state.ran < budget) {
        if (!(state.ran & 1023) && stop.load(std::memory_order_relaxed)) break;
        bool branched;
        if (!one(branched)) break;
    }
    faultJump = nullptr;
    stopReasons[reason].fetch_add(1, std::memory_order_relaxed);
    return state.ran;
}

} // namespace nestvane
