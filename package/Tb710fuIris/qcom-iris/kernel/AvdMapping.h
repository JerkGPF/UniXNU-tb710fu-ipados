// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdReplay.h"

namespace avd26 {
inline uint64_t wideWord(const uint8_t *p) {
    return word(p) | uint64_t(word(p + 4)) << 32;
}

// User-parser work areas are allocated and deallocated by the plugin.
// Iris never DMA-maps these regions or treats them as compressed input.
// Keep only the information needed to rebuild an exact Unmap echo.
struct Scratch {
    uint64_t address = 0;
    uint32_t size = 0, type = 0;
    bool decode(Bytes input) {
        if (address || !input.matches(Method::Map)) return false;
        const auto *p = input.data;
        const uint64_t base = wideWord(p + 24), n = wideWord(p + 32);
        const auto kind = word(p + 20);
        if (word(p) || !base || !n || n > (64u << 20) || ((base | n) & 4095) ||
            base > UINT64_MAX - n || wideWord(p + 8) != n || word(p + 16) != 1 ||
            (kind != 6 && kind != 7) || word(p + 40) != 1 || p[44]) return false;
        *this = {base, uint32_t(n), kind};
        return true;
    }
    void encode(uint8_t *out) const {
        __builtin_memset(out, 0, 176);
        __builtin_memcpy(out, &address, 8);
        __builtin_memcpy(out + 0x2c, &size, 4);
        __builtin_memcpy(out + 0x30, &size, 4);
        __builtin_memcpy(out + 0xa8, &type, 4);
        out[0xac] = 1;
    }
    bool release(Bytes input) {
        uint8_t echo[176];
        if (!address || !input.matches(Method::Unmap) || wideWord(input.data + 176) != 1) return false;
        encode(echo);
        if (!echoesMap(input, {echo, sizeof echo})) return false;
        *this = {};
        return true;
    }
};

// The kernel lookup result must come from the connection's IOSurface
// client. No addresses, DMA handles or private pointers are exported.
struct Mapping {
    uint8_t request[48] = {};
    uint8_t reply[176] = {};
    uint32_t refs = 0;

    Bytes descriptor() const { return {reply, sizeof reply}; }
    bool matches(Bytes input) const {
        // Bytes 4..7 and 45..47 are uninitialized alignment gaps.
        return refs && input.matches(Method::Map) && word(request) == word(input.data) &&
               !__builtin_memcmp(request + 8, input.data + 8, 37);
    }
    bool addRef(Bytes input) {
        if (!matches(input) || refs == UINT32_MAX) return false;
        ++refs;
        return true;
    }
    bool removeRef(Bytes unmap, bool busy) {
        if (!refs || (refs == 1 && busy) || !echoesMap(unmap, descriptor())) return false;
        if (!--refs) *this = {};
        return true;
    }

    bool surface(Bytes input, Bytes lookup, uint32_t width, uint32_t height) {
        if (refs || !directSurface(input)) return false;
        const uint32_t id = word(input.data);
        iris::Picture layout{};
        if (!lookupLayout(lookup, id, width, height, layout) || layout.bytes > UINT32_MAX) return false;
        Mapping result{};
        result.initialize(input, uint32_t(layout.bytes));
        result.store(0x94, word(lookup.data + 0x48));
        result.store(0x98, id);
        for (unsigned i = 0; i < 2; ++i) {
            const auto *plane = lookup.data + 0x88 + i * 0x98;
            const auto &p = i ? layout.uv : layout.y;
            const auto w = wideWord(plane), size = wideWord(plane + 0x28);
            const uint64_t end = i ? layout.bytes : layout.uv.offset;
            if (!size || size > end - p.offset || !p.stride ||
                p.rows > size / p.stride || w > UINT32_MAX || layout.rowBytes(w << i) > p.stride)
                return false;
            result.store(0x34 + 4*i, uint32_t(p.offset));
            result.store(0x4c + 4*i, uint32_t(p.stride));
            result.store(0x64 + 4*i, uint32_t(w));
            result.store(0x70 + 4*i, uint32_t(p.rows));
            result.store(0x7c + 4*i, uint32_t(size));
        }
        *this = result;
        return true;
    }

    // Clear coded samples only. Never follow an address in a submit
    // descriptor. The owner copies the mapped range at submission.
    bool coded(Bytes input) {
        if (refs || !input.matches(Method::Map)) return false;
        const auto *p = input.data;
        const auto address = wideWord(p + 24), size = wideWord(p + 32);
        if (word(p) != UINT32_MAX || wideWord(p + 8) != 1 || word(p + 16) ||
            (word(p + 20) != 5 && word(p + 20) != 7) || !address || !size ||
            size > UINT32_MAX || address > UINT64_MAX - size ||
            p[40] != 1 || p[41] || p[42] != 1 || p[43] || p[44]) return false;
        initialize(input, uint32_t(size));
        __builtin_memcpy(reply, p + 24, 8);
        return true;
    }

    bool covers(Bytes command, uint32_t bytes) const {
        return refs && word(request) == UINT32_MAX && command.matches(Method::Submit) &&
               bytes && bytes == word(command.data + 0x160) && bytes <= word(request + 32) &&
               !__builtin_memcmp(command.data + 16, reply, sizeof reply);
    }

private:
    void store(unsigned offset, uint32_t value) {
        __builtin_memcpy(reply + offset, &value, sizeof value);
    }
    void initialize(Bytes input, uint32_t length) {
        __builtin_memcpy(request, input.data, sizeof request);
        __builtin_memset(reply, 0, sizeof reply);
        store(0x2c, length);
        store(0x30, length);
        store(0xa8, word(request + 20));
        store(0xac, word(request + 16));
        refs = 1;
    }
};
}
