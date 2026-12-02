// JIT probe: on this device, how fast the benchmark runs natively, in Nestvane's interpreter, and
// copied into JIT memory, and whether JIT memory can be had at all once a debugger has attached.
// Results go to Documents/probe.txt.
#import <UIKit/UIKit.h>

#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

extern "C" int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);
extern "C" int64_t interpreter_bench(uint8_t* buffer, int64_t scale);
extern const uint8_t benchStart __asm("section$start$__TEXT$__bench");
extern const uint8_t benchEnd __asm("section$end$__TEXT$__bench");
int bench_interpreter_main(int argc, char** argv);

namespace {

constexpr int64_t scale = 2000;
constexpr uint32_t csDebugged = 0x10000000;

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t codeSigningFlags() {
    uint32_t flags = 0;
    csops(getpid(), 0, &flags, sizeof flags);
    return flags;
}

double footprintMiB() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return double(info.phys_footprint) / (1 << 20);
}

bool traced() {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    struct kinfo_proc info{};
    size_t size = sizeof info;
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0) return false;
    return info.kp_proc.p_flag & P_TRACED;
}

sigjmp_buf jump;
volatile sig_atomic_t guarded = 0;

void onFault(int signal, siginfo_t*, void*) {
    if (guarded) siglongjmp(jump, signal);
    ::signal(signal, SIG_DFL);
    raise(signal);
}

void installHandlers() {
    struct sigaction action{};
    action.sa_sigaction = onFault;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGBUS, &action, nullptr);
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGILL, &action, nullptr);
}

using BenchFunction = int64_t (*)(uint8_t*, int64_t);

// Runs the benchmark at `code` (a copy of the __bench section) and reports time, or the signal it raised.
void runCopy(const char* what, uint8_t* executable, int64_t expected) {
    std::vector<uint8_t> buffer(1 << 20);
    auto function = reinterpret_cast<BenchFunction>(
        executable + (reinterpret_cast<uintptr_t>(&benchStart) & 0xfff) +
        (reinterpret_cast<const uint8_t*>(&interpreter_bench) - &benchStart));
    guarded = 1;
    int signal = sigsetjmp(jump, 1);
    if (signal) {
        guarded = 0;
        std::printf("%s: FAILED, signal %d when running\n", what, signal);
        return;
    }
    double started = now();
    int64_t result = function(buffer.data(), scale);
    double took = now() - started;
    guarded = 0;
    std::printf("%s: %.3f s, result %s\n", what, took, result == expected ? "agrees" : "WRONG");
}

bool runStub(uint8_t* writable, uint8_t* executable, uint32_t value) {
    auto words = reinterpret_cast<uint32_t*>(writable);
    words[0] = 0x52800000U | (value << 5U); // mov w0, #value
    words[1] = 0xd65f03c0U;                 // ret
    sys_icache_invalidate(executable, 8);
    guarded = 1;
    if (sigsetjmp(jump, 1)) {
        guarded = 0;
        return false;
    }
    uint32_t got = reinterpret_cast<uint32_t (*)()>(executable)();
    guarded = 0;
    return got == value;
}

uint64_t debuggerRequest(uint64_t command, uint64_t address, uint64_t length) {
    register uint64_t x0 __asm__("x0") = address;
    register uint64_t x1 __asm__("x1") = length;
    register uint64_t x16 __asm__("x16") = command;
    __asm__ volatile("brk #0xf00d" : "+r"(x0), "+r"(x1) : "r"(x16) : "memory");
    return x0;
}

