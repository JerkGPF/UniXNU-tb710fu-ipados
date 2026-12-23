// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after AvdQueue.inc and AvdSurface.inc. The transport must
// retain the task and exclude new/in-flight calls before disconnect.
namespace avd26 {
struct Connection {
    task_t owner;
    UserParserProfile profile;
    Stage stage = Stage::Initial;
    IOLock *gate = nullptr;
    Receiver receiver;
    Queue *queue = nullptr;
    Binding bindings[48];
    Scratch scratch[192] = {};
    bool worker = false;
    uint32_t nextSequence = 0;

    void releaseResources() {
        closeQueue(queue);
        queue = nullptr;
        // AppleVideoDecoder destroys the decoder before unwinding the
        // pool and scratch maps. Drop all storage at once, but leave the
        // connection's bounded descriptors for exact late Unmap calls.
        for (auto &binding : bindings) binding.releaseStorage();
    }

    void wake() {
        if (!worker) return;
        auto &s = queue->session;
        IOLockLock(s.lock);
        IOLockWakeup(s.lock, &s.events, false);
        IOLockUnlock(s.lock);
    }

    void join() {
        wake();
        while (worker) IOLockSleep(gate, &worker, THREAD_UNINT);
    }

    static void run(void *arg, wait_result_t) {
        auto *c = static_cast<Connection *>(arg);
        IOLockLock(c->gate);
        while (c->stage == Stage::Running || c->stage == Stage::Draining) {
            const auto step = pump(c->queue);
            if (step == Step::Failed || step == Step::Drained) {
                c->stage = step == Step::Failed ? Stage::Failed : Stage::Closed;
                break;
            }
            if (step != Step::Idle) continue;
            auto &s = c->queue->session;
            IOLockLock(s.lock);
            const bool timed = c->queue->progressAt != 0;
            IOLockUnlock(c->gate);
            if (!c->queue->completed() && !c->queue->canPop() && !s.eventOverflow) {
                if (timed) {
                    uint64_t deadline;
                    clock_interval_to_deadline(100, kMillisecondScale, &deadline);
                    IOLockSleepDeadline(s.lock, &s.events, deadline, THREAD_UNINT);
                } else {
                    IOLockSleep(s.lock, &s.events, THREAD_UNINT);
                }
            }
            IOLockUnlock(s.lock);
            IOLockLock(c->gate);
        }
        // Target and capture storage must outlive every copy, including
        // cancellation, a bad event or an undeliverable notification.
        stopCopies(c->queue);
        if (c->stage == Stage::Failed) {
            activity.fail(uint32_t(Method::Submit), kIOReturnIOError);
            failPending(c->queue);
        }
        c->worker = false;
        IOLockWakeup(c->gate, &c->worker, false);
        IOLockUnlock(c->gate);
        thread_terminate(current_thread());
    }

    IOReturn create(Bytes in, uint8_t *out) {
        Stream stream{};
        if (word(in.data + 0x11c) != 6) return kIOReturnUnsupported;
        const auto length = word(in.data + 8) & 0xffffff;
        const auto address = wideWord(in.data + 0x148);
        if (!address || !length || length > sizeof(Session::parameterSets) ||
            address > UINT64_MAX - length) return kIOReturnBadArgument;
        auto *copy = static_cast<uint8_t *>(IOMalloc(length));
        if (!copy) return kIOReturnNoMemory;
        Configuration config{};
        auto status = SequenceStatus::Invalid;
        uint32_t spsProfile = 0;
        if (!copyin(address, copy, length) && configuration(in, {copy, length}, config)) {
            bool tileRejected = false;
            status = Stream::negotiateStatus(profile, in, config, stream, &spsProfile, &tileRejected);
            if (tileRejected) activity.count(activity.tileRejected);
            if (status == SequenceStatus::Ok) queue = openQueue(receiver, config, stream.height, stream.codec);
        }
        IOFree(copy, length);
        if (status != SequenceStatus::Ok) {
            const bool unsupported = status == SequenceStatus::Unsupported;
            activity.record(activity.rejectedProfile, spsProfile);
            activity.count(unsupported ? activity.unsupported : activity.invalid);
            return unsupported ? kIOReturnUnsupported : kIOReturnBadArgument;
        }
        if (!queue) return kIOReturnNotReady;
        thread_t thread;
        if (!prepareReply(queue, owner, in, stream.profile, out, shape(Method::Create).outputBytes) ||
            kernel_thread_start(run, this, &thread) != KERN_SUCCESS) {
            releaseResources();
            stage = Stage::Failed;
            return kIOReturnNoResources;
        }
        thread_deallocate(thread);
        worker = true;
        stage = Stage::Running;
        activity.count(activity.creates);
        return kIOReturnSuccess;
    }

