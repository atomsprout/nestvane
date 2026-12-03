// Times one of the two loops of tools/interpreter-loops.S (in libloops.so, built by build.sh) in
// Android: `loops add|mix [rounds]`. Run without a translation it shows the interpreter; with one
// (tools/translate-extra.py), the processor, where the additions take one cycle each.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int64_t interpreter_loop_add(uint8_t* buffer, int64_t rounds);
int64_t interpreter_loop_mix(uint8_t* buffer, int64_t rounds);

int main(int argc, char** argv) {
    const int mix = argc > 1 && !strcmp(argv[1], "mix");
    const int64_t rounds = argc > 2 ? atoll(argv[2]) : 20000000;
    static uint8_t buffer[1 << 16];
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    const int64_t result = mix ? interpreter_loop_mix(buffer, rounds) : interpreter_loop_add(buffer, rounds);
    clock_gettime(CLOCK_MONOTONIC, &end);
    printf("%s %lld rounds: %.3f s, result %lld\n", mix ? "mix" : "add", (long long)rounds,
           (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9, (long long)result);
    return 0;
}
