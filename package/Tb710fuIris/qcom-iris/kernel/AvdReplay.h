// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdTransfer.h"
#include "AvdCreate.h"

namespace avd26 {
// Single-use, serialized replay of the direct IOSurface path. A new
// connection needs a fresh object and an independent event source.
enum class Codec : uint32_t { AVC = 1, HEVC = 2 };

// View after the plugin has enriched the 200-byte reply by querying
// the user parser. Raw selector-0 output has no sequence dimensions.
struct ParsedSession {
    uint32_t deviceType, parameter22;
    uint32_t poolBase, width, height, layers, ctbSize;
    uint8_t separatePlane, chromaFormat, lumaDepthMinus8, chromaDepthMinus8;
    uint8_t maxDpb, videoRange, onDemand;

    static bool read(Bytes reply, ParsedSession &out) {
        out = {};
        if (!reply.data || reply.size != shape(Method::Create).outputBytes) return false;
        const auto *p = reply.data;
        out = {word(p + 0x40), word(p + 0x44), word(p), word(p + 0x48), word(p + 0x4c),
               word(p + 0xb0), word(p + 0x60), p[0x66], p[0x68], p[0x69], p[0x6a],
               p[0x6b], p[0xa2], p[0xc4]};
        return true;
    }

    // Restrict replay to the ordinary single-view path. This is a
    // necessary condition, not a way to manufacture a device profile.
    bool supportsReplay(Codec codec) const {
        if (!parserAvailable(deviceType) || width < 64 || height < 64 || onDemand || layers > 1) return false;
        if (codec == Codec::AVC) return width <= 4096 && height <= 4096;
        return codec == Codec::HEVC && !separatePlane && chromaFormat == 1 &&
               lumaDepthMinus8 == chromaDepthMinus8 && (lumaDepthMinus8 == 0 || lumaDepthMinus8 == 2) &&
               (ctbSize == 16 || ctbSize == 32 || ctbSize == 64);
    }
};

// Validate the *outgoing* registration before IOConnect populates the
// references. The signed function and context are opaque, never invoked.
inline bool registration(Bytes input, const uint64_t *refs, uint32_t count) {
    if (!input.matches(Method::Receiver) || !refs || count != shape(Method::Receiver).asyncRefs)
        return false;
    for (uint32_t i = 0; i < count; ++i) if (refs[i]) return false;
    return (word(input.data) || word(input.data + 4)) &&
           (word(input.data + 8) || word(input.data + 12));
}

// IOSurfaceGetID -> 11c214 passes zero address and extent. Do not
// reinterpret ordinary allocations or coded maps as direct surfaces.
inline bool directSurface(Bytes map) {
    if (!map.matches(Method::Map)) return false;
    const auto *p = map.data;
    return word(p) && word(p) != UINT32_MAX && word(p + 8) == 1 &&
           !word(p + 12) && !word(p + 16) && word(p + 20) == 3 &&
           !word(p + 24) && !word(p + 28) && !word(p + 32) && !word(p + 36) &&
           // 0x127d7c supplies a boolean for the reference pool. The
           // mapper at 0xe0c28 copies it to byte 41 on the first try.
           p[40] == 1 && p[41] <= 1 && !p[42] && !p[43] && !p[44];
}

// Same lookup result layout as VtHost::lookupSurface. Authority and
// storage must come from the caller's own retained mapping. The task
// address at offset zero is intentionally never consumed.
inline bool lookupLayout(Bytes lookup, uint32_t ownedId, uint32_t width,
                         uint32_t height, iris::Picture &result) {
    result = {};
    if (!lookup.data || lookup.size != 0xc68 || !ownedId || ownedId == UINT32_MAX ||
        word(lookup.data + 0x18) != ownedId || word(lookup.data + 0x58) != 2) return false;
    const auto read = [&](unsigned offset) {
        return uint64_t(word(lookup.data + offset)) |
               (uint64_t(word(lookup.data + offset + 4)) << 32);
    };
    // Only clear, linear IOSurfaces. Both compression records and the
    // 64-bit protection options come from the owner's lock result.
    if (read(0x80) || lookup.data[0x88 + 0x6c] || lookup.data[0x120 + 0x6c]) return false;
    const auto format = word(lookup.data + 0x48);
    const bool wide = format == 0x78343230 || format == 0x78663230; // x420, xf20
    const bool packed = format == 0x70343230; // p420, linear packed Main10
    if (packed && (word(lookup.data + 0xb8) != 0x01030004 ||
                   word(lookup.data + 0x150) != 0x01030008)) return false;
    if (!packed && !wide && format != 0x34323076 && format != 0x34323066) return false; // 420v, 420f
    const auto plane = [&](unsigned at) {
        return iris::Plane{read(at + 0x18), read(at + 0x20), read(at + 8)};
    };
    const iris::Picture layout{read(0x20), plane(0x88), plane(0x120), wide, packed};
    if (read(0x88) < width || read(0x120) < (uint64_t(width) + 1) / 2 ||
        !layout.fits(width, height)) return false;
    result = layout;
    return true;
}

class Replay {
    Transfer transfer;
    Configuration cfg{};
    uint32_t visibleHeight = 0;
    bool hevc = false, registered = false;
    enum class Phase { New, Open, Draining, Closed } phase = Phase::New;
public:
    // Parameters are an independent immutable snapshot retained by the
    // caller until the first successful submit. Codec comes from the
    // call site, not from the device type or the low byte of the reply.
    bool create(Bytes request, Bytes reply, Bytes parameters, Codec codec, uint32_t height) {
        ParsedSession parsed{};
        Configuration config{};
        if (!registered || phase != Phase::New || !ParsedSession::read(reply, parsed) ||
            !configuration(request, parameters, config) ||
            !parsed.supportsReplay(codec) || config.width < 96 || height < 96 ||
            (codec == Codec::AVC && (config.width > 4096 || height > 4096)) ||
            uint64_t(config.width) * height > 4096ull * 2176 ||
            !height || height > UINT32_MAX - 15 ||
            ((height + 15u) & ~15u) != config.codedHeight) return false;
        cfg = config;
        visibleHeight = height;
        hevc = codec == Codec::HEVC;
        phase = Phase::Open;
        return true;
    }

