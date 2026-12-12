// The main loop's watchdog (runtime/StallWatch.hpp): a loop that stops turning gets a report with its
// own stack in it, a second stage when it stays stopped, and a line when it moves again; a loop that
// keeps turning gets none.
#include "StallWatch.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <pthread.h>
#include <sstream>
#include <thread>
#include <unistd.h>

using namespace nestvane;
using namespace std::chrono;

static std::string slurp(const std::string& path) {
    std::ifstream file(path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

__attribute__((noinline)) static void standStillHere(seconds time) {
    std::this_thread::sleep_for(time);
    __asm__ volatile("");
}

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) { std::cerr << "FAILED: " << what << "\n"; ++failures; }
}

int main() {
    char directory[] = "/tmp/nestvane-stall-XXXXXX";
    if (!mkdtemp(directory)) return 2;
    stall::setDirectory(directory);
    pthread_setname_np("test.main-loop");

    stall::Options options;
    options.first = 1;
    options.lasting = 3;
    options.head = "test head\n";
    options.guestState = [] { return std::string("  guest thread 7 waits in futex\n"); };
    std::string report;
    {
        stall::Watch watch(std::move(options));
        // Turning: three seconds, no report.
        const auto until = steady_clock::now() + seconds(3);
        while (steady_clock::now() < until) {
            stall::turn();
            stall::call(1, 1, 1);
            std::this_thread::sleep_for(milliseconds(20));
        }
        expect(watch.lastReport().empty(), "no report while the loop turns");
        stall::call(98, 1234, 5678);
        // Standing: first report after one second, the second stage after three.
        standStillHere(seconds(5));
        report = watch.lastReport();
        expect(!report.empty(), "a report when the loop stands still");
        // Moving again.
        const auto again = steady_clock::now() + seconds(2);
        while (steady_clock::now() < again) {
            stall::turn();
            std::this_thread::sleep_for(milliseconds(20));
        }
    }
    // The other kind: the loop turns, but no system call is begun.
    std::string quietReport;
    {
        stall::Options quiet;
        quiet.first = 1;
        quiet.lasting = 2;
        stall::Watch watch(std::move(quiet));
        const auto until = steady_clock::now() + seconds(5);
        while (steady_clock::now() < until) {
            stall::turn();
            if (stall::guestStateWanted()) stall::deliverGuestState("  guest thread 9 waits in epoll\n");
            std::this_thread::sleep_for(milliseconds(20));
        }
        quietReport = watch.lastReport();
    }
    expect(!quietReport.empty() && quietReport != report, "a report when the loop turns without system calls");
    const std::string quietText = slurp(quietReport);
    expect(quietText.find("no guest thread has begun a system call") != std::string::npos, "the quiet kind is named");
    expect(quietText.find(stall::lastingMark) != std::string::npos, "the quiet kind counts as lasting");
    expect(quietText.find("guest thread 9 waits in epoll") != std::string::npos, "the main loop's answer is in the report");
    std::remove(quietReport.c_str());
    const std::string text = slurp(report);
    expect(text.find("test head") != std::string::npos, "the head");
    expect(text.find("number 98 by process 1234, thread 5678") != std::string::npos, "the system call last begun");
    expect(text.find("\"test.main-loop\" [the main loop]") != std::string::npos, "the main loop's thread is marked");
    expect(text.find("standStillHere") != std::string::npos, "the main loop's stack shows where it stands");
    expect(text.find(stall::lastingMark) != std::string::npos, "the second stage");
    expect(text.find("guest thread 7 waits in futex") != std::string::npos, "the guest's threads in the second stage");
    expect(text.find("The main loop moved again") != std::string::npos, "the line when it moves again");
    expect(text.find("== Images") != std::string::npos, "the images");
    if (failures) {
        std::cerr << text;
        return 1;
    }
    std::remove(report.c_str());
    rmdir(directory);
    std::cout << "stall watch: a report at 1 s, a second stage at 3 s, a line when the loop moved again\n";
    return 0;
}
