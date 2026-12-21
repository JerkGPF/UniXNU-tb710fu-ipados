// SPDX-License-Identifier: BSD-2-Clause-Patent
namespace avd26 {
// One lookup per mapped surface. Keep the client's handle until the
// final matching Unmap, but only prepare the memory for a capture copy.
struct Binding {
    Mapping map;
    IOUserClient *client = nullptr;
    uint8_t *lookup = nullptr;
    IOMemoryDescriptor *memory = nullptr;

    void releaseStorage() {
        OSSafeReleaseNULL(memory);
        if (client) {
            client->clientClose();
            OSSafeReleaseNULL(client);
        }
        if (lookup) {
            IOFree(lookup, LockResultBytes);
            lookup = nullptr;
        }
    }

    void clear() {
        releaseStorage();
        map = {};
    }

    IOReturn install(Queue *q, Bytes request) {
        if (!q || current_task() != q->owner || map.refs || !request.matches(Method::Map))
            return kIOReturnBadArgument;
        if (!directSurface(request)) {
            if (map.coded(request)) {
                activity.count(activity.coded);
                return kIOReturnSuccess;
            }
            activity.record(activity.mapFault, word(request.data) == UINT32_MAX ? 1 : 2);
            return kIOReturnUnsupported;
        }
        const uint64_t id = word(request.data);
        client = openSurfaceClient(q->owner);
        if (!client) return kIOReturnNotReady;
        lookup = static_cast<uint8_t *>(IOMallocZero(LockResultBytes));
        auto refuse = [this](IOReturn error) { clear(); return error; };
        if (!lookup) return refuse(kIOReturnNoMemory);
        auto result = surfaceMethod(client, SurfaceLookup, &id, 1, nullptr, 0, lookup, LockResultBytes);
        if (result == kIOReturnNotPermitted || result == kIOReturnBadArgument) {
            // A WebKit or VTDecoderXPC pool can belong to the sender.
            // A recycled ID may already be held (BadArgument). Require
            // a fresh export from the current task's existing holder.
            auto *holder = processSurfaceClient(proc_selfpid());
            if (!holder) {
                activity.record(activity.mapFault, 5);
                return refuse(result);
            }
            bool exported;
            bzero(lookup, LockResultBytes);
            result = importSurface(client, holder, uint32_t(id), lookup, exported);
            holder->release();
            if (result) {
                activity.record(activity.mapFault, exported ? 7 : 6);
                return refuse(result);
            }
        } else if (result) {
            activity.record(activity.mapFault, 3);
            return refuse(result);
        }
        const auto &s = q->session;
        if (!map.surface(request, {lookup, LockResultBytes}, s.width, s.height)) {
            activity.record(activity.mapFault, 4);
            return refuse(kIOReturnUnsupported);
        }
        const auto base = wideWord(lookup), length = wideWord(lookup + 0x20);
        if (!base || length > UINT64_MAX - base) return refuse(kIOReturnBadArgument);
        memory = IOMemoryDescriptor::withAddressRange(base, length, kIODirectionInOut, q->owner);
        if (!memory) return refuse(kIOReturnNoMemory);
        activity.count(activity.surfaces);
        return kIOReturnSuccess;
    }

    IOReturn submit(Queue *q, Bytes command, const CodedBuffer &coded) {
        SurfaceRecord surface;
        if (!memory || !lookup || !map.refs ||
            !surface.bind({map.request, sizeof map.request}, map.descriptor()))
            return kIOReturnNotReady;
        return queueSample(q, command, coded, surface, {lookup, LockResultBytes}, memory);
    }
};
}
