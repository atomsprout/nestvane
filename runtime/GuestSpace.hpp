#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace nestvane {

class GuestSpace;
namespace jit { struct Space; void release(Space*); void inherit(const GuestSpace&, GuestSpace&); }

// The address space of one guest process whose code runs natively (see results/G0.md, "稀疏地址空间的实现").
//
// Guest memory is host memory at an offset that depends on the chunk the guest address is in:
// host = guest + offsets()[guest >> chunkShift]. Rewritten code does this lookup itself, so the
// table's layout is fixed by experiments/g0/e3/rewrite.py (--table --chunk-shift 20).
//
// A chunk has host memory ("is backed") or its offset is voidOffset, which leads above every address
// a process can map: an access there faults, and the fault address still tells the guest address.
// Backed chunks are grouped in runs, one host reservation each with guard pages on both sides, so
// that an access that leaves the run of its base register faults instead of reaching other memory.
// Within a run guest memory is contiguous in host memory.
//
// The class places memory and keeps the per-page record that fork and the fault handler need. What a
// mapping means (file, shared, stack) stays with the caller.
class GuestSpace {
public:
    static constexpr unsigned addressBits = 39, chunkShift = 20;
    static constexpr uint64_t size = uint64_t{1} << addressBits, chunk = uint64_t{1} << chunkShift;
    static constexpr uint64_t chunks = size >> chunkShift, page = 16384;
    static constexpr uint64_t voidOffset = uint64_t{1} << 47;
    static constexpr uint64_t guardBefore = page, guardAfter = 5 * page;
    enum : int { read = 1, write = 2 };

    GuestSpace();
    ~GuestSpace();
    GuestSpace(const GuestSpace&) = delete;
    GuestSpace& operator=(const GuestSpace&) = delete;

    // A copy for a forked process: every run and the tables are copied on write.
    //
    // With `shareable` (one flag per megabyte of guest addresses), the megabytes flagged are first
    // moved to host memory that this space and the copy both point at, read-only to the host, so
    // that the two do not each reserve host addresses for them. The caller flags megabytes of private
    // mappings that no thread's stack is in. A megabyte stays shared until one side changes what is
    // mapped there or writes to it (makePrivate, which a write's fault in native code also calls); the
    // other side keeps the shared memory.
    //
    // A megabyte that may be written must not be written while it is being moved: the caller flags
    // such megabytes only when the forking thread is its process's only one, and says so with
    // `alone`. Then no thread can hold an address of the old place either, which is given back.
    std::unique_ptr<GuestSpace> fork(const std::vector<bool>* shareable = nullptr, bool alone = false);
    // Whether the megabyte of an address is in memory shared with another space.
    bool shared(uint64_t address) const {
        const uint64_t index = address >> chunkShift;
        return !sharedBits_.empty() && index < chunks && (sharedBits_[index / 8] >> (index % 8) & 1);
    }
    // Gives this space host memory of its own for the shared megabytes of a range, with what the
    // shared memory holds. Must be called before the host writes there or changes a mapping there.
    // Throws std::bad_alloc when the host has no addresses for it.
    void makePrivate(uint64_t address, uint64_t length);
    uint64_t sharedBytes() const { return sharedChunks_ << chunkShift; }
    uint64_t madePrivate() const { return madePrivate_; }

    // The table rewritten code indexes: one offset per chunk.
    const uint64_t* offsets() const { return offsets_; }
    // The host address of a guest address. In a chunk that is not backed it is an address that faults.
    uint8_t* host(uint64_t address) const { return reinterpret_cast<uint8_t*>(address + offsets_[address >> chunkShift]); }
    bool backed(uint64_t address) const { return offsets_[address >> chunkShift] != voidOffset; }
    bool mapped(uint64_t address) const { return used_[address / page / 8] >> (address / page % 8) & 1; }
    int protection(uint64_t address) const { return protection_[address / page / 4] >> (address / page % 4 * 2) & 3; }
    // How much of [address, address + length) is contiguous in host memory from its start.
    uint64_t contiguous(uint64_t address, uint64_t length) const;
    // Whether all of a range would be in one run if it were mapped now: its chunks are backed alike or
    // not backed at all. A stack needs this, because the stack pointer is a host address.
    bool placeable(uint64_t address, uint64_t length) const;

