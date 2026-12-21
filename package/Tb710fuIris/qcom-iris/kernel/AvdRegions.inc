// SPDX-License-Identifier: BSD-2-Clause-Patent
// Queue-owned mappings. Only task virtual addresses appear in replies.
// The client can change every byte after mapping. The kernel never
// derives addresses, queue ownership or bounds from these regions.
struct Region {
    IOBufferMemoryDescriptor *memory = nullptr;
    IOMemoryMap *map = nullptr;
    void clear() {
        OSSafeReleaseNULL(map);
        OSSafeReleaseNULL(memory);
    }
    bool allocate(unsigned bytes) {
        bytes = (bytes + 16383u) & ~16383u;
        memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
            IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared),
            bytes, 16384);
        if (!memory || !memory->getBytesNoCopy()) return false;
        bzero(memory->getBytesNoCopy(), bytes);
        return true;
    }
    uint64_t publish(task_t owner) {
        map = memory->createMappingInTask(owner, 0, kIOMapAnywhere);
        return map && map->getLength() >= memory->getLength() ? map->getVirtualAddress() : 0;
    }
};

struct Regions {
    Region ring, auxiliary, control;
    ~Regions() { clear(); }
    void clear() {
        control.clear();
        auxiliary.clear();
        ring.clear();
    }

    bool create(task_t owner, Bytes request, const UserParserProfile &profile, uint8_t *out, unsigned n) {
        if (ring.memory || !owner || owner == kernel_task || current_task() != owner ||
            !request.matches(Method::Create) || !out || n != shape(Method::Create).outputBytes)
            return false;
        if (!ring.allocate(CreateStorage::ringSize) || !auxiliary.allocate(CreateStorage::auxiliarySize) ||
            !control.allocate(CreateStorage::controlSize)) {
            clear();
            return false;
        }
        const CreateStorage storage{ring.publish(owner), auxiliary.publish(owner), control.publish(owner)};
        if (!storage.encode(profile, request, out, n, static_cast<uint8_t *>(control.memory->getBytesNoCopy()),
                            CreateStorage::controlSize)) {
            clear();
            return false;
        }
        return true;
    }
};
