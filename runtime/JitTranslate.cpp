#include "JitTranslate.hpp"

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>

// The rules are those of experiments/g0/e3/rewrite.py (Rewriter with table=True, chunk shift 20, no
// reuse, no split index, no host link register); the names of the functions below are its names, so
// that the two can be read side by side. Where this differs, a comment says why: the translation is of
// a page of code, not a whole file, so branches leave it often, and the code is above 4 GiB.
namespace nestvane::jit {
namespace {

constexpr unsigned base = 27, scratch = 28, table = 26, context = 25;
constexpr unsigned chunkShift = 20, chunkBits = 39 - chunkShift;
constexpr unsigned lenders[] = {9, 10, 11, 12, 13, 14, 15, 16, 17};
constexpr uint32_t nop = 0xD503201F;
constexpr uint32_t pacHints[] = {0xD50320FF, 0xD503211F, 0xD503215F, 0xD503219F, 0xD50321DF, 0xD503231F, 0xD503233F,
                                 0xD503235F, 0xD503237F, 0xD503239F, 0xD50323BF, 0xD50323DF, 0xD50323FF};

bool guestOnly(unsigned r) { return r == 18 || (r >= 25 && r <= 28); }

int64_t signedField(uint64_t value, unsigned bits) {
    return (value >> (bits - 1)) & 1 ? int64_t(value) - (int64_t{1} << bits) : int64_t(value);
}

// The bit positions of the fields of an instruction that name general registers; nullopt for an
// encoding this does not know. (rewrite.py: register_fields)
std::optional<std::vector<unsigned>> registerFields(uint32_t w) {
    using V = std::vector<unsigned>;
    if ((w & 0x1C000000) == 0x10000000) {
        static const V kinds[8] = {{0}, {0}, {0, 5}, {0, 5}, {0, 5}, {0}, {0, 5}, {0, 5, 16}};
        return kinds[w >> 23 & 7];
    }
    if ((w & 0x1C000000) == 0x14000000) {
        if ((w & 0x7C000000) == 0x14000000 || (w & 0xFF000010) == 0x54000000 || (w & 0xFF000000) == 0xD4000000) return V{};
        if ((w & 0x7E000000) == 0x34000000 || (w & 0x7E000000) == 0x36000000) return V{0};
        if ((w & 0xFE000000) == 0xD6000000) return (w >> 11 & 1) ? V{5, 0} : V{5};
        if ((w & 0xFFC00000) == 0xD5000000) {
            if ((w & 0xFFF80000) == 0xD5000000 || (w & 0xFFFFF000) == 0xD5032000 || (w & 0xFFFFF000) == 0xD5033000) return V{};
            return V{0};
        }
        return std::nullopt;
    }
    if ((w & 0x0A000000) == 0x08000000) {
        const unsigned vector = w >> 26 & 1;
        if ((w & 0xBF000000) == 0x0C000000 || (w & 0xBF000000) == 0x0D000000) return (w >> 23 & 1) ? V{5, 16} : V{5};
        if ((w & 0x3F000000) == 0x08000000) return V{0, 5, 10, 16};
        if ((w & 0x3B000000) == 0x18000000) return (vector || w >> 30 == 3) ? V{} : V{0};
        if ((w & 0x3B200C00) == 0x19000000) return V{0, 5};
        if ((w & 0x3A000000) == 0x28000000) return vector ? V{5} : V{0, 5, 10};
        if ((w & 0x3B000000) == 0x38000000 || (w & 0x3B000000) == 0x39000000) {
            const bool prefetch = !vector && (w >> 22 == 0x3E2 || w >> 22 == 0x3E6);
            V fields = (vector || prefetch) ? V{5} : V{0, 5};
            if ((w & 0x3B200C00) == 0x38200800 || (w & 0x3B200C00) == 0x38200000) fields.push_back(16);
            return fields;
        }
        return std::nullopt;
    }
    if ((w & 0x0E000000) == 0x0A000000) {
        if ((w & 0x1F000000) == 0x0A000000 || (w & 0x1F000000) == 0x0B000000) return V{0, 5, 16};
        if ((w & 0x1F000000) == 0x1B000000) return V{0, 5, 10, 16};
        if ((w & 0x1FE00000) == 0x1A000000) return V{0, 5, 16};
        if ((w & 0x1FE00000) == 0x1A400000) return (w >> 11 & 1) ? V{5} : V{5, 16};
        if ((w & 0x1FE00000) == 0x1A800000) return V{0, 5, 16};
        if ((w & 0x5FE00000) == 0x1AC00000) return V{0, 5, 16};
        if ((w & 0x5FE00000) == 0x5AC00000) return V{0, 5};
        return std::nullopt;
    }
    if ((w & 0x0E000000) == 0x0E000000) {
        if ((w & 0x5F20FC00) == 0x1E200000) {
            const unsigned opcode = w >> 16 & 7;
            if (opcode == 2 || opcode == 3 || opcode == 7) return V{5};
            return V{0};
        }
        if ((w & 0x5F200000) == 0x1E000000) return ((w >> 16 & 7) == 2 || (w >> 16 & 7) == 3) ? V{5} : V{0};
        if ((w & 0x9FE08400) == 0x0E000400) {
            const unsigned form = w >> 11 & 15;
            if (w >> 29 & 1) return V{};
            if (form == 1 || form == 3) return V{5};
            if (form == 5 || form == 7) return V{0};
            return V{};
        }
        return V{};
    }
    return V{};
}

bool canFault(uint32_t w) { return (w & 0x0A000000) == 0x08000000; }

struct Failed {};

class Translator {
public:
    Translator(uint64_t start, const uint32_t* words, size_t count, bool allFar)
        : start_(start), end_(start + count * 4), words_(words), allFar_(allFar) {}