bool mapRegion(size_t size, uint8_t*& executable, uint8_t*& writable) {
    vm_address_t address = 0;
    if (vm_allocate(mach_task_self(), &address, size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) return false;
    if (vm_protect(mach_task_self(), address, size, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS) return false;
    vm_address_t alias = 0;
    vm_prot_t current = 0, maximum = 0;
    if (vm_remap(mach_task_self(), &alias, size, 0, VM_FLAGS_ANYWHERE, mach_task_self(), address, FALSE, &current,
                 &maximum, VM_INHERIT_NONE) != KERN_SUCCESS)
        return false;
    if (vm_protect(mach_task_self(), alias, size, FALSE, VM_PROT_READ | VM_PROT_WRITE) != KERN_SUCCESS) return false;
    executable = reinterpret_cast<uint8_t*>(address);
    writable = reinterpret_cast<uint8_t*>(alias);
    return true;
}

void probe() {
    NSString* documents = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    [NSFileManager.defaultManager createDirectoryAtPath:documents withIntermediateDirectories:YES attributes:nil error:nil];
    std::freopen([[documents stringByAppendingPathComponent:@"probe.txt"] UTF8String], "w", stdout);
    setvbuf(stdout, nullptr, _IONBF, 0);
    installHandlers();

    struct utsname name{};
    uname(&name);
    NSOperatingSystemVersion os = NSProcessInfo.processInfo.operatingSystemVersion;
    std::printf("device %s, iOS %ld.%ld.%ld, code-signing flags 0x%08x at start\n", name.machine,
                (long)os.majorVersion, (long)os.minorVersion, (long)os.patchVersion, codeSigningFlags());

    // 1. Native, from the signed image.
    std::vector<uint8_t> buffer(1 << 20);
    double started = now();
    const int64_t expected = interpreter_bench(buffer.data(), scale);
    std::printf("native (signed image): %.3f s\n", now() - started);

    // 2. Nestvane's interpreter, as the runtime runs an app's library.
    char arg0[] = "bench", arg1[] = "2000";
    char* argv[] = {arg0, arg1, nullptr};
    bench_interpreter_main(2, argv);

    // 3. JIT memory: wait for a debugger to have attached.
    std::printf("waiting for a debugger (CS_DEBUGGED)...\n");
    double waitStart = now();
    while (!(codeSigningFlags() & csDebugged) && now() - waitStart < 300) usleep(100000);
    if (!(codeSigningFlags() & csDebugged)) {
        std::printf("no debugger in 300 s: JIT memory not tried\n");
        return;
    }
    std::printf("CS_DEBUGGED after %.1f s, flags 0x%08x, traced %d\n", now() - waitStart, codeSigningFlags(),
                traced());
    const size_t benchLength = size_t(&benchEnd - &benchStart);

    if (os.majorVersion < 26) {
        // Pre-TXM: one mapping, toggled writable then executable.
        void* page = mmap(nullptr, 1 << 20, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        std::memcpy(static_cast<uint8_t*>(page) + (reinterpret_cast<uintptr_t>(&benchStart) & 0xfff), &benchStart, benchLength);
        int protectedResult = mprotect(page, 1 << 20, PROT_READ | PROT_EXEC);
        std::printf("toggle route: mprotect RX %s\n", protectedResult == 0 ? "ok" : strerror(errno));
        if (protectedResult == 0) {
            sys_icache_invalidate(page, 8192);
            runCopy("toggle route, JIT copy", static_cast<uint8_t*>(page), expected);
        }
#if JITPROBE_TRY_DUAL
        // Dual mapping, as the TXM route uses. On iOS 17.3.1 the system ends the process at the first
        // instruction (no signal, no crash report), so it is off unless built with JITPROBE_TRY_DUAL=1.
        uint8_t *executable, *writable;
        size_t size = 64ull << 20;
        if (!mapRegion(size, executable, writable)) {
            std::printf("dual route: mapping failed\n");
        } else {
            std::printf("dual route: stub at first page %s, at last page %s\n",
                        runStub(writable, executable, 0x111) ? "runs" : "FAILS",
                        runStub(writable + size - 16384, executable + size - 16384, 0x222) ? "runs" : "FAILS");
            std::memcpy(writable + (reinterpret_cast<uintptr_t>(&benchStart) & 0xfff), &benchStart, benchLength);
            sys_icache_invalidate(executable, 8192);
            runCopy("dual route, JIT copy", executable, expected);
        }
#endif
    } else {
        // TXM route: an unblessed page first, to see what happens without the debugger's help.
        uint8_t *executable = nullptr, *writable = nullptr;
        size_t sizes[] = {64ull << 20, 512ull << 20};
        for (size_t size : sizes) {
            if (!traced()) {
                std::printf("debugger gone before the %zu MiB region: not prepared\n", size >> 20);
                break;
            }
            if (!mapRegion(size, executable, writable)) {
                std::printf("%zu MiB region: mapping failed\n", size >> 20);
                continue;
            }
            std::printf("  footprint before preparing: %.0f MiB\n", footprintMiB());
            started = now();
            uint64_t returned = debuggerRequest(1, reinterpret_cast<uint64_t>(executable), size);
            std::printf("%zu MiB region prepared by the debugger in %.2f s (returned %s)\n", size >> 20, now() - started,
                        returned == reinterpret_cast<uint64_t>(executable) ? "the same address" : "another address");
            std::printf("  footprint after preparing: %.0f MiB\n", footprintMiB());
            std::printf("  stub at first page %s, at last page %s\n",
                        runStub(writable, executable, 0x111) ? "runs" : "FAILS",
                        runStub(writable + size - 16384, executable + size - 16384, 0x222) ? "runs" : "FAILS");
            std::memcpy(writable + 65536 + (reinterpret_cast<uintptr_t>(&benchStart) & 0xfff), &benchStart, benchLength);
            sys_icache_invalidate(executable + 65536, 8192);
            runCopy("  JIT copy", executable + 65536, expected);
        }
        if (traced()) {
            started = now();
            debuggerRequest(0, 0, 0);
            std::printf("detach requested, back after %.2f s; traced %d\n", now() - started, traced());
        }
        sleep(3);
        std::printf("after detach: traced %d, flags 0x%08x\n", traced(), codeSigningFlags());
        if (executable) {
            std::printf("  stub after detach %s\n", runStub(writable + 32768, executable + 32768, 0x333) ? "runs" : "FAILS");
            runCopy("  JIT copy after detach", executable + 65536, expected);
        }
    }
    if (os.majorVersion >= 26 && !traced()) {
        uint8_t *e2, *w2;
        if (mapRegion(16384, e2, w2))
            std::printf("unblessed page after detach: stub %s\n", runStub(w2, e2, 0x77) ? "runs" : "FAILS (expected)");
    }
    // A minute later, and with no debugger: does the memory still work? (Pages may be reclaimed.)
    std::printf("footprint at the end: %.0f MiB\n", footprintMiB());
    std::printf("probe done at %.1f s\n", now() - waitStart);
}

} // namespace

@interface ProbeScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation ProbeScene
- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene*)scene];
    UIViewController* controller = [UIViewController new];
    UILabel* label = [[UILabel alloc] initWithFrame:controller.view.bounds];
    label.text = @"JIT probe running";
    label.textAlignment = NSTextAlignmentCenter;
    controller.view.backgroundColor = UIColor.systemBackgroundColor;
    [controller.view addSubview:label];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
}
@end

@interface ProbeDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation ProbeDelegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)options {
    std::thread(probe).detach();
    return YES;
}
- (UISceneConfiguration*)application:(UIApplication*)application configurationForConnectingSceneSession:(UISceneSession*)session options:(UISceneConnectionOptions*)options {
    UISceneConfiguration* configuration = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:session.role];
    configuration.delegateClass = [ProbeScene class];
    return configuration;
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([ProbeDelegate class]));
    }
}
