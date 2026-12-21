// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace iris {
// One compressed picture, independent of the client transport. A null
// destination measures the exact Annex B space needed before allocation.
class AccessUnit {
    uint8_t *const dst;
    const uint32_t limit;
    const bool hevc;
    bool firstVcl = true;
    uint32_t used = 0;
    bool sync = false;
    uint8_t layer = 0;
public:
    explicit AccessUnit(bool isHevc) : AccessUnit(isHevc, nullptr, UINT32_MAX) {}
    AccessUnit(bool isHevc, uint8_t *out, uint32_t capacity)
        : dst(out), limit(capacity), hevc(isHevc) {}

    uint32_t size() const { return used; }
    bool isSync() const { return sync; }
    uint8_t temporalId() const { return layer; }

    // Input is a complete NAL including its header, without a start code.
    // Discard the whole access unit if any append fails.
    bool append(const uint8_t *nal, uint32_t n) {
        if (!nal || n < (hevc ? 2u : 1u) || limit - used < 4 || n > limit - used - 4)
            return false;
        if (firstVcl) {
            const unsigned type = hevc ? ((nal[0] >> 1) & 63) : (nal[0] & 31);
            if (hevc ? type < 32 : (type >= 1 && type <= 5)) {
                firstVcl = false;
                sync = hevc ? type >= 16 && type <= 23 : type == 5;
                if (hevc && (nal[1] & 7)) layer = (nal[1] & 7) - 1;
            }
        }
        if (dst) {
            uint8_t *p = dst + used;
            p[0] = p[1] = p[2] = 0;
            p[3] = 1;
            __builtin_memcpy(p + 4, nal, n);
        }
        used += 4 + n;
        return true;
    }

    bool appendSample(const uint8_t *p, uint32_t remaining, uint32_t width) {
        if (!p || !remaining || !width || width > 4) return false;
        while (remaining) {
            if (remaining < width) return false;
            uint32_t n = 0;
            for (uint32_t i = 0; i < width; ++i) n = (n << 8) | p[i];
            p += width;
            remaining -= width;
            if (n > remaining || !append(p, n)) return false;
            p += n;
            remaining -= n;
        }
        return true;
    }
};
}