    bool run(Translation& out) {
        out.starts.resize(words_ ? (end_ - start_) / 4 : 0);
        for (uint64_t pc = start_; pc < end_; pc += 4) {
            const size_t index = (pc - start_) / 4;
            out.starts[index] = uint32_t(code_.size());
            instruction(pc, words_[index]);
        }
        // Execution that runs off the end goes on at the next instruction, wherever that is translated.
        out.tail = code_.size();
        external(end_);
        for (const auto& fix : fixes_) {
            const int64_t distance = int64_t(out.starts[fix.target]) - int64_t(fix.at);
            uint32_t& word = code_[fix.at];
            if (fix.bits == 26) {
                word |= uint32_t(distance) & 0x3FFFFFF;
            } else if (fix.bits == 19) {
                if (distance < -(1 << 18) || distance >= (1 << 18)) return false;
                word |= (uint32_t(distance) & 0x7FFFF) << 5;
            } else {
                if (distance < -(1 << 13) || distance >= (1 << 13)) return false;
                word |= (uint32_t(distance) & 0x3FFF) << 5;
            }
        }
        out.code = std::move(code_);
        out.interpreted = interpreted_;
        out.guestInstructions = unsigned((end_ - start_) / 4);
        return true;
    }

private:
    struct Fix { size_t at; size_t target; unsigned bits; };

    uint64_t start_, end_;
    const uint32_t* words_;
    bool allFar_;
    std::vector<uint32_t> code_;
    std::vector<Fix> fixes_;
    unsigned interpreted_ = 0;

    void word(uint32_t w) { code_.push_back(w); }
    bool isCode(uint64_t address) const { return address >= start_ && address < end_ && address % 4 == 0; }
    size_t indexOf(uint64_t address) const { return (address - start_) / 4; }

