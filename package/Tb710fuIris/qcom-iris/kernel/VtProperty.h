// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "VtWire.h"

namespace vtwire {
// Non-owning, bounded binary plist view. Only follow references requested by
// the property schema. Never recurse into guest-supplied collections.
struct Property {
    const uint8_t *base = nullptr, *body = nullptr;
    uint32_t table = 0, objects = 0, refs = 0, offsets = 0, count = 0, kind = 0;
    static uint64_t read(const uint8_t *p, unsigned n) {
        uint64_t result = 0;
        while (n--) result = (result << 8) | *p++;
        return result;
    }
    bool select(uint64_t index) {
        if (index >= objects) return false;
        uint64_t at = read(base + table + index * offsets, offsets);
        if (at < 8 || at >= table) return false;
        const uint8_t tag = base[at++];
        kind = tag >> 4;
        count = tag & 15;
        if (kind == 0) {
            if (tag != 8 && tag != 9) return false;
            count = tag & 1;
        } else if (kind == 1 || kind == 2) {
            if (count > 3 || (kind == 2 && count < 2)) return false;
            count = 1u << count;
            if (count > table - at) return false;
        } else {
            if (kind != 5 && kind != 10 && kind != 13) return false;
            if (count == 15) {
                if (at >= table || base[at] < 0x10 || base[at] > 0x12) return false;
                unsigned bytes = 1u << (base[at++] & 15);
                if (bytes > table - at) return false;
                count = uint32_t(read(base + at, bytes));
                at += bytes;
            }
            const unsigned stride = kind == 5 ? 1 : refs * (kind == 13 ? 2 : 1);
            if (count > (table - at) / stride) return false;
        }
        body = base + at;
        return true;
    }
    bool open(const uint8_t *p, uint32_t n) {
        if (n < 41 || memcmp(p, "bplist00", 8)) return false;
        const uint8_t *t = p + n - 32;
        offsets = t[6]; refs = t[7];
        uint64_t total = be64(t + 8), start = be64(t + 24);
        if (!offsets || offsets > 8 || !refs || refs > 8 || start < 9 || start > n - 32 ||
            total > (n - 32 - start) / offsets) return false;
        base = p; table = uint32_t(start); objects = uint32_t(total);
        return select(be64(t + 16));
    }
    bool child(unsigned i, Property &v) const {
        if ((kind != 10 && kind != 13) || i >= count * (kind == 13 ? 2ull : 1ull)) return false;
        v = *this;
        return v.select(read(body + uint64_t(i) * refs, refs));
    }
    bool text(char *out, unsigned size) const {
        if (kind != 5 || count >= size || memchr(body, 0, count)) return false;
        memcpy(out, body, count);
        out[count] = 0;
        return true;
    }
    // Positive numbers in Q16, using integer operations even for CFNumber doubles.
    bool number(uint64_t &q) const {
        if (kind != 1 && kind != 2) return false;
        uint64_t v = read(body, count);
        if (kind == 1) {
            if (v > UINT32_MAX) return false;
            q = v << 16;
            return true;
        }
        const int fraction = count == 8 ? 52 : 23;
        const int bias = count == 8 ? 1023 : 127;
        if (v >> (8 * count - 1)) return false;
        const int exp = int(v >> fraction) - bias;
        if (exp > 31) return false;
        if (exp < -16) { q = 0; return true; }
        v = (v & ((1ull << fraction) - 1)) | (1ull << fraction);
        const int shift = fraction - 16 - exp;
        q = shift > 0 ? v >> shift : v << -shift;
        return true;
    }
};
}
