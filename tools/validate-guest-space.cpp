// Host checks for GuestSpace: placement, lazy backing, fork, shared mappings and address recovery.
#include "GuestSpace.hpp"

#include <cstdio>
#include <cstring>
#include <mach/mach.h>
#include <sys/mman.h>
#include <vector>

using nestvane::GuestSpace;

static int failures;
static void check(const char* name, bool ok) {
    std::printf("%s: %s\n", name, ok ? "ok" : "FAILED");
    failures += !ok;
}

int main() {
    constexpr uint64_t page = GuestSpace::page, chunk = GuestSpace::chunk;
    GuestSpace space;
    const uint64_t base = 0x4000000000 - 64 * chunk;

    check("empty space maps nothing", !space.mapped(base) && !space.backed(base) && space.reservedBytes() == 0);
    check("map anonymous", space.mapAnonymous(base, 4 * page, GuestSpace::read | GuestSpace::write));
    std::memset(space.host(base), 0x5a, 4 * page);
    check("mapped and backed", space.mapped(base + page) && space.backed(base) && space.protection(base) == 3 && space.host(base)[100] == 0x5a);
    uint64_t guest = 0;
    bool inRun = false;
    check("host address back to guest", space.guestAddress(reinterpret_cast<uint64_t>(space.host(base + 12345)), guest, &inRun) && guest == base + 12345 && inRun);
    check("void address back to guest", space.guestAddress(reinterpret_cast<uint64_t>(space.host(0x1234567)), guest, &inRun) && guest == 0x1234567 && !inRun);

    // A large mapping gets host memory as it is touched: the touched chunk and up to seven mapped ones
    // after it, in one run, so that they are contiguous in host memory too.
    const uint64_t large = base + 8 * chunk;
    check("map lazily", space.mapAnonymous(large, 16 * chunk, 3, false) && space.mapped(large + 5 * chunk) && !space.backed(large + 5 * chunk));
    check("touch out of order", space.touch(large + 3 * chunk) && space.touch(large + chunk) && space.touch(large + 2 * chunk) && space.touch(large));
    space.host(large + 3 * chunk)[7] = 1;
    check("untouched chunk stays unbacked", !space.backed(large + 12 * chunk) && space.backed(large + 2 * chunk) &&
                                                space.backed(large + 10 * chunk) && !space.backed(large + 11 * chunk));
    check("chunks backed together are contiguous", space.host(large + 10 * chunk) == space.host(large + 3 * chunk) + 7 * chunk);
    std::vector<uint8_t> pattern(3 * chunk + 999);
    for (size_t index = 0; index < pattern.size(); ++index) pattern[index] = uint8_t(index * 31 + index / 4096);
    std::vector<uint8_t> copy(pattern.size());
    check("copy across chunks", space.copyIn(large + chunk - 500, pattern.data(), pattern.size()) &&
                                    space.copyOut(copy.data(), large + chunk - 500, copy.size()) && copy == pattern);
    check("copy to unmapped fails", !space.copyIn(base + 40 * chunk, pattern.data(), 100));

    // fork: both sides keep their own memory, and the tables are separate.
    auto child = space.fork();
    check("fork", child && child->mapped(base) && child->host(base) != space.host(base) && child->host(base)[100] == 0x5a);
    child->host(base)[100] = 1;
    space.host(base)[101] = 2;
    check("fork copies on write", space.host(base)[100] == 0x5a && child->host(base)[101] == 0x5a);
    check("fork keeps lazy mappings", child->mapped(large + 12 * chunk) && !child->backed(large + 12 * chunk) && child->touch(large + 12 * chunk) &&
                                        !space.backed(large + 12 * chunk));
    child->unmap(base, 4 * page);
    check("unmap in the child only", !child->mapped(base) && space.mapped(base) && space.host(base)[100] == 0x5a);

    // A buffer shared with host memory elsewhere, as for memory files and binder buffers.
    auto* buffer = static_cast<uint8_t*>(mmap(nullptr, 4 * page, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0));
    std::memset(buffer, 7, 4 * page);
    const uint64_t shared = base + 40 * chunk - 2 * page;  // across a chunk boundary
    check("map shared", space.mapFrom(shared, 4 * page, 3, buffer, true) && space.host(shared)[5] == 7);
    uint8_t byte = 9;
    space.copyIn(shared + 2 * page + 3, &byte, 1);
    buffer[10] = 8;
    check("shared both ways", buffer[2 * page + 3] == 9 && space.host(shared)[10] == 8);
    const uint64_t priv = base + 44 * chunk;
    check("map private copy", space.mapFrom(priv, 4 * page, 3, buffer, false) && space.host(priv)[10] == 8);
    space.host(priv)[10] = 3;
    check("private copy is private", buffer[10] == 8);

    space.protect(base, page, GuestSpace::read);
    check("protect recorded", space.protection(base) == 1 && space.protection(base + page) == 3);
    space.discard(base + page, 2 * page);
    check("discard zeroes", space.host(base + page)[0] == 0 && space.host(base + 3 * page)[0] == 0x5a);

    const uint64_t target = base + 50 * chunk;
    check("move pages", space.mapAnonymous(target, 4 * page, 3) && space.move(base, target, 4 * page) && space.host(target)[3 * page + 1] == 0x5a);

    const uint64_t reserved = space.reservedBytes();
    space.unmap(large, 16 * chunk);
    check("unmap returns host memory", space.reservedBytes() < reserved && !space.mapped(large) && !space.backed(large + chunk));
    {
        // Writable memory shared at a fork whose process has one thread (since 1.30): parent and child
        // point at one piece of host memory, read-only to the host, until either writes; the parent's
        // old host addresses are given back; a page the guest may not touch stays without access.
        GuestSpace parent;
        const uint64_t at = 0x2000000000;
        parent.mapAnonymous(at, 4 * chunk, 3);
        for (uint64_t index = 0; index < 4; ++index) std::memset(parent.host(at + index * chunk), int(0x10 + index), chunk);
        parent.protect(at + 2 * chunk + 5 * page, page, 0);
        const uint64_t before = parent.reservedBytes();
        std::vector<bool> shareable(GuestSpace::chunks, false);
        for (uint64_t index = 0; index < 4; ++index) shareable[(at >> GuestSpace::chunkShift) + index] = true;
        auto forked = parent.fork(&shareable, true);
        check("writable memory shared at fork", forked && parent.shared(at) && forked->shared(at + 3 * chunk) &&
                                                     parent.host(at + chunk) == forked->host(at + chunk) && forked->host(at + chunk)[9] == 0x11);
        check("parent gives its old addresses back", parent.reservedBytes() < before);
        check("each writable megabyte is shared on its own", parent.host(at + chunk) != parent.host(at) + chunk);
        const auto hostProtection = [](const uint8_t* address) {
            vm_address_t region = reinterpret_cast<vm_address_t>(address);
            vm_size_t size = 0;
            vm_region_basic_info_data_64_t info{};
            mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t object = MACH_PORT_NULL;
            if (vm_region_64(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info), &count,
                             &object) != KERN_SUCCESS || region > reinterpret_cast<vm_address_t>(address))
                return -1;
            return int(info.protection);
        };
        check("shared memory is read-only to the host", hostProtection(forked->host(at)) == PROT_READ &&
                                                             hostProtection(forked->host(at + 2 * chunk + 5 * page)) == PROT_NONE);
        const uint8_t one = 0xee;
        const uint64_t tagged = 0xb400000000000000ULL | reinterpret_cast<uint64_t>(forked->host(at + chunk + 9));
        const uint64_t generation = forked->generation();
        forked->copyIn(at + chunk + 9, &one, 1);
        uint64_t rebased = 0;
        check("a host address in the old place follows the memory", forked->generation() != generation &&
                                                                       forked->rebase(tagged, rebased) &&
                                                                       rebased == (0xb400000000000000ULL | reinterpret_cast<uint64_t>(forked->host(at + chunk + 9))) &&
                                                                       !forked->rebase(rebased, rebased));
        check("a write gives the writer its own megabyte", !forked->shared(at + chunk) && parent.shared(at + chunk) &&
                                                               forked->host(at + chunk)[9] == 0xee && parent.host(at + chunk)[9] == 0x11 &&
                                                               forked->host(at + chunk)[10] == 0x11 && hostProtection(forked->host(at + chunk)) == 3);
        parent.copyIn(at + 3 * chunk, &one, 1);
        check("and the other side keeps the shared one", forked->shared(at + 3 * chunk) && forked->host(at + 3 * chunk)[0] == 0x13 &&
                                                             parent.host(at + 3 * chunk)[0] == 0xee);
        // Joined across a boundary (NativeCode.cpp): the lower megabyte, then the higher, made the
        // child's own, end up next to each other in host memory.
        forked->makePrivate(at + 2 * chunk, chunk);
        forked->makePrivate(at + 3 * chunk, chunk);
        check("two megabytes made own in turn are contiguous", forked->host(at + 3 * chunk) == forked->host(at + 2 * chunk) + chunk &&
                                                                    forked->host(at + 3 * chunk)[0] == 0x13);
        // What a child wrote is not shared with the next child (it would only fault there too).
        auto second = parent.fork(&shareable, true);
        check("a megabyte a child wrote is not shared with the next", second && !second->shared(at + chunk) && second->shared(at) &&
                                                                       second->host(at + chunk)[9] == 0x11);
        second.reset();
        forked.reset();
        check("shared memory outlives the child", parent.host(at)[0] == 0x10 && parent.host(at + 2 * chunk)[0] == 0x12);
    }
    std::printf("runs=%zu reserved_mib=%llu failures=%d\n", space.runCount(), static_cast<unsigned long long>(space.reservedBytes() >> 20), failures);
    return failures != 0;
}