    // --- encodings of the host instructions this emits
    void movz(unsigned rd, uint64_t imm, unsigned shift) { word(0xD2800000 | (shift / 16) << 21 | uint32_t(imm & 0xFFFF) << 5 | rd); }
    void movk(unsigned rd, uint64_t imm, unsigned shift) { word(0xF2800000 | (shift / 16) << 21 | uint32_t(imm & 0xFFFF) << 5 | rd); }
    void ubfx(unsigned rd, unsigned rn, unsigned lsb, unsigned width) {
        word(0xD3400000 | lsb << 16 | (lsb + width - 1) << 10 | rn << 5 | rd);
    }
    void ldrIndexed(unsigned rt, unsigned rn, unsigned rm) { word(0xF8607800 | rm << 16 | rn << 5 | rt); }  // ldr xt, [xn, xm, lsl #3]
    void addShifted(unsigned rd, unsigned rn, unsigned rm, unsigned amount = 0) { word(0x8B000000 | rm << 16 | amount << 10 | rn << 5 | rd); }
    void addExtended(unsigned rd, unsigned rn, unsigned rm, unsigned option, unsigned amount) {
        word(0x8B200000 | rm << 16 | option << 13 | amount << 10 | rn << 5 | rd);
    }
    void subExtended(unsigned rd, unsigned rn, unsigned rm) { word(0xCB206000 | rm << 16 | rn << 5 | rd); }  // uxtx #0: rn may be sp
    void eor(unsigned rd, unsigned rn, unsigned rm) { word(0xCA000000 | rm << 16 | rn << 5 | rd); }
    void addImmediate(unsigned rd, unsigned rn, uint32_t imm, bool shifted = false) {
        if (imm > 0xFFF) throw Failed{};
        word(0x91000000 | uint32_t(shifted) << 22 | imm << 10 | rn << 5 | rd);
    }
    void subImmediate(unsigned rd, unsigned rn, uint32_t imm) {
        if (imm > 0xFFF) throw Failed{};
        word(0xD1000000 | imm << 10 | rn << 5 | rd);
    }
    void ldrX(unsigned rt, unsigned rn, uint32_t offset) {
        if (offset % 8 || offset / 8 > 0xFFF) throw Failed{};
        word(0xF9400000 | (offset / 8) << 10 | rn << 5 | rt);
    }
    void strX(unsigned rt, unsigned rn, uint32_t offset) {
        if (offset % 8 || offset / 8 > 0xFFF) throw Failed{};
        word(0xF9000000 | (offset / 8) << 10 | rn << 5 | rt);
    }
    void ldrW(unsigned rt, unsigned rn, uint32_t offset) { word(0xB9400000 | (offset / 4) << 10 | rn << 5 | rt); }
    void strW(unsigned rt, unsigned rn, uint32_t offset) { word(0xB9000000 | (offset / 4) << 10 | rn << 5 | rt); }
    void br(unsigned rn) { word(0xD61F0000 | rn << 5); }
    void branchTo(size_t target) { fixes_.push_back({code_.size(), target, 26}); word(0x14000000); }

    // --- rewrite.py's helpers
    void constant(unsigned reg, uint64_t value) {
        if (value >= uint64_t{1} << 48) throw Failed{};
        movz(reg, value & 0xFFFF, 0);
        for (unsigned shift : {16u, 32u})
            if (const uint64_t part = value >> shift & 0xFFFF) movk(reg, part, shift);
    }
    void addBase(unsigned reg) {
        // Only the address bits pick the chunk: Bionic keeps a tag in the top byte of heap pointers.
        ubfx(scratch, reg, chunkShift, chunkBits);
        ldrIndexed(scratch, base, scratch);
        addShifted(scratch, scratch, reg);
    }
    // The same for a constant guest address in x28; x27 is borrowed for the chunk's offset. rewrite.py
    // reaches the entry with one load, for code below 4 GiB; this code is above it, where the entry's
    // offset needs an add first.
    void addBaseConstant(uint64_t address) {
        const uint64_t offset = (address >> chunkShift) * 8;
        if (offset > 0xFFF * 8) {
            addImmediate(base, base, uint32_t(offset >> 12), true);
            ldrX(base, base, uint32_t(offset & 0xFFF));
        } else {
            ldrX(base, base, uint32_t(offset));
        }
        addShifted(scratch, base, scratch);
        ldrX(base, context, contextMemoryTable);
    }
    void adjust(unsigned reg, int64_t amount) {
        if (amount > 0) addImmediate(reg, reg, uint32_t(amount));
        else if (amount < 0) subImmediate(reg, reg, uint32_t(-amount));
    }
    void lookup(unsigned reg) {
        addShifted(scratch, table, reg, 1);
        ldrX(scratch, scratch, 0);
    }
    // A jump to a guest address that is not in this translation: through the table.
    void external(uint64_t target, std::optional<uint64_t> link = std::nullopt) {
        constant(scratch, target);
        lookup(scratch);
        if (link) constant(30, *link);
        br(scratch);
    }
    void interpret(uint64_t pc) {
        constant(scratch, pc);
        ldrX(base, context, contextTrapEntry);
        br(base);
        ++interpreted_;
    }

