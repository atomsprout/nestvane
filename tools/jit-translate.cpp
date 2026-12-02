// Translates guest instructions with the optional JIT's translator (runtime/JitTranslate.cpp) and prints
// the host instructions, for tools/validate-rewriter.py --jit.
//
//   jit-translate <start address> <word>...
//
// Prints one line per guest instruction: its host instructions in hex, without the jump after the last.
#include "../runtime/JitTranslate.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const uint64_t start = std::strtoull(argv[1], nullptr, 0);
    std::vector<uint32_t> words;
    for (int i = 2; i < argc; ++i) words.push_back(uint32_t(std::strtoul(argv[i], nullptr, 0)));
    nestvane::jit::Translation out;
    if (!nestvane::jit::translate(start, words.data(), words.size(), out) &&
        !nestvane::jit::translate(start, words.data(), words.size(), out, true))
        return 1;
    for (size_t i = 0; i < words.size(); ++i) {
        const size_t end = i + 1 < words.size() ? out.starts[i + 1] : out.tail;
        for (size_t at = out.starts[i]; at < end; ++at) std::printf("%s0x%08x", at == out.starts[i] ? "" : " ", out.code[at]);
        std::printf("\n");
    }
    return 0;
}