    IOReturn map(Bytes in, uint8_t *out) {
        if (!word(in.data)) {
            Scratch entry, *slot = nullptr;
            if (!entry.decode(in)) return kIOReturnUnsupported;
            for (auto &s : scratch) {
                if (!s.address) {
                    if (!slot) slot = &s;
                    continue;
                }
                if (entry.address < s.address + s.size && s.address < entry.address + entry.size)
                    return kIOReturnBusy;
            }
            if (!slot) return kIOReturnNoSpace;
            // Confirm both ends in the calling task. This is not a pin,
            // and no consumer may later read or write through this token.
            uint8_t byte;
            if (copyin(entry.address, &byte, 1) || copyin(entry.address + entry.size - 1, &byte, 1))
                return kIOReturnBadArgument;
            *slot = entry;
            slot->encode(out);
            return kIOReturnSuccess;
        }
        Binding *empty = nullptr;
        for (auto &b : bindings) {
            if (!b.map.refs) {
                if (!empty) empty = &b;
                continue;
            }
            if (word(in.data) != word(b.map.request)) continue;
            if (word(in.data) == UINT32_MAX &&
                wideWord(in.data + 24) != wideWord(b.map.request + 24)) continue;
            if (!b.map.addRef(in)) return kIOReturnBusy;
            memcpy(out, b.map.reply, sizeof b.map.reply);
            return kIOReturnSuccess;
        }
        if (!empty) return kIOReturnNoSpace;
        auto result = empty->install(queue, in);
        if (!result) memcpy(out, empty->map.reply, sizeof empty->map.reply);
        return result;
    }

    IOReturn unmap(Bytes in) {
        if (word(in.data + 0xac) == 1) {
            for (auto &s : scratch)
                if (s.address == wideWord(in.data) && s.release(in)) return kIOReturnSuccess;
            return kIOReturnBadArgument;
        }
        for (auto &b : bindings) {
            if (!b.map.refs || !echoesMap(in, b.map.descriptor())) continue;
            if (!b.map.removeRef(in, queue && queue->frames.busy(word(b.map.request)))) return kIOReturnBusy;
            if (!b.map.refs) b.clear();
            return kIOReturnSuccess;
        }
        return kIOReturnBadArgument;
    }

    IOReturn submit(Bytes in) {
        Submission frame{};
        auto invalid = [](unsigned reason) {
            activity.record(activity.submitFault, reason);
            return kIOReturnBadArgument;
        };
        if (!submission(in, frame)) return invalid(1);
        if (frame.status) return invalid(2);
        if (!frame.sampleBytes || frame.sampleBytes > queue->session.output[0].length) return invalid(3);
        if (!queue->first && frame.sequence != nextSequence) {
            activity.count(activity.sequenceGap);
            return invalid(4);
        }
        Mapping *source = nullptr;
        Binding *dest = nullptr;
        for (auto &b : bindings) {
            if (!b.map.refs) continue;
            if (b.map.covers(in, frame.sampleBytes)) source = &b.map;
            if (b.memory && word(b.map.request) == frame.selected) dest = &b;
        }
        if (!source || !dest) return invalid(!dest ? 5 : 6);
        if (frame.selected != (frame.usePrimary ? frame.primary : frame.alternate)) return invalid(7);
        auto *copy = static_cast<uint8_t *>(IOMalloc(frame.sampleBytes));
        if (!copy) return kIOReturnNoMemory;
        CodedBuffer coded;
        IOReturn result = kIOReturnBadArgument;
        if (!copyin(wideWord(source->request + 24), copy, frame.sampleBytes) &&
            coded.bindPrefix({source->request, sizeof source->request}, source->descriptor(),
                             {copy, frame.sampleBytes}))
            result = dest->submit(queue, in, coded);
        IOFree(copy, frame.sampleBytes);
        if (result) activity.record(activity.submitFault, result == kIOReturnBusy ? 8 : 9);
        if (!result) {
            nextSequence = frame.sequence + 1;
            activity.count(activity.accepted);
        }
        if (!result || queue->failed) wake();
        return result;
    }