    void memory(uint64_t pc, uint32_t w) {
        if ((w & 0x3B000000) == 0x18000000) {  // pc-relative literal
            const uint64_t target = pc + signedField(w >> 5 & 0x7FFFF, 19) * 4;
            const unsigned opc = w >> 30, vector = w >> 26 & 1, rt = w & 31;
            constant(scratch, target);
            addBaseConstant(target);
            if (vector) {
                static const uint32_t forms[3] = {0xBD400000, 0xFD400000, 0x3DC00000};  // ldr s, d, q [x28]
                if (opc > 2) throw Failed{};
                word(forms[opc] | scratch << 5 | rt);
            } else {
                static const uint32_t forms[4] = {0xB9400000, 0xF9400000, 0xB9800000, 0xF9800000};  // ldr w, x, ldrsw, prfm
                word(forms[opc] | scratch << 5 | rt);
            }
            return;
        }
        const unsigned rn = w >> 5 & 31;
        if (rn == 31) {
            word(w);
            return;
        }
        // `after` is the write-back, applied after the access, so that a faulting access has changed
        // nothing and can be reported or made again as one guest instruction.
        int64_t after = 0;
        int afterRegister = -1;
        uint32_t plain = w;
        if ((w & 0xBFA00000) == 0x0C800000) {  // AdvSIMD multiple structures, post-index
            const unsigned rm = w >> 16 & 31;
            static const std::map<unsigned, unsigned> registers = {{0, 4}, {2, 4}, {4, 3}, {6, 3}, {7, 1}, {8, 2}, {10, 2}};
            const auto found = registers.find(w >> 12 & 15);
            if (found == registers.end()) throw Failed{};
            if (rm == 31) after = found->second * ((w >> 30 & 1) ? 16 : 8);
            else afterRegister = int(rm);
            plain = w & ~(1u << 23 | 31u << 16);
        } else if ((w & 0xBF800000) == 0x0D800000) {  // AdvSIMD single structure, post-index
            const unsigned rm = w >> 16 & 31, opcode = w >> 13 & 7, size = w >> 10 & 3;
            const unsigned elements = ((opcode & 1) << 1 | (w >> 21 & 1)) + 1;
            const unsigned scale = opcode >> 1;
            const unsigned width = scale == 3 ? 1u << size : (scale == 0 ? 1u : scale == 1 ? 2u : (size & 1) ? 8u : 4u);
            if (rm == 31) after = elements * width;
            else afterRegister = int(rm);
            plain = w & ~(1u << 23 | 31u << 16);
        } else if ((w & 0x3A000000) == 0x28000000) {  // pair
            const unsigned mode = w >> 23 & 3;
            if (mode == 1 || mode == 3) {
                const unsigned opc = w >> 30, vector = w >> 26 & 1;
                after = signedField(w >> 15 & 0x7F, 7) * (int64_t{1} << (vector ? 2 + opc : 2 + (opc >> 1)));
                plain = (w & ~(3u << 23)) | 2u << 23;
                if (mode == 1) plain &= ~(0x7Fu << 15);
            }
        } else if ((w & 0x3B200000) == 0x38000000) {  // register with a 9-bit offset
            const unsigned mode = w >> 10 & 3;
            if (mode == 1 || mode == 3) {
                after = signedField(w >> 12 & 0x1FF, 9);
                plain = w & ~(3u << 10);
                if (mode == 1) plain &= ~(0x1FFu << 12);
            }
        }
        if ((w & 0x3B200C00) == 0x38200800) {
            // A register offset can reach any chunk, so the chunk is that of the whole address. The access
            // keeps its index, and x28 becomes the base plus the chunk's offset.
            const unsigned rm = w >> 16 & 31, option = w >> 13 & 7, vector = w >> 26 & 1;
            const unsigned amount = (w >> 12 & 1) ? ((vector && (w >> 23 & 1)) ? 4 : w >> 30) : 0;
            if (option == 3) addShifted(scratch, rn, rm, amount);
            else if (option == 2 || option == 6 || option == 7) addExtended(scratch, rn, rm, option, amount);
            else throw Failed{};
            ubfx(scratch, scratch, chunkShift, chunkBits);
            ldrIndexed(scratch, base, scratch);
            addShifted(scratch, scratch, rn);
        } else {
            addBase(rn);
        }
        word((plain & ~(31u << 5)) | scratch << 5);
        if (afterRegister >= 0) addShifted(rn, rn, unsigned(afterRegister));
        else adjust(rn, after);
    }

