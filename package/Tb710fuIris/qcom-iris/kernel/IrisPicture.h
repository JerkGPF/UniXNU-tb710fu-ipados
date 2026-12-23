// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace iris {
// XNU memcpy can finish with a paired store relative to the end of
// the range. Device mappings fault on an unaligned tail (e.g. 886 bytes).
// Only hand it whole aligned blocks. Volatile keeps the compiler from
// widening residual byte accesses or turning them back into memcpy.
inline void copyLinear(uint8_t *dst, const uint8_t *src, uint64_t bytes) {
    if (!((uintptr_t(dst) | uintptr_t(src)) & 15)) {
        const uint64_t bulk = bytes & ~uint64_t(63);
        if (bulk) __builtin_memcpy(dst, src, bulk);
        dst += bulk;
        src += bulk;
        bytes -= bulk;
        if (!bytes) return;
    }
    // Padded NV12 canvases can leave 1..63 active bytes at the end of
    // every row. Only issue naturally aligned accesses on device mappings.
    // Fixed size transfers plus volatile prevent a paired end-relative copy.
    if (bytes >= 8 && !((uintptr_t(dst) | uintptr_t(src)) & 7)) {
        using Word = uint64_t __attribute__((may_alias));
        do {
            *reinterpret_cast<volatile Word *>(dst) = *reinterpret_cast<const volatile Word *>(src);
            dst += 8;
            src += 8;
            bytes -= 8;
        } while (bytes >= 8);
    }
    volatile uint8_t *out = dst;
    const volatile uint8_t *in = src;
    for (uint64_t i = 0; i < bytes; ++i) out[i] = in[i];
}


// The VPU mapping is expensive to read component by component. Load
// three groups of four samples, then store four packed words. Fixed
// size copies keep unaligned rows safe and never cross the active edge.
template<class T> __attribute__((always_inline)) inline void packTwelve(const uint8_t *src, uint8_t *dst) {
    constexpr unsigned step = sizeof(T) * 2;
    T a, b, c;
    __builtin_memcpy(&a, src, sizeof a);
    __builtin_memcpy(&b, src + sizeof a, sizeof b);
    __builtin_memcpy(&c, src + 2 * sizeof a, sizeof c);
    uint64_t first, second;
    if constexpr (sizeof(T) == 8) {
        // P010 samples start at bits 6,22,38,54 of each input.
        // Place them directly at 0,10,20,32,42,52 of each output.
        // This avoids rebuilding the two groups spanning input words.
        constexpr uint64_t m = 1023;
        first = ((a >> 6) & m) | ((a >> 12) & (m << 10)) | ((a >> 18) & (m << 20)) |
                ((a >> 22) & (m << 32)) | ((b << 36) & (m << 42)) | ((b << 30) & (m << 52));
        second = ((b >> 38) & m) | ((b >> 44) & (m << 10)) | ((c << 14) & (m << 20)) |
                 ((c << 10) & (m << 32)) | ((c << 4) & (m << 42)) | ((c >> 2) & (m << 52));
    } else {
        auto pack = [](T v) -> uint64_t {
            return ((v << 2) & 0x3fcu) | ((v << 4) & 0xff000u) | ((v << 6) & 0x3fc00000u);
        };
        first = pack(a) | (pack((a >> (3*step)) | (b << step)) << 32);
        second = pack((b >> (2*step)) | (c << (2*step))) | (pack(c >> step) << 32);
    }
    __builtin_memcpy(dst, &first, 8);
    __builtin_memcpy(dst + 8, &second, 8);
}

// Offsets are relative to one already mapped allocation. The caller owns
// both mappings and synchronizes DMA before and after the copy.
struct Plane {
    uint64_t offset, stride, rows;
};

struct Picture {
    uint64_t bytes;
    Plane y, uv;
    bool p010;
    bool packed10 = false;
    uint32_t column = 0, row = 0; // origin in a linear NV12 tile canvas

    uint64_t rowBytes(uint64_t samples) const {
        return packed10 ? ((samples + 2) / 3) * 4 : samples * (p010 ? 2u : 1u);
    }

    bool fits(uint32_t width, uint32_t height) const {
        if (!width || !height || (p010 && packed10)) return false;
        if (column || row) {
            if (p010 || packed10 || ((column | row) & 1) ||
                width > UINT32_MAX - column || height > UINT32_MAX - row) return false;
            width += column;
            height += row;
        }
        const uint64_t uvRows = (uint64_t(height) + 1) / 2;
        const uint64_t uvSamples = (uint64_t(width) + 1) & ~uint64_t(1);
        // Only accept Y followed by UV. Padding and a gap are both legal.
        return y.offset <= uv.offset && uv.offset <= bytes &&
               y.rows >= height && uv.rows >= uvRows &&
               y.stride >= rowBytes(width) && uv.stride >= rowBytes(uvSamples) &&
               height <= (uv.offset - y.offset) / y.stride &&
               uvRows <= (bytes - uv.offset) / uv.stride;
    }
};