    bool receiver(Bytes request, const uint64_t *refs, uint32_t count) {
        if (registered || phase != Phase::New ||
            !registration(request, refs, count)) return false;
        registered = true;
        return true;
    }

    bool map(Bytes request, Bytes reply, uint32_t ownedId, Bytes lookup,
             uint8_t *storage, uint64_t capacity) {
        iris::Picture layout{};
        return phase == Phase::Open && directSurface(request) &&
               lookupLayout(lookup, ownedId, cfg.width, visibleHeight, layout) &&
               transfer.bind(request, reply, ownedId, layout, storage, capacity);
    }

    bool submit(Bytes command, const CodedBuffer &coded, uint8_t *out, uint32_t capacity,
                uint32_t &written) {
        written = 0;
        if (!registered || phase != Phase::Open ||
            !transfer.submitSample(command, cfg.width, visibleHeight, coded, cfg.lengthBytes,
                                   hevc, out, capacity, written, cfg.parameters)) return false;
        cfg.parameters = {};
        return true;
    }

    bool receive(int32_t result, const uint64_t *args, uint32_t count,
                 iris::Picture layout, const uint8_t *pixels, uint64_t capacity) {
        Event e{};
        if (!registered || (phase != Phase::Open && phase != Phase::Draining) ||
            !event(result, args, count, e) || e.kind || e.extra[2] > UINT32_MAX) return false;
        return transfer.complete(e, layout, pixels, capacity);
    }

    bool unmap(Bytes request) {
        return (phase == Phase::Open || phase == Phase::Draining) && transfer.release(request);
    }

    void drain() {
        if (phase == Phase::Open) phase = Phase::Draining;
    }

    // Caller stops the event source before teardown. Never acknowledge
    // destruction with outstanding work, including unhandled error events.
    bool destroy(Bytes request) {
        if (phase != Phase::Draining || !transfer.idle() ||
            !request.matches(Method::Destroy) || word(request.data)) return false;
        transfer.reset();
        cfg = {};
        registered = false;
        phase = Phase::Closed;
        return true;
    }
};
}
