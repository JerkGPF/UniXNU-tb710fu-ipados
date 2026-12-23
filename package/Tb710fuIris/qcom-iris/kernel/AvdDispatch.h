// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdMapping.h"
#include "AvdCreate.h"
#include "AvdSequence.h"
#include "AvdCapability.h"

namespace avd26 {
struct Activity {
    uint32_t clients, creates, maps, accepted, delivered, failures, selector, error;
    // Distinguish an incompatible map from the subsequent rejected
    // command. Never export addresses, surface IDs or bitstream contents.
    uint32_t surfaces, coded, mapFault, submitFault;
    uint32_t unsupported, invalid, rejectedProfile;
    uint32_t tileRejected, busyTarget, busyOutput, busyReserve, sequenceGap, queueTimeout;
    void record(uint32_t &field, uint32_t value) { __atomic_store_n(&field, value, __ATOMIC_RELAXED); }
    void count(uint32_t &value) { __atomic_fetch_add(&value, 1u, __ATOMIC_RELAXED); }
    void fail(uint32_t method, uint32_t status) {
        __atomic_store_n(&selector, method, __ATOMIC_RELAXED);
        __atomic_store_n(&error, status, __ATOMIC_RELAXED);
        count(failures);
    }
};
inline Activity activity{};
// Only the provider selects the parser ABI. The sequence and visible
// crop become known later, at Create, from a private parameter snapshot.
struct Stream {
    UserParserProfile profile;
    Codec codec;
    uint32_t width, height;
    uint8_t profileId, depth, level;

    bool valid() const {
        return profile.valid() && canDecode(codec, profileId, depth, level, width, height);
    }

    bool matches(Bytes in) const {
        return valid() && in.matches(Method::Create) && word(in.data + 0x15c) == uint32_t(codec) &&
               word(in.data + 0x11c) == 6 && word(in.data) == width &&
               word(in.data + 4) == ((height + 15u) & ~15u);
    }

    static SequenceStatus negotiateStatus(const UserParserProfile &abi, Bytes in, const Configuration &cfg, Stream &out,
                                          uint32_t *spsProfile = nullptr, bool *tileRejected = nullptr) {
        if (tileRejected) *tileRejected = false;
        if (!abi.valid() || !in.matches(Method::Create) || word(in.data + 0x11c) != 6) return SequenceStatus::Invalid;
        const auto codec = Codec(word(in.data + 0x15c));
        Sequence seq{};
        const auto status = Sequence::parseStatus(codec, cfg, seq, spsProfile);
        if (status != SequenceStatus::Ok) return status;
        const Stream stream{abi, codec, seq.width, seq.height, seq.profile, seq.depth, seq.level};
        if (word(in.data) != stream.width || word(in.data + 4) != ((stream.height + 15u) & ~15u))
            return SequenceStatus::Invalid;
        // The tile decoder pipelines several pieces into the same canvas.
        // Frames::reserve requires exclusive ownership of a destination until
        // completion. A synchronous Busy hereafter strands the client's CPBs.
        // Decline at Create, before allocating a queue or accepting a tile.
        // Use the tile flag from prepareReply, not the normalized SPS profile.
        if (codec == Codec::HEVC && in.data[0x158] == 1) {
            if (tileRejected) *tileRejected = true;
            return SequenceStatus::Unsupported;
        }
        if (!stream.valid()) return SequenceStatus::Unsupported;
        out = stream;
        return SequenceStatus::Ok;
    }

    static bool negotiate(const UserParserProfile &abi, Bytes in, const Configuration &cfg, Stream &out) {
        return negotiateStatus(abi, in, cfg, out) == SequenceStatus::Ok;
    }
};

enum class Stage { Initial, Registered, Rejected, Running, Draining, Closed, Failed };

inline bool permitted(Stage stage, Method method) {
    if (stage == Stage::Closed) return method == Method::Unmap;
    if (stage == Stage::Rejected) return method == Method::Create || method == Method::Destroy;
    if (stage == Stage::Failed) return method == Method::Destroy;
    switch (method) {
        case Method::DeviceType: return true;
        case Method::Receiver: return stage == Stage::Initial;
        case Method::Create: return stage == Stage::Registered;
        case Method::Map:
        case Method::Submit: return stage == Stage::Running;
        case Method::Destroy:
        case Method::Unmap: return stage == Stage::Running || stage == Stage::Draining;
        default: return false;
    }
}

// Internal transport. A provider must authorize and bind a client before
// returning it. Nothing here publishes or matches an IOService.
#ifdef KERNEL
struct Connection;
Connection *connectStream(task_t owner, const UserParserProfile &profile);
IOReturn dispatch(Connection *c, IOExternalMethodArguments &args);
void disconnectStream(Connection *c);
#endif
}

#ifdef KERNEL
class Tb710fuIrisAVDClient : public IOUserClient {
    OSDeclareDefaultStructors(Tb710fuIrisAVDClient)
    IOLock *lifetime = nullptr;
    task_t owner = nullptr;
    avd26::Connection *connection = nullptr;
    bool closing = false;
    void shutdownConnection();
public:
    bool initWithTask(task_t task, void *token, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override;
    IOReturn clientClose() override;
    void free() override;
};
#endif