// NV12 to P010 on the little-endian VPU. The kernel is built without SIMD.
// Expand four samples with one naturally aligned load and store. Shift the
// original byte into the high eight bits and clear all low bits.
inline void expandDepth(uint8_t *dst, const uint8_t *src, uint64_t samples) {
    using Wide = uint64_t __attribute__((may_alias));
    using Slim = uint32_t __attribute__((may_alias));
    if (!(uintptr_t(dst) & 7) && !(uintptr_t(src) & 3)) {
        while (samples >= 4) {
            const uint64_t x = *reinterpret_cast<const volatile Slim *>(src);
            const uint64_t pair = (x & 0xffffu) | ((x & 0xffff0000u) << 16);
            *reinterpret_cast<volatile Wide *>(dst) =
                ((pair & 0x000000ff000000ffull) << 8) | ((pair & 0x0000ff000000ff00ull) << 16);
            src += 4;
            dst += 8;
            samples -= 4;
        }
    }
    const volatile uint8_t *p = src;
    volatile uint8_t *q = dst;
    for (uint64_t x = 0; x < samples; ++x) {
        q[2*x] = 0;
        q[2*x+1] = p[x];
    }
}

// Linear NV12/P010, little-endian. Only copy active pixels. Never expose
// row padding or the VPU's extra scanlines through the destination.
// Copy rows [first, first + rows) of the picture (first even). The full picture
// is copyPicture() below (first 0, rows height).
inline bool copyPictureRange(uint32_t width, uint32_t height,
                             const Picture &src, const uint8_t *in,
                             const Picture &dst, uint8_t *out,
                             uint32_t first, uint32_t rows) {
    if (!in || !out || src.packed10 || src.column || src.row ||
        !src.fits(width, height) || !dst.fits(width, height) ||
        (first & 1u) || first > height || rows > height - first) return false;
    auto copy = [&](Plane a, Plane b, uint64_t samples, uint64_t firstRow, uint64_t rowCount) {
        const uint64_t active = samples * (src.p010 ? 2u : 1u);
        if (!dst.packed10 && src.p010 == dst.p010 && a.stride == active && b.stride == active) {
            copyLinear(out + b.offset + firstRow * b.stride, in + a.offset + firstRow * a.stride, rowCount * active);
            return;
        }
        for (uint64_t row = 0; row < rowCount; ++row) {
            const uint8_t *p = in + a.offset + (firstRow + row) * a.stride;
            uint8_t *q = out + b.offset + (firstRow + row) * b.stride;
            if (dst.packed10) {
                // Linear p420 packs three consecutive ten-bit components
                // per little-endian word, including interleaved Cb/Cr.
                auto component = [&](uint64_t x) -> uint32_t {
                    if (!src.p010) return uint32_t(p[x]) << 2;
                    return (p[2*x] >> 6) | (uint32_t(p[2*x+1]) << 2);
                };
                uint64_t x = 0;
                if (src.p010) {
                    // Four packs fill one 64-byte output line. Keep the
                    // streaming read hint within the active P010 row.
                    for (; x + 144 <= samples; x += 48, q += 64) {
                        const auto *block = p + 2*x;
                        __builtin_prefetch(block + 256, 0, 0);
                        packTwelve<uint64_t>(block, q);
                        packTwelve<uint64_t>(block + 24, q + 16);
                        packTwelve<uint64_t>(block + 48, q + 32);
                        packTwelve<uint64_t>(block + 72, q + 48);
                    }
                    for (; x + 12 <= samples; x += 12, q += 16) packTwelve<uint64_t>(p + 2*x, q);
                } else {
                    for (; x + 12 <= samples; x += 12, q += 16) packTwelve<uint32_t>(p + x, q);
                }
                for (; x + 3 <= samples; x += 3, q += 4) {
                    uint32_t bits = component(x) | (component(x+1) << 10) | (component(x+2) << 20);
                    __builtin_memcpy(q, &bits, 4);
                }
                if (x < samples) {
                    uint32_t bits = component(x);
                    if (x + 1 < samples) bits |= component(x+1) << 10;
                    __builtin_memcpy(q, &bits, 4);
                }
            } else if (src.p010 == dst.p010) {
                copyLinear(q, p, active);
            } else if (src.p010) {
                for (uint64_t x = 0; x < samples; ++x) q[x] = p[2*x+1];
            } else {
                expandDepth(q, p, samples);
            }
        }
    };
    auto y = dst.y, uv = dst.uv;
    y.offset += dst.row * y.stride + dst.column;
    uv.offset += (dst.row / 2) * uv.stride + dst.column;
    if (rows) copy(src.y, y, width, first, rows);
    const uint64_t chromaFirst = first / 2;
    const uint64_t chromaRows = (uint64_t(first) + rows + 1) / 2 - chromaFirst;
    if (chromaRows) copy(src.uv, uv, (uint64_t(width) + 1) & ~uint64_t(1), chromaFirst, chromaRows);
    return true;
}

inline bool copyPicture(uint32_t width, uint32_t height,
                        const Picture &src, const uint8_t *in,
                        const Picture &dst, uint8_t *out) {
    return copyPictureRange(width, height, src, in, dst, out, 0, height);
}
}
