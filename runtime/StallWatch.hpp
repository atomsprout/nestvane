#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// A watchdog for the main loop (2.7). The loop that runs Android's system calls and its scheduler
// counts its turns; a thread of its own looks at the count once a second. When the count has stood
// still for some seconds it writes down, without the main loop's help, where every host thread is
// and which system call was last begun. If the loop is still standing later, it adds what each guest
// thread waits for. The file is what is left of a stall that nobody was there to look at.
namespace nestvane::stall {

struct Beat {
    std::atomic<uint64_t> turns{0};
    // The system call last begun: number, process and thread, and the turn it was begun in.
    std::atomic<uint64_t> call{0}, callTurn{0};
};
extern Beat beat;

// The main loop, once a turn and once for each wait in which nothing can run.
inline void turn() { beat.turns.fetch_add(1, std::memory_order_relaxed); }
// The main loop, as a system call begins.
inline void call(uint64_t number, uint64_t process, uint64_t thread) {
    beat.call.store((number & 0xffff) << 48 | (process & 0xffffff) << 24 | (thread & 0xffffff), std::memory_order_relaxed);
    beat.callTurn.store(beat.turns.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

// Where reports go ("<directory>/stall-<time>.txt"); empty, the default, means no watchdog.
void setDirectory(std::string directory);
const std::string& directory();
// A few words for the head of every report (version, device), from the app.
void setHead(std::string head);
const std::string& head();

// A line with the time in "<directory>/app-state.txt": what happened to the app as a whole (it left the
// foreground, it came back, the whole process stood still). A new Watch starts the file anew. A start of
// Android that stops with no stall report next to it is explained here, or by nothing.
inline constexpr const char* stateFile = "app-state.txt";
void note(const std::string& text);

// A line a report of the second stage begins with: a stall that lasted, which the app tells of.
inline constexpr const char* lastingMark = "== Still standing";

// The other kind of stall: the main loop turns, but no guest thread has begun a system call for
// Options::lasting seconds. Android is never that quiet while the app runs, so everything in it is
// waiting for something that does not come. The main loop is alive then, and writes down the guest's
// threads itself: the watchdog asks, and the loop answers at its next look at the clock.
bool guestStateWanted();
void deliverGuestState(const std::string& text);

struct Options {
    // Seconds without a turn before the first report, and before the second stage.
    unsigned first = 5, lasting = 30;
    // What the second stage adds: the guest's threads, read without the main loop (it may fail).
    std::function<std::string()> guestState;
    // A few words for the head of a report: version, device.
    std::string head;
};

// Watches from its construction to its destruction. The thread that constructs it is the main loop.
class Watch {
public:
    explicit Watch(Options options);
    ~Watch();
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    // The file of the last report this watch wrote, empty if none.
    std::string lastReport() const;

private:
    struct State;
    std::unique_ptr<State> state;
};

// The stacks of all host threads but the caller's, as text. For reports and for tests.
std::string hostThreads(uint64_t mainLoopThread = 0);

} // namespace nestvane::stall
