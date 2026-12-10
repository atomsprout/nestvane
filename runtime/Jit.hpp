#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

// The optional JIT (2.0). Code that has no translation ahead of time, such as the libraries an app
// brings and Android System WebView's, is interpreted, 70 to 90 times slower than natively. With a
// debugger's help once per launch iOS lets an app write code and run it (results/G0.md, “先量 2.0：可选
// 的 JIT”), and then such code is translated here, 8 KiB of guest code at a time when native code first
// jumps there, by the rules of the ahead-of-time translations (JitTranslate.hpp).
//
// The table of host code per guest instruction (NativeCode.cpp) is one for all processes: the
// translated files are at the same addresses in every process. Code without a translation is not: two
// apps put different libraries at the same addresses. So a process that runs translated code of its
// own gets a view of the table of its own, which shares every page of the common table and has its
// own pages for these addresses, and its native code looks guest addresses up in that view.
namespace nestvane {
class GuestSpace;
}

namespace nestvane::jit {

// The guest addresses whose code may be translated here: those for code without a translation and
// WebView's (native::foreignLow to native::foreignEnd).
inline constexpr uint64_t windowLow = 0x1'0000'0000, windowHigh = 0x1'C000'0000;
inline constexpr uint64_t unitBytes = 8192;  // of guest code: a page of the table holds its entries

// Makes executable memory with the debugger's help, if the user asked for the JIT and a debugger is
// attached or was. Call once, as the app starts, before Android does: on iOS 26 and later the debugger
// writes each page of the memory, which stops the whole app meanwhile, and is then asked to detach,
// since while it is attached every fault stops in it and native code relies on faults.
// Returns a line for the log: what was done, or why there is no JIT.
std::string prepare();
bool active();
// Whether processes have asked for the JIT and none could have it: each needs a view of the code table,
// some 10 GiB of contiguous addresses, and a 6 GB iPhone has no such room once Android has started.
bool roomless();
// Gives back the view of the process that matters least and runs no native code now, for the guest's
// processes to have its addresses; false when there is none. On the main loop.
bool giveBackView();

// What the per-process views are made from: the common table (NativeCode.cpp's registry).
struct TableInfo {
    int file = -1;                     // the table's file
    uint64_t low = 0, covered = 0;     // guest addresses it spans
    const std::atomic<uint8_t>* made = nullptr;  // per page of the table: made
    size_t pages = 0;
    const uint64_t* common = nullptr;  // the common table's mapping
    uint64_t signalPage = 0;           // the guest page whose entries are memory of the mapping, not of the file
};
void setTable(const TableInfo& info);

// Per address space: its view of the table and what of its window has a translation.
struct Space;
// A file's code was mapped at [start, end) in the window, executable, where it has no translation: it
// may be translated for this space from now on, as long as the mapping stays (`invalidate`).
// Leaves guest code in [start, end) to the interpreter (NESTVANE_JIT_EXCLUDE, for finding a fault).
void excludeRange(uint64_t start, uint64_t end);
void allow(GuestSpace& space, uint64_t start, uint64_t end);
// The view's base for x26 (the entry for guest pc at base + 2 * pc), or 0 when the space has none.
uint64_t tableBase(const GuestSpace& space);
// Whether pc has a translation in this space, and its host code. Safe on any thread.
bool translated(const GuestSpace& space, uint64_t pc, uint64_t* host = nullptr);
// Makes the translation of the code at pc for this space, if it is code that may be translated:
// mapped, executable, not writable. False when it cannot (not such code, the region full, too many
// spaces with views): the code is interpreted as without the JIT. Main loop only.
bool make(GuestSpace& space, uint64_t pc);
// A fault of native code at a host address in the space's view, at a page that is not readable there:
// a page of the common table made since (made readable now), or one not made yet (made by `makeCommon`,
// which is NativeCode's makePage). True when the look-up can be made again.
bool viewFault(GuestSpace& space, uint64_t address, bool (*makeCommon)(uint64_t pc));
// Whether a host address is in the space's view; the guest pc it looks up.
bool inView(const GuestSpace& space, uint64_t address, uint64_t& pc);
// What was mapped at [start, end) changed: translations of it are dropped, and if it was unmapped or
// replaced (not only protected anew), it may no longer be translated. Main loop only.
void invalidate(GuestSpace& space, uint64_t start, uint64_t end, bool unmapped);
void release(Space* space);
// How much the process of a space matters now, as Android's oom_score_adj: lower is more (the app in
// front is 0, cached apps 900 and more). A view of the table goes from a process that matters less to
// one that matters more when there are no addresses for another.
void setImportance(int (*importance)(const GuestSpace& space));
// Whether a worker runs native code of the space now (native::runningOnWorker): its view stays.
void setRunning(bool (*running)(const GuestSpace& space));
// Whether the space has a view of the table: translations of its own (for reports).
bool viewed(const GuestSpace& space);
// A forked space starts with its parent's ranges of code the JIT may translate.
void inherit(const GuestSpace& parent, GuestSpace& child);

// Host code of translations. Both safe in a signal handler.
bool inCode(uint64_t hostPc);
// The guest instruction whose translation starts at or before a host pc, and whether exactly there.
bool guestCode(uint64_t hostPc, uint64_t& guestPc, bool& atStart);

std::string statistics();

} // namespace nestvane::jit
