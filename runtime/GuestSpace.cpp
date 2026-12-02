#include "GuestSpace.hpp"

#include <new>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mach/mach.h>
#include <mutex>
#include <sys/mman.h>

namespace nestvane {
namespace {

constexpr uint64_t tableBytes = (GuestSpace::chunks * 8 + GuestSpace::size / GuestSpace::page / 8 +
                                 GuestSpace::size / GuestSpace::page / 4 + GuestSpace::page - 1) & ~(GuestSpace::page - 1);

// The tables of an empty space are a copy-on-write copy of one block that is filled in once, so that
// a process only pays for the parts of them it uses.
void* emptyTables() {
    static void* block = [] {
        auto* offsets = static_cast<uint64_t*>(mmap(nullptr, tableBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
        std::fill(offsets, offsets + GuestSpace::chunks, GuestSpace::voidOffset);
        return static_cast<void*>(offsets);
    }();
    return block;
}

void* copyOnWrite(const void* source, uint64_t length, void* target = nullptr) {
    vm_address_t address = reinterpret_cast<vm_address_t>(target);
    vm_prot_t current, maximum;
    const int flags = target ? VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE : VM_FLAGS_ANYWHERE;
    if (vm_remap(mach_task_self(), &address, length, 0, flags, mach_task_self(), reinterpret_cast<vm_address_t>(source), TRUE,
                 &current, &maximum, VM_INHERIT_COPY) != KERN_SUCCESS)
        return nullptr;
    return reinterpret_cast<void*>(address);
}

} // namespace

GuestSpace::GuestSpace() : GuestSpace(copyOnWrite(emptyTables(), tableBytes)) {
    // No host addresses for the tables: the caller is out of memory (an execve is told ENOMEM), where
    // going on wrote through a null pointer and ended the app.
    if (!tables_) throw std::bad_alloc();
}

GuestSpace::GuestSpace(void* tables) { attach(tables); moved(); }

void GuestSpace::moved() {
    static std::atomic<uint64_t> next{0};
    generation_.store(next.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_release);
}

bool GuestSpace::rebase(uint64_t value, uint64_t& rebased) const {
    constexpr uint64_t tag = 0xff00'0000'0000'0000ULL;
    uint64_t guest = 0;
    if (!guestAddress(value & ~tag, guest) || guest >= size) return false;
    const uint64_t now = guest + offsets_[guest >> chunkShift];
    if (now == (value & ~tag)) return false;
    rebased = (value & tag) | now;
    return true;
}

void GuestSpace::attach(void* tables) {
    tables_ = tables;
    offsets_ = static_cast<uint64_t*>(tables);
    used_ = static_cast<uint8_t*>(tables) + chunks * 8;
    protection_ = used_ + size / page / 8;
}

GuestSpace::~GuestSpace() {
    for (const auto& run : runs_) munmap(run.memory - guardBefore, guardBefore + run.length + guardAfter);
    for (const auto& piece : retired_) munmap(piece.memory, piece.length);
    if (tables_) munmap(tables_, tableBytes);
}

GuestSpace::SharedRun::~SharedRun() { munmap(memory - guardBefore, guardBefore + length + guardAfter); }

void GuestSpace::setShared(uint64_t index, bool on) {
    const bool was = sharedBits_[index / 8] >> (index % 8) & 1;
    if (was == on) return;
    sharedBits_[index / 8] = uint8_t(on ? sharedBits_[index / 8] | 1 << index % 8 : sharedBits_[index / 8] & ~(1 << index % 8));
    sharedChunks_ += on ? 1 : uint64_t(-1);
}

// The host protection of a range that has host memory: what each mapped page is mapped with, at most
// reading when the memory is shared, and no access where nothing is mapped. A page the guest may not
// read stays without access when shared, so that touching it is still the guest's fault.
void GuestSpace::applyProtection(uint64_t guest, uint64_t length, bool readOnly, uint64_t offset) {
    const auto hostProtection = [&](uint64_t at) { return mapped(at) ? (readOnly ? protection(at) & read : protection(at)) : 0; };
    for (uint64_t at = guest; at < guest + length;) {
        const int wanted = hostProtection(at);
        uint64_t end = at + page;
        while (end < guest + length && hostProtection(end) == wanted) end += page;
        mprotect(offset == voidOffset ? host(at) : reinterpret_cast<uint8_t*>(at + offset), end - at, wanted);
        at = end;
    }
}

// Takes [guest, guest + length) out of the run it is in. The host addresses stay reserved with no
// access, or with `release` are given back; the run is cut in two around them, and each part keeps its
// guard pages, which lie in the first and last pages of what was taken out.
void GuestSpace::retire(uint64_t guest, uint64_t length, bool release) {
    Run* run = runAt(guest);
    uint8_t* memory = run->memory + (guest - run->guest);
    mmap(memory, length, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    const bool first = guest == run->guest, last = guest + length == run->guest + run->length;
    // What the neighbours keep as their guards is theirs to unmap; the rest is this piece's.
    uint8_t* from = first ? memory - guardBefore : memory + guardAfter;
    uint8_t* to = last ? memory + length + guardAfter : memory + length - guardBefore;
    if (release) {
        munmap(from, uint64_t(to - from));
        reserved_ -= std::min<uint64_t>(reserved_, uint64_t(to - from));
    } else {
        retired_.push_back({guest + uint64_t(from - memory), uint64_t(to - from), from});
    }
    if (first && last) {
        *run = runs_.back();
        runs_.pop_back();
    } else if (first) {
        run->memory += length;
        run->guest += length;
        run->length -= length;
    } else if (last) {
        run->length -= length;
    } else {
        const Run right{guest + length, run->guest + run->length - guest - length, memory + length};
        run->length = guest - run->guest;
        runs_.push_back(right);
    }
}

bool GuestSpace::writableChunk(uint64_t index) const {
    for (uint64_t at = index << chunkShift; at < (index + 1) << chunkShift; at += page)
        if (mapped(at) && (protection(at) & write)) return true;
    return false;
}

void GuestSpace::share(const std::vector<bool>& eligible, bool release) {
    // Megabytes this space still shares from an earlier fork, writable, that a child wrote: this space
    // takes them back as its own, so that the next child gets a copy of them as before 1.30.
    if (written_ && !sharedBits_.empty()) {
        for (uint64_t index = 0; index < chunks; ++index) {
            const uint8_t both = uint8_t(sharedBits_[index / 8] & (*written_)[index / 8]);
            if (!both) { index |= 7; continue; }
            if (!(both >> (index % 8) & 1) || !writableChunk(index)) continue;
            try {
                reclaiming_ = true;
                makePrivate(index << chunkShift, chunk);
            } catch (const std::bad_alloc&) {
            }
            reclaiming_ = false;
        }
    }
    // A megabyte that may be written goes into shared memory of its own, between guard pages. Once
    // one side has its own copy of it, the shared memory still holds what it was before, and an access
    // whose base register is in a neighbouring megabyte reaches into the next one at the neighbour's
    // offset (rewritten code looks the offset up by the base register). With the two in one piece of
    // shared memory that access read the old contents, without a fault: a forked system_server read a
    // library's symbols as they had been (dlopen failed), the network stack its regex tables. Between
    // guard pages it faults, and is made again at the right address. Megabytes that are not writable
    // stay together: what they hold does not change.
    struct Range { uint64_t first, last; };
    std::vector<Range> ranges;
    for (const auto& run : runs_) {
        const uint64_t end = (run.guest + run.length) >> chunkShift;
        for (uint64_t index = run.guest >> chunkShift; index < end;) {
            if (index >= eligible.size() || !eligible[index]) { ++index; continue; }
            // Writable and written by an earlier child: each child would fault on it.
            if (writableChunk(index) && wasWritten(written_.get(), index)) { ++index; continue; }
            uint64_t last = index + 1;
            if (!writableChunk(index))
                while (last < end && last < eligible.size() && eligible[last] && !writableChunk(last)) ++last;
            ranges.push_back({index, last});
            index = last;
        }
    }
    if (ranges.empty()) return;
    if (sharedBits_.empty()) sharedBits_.assign(chunks / 8, 0);
    for (const auto& range : ranges) {
        const uint64_t guest = range.first << chunkShift, length = (range.last - range.first) << chunkShift;
        void* reserved = mmap(nullptr, guardBefore + length + guardAfter, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (reserved == MAP_FAILED) continue; // no host addresses for it: it stays as it is
        uint8_t* memory = static_cast<uint8_t*>(reserved) + guardBefore;
        if (!copyOnWrite(host(guest), length, memory)) {
            munmap(reserved, guardBefore + length + guardAfter);
            continue;
        }
        shared_.push_back(std::shared_ptr<SharedRun>(new SharedRun{guest, length, memory}));
        retire(guest, length, release);
        for (uint64_t index = range.first; index < range.last; ++index) {
            offsets_[index] = reinterpret_cast<uint64_t>(memory) - guest;
            setShared(index, true);
        }
        applyProtection(guest, length, true);
        moved();
    }
}

void GuestSpace::makePrivate(uint64_t address, uint64_t length) {
    if (sharedBits_.empty() || !length) return;
    const uint64_t end = std::min<uint64_t>((address + length + chunk - 1) >> chunkShift, chunks);
    for (uint64_t index = address >> chunkShift; index < end;) {
        if (!shared(index << chunkShift)) { ++index; continue; }
        // As many as lie together in the shared memory get host memory together.
        const uint64_t offset = offsets_[index];
        uint64_t last = index + 1;
        while (last < end && shared(last << chunkShift) && offsets_[last] == offset) ++last;
        const uint64_t guest = index << chunkShift, bytes = (last - index) << chunkShift;
        const uint8_t* source = reinterpret_cast<const uint8_t*>(guest + offset);
        // Threads of this process may be running on workers meanwhile. The table points nowhere while
        // the copy is made, so that an access faults and is made again afterwards; it points at the
        // copy only once the copy holds what the shared memory does. Pointed at first, the new memory
        // was read as zeros by another thread, and what that thread wrote there was then copied over.
        for (uint64_t at = index; at < last; ++at) {
            offsets_[at] = voidOffset;
            setShared(at, false);
        }
        uint64_t copied = voidOffset;
        const bool backed = backRange(index, last, &copied);
        if (!backed || !copyOnWrite(source, bytes, reinterpret_cast<uint8_t*>(guest + copied))) {
            // No host addresses for a copy. The shared memory is pointed at again, and the caller told.
            for (uint64_t at = index; at < last; ++at) {
                if (backed) freeChunk(at);
                offsets_[at] = offset;
                setShared(at, true);
            }
            throw std::bad_alloc();
        }
        applyProtection(guest, bytes, false, copied);
        for (uint64_t at = index; at < last && !reclaiming_; ++at) {
            if (written_) markWritten(*written_, at);
            if (parentWritten_) markWritten(*parentWritten_, at);
        }
        std::atomic_thread_fence(std::memory_order_release);
        for (uint64_t at = index; at < last; ++at) __atomic_store_n(&offsets_[at], copied, __ATOMIC_RELEASE);
        moved();
        madePrivate_ += last - index;
        index = last;
    }
}

void GuestSpace::detach(uint64_t address, uint64_t length, bool drop) {
    if (sharedBits_.empty() || !length) return;
    const uint64_t end = std::min<uint64_t>((address + length + chunk - 1) >> chunkShift, chunks);
    for (uint64_t index = address >> chunkShift; index < end; ++index) {
        const uint64_t guest = index << chunkShift;
        if (!shared(guest)) continue;
        if (drop && address <= guest && guest + chunk <= address + length) {
            offsets_[index] = voidOffset;
            setShared(index, false);
            moved();
        } else {
            makePrivate(guest, chunk);
        }
    }
}

std::unique_ptr<GuestSpace> GuestSpace::fork(const std::vector<bool>* shareable, bool alone) {
    if (shareable) share(*shareable, alone);
    void* tables = copyOnWrite(tables_, tableBytes);
    if (!tables) return nullptr;
    std::unique_ptr<GuestSpace> child(new GuestSpace(tables));
    if (!written_) written_ = std::make_shared<std::vector<uint8_t>>(chunks / 8);
    child->parentWritten_ = written_;
    child->code_ = code_;
    child->interpreted_ = interpreted_;
    child->linker_ = linker_;
    child->prelink = prelink;
    child->shared_ = shared_;
    child->sharedBits_ = sharedBits_;
    child->sharedChunks_ = sharedChunks_;
    for (const auto& run : runs_) {
        uint8_t* memory = child->reserve(nullptr, guardBefore + run.length + guardAfter);
        if (!memory) return nullptr;
        child->runs_.push_back({run.guest, run.length, memory + guardBefore});
        if (!copyOnWrite(run.memory, run.length, memory + guardBefore)) return nullptr;
        for (uint64_t index = run.guest >> chunkShift; index < (run.guest + run.length) >> chunkShift; ++index)
            child->offsets_[index] = reinterpret_cast<uint64_t>(memory) + guardBefore - run.guest;
    }
    return child;
}

uint8_t* GuestSpace::reserve(uint8_t* hint, uint64_t length) {
    void* result = mmap(hint, length, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (result == MAP_FAILED) return nullptr;
    reserved_ += length;
    return static_cast<uint8_t*>(result);
}

void GuestSpace::unreserve(uint8_t* memory, uint64_t length) {
    munmap(memory, length);
    reserved_ -= length;
}

GuestSpace::Run* GuestSpace::runAt(uint64_t guest) {
    for (auto& run : runs_)
        if (guest - run.guest < run.length) return &run;
    return nullptr;
}

bool GuestSpace::chunkEmpty(uint64_t index) const {
    const uint8_t* bits = used_ + index * (chunk / page / 8);
    return std::all_of(bits, bits + chunk / page / 8, [](uint8_t byte) { return byte == 0; });
}

// Gives host memory to chunks [first, last), none of which has any. It continues the run on either
// side when the host addresses next to it are free, so that neighbours in the guest stay neighbours
// in the host.
bool GuestSpace::backRange(uint64_t first, uint64_t last, uint64_t* unpublished) {
    const uint64_t guest = first << chunkShift, length = (last - first) << chunkShift;
    Run* before = first ? runAt(guest - 1) : nullptr;
    Run* after = last < chunks ? runAt(guest + length) : nullptr;
    Run* run = nullptr;
    if (before) {  // the new chunks take over its trailing guard, and end with a new one
        uint8_t* wanted = before->memory + before->length + guardAfter;
        uint8_t* got = reserve(wanted, length);
        if (got == wanted) {
            before->length += length;
            run = before;
        } else if (got) {
            unreserve(got, length);
        }
    }
    if (!run && after) {
        uint8_t* wanted = after->memory - guardBefore - length;
        uint8_t* got = reserve(wanted, length);
        if (got == wanted) {
            after->memory -= length;
            after->guest -= length;
            after->length += length;
            run = after;
        } else if (got) {
            unreserve(got, length);
        }
    }
    if (!run) {
        uint8_t* got = reserve(nullptr, guardBefore + length + guardAfter);
        if (!got) return false;
        runs_.push_back({guest, length, got + guardBefore});
        run = &runs_.back();
    }
    const uint64_t offset = reinterpret_cast<uint64_t>(run->memory) - run->guest;
    // For a copy the caller maps over it and protects it after.
    if (unpublished) {
        *unpublished = offset;
        return true;
    }
    for (uint64_t index = first; index < last; ++index) offsets_[index] = offset;
    moved();
    // Mapped pages in these chunks were untouched anonymous memory. Now they are host memory.
    for (uint64_t at = guest; at < guest + length;) {
        const int wanted = mapped(at) ? protection(at) : 0;
        uint64_t end = at + page;
        while (end < guest + length && (mapped(end) ? protection(end) : 0) == wanted) end += page;
        if (wanted) mprotect(reinterpret_cast<uint8_t*>(at + offset), end - at, wanted);
        at = end;
    }
    return true;
}

bool GuestSpace::back(uint64_t address, uint64_t length) {
    const uint64_t end = (address + length + chunk - 1) >> chunkShift;
    for (uint64_t index = address >> chunkShift; index < end;) {
        if (offsets_[index] != voidOffset) { ++index; continue; }
        uint64_t last = index + 1;
        while (last < end && offsets_[last] == voidOffset) ++last;
        if (!backRange(index, last)) return false;
        index = last;
    }
    return true;
}

// Returns a chunk's host memory. The guards of what remains of its run are kept.
void GuestSpace::freeChunk(uint64_t index) {
    const uint64_t guest = index << chunkShift;
    Run* run = runAt(guest);
    uint8_t* memory = run->memory + (guest - run->guest);
    const bool first = guest == run->guest, last = guest + chunk == run->guest + run->length;
    const auto guard = [](uint8_t* at, uint64_t length) { mmap(at, length, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0); };
    if (first && last) {
        unreserve(memory - guardBefore, guardBefore + chunk + guardAfter);
        *run = runs_.back();
        runs_.pop_back();
    } else if (first) {
        guard(memory + chunk - guardBefore, guardBefore);
        unreserve(memory - guardBefore, chunk);
        run->memory += chunk;
        run->guest += chunk;
        run->length -= chunk;
    } else if (last) {
        guard(memory, guardAfter);
        unreserve(memory + guardAfter, chunk);
        run->length -= chunk;
    } else {
        const Run right{guest + chunk, run->guest + run->length - guest - chunk, memory + chunk};
        run->length = guest - run->guest;
        guard(memory, guardAfter);
        guard(memory + chunk - guardBefore, guardBefore);
        unreserve(memory + guardAfter, chunk - guardAfter - guardBefore);
        runs_.push_back(right);
    }
    offsets_[index] = voidOffset;
    moved();
}

GuestSpace::Usage GuestSpace::usage(uint64_t guest, uint64_t length) const {
    Usage total;
    for (uint64_t done = 0; done < length;) {
        const uint64_t part = contiguous(guest + done, length - done);
        if (backed(guest + done)) {
            vm_address_t address = reinterpret_cast<vm_address_t>(host(guest + done));
            const vm_address_t end = address + part;
            while (address < end) {
                vm_size_t size = 0;
                vm_region_extended_info_data_t info{};
                mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
                mach_port_t object = MACH_PORT_NULL;
                const vm_address_t asked = address;
                if (vm_region_64(mach_task_self(), &address, &size, VM_REGION_EXTENDED_INFO,
                                   reinterpret_cast<vm_region_info_t>(&info), &count, &object) != KERN_SUCCESS || address >= end)
                    break;
                // The region may be larger than the range: take its share by length.
                const uint64_t from = std::max<uint64_t>(address, asked), to = std::min<uint64_t>(address + size, end);
                const double share = size ? double(to - from) / double(size) : 0;
                total.resident += uint64_t(info.pages_resident * share) * page;
                total.dirty += uint64_t(info.pages_dirtied * share) * page;
                total.swapped += uint64_t(info.pages_swapped_out * share) * page;
                address += size;
            }
        }
        done += part;
    }
    return total;
}

GuestSpace::Usage GuestSpace::usage() const {
    Usage total;
    for (const auto& run : runs_) {
        vm_address_t address = reinterpret_cast<vm_address_t>(run.memory);
        const vm_address_t end = address + run.length;
        while (address < end) {
            vm_size_t length = 0;
            vm_region_extended_info_data_t info{};
            mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
            mach_port_t object = MACH_PORT_NULL;
            if (vm_region_64(mach_task_self(), &address, &length, VM_REGION_EXTENDED_INFO,
                               reinterpret_cast<vm_region_info_t>(&info), &count, &object) != KERN_SUCCESS || address >= end)
                break;
            total.resident += uint64_t{info.pages_resident} * page;
            total.dirty += uint64_t{info.pages_dirtied} * page;
            total.swapped += uint64_t{info.pages_swapped_out} * page;
            address += length;
        }
    }
    return total;
}

GuestSpace::ReadOnly GuestSpace::readOnly() const {
    ReadOnly result;
    const auto writable = [&](uint64_t index) {
        for (uint64_t at = index << chunkShift; at < (index + 1) << chunkShift; at += page)
            if (mapped(at) && (protection(at) & write)) return true;
        return false;
    };
    for (const auto& run : runs_) {
        bool whole = true;
        for (uint64_t index = run.guest >> chunkShift; index < (run.guest + run.length) >> chunkShift; ++index) {
            ++result.all;
            if (writable(index)) whole = false;
            else ++result.chunks;
        }
        if (whole) result.runs += run.length >> chunkShift;
    }
    return result;
}

uint64_t GuestSpace::contiguous(uint64_t address, uint64_t length) const {
    const uint64_t offset = offsets_[address >> chunkShift];
    uint64_t end = (address | (chunk - 1)) + 1;
    while (end < address + length && offsets_[end >> chunkShift] == offset) end += chunk;
    return std::min(end - address, length);
}

bool GuestSpace::placeable(uint64_t address, uint64_t length) const {
    const uint64_t offset = offsets_[address >> chunkShift];
    for (uint64_t index = address >> chunkShift; index <= (address + length - 1) >> chunkShift; ++index)
        if (offsets_[index] != offset) return false;
    return true;
}

void GuestSpace::mark(uint64_t address, uint64_t length, bool used, int protection) {
    uint64_t at = address / page;
    const uint64_t end = (address + length) / page;
    while (at < end) {
        if (at % 8 == 0 && end - at >= 8) {  // whole bytes of both tables
            const uint64_t pages = (end - at) & ~uint64_t{7};
            std::memset(used_ + at / 8, used ? 0xff : 0, pages / 8);
            std::memset(protection_ + at / 4, protection * 0x55, pages / 4);
            at += pages;
            continue;
        }
        if (used) used_[at / 8] |= uint8_t(1 << at % 8);
        else used_[at / 8] &= uint8_t(~(1 << at % 8));
        protection_[at / 4] = uint8_t((protection_[at / 4] & ~(3 << at % 4 * 2)) | protection << at % 4 * 2);
        ++at;
    }
}

bool GuestSpace::mapAnonymous(uint64_t address, uint64_t length, int protection, bool now) {
    if (address % page || length % page || address + length > size) return false;
    detach(address, length, false);
    if (now && !back(address, length)) return false;
    mark(address, length, true, protection);
    for (uint64_t done = 0; done < length;) {
        const uint64_t part = contiguous(address + done, length - done);
        if (backed(address + done) &&
            mmap(host(address + done), part, protection, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
            return false;
        done += part;
    }
    return true;
}

bool GuestSpace::mapFrom(uint64_t address, uint64_t length, int protection, const uint8_t* source, bool shared) {
    if (address % page == 0 && length % page == 0 && address + length <= size) detach(address, length, false);
    if (address % page || length % page || address + length > size || !back(address, length)) return false;
    mark(address, length, true, protection);
    for (uint64_t done = 0; done < length;) {
        const uint64_t part = contiguous(address + done, length - done);
        vm_address_t target = reinterpret_cast<vm_address_t>(host(address + done));
        vm_prot_t current, maximum;
        if (vm_remap(mach_task_self(), &target, part, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                     reinterpret_cast<vm_address_t>(source + done), shared ? FALSE : TRUE, &current, &maximum,
                     shared ? VM_INHERIT_SHARE : VM_INHERIT_COPY) != KERN_SUCCESS)
            return false;
        mprotect(reinterpret_cast<void*>(target), part, protection);
        done += part;
    }
    return true;
}

void GuestSpace::protect(uint64_t address, uint64_t length, int protection) {
    makePrivate(address, length);
    for (uint64_t at = address / page; at < (address + length) / page; ++at)
        protection_[at / 4] = uint8_t((protection_[at / 4] & ~(3 << at % 4 * 2)) | protection << at % 4 * 2);
    for (uint64_t done = 0; done < length;) {
        const uint64_t part = contiguous(address + done, length - done);
        if (backed(address + done)) mprotect(host(address + done), part, protection);
        done += part;
    }
}

void GuestSpace::unmap(uint64_t address, uint64_t length) {
    if (!length || address + length > size) return;
    detach(address, length, true);
    for (uint64_t done = 0; done < length;) {
        const uint64_t part = contiguous(address + done, length - done);
        if (backed(address + done)) mmap(host(address + done), part, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        done += part;
    }
    mark(address, length, false, 0);
    for (uint64_t index = address >> chunkShift; index <= (address + length - 1) >> chunkShift; ++index)
        if (offsets_[index] != voidOffset && chunkEmpty(index)) freeChunk(index);
}

void GuestSpace::discard(uint64_t address, uint64_t length) {
    makePrivate(address, length);
    for (uint64_t at = address; at < address + length;) {
        uint64_t end = at + page;
        const bool present = mapped(at) && backed(at);
        const int wanted = protection(at);
        while (end < address + length && (end & (chunk - 1)) && mapped(end) == mapped(at) && protection(end) == wanted) end += page;
        if (present) mmap(host(at), end - at, wanted, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        at = end;
    }
}

bool GuestSpace::move(uint64_t from, uint64_t to, uint64_t length) {
    makePrivate(from, length);
    makePrivate(to, length);
    for (uint64_t done = 0; done < length;) {
        uint64_t part = contiguous(from + done, length - done);
        if (backed(from + done)) {
            if (!backed(to + done) && !touch(to + done)) return false;
            part = std::min(part, contiguous(to + done, length - done));
            vm_address_t target = reinterpret_cast<vm_address_t>(host(to + done));
            vm_prot_t current, maximum;
            if (vm_remap(mach_task_self(), &target, part, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                         reinterpret_cast<vm_address_t>(host(from + done)), FALSE, &current, &maximum, VM_INHERIT_COPY) != KERN_SUCCESS)
                return false;
        }
        done += part;
    }
    return true;
}

bool GuestSpace::touch(uint64_t address) {
    if (address >= size || !mapped(address)) return false;
    if (backed(address)) return true;
    // The chunks after it that have mapped pages and no host memory yet get theirs in the same run,
    // a few at a time. Given one by one, the next chunk often found the host addresses after the run
    // taken and went to a run of its own, and code reaching across the boundary faulted on every
    // access. Host memory is only address space until it is written, so this costs no memory.
    constexpr uint64_t ahead = 8;
    const uint64_t first = address >> chunkShift;
    uint64_t last = first + 1;
    while (last < chunks && last < first + ahead && offsets_[last] == voidOffset && !chunkEmpty(last)) ++last;
    return backRange(first, last);
}

bool GuestSpace::guestAddress(uint64_t hostAddress, uint64_t& address, bool* inRun) const {
    if (inRun) *inRun = false;
    if (hostAddress - voidOffset < size + chunk) {
        address = hostAddress - voidOffset;
        return true;
    }
    for (const auto& run : runs_) {
        const uint64_t start = reinterpret_cast<uint64_t>(run.memory);
        if (hostAddress - (start - guardBefore) >= guardBefore + run.length + guardAfter) continue;
        address = hostAddress - (start - run.guest);
        if (inRun) *inRun = hostAddress - start < run.length;
        return true;
    }
    for (const auto& run : shared_) {
        const uint64_t start = reinterpret_cast<uint64_t>(run->memory);
        if (hostAddress - (start - guardBefore) >= guardBefore + run->length + guardAfter) continue;
        address = hostAddress - (start - run->guest);
        if (inRun) *inRun = hostAddress - start < run->length;
        return true;
    }
    for (const auto& piece : retired_) {
        const uint64_t start = reinterpret_cast<uint64_t>(piece.memory);
        if (hostAddress - start >= piece.length) continue;
        address = hostAddress - (start - piece.guest);
        return true;
    }
    return false;
}

int GuestSpace::locate(uint64_t hostAddress, uint64_t& address, uint64_t* runGuest, uint64_t* runLength) const {
    if (hostAddress - voidOffset < size + chunk) {
        address = hostAddress - voidOffset;
        return 6;
    }
    for (const auto& run : runs_) {
        const uint64_t start = reinterpret_cast<uint64_t>(run.memory);
        if (hostAddress - (start - guardBefore) >= guardBefore + run.length + guardAfter) continue;
        address = hostAddress - (start - run.guest);
        if (runGuest) *runGuest = run.guest;
        if (runLength) *runLength = run.length;
        return hostAddress - start < run.length ? 1 : 2;
    }
    for (const auto& run : shared_) {
        const uint64_t start = reinterpret_cast<uint64_t>(run->memory);
        if (hostAddress - (start - guardBefore) >= guardBefore + run->length + guardAfter) continue;
        address = hostAddress - (start - run->guest);
        if (runGuest) *runGuest = run->guest;
        if (runLength) *runLength = run->length;
        return hostAddress - start < run->length ? 3 : 4;
    }
    for (const auto& piece : retired_) {
        const uint64_t start = reinterpret_cast<uint64_t>(piece.memory);
        if (hostAddress - start >= piece.length) continue;
        address = hostAddress - (start - piece.guest);
        return 5;
    }
    return 0;
}

bool GuestSpace::copyIn(uint64_t address, const void* from, uint64_t length) {
    makePrivate(address, length);
    for (uint64_t done = 0; done < length;) {
        if (!touch(address + done)) return false;
        const uint64_t part = std::min(contiguous(address + done, length - done), chunk - ((address + done) & (chunk - 1)));
        std::memcpy(host(address + done), static_cast<const uint8_t*>(from) + done, part);
        done += part;
    }
    return true;
}

bool GuestSpace::copyOut(void* to, uint64_t address, uint64_t length) {
    for (uint64_t done = 0; done < length;) {
        if (!touch(address + done)) return false;
        const uint64_t part = std::min(contiguous(address + done, length - done), chunk - ((address + done) & (chunk - 1)));
        std::memcpy(static_cast<uint8_t*>(to) + done, host(address + done), part);
        done += part;
    }
    return true;
}

} // namespace nestvane
