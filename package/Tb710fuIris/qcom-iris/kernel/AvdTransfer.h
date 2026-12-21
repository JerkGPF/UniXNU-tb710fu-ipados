// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdWire.h"
#include "IrisAccessUnit.h"
#include "IrisPicture.h"

namespace avd26 {
// Offline replay of a single connection. The caller serializes operations,
// retains both allocations and supplies their independently verified extents.
// A surface ID in a request never provides access to memory.
class Transfer {
    static bool overlaps(const uint8_t *a, uint64_t an, const uint8_t *b, uint64_t bn) {
        const uintptr_t x = reinterpret_cast<uintptr_t>(a), y = reinterpret_cast<uintptr_t>(b);
        if (!an || !bn) return false;
        return x <= y ? y - x < an : x - y < bn;
    }

    struct Slot {
        uint32_t sequence;
        uint32_t key;
        uint32_t width, height;
    } slots[16] = {};

    struct Binding {
        SurfaceRecord record;
        iris::Picture layout;
        uint8_t *storage;
        uint64_t capacity;
    };
    Binding *find(uint32_t key) {
        if (!key) return nullptr;
        for (auto &b : bindings) if (b.record.key == key) return &b;
        return nullptr;
    }

    bool pending(uint32_t key) const {
        for (const auto &slot : slots) if (slot.key == key) return true;
        return false;
    }

    // Bounded replay storage, not a claim about the device's mapping limit.
    Binding bindings[16] = {};
public:
    Transfer() = default;
    Transfer(const Transfer &) = delete;
    Transfer &operator=(const Transfer &) = delete;

    bool bind(Bytes request, Bytes reply, uint32_t ownedId, iris::Picture layout,
              uint8_t *storage, uint64_t capacity) {
        SurfaceRecord record;
        if (!storage || !layout.bytes || layout.bytes > capacity ||
            !record.bind(request, reply) || record.surfaceId != ownedId || find(record.key))
            return false;
        for (const auto &b : bindings)
            if (b.record.surfaceId == ownedId ||
                overlaps(b.storage, b.layout.bytes, storage, layout.bytes)) return false;
        for (auto &b : bindings) {
            if (b.record.key) continue;
            b = {record, layout, storage, capacity};
            return true;
        }
        return false;
    }

    bool release(Bytes request) {
        for (auto &b : bindings) {
            if (!b.record.key || pending(b.record.key) || !b.record.release(request)) continue;
            b = {};
            return true;
        }
        return false;
    }

    bool submit(Bytes request, uint32_t width, uint32_t height) {
        Submission frame{};
        if (!submission(request, frame) || frame.status || slots[frame.slot()].key) return false;
        auto *b = find(frame.selected);
        if (!b || !b->record.selectedBy(frame) || pending(frame.selected) ||
            !b->layout.fits(width, height)) return false;
        slots[frame.slot()] = {frame.sequence, frame.selected, width, height};
        return true;
    }

    // The caller supplies a separately identified, immutable length-prefixed
    // sample. Its length alone is not a way to identify a coded buffer.
    // Parameter sets and the destination belong to the caller.
    bool submitSample(Bytes request, uint32_t width, uint32_t height, const CodedBuffer &coded,
                      uint32_t lengthBytes, bool hevc, uint8_t *annexB,
                      uint32_t capacity, uint32_t &written, Bytes parameters = {}) {
        written = 0;
        const Bytes sample = coded.sample(request);
        if (!annexB || !sample.data || overlaps(annexB, capacity, sample.data, sample.size) ||
            overlaps(annexB, capacity, request.data, request.size) ||
            overlaps(annexB, capacity, parameters.data, parameters.size) ||
            (lengthBytes != 1 && lengthBytes != 2 && lengthBytes != 4)) return false;
        for (const auto &b : bindings)
            if (overlaps(b.storage, b.layout.bytes, annexB, capacity)) return false;
        iris::AccessUnit picture(hevc, annexB, capacity);
        if (parameters.size &&
            !picture.appendSample(parameters.data, parameters.size, lengthBytes)) return false;
        if (!picture.appendSample(sample.data, sample.size, lengthBytes) ||
            !submit(request, width, height)) return false;
        written = picture.size();
        return true;
    }

    // Replay a successful frame event against a linear Iris capture buffer.
    // Fail closed on nonzero status, partial pictures or a stale completion.
    bool complete(const Event &e, const iris::Picture &capture, const uint8_t *pixels,
                  uint64_t capacity) {
        if (e.kind || e.extra[0] || e.extra[1] >= 16 || !pixels ||
            capture.bytes > capacity) return false;
        auto &slot = slots[e.extra[1]];
        if (!slot.key || slot.sequence != e.value) return false;
        auto *b = find(slot.key);
        if (!b || overlaps(pixels, capture.bytes, b->storage, b->layout.bytes) ||
            b->layout.bytes > b->capacity ||
            !iris::copyPicture(slot.width, slot.height, capture, pixels,
                               b->layout, b->storage)) return false;
        slot = {};
        return true;
    }

    bool idle() const {
        for (const auto &slot : slots) if (slot.key) return false;
        return true;
    }

    // Discard the entire session only after its event source has stopped.
    void reset() {
        for (auto &s : slots) s = {};
        for (auto &b : bindings) b = {};
    }
};
}
