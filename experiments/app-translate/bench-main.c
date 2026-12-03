// An Android program and its library, standing in for an app's own native code: the library holds the
// interpreter benchmark (tools/interpreter-bench.c), the program times it. Built by build.sh.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int64_t interpreter_bench(uint8_t* buffer, int64_t scale);

int main(int argc, char** argv) {
    const int64_t scale = argc > 1 ? atoll(argv[1]) : 200;
    static uint8_t buffer[1 << 20];
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    const int64_t result = interpreter_bench(buffer, scale);
    clock_gettime(CLOCK_MONOTONIC, &end);
    printf("scale %lld: %.3f s, result %lld\n", (long long)scale,
           (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) / 1e9, (long long)result);
    return 0;
}
