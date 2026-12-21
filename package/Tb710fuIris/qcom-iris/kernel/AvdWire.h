// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// AppleVideoDecoder 26C5035r, arm64e family. Read-only views of copied
// messages. No user pointers are followed. Not an IOService registration.
namespace avd26 {
enum class Method : uint32_t {
    Create = 0, Destroy = 1, Submit = 2, Map = 3, Unmap = 4, Dump = 5, CryptSession = 6, DeviceType = 7, Receiver = 8
};

struct Shape {
    uint32_t inputBytes, outputBytes, asyncRefs;
};

// Output is the capacity requested by this plugin, not bytes produced.
inline Shape shape(Method method) {
    switch (method) {
        case Method::Create:      return {464, 200, 0};
        case Method::Destroy:     return {4, 3528, 0};
        case Method::Submit:      return {2888, 4, 0};
        case Method::Map:         return {48, 176, 0};
        case Method::Unmap:       return {184, 4, 0};
        case Method::Dump:        return {4, 4, 0};
        case Method::CryptSession: return {24, 4, 0};
        case Method::DeviceType:  return {4, 4, 0};
        case Method::Receiver:    return {16, 4, 8};
    }
    return {};
}

struct Bytes {
    const uint8_t *data;
    uint32_t size;
    bool matches(Method method) const {
        return data && size && size == shape(method).inputBytes;
    }
};

inline uint32_t word(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

// Only the length-prefixed configuration path. The address at +0x148
// is not an identity or a source of bytes. The caller supplies a copy.
struct Configuration {
    uint32_t width, codedHeight, lengthBytes;
    Bytes parameters;
};

inline bool configuration(Bytes input, Bytes copy, Configuration &result) {
    result = {};
    if (!input.matches(Method::Create) || !copy.data || !copy.size) return false;
    const uint32_t packed = word(input.data + 8);
    const uint32_t prefix = packed >> 24;
    if ((packed & 0xffffff) != copy.size || word(input.data + 12) != prefix ||
        (prefix != 1 && prefix != 2 && prefix != 4)) return false;
    const auto width = word(input.data), height = word(input.data + 4);
    if (!width || !height) return false;
    result = {width, height, prefix, copy};
    return true;
}

// A pair of equal-length word arrays copied by the submitter. These
// are NOT byte ranges until their units and backing store are verified.
struct Submission {
    uint32_t count;
    const uint8_t *first;
    const uint8_t *second;
    uint32_t selected, primary, alternate;
    bool usePrimary;
    uint32_t sequence;
    uint32_t sampleBytes, status;
    uint32_t slot() const { return sequence & 15; }
    bool pair(uint32_t index, uint32_t &a, uint32_t &b) const {
        if (index >= count || index >= 256 || !first || !second) return false;
        a = word(first + index * 4);
        b = word(second + index * 4);
        return true;
    }
};

inline bool submission(Bytes input, Submission &result) {
    result = {};
    if (!input.matches(Method::Submit)) return false;
    const uint32_t count = word(input.data + 0x14c);
    if (count > 256) return false;
    const auto *p = input.data;
    result = {count, p + 0x164, p + 0x564, word(p + 0x128), word(p + 0x150),
              word(p + 0x154), (p[0x158] & 1) != 0, word(p + 0x12c), word(p + 0x160), word(p + 0x130)};
    return true;
}

// Used only to match a captured unmap to its map reply. Never use an
// echoed descriptor as proof of surface ownership or a DMA address.
inline bool echoesMap(Bytes unmap, Bytes reply) {
    if (!unmap.matches(Method::Unmap) || !reply.data || reply.size != shape(Method::Map).outputBytes)
        return false;
    return __builtin_memcmp(unmap.data, reply.data, reply.size) == 0;
}

// One record per successful surface map in one connection. The owner
// retains the backing storage; only opaque values are compared here.
struct SurfaceRecord {
    uint32_t surfaceId = 0;
    uint32_t key = 0;
    uint8_t descriptor[176] = {};

    bool bind(Bytes request, Bytes reply) {
        if (surfaceId || !request.matches(Method::Map) || !reply.data ||
            reply.size != sizeof descriptor) return false;
        // Zero identifies ordinary allocations, all ones identifies coded data.
        const uint32_t id = word(request.data);
        const uint32_t token = word(reply.data + 0x98);
        // Direct IOSurface allocations echo ID, map type and memory type.
        if (!id || id == UINT32_MAX || token != id ||
            word(reply.data + 0xa8) != word(request.data + 20) ||
            word(reply.data + 0xac) != word(request.data + 16)) return false;
        __builtin_memcpy(descriptor, reply.data, sizeof descriptor);
        surfaceId = id;
        key = token;
        return true;
    }

    bool selectedBy(const Submission &s) const {
        return surfaceId && key == surfaceId && key == s.selected &&
               s.selected == (s.usePrimary ? s.primary : s.alternate);
    }

    bool release(Bytes request) {
        if (!surfaceId || !echoesMap(request, {descriptor, sizeof descriptor})) return false;
        *this = {};
        return true;
    }
};

// The caller must independently acquire and own a snapshot of the mapped
// region. Its client-side address is deliberately never interpreted here.
class CodedBuffer {
    uint8_t descriptor[176] = {};
    Bytes snapshot{};
public:
    bool bind(Bytes request, Bytes reply, Bytes owned) {
        if (snapshot.data || !request.matches(Method::Map) ||
            word(request.data) != UINT32_MAX || !owned.data || !owned.size ||
            !reply.data || reply.size != sizeof descriptor) return false;
        const auto extent = word(request.data + 32);
        if (word(request.data + 36) != 0 || !extent || extent > owned.size) return false;
        __builtin_memcpy(descriptor, reply.data, sizeof descriptor);
        snapshot = {owned.data, extent};
        return true;
    }

    // One submit may use a prefix of a larger mapping. Never expose the
    // unused suffix or require copying it from the owner.
    bool bindPrefix(Bytes request, Bytes reply, Bytes owned) {
        if (snapshot.data || !request.matches(Method::Map) || word(request.data) != UINT32_MAX ||
            !reply.data || reply.size != sizeof descriptor || !owned.data || !owned.size ||
            word(request.data + 36) || owned.size > word(request.data + 32)) return false;
        __builtin_memcpy(descriptor, reply.data, sizeof descriptor);
        snapshot = owned;
        return true;
    }

    Bytes sample(Bytes command) const {
        Submission s{};
        if (!snapshot.data || !submission(command, s) || !s.sampleBytes ||
            s.sampleBytes > snapshot.size ||
            __builtin_memcmp(command.data + 16, descriptor, sizeof descriptor)) return {};
        return {snapshot.data, s.sampleBytes};
    }

    bool release(Bytes request) {
        if (!snapshot.data || !echoesMap(request, {descriptor, sizeof descriptor})) return false;
        *this = {};
        return true;
    }
};

// The receiver checks the completion result and six argument slots.
// The last slot is not forwarded. The two branches use different arities.
struct Event {
    uint32_t kind = UINT32_MAX;
    uint32_t value = 0;
    uint64_t extra[3] = {};
    // processFrameDone sign-extends the decode result into argument 2.
    int32_t status() const { return int32_t(uint32_t(extra[0])); }
    uint64_t slot() const { return extra[1]; }
    bool profiled() const { return extra[2] != 0; }
};

inline bool event(int32_t status, const uint64_t *args, uint32_t count, Event &result) {
    result = {};
    if (status || !args || count != 6 || args[0] > 1 || args[1] > UINT32_MAX) return false;
    result.kind = uint32_t(args[0]);
    result.value = uint32_t(args[1]);
    if (result.kind == 0) {
        for (uint32_t i = 0; i < 3; ++i) result.extra[i] = args[i + 2];
    }
    return true;
}

// A matching slot is necessary but not sufficient to retire a frame:
// the client reuses it after 16 submissions. Never infer a generation
// or an IOSurface ownership transfer from the slot alone.
inline bool sameSlot(const Submission &s, const Event &e) {
    return s.first && s.second && e.kind == 0 && e.extra[1] == s.slot();
}
}