    void setSp() {
        strX(scratch, context, contextSpare);
        ubfx(scratch, scratch, chunkShift, chunkBits);
        ldrIndexed(scratch, base, scratch);
        strX(scratch, context, contextBase);
        ldrX(base, context, contextSpare);
        addExtended(31, base, scratch, 3, 0);  // add sp, x27, x28
        ldrX(base, context, contextMemoryTable);
    }

    bool stackPointer(uint32_t w) {
        const bool immediate = (w & 0x1F000000) == 0x11000000;
        const bool extended = (w & 0x1F200000) == 0x0B200000;
        const bool logical = (w & 0x1F800000) == 0x12000000;
        const unsigned rd = w & 31, rn = w >> 5 & 31, flags = w >> 29 & 1;
        if (immediate || extended) {
            const bool reads = rn == 31, writes = rd == 31 && !flags;
            if (reads == writes) return false;
            if (reads) {
                ldrX(scratch, context, contextBase);
                subExtended(scratch, 31, scratch);
                word((w & ~(31u << 5)) | scratch << 5);
            } else {
                word((w & ~31u) | scratch);
                setSp();
            }
            return true;
        }
        if (logical && rd == 31 && (w >> 29 & 3) != 3) {
            word((w & ~31u) | scratch);
            setSp();
            return true;
        }
        return false;
    }

    // A conditional branch, cbz, cbnz, tbz or tbnz (`w` with its offset field cleared and `bits` wide) to
    // a guest address: direct inside the translation, else over a jump through the table.
    void conditional(uint32_t w, unsigned bits, uint64_t target, uint32_t inverted) {
        const unsigned shift = 5;
        if (isCode(target) && !allFar_) {
            fixes_.push_back({code_.size(), indexOf(target), bits});
            word(w);
            return;
        }
        // The inverted condition skips the long form.
        const size_t at = code_.size();
        word(inverted);
        if (isCode(target)) branchTo(indexOf(target));
        else external(target);
        const uint32_t distance = uint32_t(code_.size() - at);
        code_[at] |= (distance & ((1u << bits) - 1)) << shift;
    }

    bool branch(uint64_t pc, uint32_t w) {
        if ((w & 0x7C000000) == 0x14000000) {
            const uint64_t target = pc + signedField(w & 0x3FFFFFF, 26) * 4;
            const bool link = w >> 31;
            if (!isCode(target)) {
                if (target >= uint64_t{1} << 48 || target % 4) return false;
                external(target, link ? std::optional<uint64_t>(pc + 4) : std::nullopt);
                return true;
            }
            if (link) constant(30, pc + 4);
            branchTo(indexOf(target));
            return true;
        }
        if ((w & 0xFF000010) == 0x54000000) {
            const uint64_t target = pc + signedField(w >> 5 & 0x7FFFF, 19) * 4;
            if (target >= uint64_t{1} << 48) return false;
            if ((w & 15) >= 14) {  // b.al and b.nv branch always
                if (isCode(target)) branchTo(indexOf(target)); else external(target);
                return true;
            }
            conditional(w & 0xFF00001F, 19, target, (w & 0xFF00001F) ^ 1);
            return true;
        }
        if ((w & 0x7E000000) == 0x34000000) {
            const uint64_t target = pc + signedField(w >> 5 & 0x7FFFF, 19) * 4;
            if (target >= uint64_t{1} << 48) return false;
            conditional(w & 0xFF00001F, 19, target, (w & 0xFF00001F) ^ (1u << 24));
            return true;
        }
        if ((w & 0x7E000000) == 0x36000000) {
            const uint64_t target = pc + signedField(w >> 5 & 0x3FFF, 14) * 4;
            if (target >= uint64_t{1} << 48) return false;
            conditional(w & 0xFFF8001F, 14, target, (w & 0xFFF8001F) ^ (1u << 24));
            return true;
        }
        if ((w & 0xFF9FFC1F) == 0xD61F0000) {
            const unsigned kind = w >> 21 & 3, rn = w >> 5 & 31;
            if (kind > 2) return false;
            lookup(rn);
            if (kind == 1) constant(30, pc + 4);
            br(scratch);
            return true;
        }
        return false;
    }

