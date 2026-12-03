/* getprop and setprop for the guest's shell: Android's own are in toolbox, which the image does not
 * carry. Built twice, with SETPROP for setprop (tools/prepare-property-reader.sh).
 *   getprop                 every property as "[name]: [value]", sorted by name
 *   getprop name [default]  the property's value, or the default (an empty line without one)
 *   setprop name value      asks init to set it
 * bionic reads the property area when the linker loads libc, before the entry point runs. */

int __system_property_foreach(void (*callback)(const void *property, void *cookie), void *cookie);
void __system_property_read_callback(const void *property,
                                     void (*callback)(void *cookie, const char *name, const char *value, unsigned serial),
                                     void *cookie);
const void *__system_property_find(const char *name);
int __system_property_set(const char *name, const char *value);

static long system_call(long number, long a, long b, long c) {
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    register long x8 asm("x8") = number;
    asm volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory", "cc");
    return x0;
}

enum { write_call = 64, exit_group = 94, capacity = 1 << 20, most = 8192 };

__attribute__((noreturn)) static void finish(int code) {
    system_call(exit_group, code, 0, 0);
    __builtin_unreachable();
}

static char text[capacity];
static unsigned long used;
#ifndef SETPROP
static const char *lines[most];
static unsigned count;
#endif

static void put(const char *from) {
    while (*from && used < capacity - 1) text[used++] = *from++;
}

static void flush(void) {
    unsigned long done = 0;
    while (done < used) {
        const long written = system_call(write_call, 1, (long)(text + done), (long)(used - done));
        if (written == -4) continue;
        if (written <= 0) finish(1);
        done += (unsigned long)written;
    }
    used = 0;
}

#ifndef SETPROP
static int before(const char *a, const char *b) {
    while (*a && *a == *b) ++a, ++b;
    return (unsigned char)*a < (unsigned char)*b;
}

static void line(void *cookie, const char *name, const char *value, unsigned serial) {
    (void)cookie;
    (void)serial;
    if (count == most || used > capacity - 512) return;
    lines[count++] = text + used;
    put("[");
    put(name);
    put("]: [");
    put(value);
    put("]\n");
    text[used++] = '\0';
}

static void each(const void *property, void *cookie) {
    __system_property_read_callback(property, line, cookie);
}

static void value_only(void *cookie, const char *name, const char *value, unsigned serial) {
    (void)cookie;
    (void)name;
    (void)serial;
    put(value);
}

#endif

__attribute__((used, noreturn)) static void run(long argc, const char *const *argv) {
#ifdef SETPROP
    if (argc != 3) {
        put("usage: setprop NAME VALUE\n");
        flush();
        finish(1);
    }
    finish(__system_property_set(argv[1], argv[2]) ? 1 : 0);
#else
    if (argc >= 2) {
        const void *property = __system_property_find(argv[1]);
        if (property) __system_property_read_callback(property, value_only, 0);
        if (!used && argc >= 3) put(argv[2]);
        put("\n");
        flush();
        finish(0);
    }
    __system_property_foreach(each, 0);
    /* Sorted as Android's getprop prints them: a shell sort, the list is a thousand or two long. */
    for (unsigned gap = count / 2; gap; gap /= 2)
        for (unsigned i = gap; i < count; ++i) {
            const char *moved = lines[i];
            unsigned j = i;
            for (; j >= gap && before(moved, lines[j - gap]); j -= gap) lines[j] = lines[j - gap];
            lines[j] = moved;
        }
    static char out[capacity];
    unsigned long length = 0;
    for (unsigned i = 0; i < count; ++i)
        for (const char *from = lines[i]; *from; ++from) out[length++] = *from;
    for (unsigned long i = 0; i < length; ++i) text[i] = out[i];
    used = length;
    flush();
    finish(0);
#endif
}

/* Android starts this at the ELF entry with argc and argv on the stack. */
__asm__(".text\n"
        ".global _start\n"
        ".type _start, %function\n"
        "_start:\n"
        "ldr x0, [sp]\n"
        "add x1, sp, #8\n"
        "b run\n"
        ".size _start, .-_start\n");
