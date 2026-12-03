// Load probe: can an app run code that was not in it when it was installed? It dlopens every
// Documents/libs/*.dylib (copied in after installing, signed in different ways), calls probe_value(),
// and for libraries with probe_pages[] calls one function at the start of every 16 KiB page, twice,
// to time how fast signed code is paged in. Results go to Documents/probe.txt.
#import <UIKit/UIKit.h>

#include <dlfcn.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double footprintMiB() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return double(info.phys_footprint) / (1 << 20);
}

using PageFunction = int (*)();

void tryLibrary(const std::string& path, const std::string& name) {
    std::printf("%s (%.1f MiB file)\n", name.c_str(),
                double([[[NSFileManager defaultManager] attributesOfItemAtPath:@(path.c_str()) error:nil] fileSize]) / (1 << 20));
    double start = now();
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    double opened = now();
    if (!handle) {
        std::printf("  dlopen FAILED after %.1f ms: %s\n", (opened - start) * 1e3, dlerror());
        return;
    }
    std::printf("  dlopen ok in %.1f ms\n", (opened - start) * 1e3);
    if (auto value = reinterpret_cast<int (*)()>(dlsym(handle, "probe_value")))
        std::printf("  probe_value() = %d\n", value());
    auto pages = reinterpret_cast<PageFunction*>(dlsym(handle, "probe_pages"));
    auto count = reinterpret_cast<const int*>(dlsym(handle, "probe_page_count"));
    if (pages && count) {
        double before = footprintMiB();
        for (int pass = 1; pass <= 2; pass++) {
            double t0 = now();
            long sum = 0;
            for (int i = 0; i < *count; i++) sum += pages[i]();
            std::printf("  pass %d over %d pages (%.0f MiB of code): %.1f ms, sum %ld\n", pass, *count,
                        *count * 16384.0 / (1 << 20), (now() - t0) * 1e3, sum);
        }
        std::printf("  footprint %.0f -> %.0f MiB\n", before, footprintMiB());
    }
}

void probe() {
    NSString* documents = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    std::string report = std::string(documents.UTF8String) + "/probe.txt";
    std::freopen(report.c_str(), "w", stdout);
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    struct utsname name{};
    uname(&name);
    NSOperatingSystemVersion os = NSProcessInfo.processInfo.operatingSystemVersion;
    std::printf("%s, iOS %ld.%ld.%ld\n", name.machine, long(os.majorVersion), long(os.minorVersion), long(os.patchVersion));
    NSString* libs = [documents stringByAppendingPathComponent:@"libs"];
    NSArray<NSString*>* files = [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:libs error:nil]
        sortedArrayUsingSelector:@selector(compare:)];
    for (NSString* file in files)
        if ([file hasSuffix:@".dylib"])
            tryLibrary(std::string([libs stringByAppendingPathComponent:file].UTF8String), file.UTF8String);
    std::printf("probe done\n");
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
    label.text = @"Load probe running";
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