    // Hand-written assembly that uses x25-x28 as ordinary registers, in the forms rewrite.py's
    // `reserved` knows: moves, and stp/ldp at sp.
    bool reserved(uint32_t w) {
        auto isGuest = [](unsigned r) { return r >= 25 && r <= 28; };
        if ((w & 0x7FE0FFE0) == 0x2A0003E0) {  // mov: orr rd, zr, rm
            const unsigned wide = w >> 31, rd = w & 31, rm = w >> 16 & 31;
            if ((!isGuest(rd) && !isGuest(rm)) || rd == 18 || rm == 18) return false;
            if (isGuest(rm) && isGuest(rd)) {
                if (wide) ldrX(scratch, context, 8 * rm); else ldrW(scratch, context, 8 * rm);
                strX(scratch, context, 8 * rd);
            } else if (isGuest(rm)) {
                if (rd != 31) { if (wide) ldrX(rd, context, 8 * rm); else ldrW(rd, context, 8 * rm); }
            } else {
                if (wide) {
                    strX(rm, context, 8 * rd);  // rm 31 is xzr here
                } else {
                    strW(rm, context, 8 * rd);
                    strW(31, context, 8 * rd + 4);
                }
            }
            return true;
        }
        if ((w & 0xFE0003E0) == 0xA80003E0) {  // stp or ldp of x registers at sp
            const unsigned mode = w >> 23 & 3, load = w >> 22 & 1, first = w & 31, second = w >> 10 & 31;
            if ((!isGuest(first) && !isGuest(second)) || mode == 0 || first == 18 || second == 18) return false;
            const int64_t offset = signedField(w >> 15 & 0x7F, 7) * 8;
            const int64_t at = mode == 2 ? offset : 0;
            if (at < 0 || at >= 4096) return false;
            if (mode == 3) adjust(31, offset);
            for (const auto& [reg, position] : {std::pair<unsigned, int64_t>{first, at}, {second, at + 8}}) {
                if (isGuest(reg)) {
                    if (load) {
                        ldrX(scratch, 31, uint32_t(position));
                        strX(scratch, context, 8 * reg);
                    } else {
                        ldrX(scratch, context, 8 * reg);
                        strX(scratch, 31, uint32_t(position));
                    }
                } else if (reg != 31 || !load) {
                    if (load) ldrX(reg, 31, uint32_t(position)); else strX(reg, 31, uint32_t(position));
                }
            }
            if (mode == 1) adjust(31, offset);
            return true;
        }
        return false;
    }

    // An instruction that names x18 or x25-x28 as guest registers. (rewrite.py: lent)
    bool lent(uint64_t pc, uint32_t w) {
        const auto fields = registerFields(w);
        if (!fields || fields->empty()) return false;
        std::vector<unsigned> used;
        for (unsigned field : *fields)
            if (guestOnly(w >> field & 31)) used.push_back(field);
        if (used.empty()) return false;
        if (reserved(w)) return true;
        std::set<unsigned> guestSet;
        for (unsigned field : used) guestSet.insert(w >> field & 31);
        const std::vector<unsigned> guests(guestSet.begin(), guestSet.end());
        const bool casp = (w & 0xBFA07C00) == 0x08207C00;
        const bool authenticated = (w & 0xFE000000) == 0xD6000000 && (w >> 11 & 1);
        const bool test = (w & 0x7E000000) == 0x34000000 || (w & 0x7E000000) == 0x36000000;
        if (casp || authenticated || (guests.size() > 1 && test)) {
            interpret(pc);
            return true;
        }
        if (test || (w & 0xFE000000) == 0xD6000000) {
            const unsigned field = used[0];
            ldrX(scratch, context, 8 * guests[0]);
            if (!branch(pc, (w & ~(31u << field)) | scratch << field)) throw Failed{};
            return true;
        }
        std::set<unsigned> named;
        for (unsigned field : {0u, 5u, 10u, 16u}) named.insert(w >> field & 31);
        std::vector<unsigned> available;
        for (unsigned r : lenders)
            if (!named.contains(r)) available.push_back(r);
        if (available.size() < guests.size()) throw Failed{};
        std::map<unsigned, unsigned> lentTo;
        for (size_t i = 0; i < guests.size(); ++i) lentTo[guests[i]] = available[i];
        uint32_t substituted = w;
        for (unsigned field : used) substituted = (substituted & ~(31u << field)) | lentTo[w >> field & 31] << field;
        const bool faults = canFault(w);
        if (faults) {
            uint64_t value = 0;
            unsigned index = 0;
            for (const auto& [guest, lender] : lentTo) value |= uint64_t(lender | guest << 5) << (10 * index++);
            constant(scratch, value);
            strX(scratch, context, contextBorrowed);
        }
        unsigned index = 0;
        for (const auto& [guest, lender] : lentTo) {
            strX(lender, context, contextLent + 8 * index++);
            ldrX(lender, context, 8 * guest);
        }
        translate(pc, substituted);
        index = 0;
        for (const auto& [guest, lender] : lentTo) {
            strX(lender, context, 8 * guest);
            ldrX(lender, context, contextLent + 8 * index++);
        }
        if (faults) strX(31, context, contextBorrowed);
        return true;
    }