    // Maps zero-filled private memory. With `now` false, chunks that have no host memory yet get it
    // when the range is first touched (see touch), which keeps large sparse mappings cheap.
    bool mapAnonymous(uint64_t address, uint64_t length, int protection, bool now = true);
    // Maps host memory that exists elsewhere, such as a shared buffer or cached file pages, into the
    // range: shared with the source, or as a private copy made on write.
    bool mapFrom(uint64_t address, uint64_t length, int protection, const uint8_t* source, bool shared);
    void protect(uint64_t address, uint64_t length, int protection);
    // Removes mappings and returns the host memory of chunks that hold nothing any more.
    void unmap(uint64_t address, uint64_t length);
    // Makes private anonymous pages read as zero again (MADV_DONTNEED).
    void discard(uint64_t address, uint64_t length);
    // Moves the pages of one range to another without copying them. Both are mapped.
    bool move(uint64_t from, uint64_t to, uint64_t length);
    // Gives host memory to the chunk of a mapped address that has none. False if it is not mapped.
    bool touch(uint64_t address);

    // The guest address that a host address stands for: in the void, or in a run or its guards.
    // `inRun` tells the two apart from an address in a run's own memory.
    bool guestAddress(uint64_t hostAddress, uint64_t& address, bool* inRun = nullptr) const;
    // Copies between host memory and a guest range that need not be contiguous in host memory.
    // False if part of the range is not mapped.
    bool copyIn(uint64_t address, const void* from, uint64_t length);
    bool copyOut(void* to, uint64_t address, uint64_t length);

    // Where translated code is mapped as it was translated for, so that it can run natively.
    void addCode(uint64_t start, uint64_t end) { if (!interpreted_) { code_.push_back({start, end}); lastGap_ = {}; } }
    // For a process that has code without a translation: none of its code runs natively any more.
    void dropCode() { interpreted_ = true; code_.clear(); lastCode_ = {}; lastGap_ = {}; }
    bool interpreted() const { return interpreted_; }
    // The dynamic linker's code: the kernel layer tells its address space reservations by it.
    void setLinker(uint64_t start, uint64_t end) { linker_ = {start, end - start}; }
    bool inLinker(uint64_t pc) const { return pc - linker_.start < linker_.length; }
    // Code the optional JIT translated, or may translate and has not been asked to (4): safe on any thread.
    bool jitCode(uint64_t pc) const {
        return jitState_ && pc - jitLow < jitHigh - jitLow && (jitState_[(pc - jitLow) >> 13] & (1 << ((pc >> 12) & 1) | 4));
    }
    bool hasCode(uint64_t pc) const {
        if (pc - lastCode_.start < lastCode_.length) return true;
        // Code the optional JIT translated for this space (Jit.hpp), 4 KiB at a time, or may translate and
        // has not been asked to: native execution asks it to, once.
        if (jitCode(pc)) return true;
        // Code without a translation is interpreted one instruction after another, and each one asks.
        if (pc - lastGap_.start < lastGap_.length) return false;
        uint64_t below = 0, above = UINT64_MAX;
        for (const auto& range : code_) {
            if (pc >= range.start && pc < range.end) {
                lastCode_ = {range.start, range.end - range.start};
                return true;
            }
            if (range.end <= pc) below = std::max(below, range.end);
            else above = std::min(above, range.start);
        }
        lastGap_ = {below, above - below};
        return false;
    }
    // How far the code without a translation that pc is in goes, at most to `end`: every address from
    // pc up to the result answers hasCode with false. 0 if pc itself is translated code.
    uint64_t untranslatedUntil(uint64_t pc, uint64_t end) const {
        if (hasCode(pc)) return 0;
        if (pc - lastGap_.start < lastGap_.length && lastGap_.length < end - lastGap_.start) end = lastGap_.start + lastGap_.length;
        else if (pc - lastGap_.start >= lastGap_.length) return pc + 4;
        if (jitState_) {
            // The JIT's state is kept for every 4 KiB of its window.
            if (pc - jitLow < jitHigh - jitLow) end = std::min(end, (pc | 0xfff) + 1);
            else if (pc < jitLow) end = std::min(end, jitLow);
        }
        return end;
    }
    // The optional JIT's record of this space (Jit.hpp), and its per-8-KiB state of the JIT's window.
    jit::Space* jitSpace() const { return jit_; }
    void setJitSpace(jit::Space* space, const uint8_t* state) { jit_ = space; jitState_ = state; }
    static constexpr uint64_t jitLow = 0x1'0000'0000, jitHigh = 0x1'C000'0000;  // jit::windowLow, windowHigh
    // The records the dynamic linker reads to load translated files where they were translated for
    // (see experiments/aosp/patch.py): where the process's table is, and which files are in it.
    struct Prelink {
        static constexpr uint64_t capacity = 2048;
        uint64_t table = 0;
        std::vector<std::pair<uint64_t, uint64_t>> files;  // device and inode
        std::vector<uint64_t> keys;                        // the content key of the file each stood for
        std::vector<uint64_t> addresses;                   // where each of them is to be loaded next
        std::vector<uint64_t> used;                        // every address given out so far
        std::vector<uint64_t> boundaries;                  // where each file's writable part begins once loaded (compatBoundary)
        // The second list (2.5): libraries stored uncompressed in an APK, by device, inode and the
        // offset of the library in the APK. 32 bytes a record.
        static constexpr uint64_t partCapacity = 256;
        uint64_t partTable = 0;
        uint64_t partCount = 0;
        std::vector<std::pair<uint64_t, uint64_t>> archives;  // the APKs whose libraries are in it
    } prelink;