    IOReturn handle(Method method, IOExternalMethodArguments &a) {
        if (!permitted(stage, method)) return kIOReturnNotReady;
        Bytes in{static_cast<const uint8_t *>(a.structureInput), a.structureInputSize};
        auto *out = static_cast<uint8_t *>(a.structureOutput);
        switch (method) {
            case Method::DeviceType:
                memcpy(out, &profile.deviceType, 4);
                return kIOReturnSuccess;
            case Method::Receiver: {
                const auto result = receiver.attach(a);
                if (!result) stage = Stage::Registered;
                return result;
            }
            case Method::Create: {
                const auto result = create(in, out);
                if (result && stage == Stage::Registered) stage = Stage::Rejected;
                return result;
            }
            case Method::Map: return map(in, out);
            case Method::Unmap: return unmap(in);
            case Method::Submit: return submit(in);
            case Method::Destroy:
                if (word(in.data)) return kIOReturnBadArgument;
                // A rejected Create still owns the registered callback.
                // The plugin sends Destroy even if a queue never opened.
                if (stage == Stage::Rejected) {
                    receiver.reset();
                    stage = Stage::Closed;
                    return kIOReturnSuccess;
                }
                if (stage == Stage::Failed) {
                    const bool hadQueue = queue != nullptr;
                    join();
                    releaseResources();
                    receiver.reset();
                    stage = Stage::Closed;
                    return hadQueue ? kIOReturnIOError : kIOReturnSuccess;
                }
                if (stage != Stage::Running) return kIOReturnBusy;
                stage = drain(queue) ? Stage::Draining : Stage::Failed;
                join();
                releaseResources();
                return stage == Stage::Closed ? kIOReturnSuccess : kIOReturnIOError;
            default: return kIOReturnUnsupported;
        }
    }
};

Connection *connectStream(task_t owner, const UserParserProfile &profile) {
    if (!owner || owner == kernel_task || owner != current_task() || !profile.valid()) return nullptr;
    auto *c = new Connection();
    if (!c) return nullptr;
    c->owner = owner;
    c->profile = profile;
    c->gate = IOLockAlloc();
    if (!c->gate) { delete c; return nullptr; }
    activity.count(activity.clients);
    return c;
}

IOReturn dispatch(Connection *c, IOExternalMethodArguments &a) {
    if (!c || current_task() != c->owner) return kIOReturnNotPermitted;
    const auto method = Method(a.selector);
    const auto spec = shape(method);
    if (!spec.inputBytes || method == Method::Dump || method == Method::CryptSession)
        return kIOReturnUnsupported;
    if (a.structureInputDescriptor || a.structureOutputDescriptor ||
        !a.structureInput || a.structureInputSize != spec.inputBytes ||
        !a.structureOutput || a.structureOutputSize != spec.outputBytes ||
        a.scalarInputCount || a.scalarOutputCount || a.asyncReferenceCount != spec.asyncRefs ||
        (!spec.asyncRefs && a.asyncWakePort)) return kIOReturnBadArgument;
    bzero(a.structureOutput, spec.outputBytes);
    IOLockLock(c->gate);
    const auto result = c->handle(method, a);
    if (!result && method == Method::Map) activity.count(activity.maps);
    if (result) activity.fail(a.selector, result);
    IOLockUnlock(c->gate);
    if (result) bzero(a.structureOutput, spec.outputBytes);
    return result;
}

void disconnectStream(Connection *c) {
    if (!c) return;
    IOLockLock(c->gate);
    c->stage = Stage::Closed;
    c->join();
    c->releaseResources();
    IOLockUnlock(c->gate);
    IOLockFree(c->gate);
    delete c;
}
}
