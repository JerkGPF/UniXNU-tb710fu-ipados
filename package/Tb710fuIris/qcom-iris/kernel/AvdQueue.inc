// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in VtHost.cpp to share its device sink, table and V4L2 setup.
// The optional board provider supplies the profile on service open.
namespace avd26 {

// Access IOKit's protected static notification API without instantiating
// another IOUserClient. Never interpret a user callback as kernel code.
class Notification : public IOUserClient {
public:
    static void configure(OSAsyncReference64 &ref, IOExternalMethodArguments &args, const uint8_t *in) {
        // XNU already set reference[0], including the 64-bit task flag.
        ref[0] = args.asyncReference[0];
        const uint64_t fn = word(in) | uint64_t(word(in + 4)) << 32;
        const uint64_t ctx = word(in + 8) | uint64_t(word(in + 12)) << 32;
        setAsyncReference64(ref, args.asyncWakePort, fn, ctx);
    }

    static IOReturn send(OSAsyncReference64 &ref, const Frames::Frame &frame, int32_t status = 0) {
        io_user_reference_t args[6];
        frame.arguments(args, status);
        return sendAsyncResult64WithOptions(ref, kIOReturnSuccess, args, 6, kIOUserNotifyOptionCanDrop);
    }
};

#include "AvdRegions.inc"

struct Queue {
    Regions regions;
    task_t owner = {};  // borrowed from the owning user client until closeQueue
    Session session;
    OSAsyncReference64 ref = {};
    Frames frames;
    struct Target {
        IOMemoryDescriptor *memory;
        iris::Picture layout;
    } targets[16] = {};
    // The queue owner assigns each dequeued capture and retained target
    // to one copier. Only the owner notifies, retires and requeues, in
    // capture order. No VPU buffers are allocated by these workers.
    struct Copy {
        Queue *owner = nullptr;
        ::Event event{};
        unsigned slot = 0;
        bool ready = false, done = false, success = false;
    } copies[3];
    unsigned copiers = 0, firstCopy = 0, pending = 0;
    bool stopping = false;
    // Called under session.lock. Hold EOS until earlier copies retire.
    bool completed() const { return pending && copies[firstCopy].done; }
    bool canPop() const {
        return session.eventHead != session.eventTail &&
               (!pending || (pending < copiers && session.events[session.eventTail % 64].kind != MediaEvtEvent));
    }
    uint64_t progressAt = 0;
    bool hevc = false, tiles = false, first = true, draining = false, failed = false, eos = false;
    bool portFailed = false;
};

static void releaseTarget(Queue::Target &target) {
    OSSafeReleaseNULL(target.memory);
}

void closeQueue(Queue *q) {
    if (!q) return;
    auto *s = &q->session;
    closeDevice(s);
    for (auto &target : q->targets) releaseTarget(target);
    if (q->ref[0]) IOUserClient::releaseAsyncReference64(q->ref);
    if (s->lock) IOLockFree(s->lock);
    delete q;
}

Queue *openQueue(Receiver &receiver, const Configuration &config, uint32_t height, Codec codec) {
    if (!receiver.ref[0] || config.width < 96 || height < 96 || uint64_t(config.width) * height > 4096ull * 2176 ||
        config.codedHeight != ((height + 15u) & ~15u) ||
        (codec != Codec::AVC && codec != Codec::HEVC) ||
        (config.lengthBytes != 1 && config.lengthBytes != 2 && config.lengthBytes != 4) ||
        !ensureSessionTable()) return nullptr;
    auto *q = new Queue();
    if (!q) return nullptr;
    auto *s = &q->session;
    auto fail = [q]() -> Queue * { closeQueue(q); return nullptr; };
    q->hevc = codec == Codec::HEVC;
    s->width = config.width;
    s->height = height;
    s->nalLength = config.lengthBytes;
    iris::AccessUnit prefix(q->hevc, s->parameterSets, sizeof s->parameterSets);
    if (!prefix.appendSample(config.parameters.data, config.parameters.size, s->nalLength))
        return fail();
    s->parameterSetsSize = prefix.size();
    s->lock = IOLockAlloc();
    s->device = decoderDevice();
    if (!s->lock || s->device == ~0u || iris_media_open(s->device, &s->v4l2)) return fail();
    s->open = true;
    // No VT worker or guest requests. The queue's serialized owner drains
    // this session's ring, so makeRoom must never select it for eviction.
    const uint32_t format = q->hevc ? cc("CVEH") : cc("462H");
    if (!registerSession(s) || !decodableSize(s, format) ||
        prepareDecoderOutput(s, format) || !s->decodeOrder) return fail();
    uint32_t type = TypeOutputMplane;
    if (ioctl(s, IocStreamon, &type, sizeof type, 0)) return fail();
    s->outputStreaming = true;
    memcpy(q->ref, receiver.ref, sizeof q->ref);
    bzero(receiver.ref, sizeof receiver.ref);
    return q;
}

Receiver::~Receiver() { reset(); }

void Receiver::reset() {
    if (ref[0]) IOUserClient::releaseAsyncReference64(ref);
    bzero(ref, sizeof ref);
}

IOReturn Receiver::attach(IOExternalMethodArguments &args) {
    if (ref[0] || args.selector != uint32_t(Method::Receiver) ||
        !args.asyncWakePort || !args.asyncReference || args.asyncReferenceCount != 8 ||
        !args.asyncReference[0] || args.scalarInputCount || args.scalarOutputCount ||
        !args.structureInput || args.structureInputSize != 16 ||
        !args.structureOutput || args.structureOutputSize != 4) return kIOReturnBadArgument;
    const auto *in = static_cast<const uint8_t *>(args.structureInput);
    for (unsigned i = 1; i < 8; ++i) if (args.asyncReference[i]) return kIOReturnBadArgument;
    if (!(word(in) | word(in + 4)) || !(word(in + 8) | word(in + 12))) return kIOReturnBadArgument;
    Notification::configure(ref, args, in);
    bzero(args.structureOutput, 4);
    return kIOReturnSuccess;
}

bool prepareReply(Queue *q, task_t owner, Bytes request, const UserParserProfile &profile,
                  uint8_t *out, unsigned size) {
    if (!q || !q->first || q->failed || q->draining || !request.matches(Method::Create) ||
        word(request.data + 0x15c) != (q->hevc ? 2u : 1u) ||
        word(request.data) != q->session.width ||
        word(request.data + 4) != ((q->session.height + 15u) & ~15u) ||
        word(request.data + 12) != q->session.nalLength) return false;
    if (!q->regions.create(owner, request, profile, out, size)) return false;
    q->tiles = q->hevc && request.data[0x158] == 1;
    q->owner = owner;
    return true;
}

static IOReturn queueSample(Queue *q, Bytes command, const CodedBuffer &coded, const SurfaceRecord &surface,
                 Bytes lookup, IOMemoryDescriptor *destination) {
    if (!q || q->failed || q->draining || !q->ref[0] || !q->regions.ring.map) return kIOReturnNotReady;
    Session *s = &q->session;
    Submission frame{};
    iris::Picture layout{};
    const auto sample = coded.sample(command);
    if (!sample.data || !submission(command, frame) || frame.status || !destination ||
        !lookupLayout(lookup, surface.surfaceId, s->width, s->height, layout) ||
        destination->getLength() != layout.bytes || !surface.selectedBy(frame))
        return kIOReturnBadArgument;
    for (const auto &t : q->targets) {
        if (t.memory == destination) {
            activity.count(activity.busyTarget);
            return kIOReturnBusy;
        }
    }
    if (q->tiles) {
        // Snapshot the byte column and luma row from this command's slot.
        // All bounds and plane addresses still come from the held surface.
        constexpr unsigned origin = 0xe38;
        static_assert(origin + 8 <= CreateStorage::slotSize && CreateStorage::slots == 16);
        const auto *ring = static_cast<const uint8_t *>(q->regions.ring.memory->getBytesNoCopy());
        const auto *entry = ring + frame.slot() * CreateStorage::slotSize + origin;
        const auto xy = __atomic_load_n(reinterpret_cast<const uint64_t *>(entry), __ATOMIC_RELAXED);
        const auto x = uint32_t(xy), y = uint32_t(xy >> 32);
        if (x || y) {
            // The tile canvas path supports linear 8-bit 4:2:0. Packed
            // Main10 and P010 still require a separate surface per tile.
            if (layout.packed10 || layout.p010 || (x & 63) || (y & 1) ||
                x > UINT32_MAX - s->width || y > UINT32_MAX - s->height ||
                !lookupLayout(lookup, surface.surfaceId, x + s->width, y + s->height, layout))
                return kIOReturnBadArgument;
            layout.column = x;
            layout.row = y;
        }
    }
    unsigned i = 0;
    while (i < OutputBuffers && s->output[i].queued) ++i;
    if (i == OutputBuffers) {
        activity.count(activity.busyOutput);
        return kIOReturnBusy;
    }
    auto &out = s->output[i];
    const uint32_t prefix = q->first ? s->parameterSetsSize : 0;
    if (!out.bytes || out.length > UINT32_MAX || prefix >= out.length) return kIOReturnNoSpace;
    iris::AccessUnit au(q->hevc, out.bytes + prefix, uint32_t(out.length) - prefix);
    if (!au.appendSample(sample.data, sample.size, s->nalLength)) return kIOReturnBadArgument;
    if (prefix) memcpy(out.bytes, s->parameterSets, prefix);
    const auto tag = q->frames.reserve(frame, surface);
    if (!tag) {
        activity.count(activity.busyReserve);
        return kIOReturnBusy;
    }
    V4l2Buffer b = {};
    b.type = TypeOutputMplane;
    b.index = i;
    b.sec = tag;
    b.plane.bytesused = prefix + au.size();
    if (queueBuffer(s, b, out)) {
        q->frames.retire(tag);
        q->failed = true;
        return kIOReturnIOError;
    }
    if (!q->progressAt) q->progressAt = mach_absolute_time();
    destination->retain();
    q->targets[frame.slot()] = {destination, layout};
    out.queued = true;
    q->first = false;
    return kIOReturnSuccess;
}

static bool copyCapture(Queue *q, const ::Event &e, unsigned slot) {
    Session *s = &q->session;
    auto &src = s->capture[e.index];
    if (!src.buffer || !src.bytes || e.bytesused > src.length) return false;
    auto &target = q->targets[slot];
    auto *memory = target.memory;
    const uint64_t stride = s->captureStride, rows = s->captureHeight;
    const iris::Picture layout{src.length, {0, stride, rows},
                               {stride * rows, stride, (rows + 1) / 2}, s->captureP010};
    if (!memory || memory->prepare() != kIOReturnSuccess) return false;
    // The VPU wrote the picture past this CPU's caches: drop anything the cache
    // still holds of the capture buffer before reading it.
    if (src.buffer) iris::cacheMaintainDescriptor(src.buffer, 0, src.length, iris::CacheOpInvalidate);
    else iris::cacheInvalidate(src.bytes, src.length);
    auto *map = memory->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    auto *dst = map ? reinterpret_cast<uint8_t *>(map->getVirtualAddress()) : nullptr;
    bool copied = dst && map->getLength() >= target.layout.bytes;
    if (copied) {
        // Banded copy+clean on the same core (XNU's IncoherentIOFlush is a no-op
        // on this coherent-IO kernel while the compositor's GPU is not coherent).
        constexpr uint32_t bandRows = 32;
        const uint32_t width = s->width, height = s->height;
        const auto &d = target.layout;
        const uint64_t yBase = d.y.offset + (uint64_t)d.row * d.y.stride + d.column;
        const uint64_t uvBase = d.uv.offset + (uint64_t)(d.row / 2) * d.uv.stride + d.column;
        for (uint32_t r = 0; r < height && copied; r += bandRows) {
            const uint32_t bh = height - r < bandRows ? height - r : bandRows;
            disable_preemption();
            copied = iris::copyPictureRange(width, height, layout, src.bytes, d, dst, r, bh);
            if (copied) {
                iris::cacheMaintainDescriptor(memory, yBase + (uint64_t)r * d.y.stride,
                                              (uint64_t)bh * d.y.stride, iris::CacheOpClean);
                const uint32_t chromaFirst = r / 2;
                const uint32_t chromaRows = (r + bh + 1) / 2 - chromaFirst;
                if (chromaRows) {
                    iris::cacheMaintainDescriptor(memory, uvBase + (uint64_t)chromaFirst * d.uv.stride,
                                                  (uint64_t)chromaRows * d.uv.stride, iris::CacheOpClean);
                }
            }
            enable_preemption();
        }
    }
    OSSafeReleaseNULL(map);
    const auto result = memory->complete();
    return copied && !result;
}

static void copyWorker(void *arg, wait_result_t) {
    auto &job = *static_cast<Queue::Copy *>(arg);
    auto *q = job.owner;
    auto &s = q->session;
    IOLockLock(s.lock);
    while (!q->stopping) {
        if (!job.ready) {
            IOLockSleep(s.lock, &job, THREAD_UNINT);
            continue;
        }
        job.ready = false;
        IOLockUnlock(s.lock);
        const bool ok = copyCapture(q, job.event, job.slot);
        IOLockLock(s.lock);
        job.success = ok;
        job.done = true;
        IOLockWakeup(s.lock, &s.events, false);
    }
    --q->copiers;
    IOLockWakeup(s.lock, &q->copiers, false);
    IOLockUnlock(s.lock);
    thread_terminate(current_thread());
}

static void startCopies(Queue *q) {
    auto &s = q->session;
    if (uint64_t(s.width) * s.height < 1280u * 720u) return;
    for (auto &job : q->copies) {
        job.owner = q;
        thread_t thread;
        // Large frame copies compete with compositing during scroll. Let
        // interactive work preempt them without lowering event delivery.
        if (iris_start_copy_thread(copyWorker, &job, &thread) != KERN_SUCCESS) break;
        ++q->copiers;
        thread_deallocate(thread);
    }
}

static void stopCopies(Queue *q) {
    auto *lock = q->session.lock;
    IOLockLock(lock);
    q->stopping = true;
    for (auto &job : q->copies) IOLockWakeup(lock, &job, false);
    while (q->copiers) IOLockSleep(lock, &q->copiers, THREAD_UNINT);
    IOLockUnlock(lock);
}

static bool deliver(Queue *q, const ::Event &e) {
    const auto *frame = q->frames.find(e.sec);
    if (!frame) return false;
    auto &target = q->targets[frame->slot()];
    if (Notification::send(q->ref, *frame)) {
        q->portFailed = true;
        return false;
    }
    releaseTarget(target);
    activity.count(activity.delivered);
    return q->frames.retire(e.sec);
}

// Only after a terminal queue failure. No additional capture copies
// can occur. Never retry an ambiguous send on a failed callback port.
static void failPending(Queue *q) {
    constexpr int32_t queueFailure = 0x13b;
    closeDevice(&q->session);
    while (const auto *frame = q->frames.oldest()) {
        releaseTarget(q->targets[frame->slot()]);
        if (!q->portFailed && Notification::send(q->ref, *frame, queueFailure))
            q->portFailed = true;
        q->frames.retire(frame->tag);
    }
}

Step pump(Queue *q) {
    if (!q || q->failed) return Step::Failed;
    if (q->eos) return Step::Drained;
    auto fail = [q]() { q->failed = true; return Step::Failed; };
    Session *s = &q->session;
    IOLockLock(s->lock);
    const bool overflow = s->eventOverflow;
    const bool completed = q->completed();
    const bool ready = !completed && q->canPop();
    ::Event e{};
    bool success = true;
    if (completed) {
        auto &job = q->copies[q->firstCopy];
        success = job.success;
        e = job.event;
        job.done = false;
        q->firstCopy = (q->firstCopy + 1) % q->copiers;
        --q->pending;
    }
    if (ready) e = s->events[s->eventTail++ % 64];
    IOLockUnlock(s->lock);
    if (overflow || !success) return fail();
    if (!ready && !completed) {
        if (q->progressAt) {
            uint64_t timeout;
            nanoseconds_to_absolutetime(5000000000ull, &timeout);
            if (mach_absolute_time() - q->progressAt >= timeout) {
                activity.count(activity.queueTimeout);
                return fail();
            }
        }
        return Step::Idle;
    }
    if (e.kind == MediaEvtEvent && e.type == EventSourceChange) {
        if (s->captureStreaming || !setUpCapture(s, false)) return fail();
        startCopies(q);
        if (q->draining && decoderCommand(s, DecCmdStop)) return fail();
        q->progressAt = mach_absolute_time();
        return Step::Progress;
    }
    if (e.kind == MediaEvtEvent && e.type == EventEos) {
        if (!q->draining || !q->frames.idle()) return fail();
        q->eos = true;
        return Step::Drained;
    }
    if (e.kind != MediaEvtDqbuf || (e.flags & BufFlagError)) return fail();
    if (e.type == TypeOutputMplane) {
        if (e.index >= OutputBuffers || !s->output[e.index].queued) return fail();
        s->output[e.index].queued = false;
        return Step::Progress;
    }
    if (!completed) {
        if (e.type != TypeCaptureMplane || e.index >= s->captureCount ||
            !s->capture[e.index].queued) return fail();
        s->capture[e.index].queued = false;
        if (e.bytesused) {
            const auto *frame = q->frames.find(e.sec);
            if (!frame) return fail();
            if (q->copiers) {
                // Reject a repeated timestamp before another writer
                // could touch the same destination.
                for (unsigned i = 0; i < q->pending; ++i)
                    if (q->copies[(q->firstCopy + i) % q->copiers].slot == frame->slot()) return fail();
                IOLockLock(s->lock);
                auto &job = q->copies[(q->firstCopy + q->pending++) % q->copiers];
                job.event = e;
                job.slot = frame->slot();
                job.ready = true;
                IOLockWakeup(s->lock, &job, false);
                IOLockUnlock(s->lock);
                return Step::Progress;
            }
            if (!copyCapture(q, e, frame->slot())) return fail();
        }
    }
    if (e.bytesused) {
        if (!deliver(q, e)) return fail();
        q->progressAt = q->frames.idle() && !q->draining ? 0 : mach_absolute_time();
    }
    if (e.flags & BufFlagLast) {
        // Iris emits EOS after LAST. Do not recycle LAST or notify twice.
        if (!q->draining) return fail();
    } else {
        requeueCapture(s, e.index);
        if (!s->capture[e.index].queued) return fail();
    }
    return e.bytesused ? Step::Delivered : Step::Progress;
}

bool drain(Queue *q) {
    if (!q || q->failed || q->draining) return false;
    q->draining = true;
    if (q->first) {
        q->eos = true;
        return true;
    }
    // A short stream may finish before its first source change. Iris
    // accepts STOP only after both queues have reached STREAMON.
    q->progressAt = mach_absolute_time();
    if (q->session.captureStreaming && decoderCommand(&q->session, DecCmdStop)) {
        q->failed = true;
        return false;
    }
    return true;
}
}