    // Changes whenever host memory behind a backed chunk moves or goes, and differs between spaces.
    uint64_t generation() const { return generation_.load(std::memory_order_acquire); }
    // A host address the space no longer has at that place (memory that moved: shared, made private,
    // retired, or given host memory since), as the host address it has now; the top byte (a tag) kept.
    // False when `value` is no such address. Main loop only: it reads the lists of runs.
    bool rebase(uint64_t value, uint64_t& rebased) const;
    // For diagnostics: where a host address is. 0 nowhere known, 1 a run's memory, 2 a run's guards,
    // 3 shared memory, 4 shared memory's guards, 5 retired, 6 the void. `guest` is its guest address.
    // With `runGuest` and `runLength`, the guest range of the run or shared memory it is in or beside.
    int locate(uint64_t hostAddress, uint64_t& guest, uint64_t* runGuest = nullptr, uint64_t* runLength = nullptr) const;

    uint64_t reservedBytes() const { return reserved_; }
    // Host pages behind the space's memory, in bytes: resident, written to, and moved to the compressor.
    struct Usage { uint64_t resident = 0, dirty = 0, swapped = 0; };
    Usage usage() const;
    // The same for one range of guest addresses.
    Usage usage(uint64_t address, uint64_t length) const;
    size_t runCount() const { return runs_.size(); }
    // How much of the host memory holds nothing a program may write, in megabytes: in runs that are
    // so as a whole, and counted megabyte by megabyte. Such memory could be one for a process and
    // the processes forked from it.
    struct ReadOnly { uint64_t runs = 0, chunks = 0, all = 0; };
    ReadOnly readOnly() const;

private:
    struct Run { uint64_t guest, length; uint8_t* memory; };
    explicit GuestSpace(void* tables);
    void attach(void* tables);
    Run* runAt(uint64_t guest);
    // With `unpublished`, the table is left as it is and the chunks' offset is given there instead.
    bool backRange(uint64_t first, uint64_t last, uint64_t* unpublished = nullptr);
    bool back(uint64_t address, uint64_t length);
    void freeChunk(uint64_t index);
    bool chunkEmpty(uint64_t index) const;
    void mark(uint64_t address, uint64_t length, bool used, int protection);
    uint8_t* reserve(uint8_t* hint, uint64_t length);
    void unreserve(uint8_t* memory, uint64_t length);

    void* tables_ = nullptr;        // offsets, mapped bits and protection bits in one block, so that fork copies them lazily
    uint64_t* offsets_ = nullptr;
    uint8_t* used_ = nullptr;       // one bit per guest page that is mapped
    uint8_t* protection_ = nullptr; // two bits per guest page
    std::vector<Run> runs_;
    struct CodeRange { uint64_t start, end; };
    std::vector<CodeRange> code_;
    mutable struct { uint64_t start = 0, length = 0; } lastCode_, lastGap_;
    bool interpreted_ = false;
    jit::Space* jit_ = nullptr;
    const uint8_t* jitState_ = nullptr;
    struct { uint64_t start = 0, length = 0; } linker_;
    uint64_t reserved_ = 0;
    std::atomic<uint64_t> generation_{0};
    void moved();

    // Host memory that several spaces point at, unmapped when the last of them goes.
    struct SharedRun {
        uint64_t guest, length;
        uint8_t* memory;
        ~SharedRun();
    };
    // Host addresses this space used for megabytes it then moved to shared memory. They stay reserved
    // and without access: a thread that still holds an address there faults and is found a guest address.
    struct Retired { uint64_t guest, length; uint8_t* memory; };
    std::vector<std::shared_ptr<SharedRun>> shared_;
    std::vector<Retired> retired_;
    std::vector<uint8_t> sharedBits_; // one bit per megabyte, empty until something is shared
    uint64_t sharedChunks_ = 0, madePrivate_ = 0;
    bool writableChunk(uint64_t index) const;
    void share(const std::vector<bool>& eligible, bool release);
    void retire(uint64_t guest, uint64_t length, bool release = false);
    void setShared(uint64_t index, bool on);
    // With `offset`, for host memory the table does not point at yet.
    void applyProtection(uint64_t guest, uint64_t length, bool readOnly, uint64_t offset = voidOffset);
    // Before a mapping in a range changes: shared megabytes the range covers whole are let go of
    // (when `drop`), the others are made private.
    void detach(uint64_t address, uint64_t length, bool drop);
};

} // namespace nestvane
