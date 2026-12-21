// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdWire.h"

namespace avd26 {
// Correlate CAPTURE timestamps, never OUTPUT indices, with the decoder's
// completion slots. Monotonic tags also distinguish a reused sequence.
class Frames {
public:
    struct Frame {
        int64_t tag;
        uint32_t sequence, surfaceId;
        uint32_t slot() const { return sequence & 15; }
        template<class Word> void arguments(Word (&args)[6], int32_t status = 0) const {
            args[0] = 0;
            args[1] = sequence;
            args[2] = Word(int64_t(status));
            args[3] = slot();
            args[4] = args[5] = 0;
        }
    };
    const Frame *find(int64_t tag) const {
        if (tag > 0) for (const auto &f : pending) if (f.tag == tag) return &f;
        return nullptr;
    }
    int64_t reserve(const Submission &s, const SurfaceRecord &surface) {
        if (!surface.selectedBy(s) || pending[s.slot()].tag || next == INT64_MAX) return 0;
        for (const auto &f : pending) if (f.surfaceId == surface.surfaceId) return 0;
        pending[s.slot()] = {++next, s.sequence, surface.surfaceId};
        return next;
    }
    bool retire(int64_t tag) {
        const auto *f = find(tag);
        if (!f) return false;
        pending[f->slot()] = {};
        return true;
    }
    const Frame *oldest() const {
        const Frame *first = nullptr;
        for (const auto &f : pending) if (f.tag && (!first || f.tag < first->tag)) first = &f;
        return first;
    }
    bool busy(uint32_t id) const {
        for (const auto &f : pending) if (f.tag && f.surfaceId == id) return true;
        return false;
    }
    bool idle() const {
        for (const auto &f : pending) if (f.tag) return false;
        return true;
    }
private:
    Frame pending[16] = {};
    int64_t next = 0;
};
}