    void translate(uint64_t pc, uint32_t w) {
        if ((w & 0xFF200400) == 0xF8200400) return interpret(pc);  // ldraa, ldrab
        if (lent(pc, w)) return;
        if (branch(pc, w)) return;
        // Branches it does not take natively (authenticated ones, targets out of range): the interpreter.
        if ((w & 0xFE000000) == 0xD6000000 || (w & 0x7C000000) == 0x14000000 || (w & 0xFF000010) == 0x54000000 ||
            (w & 0x7C000000) == 0x34000000)
            return interpret(pc);
        if (std::find(std::begin(pacHints), std::end(pacHints), w) != std::end(pacHints)) return word(nop);
        if ((w & 0xFFE0001F) == 0xD4000001) {  // svc: enter the runtime, which returns after it
            word(0x10000000 | (3u << 5) | scratch);  // adr x28, .+12
            ldrX(base, context, contextSvcEntry);
            br(base);
            return;
        }
        if ((w & 0xFFFFFFE0) == 0xD53BD040) return ldrX(w & 31, context, contextTpidr);  // mrs tpidr_el0
        if ((w & 0xFFFFFFE0) == 0xD51BD040) return strX(w & 31, context, contextTpidr);  // msr tpidr_el0
        if ((w & 0xFFFFFFE0) == 0xD50B7420) {  // dc zva
            addBase(w & 31);
            return word((w & ~31u) | scratch);
        }
        // Other cache maintenance by guest address (dc cvau, ic ivau and the like) would use a guest
        // address as a host one. Nothing in the host needs it: code that changes is not run natively.
        if ((w & 0xFFF80000) == 0xD5080000) return word(nop);
        if ((w & 0x1F000000) == 0x10000000) {  // adr, adrp
            const int64_t offset = signedField((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3), 21);
            const uint64_t target = (w >> 31) ? (pc & ~uint64_t{0xFFF}) + uint64_t(offset << 12) : pc + uint64_t(offset);
            if ((w & 31) == 31) return word(nop);
            return constant(w & 31, target);
        }
        if ((w & 0x0A000000) == 0x08000000) return memory(pc, w);
        if (stackPointer(w)) return;
        word(w);
    }

    void instruction(uint64_t pc, uint32_t w) {
        const size_t mark = code_.size(), fixMark = fixes_.size();
        const unsigned interpretedMark = interpreted_;
        try {
            translate(pc, w);
        } catch (const Failed&) {
            // Not an instruction but data in the code, or a form this does not translate: the interpreter
            // runs it, and makes it the guest's fault if it is none.
            code_.resize(mark);
            fixes_.resize(fixMark);
            interpreted_ = interpretedMark;
            interpret(pc);
        }
    }
};

} // namespace

bool translate(uint64_t start, const uint32_t* words, size_t count, Translation& out, bool allFar) {
    if (start % 4) return false;
    Translator translator(start, words, count, allFar);
    return translator.run(out);
}

} // namespace nestvane::jit
