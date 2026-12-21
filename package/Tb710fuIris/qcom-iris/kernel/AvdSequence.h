// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdReplay.h"

namespace avd26 {
enum class SequenceStatus { Ok, Invalid, Unsupported };
// Read only the sequence prefix needed to cross-check the Create request.
// Input is a bounded private copy. Parse one progressive 4:2:0 sequence.
class SequenceBits {
    const uint8_t *next;
    uint32_t left, zeros = 0, remaining = 0, current = 0;
    bool failed = false;

    bool refill() {
        if (!left) return false;
        if (zeros == 2 && *next == 3) {
            if (left < 2 || next[1] > 3) return false;
            --left;
            ++next;
            zeros = 0;
        }
        current = *next++;
        --left;
        zeros = current ? 0 : zeros + 1;
        remaining = 8;
        return true;
    }
public:
    SequenceBits(const uint8_t *p, uint32_t n) : next(p), left(n) {}
    bool ok() const { return !failed; }
    uint32_t read(unsigned count) {
        uint32_t value = 0;
        while (count--) {
            if (!remaining && !refill()) {
                failed = true;
                return 0;
            }
            value = (value << 1) | ((current >> --remaining) & 1);
        }
        return value;
    }
    uint32_t ue() {
        unsigned n = 0;
        while (!read(1)) {
            if (failed || ++n > 30) {
                failed = true;
                return 0;
            }
        }
        return ((1u << n) - 1) + read(n);
    }
};

struct Sequence {
    uint32_t width = 0, height = 0;
    uint8_t profile = 0, depth = 0, level = 0;

    SequenceStatus crop(SequenceBits &r, uint32_t w, uint32_t h) {
        if (!w || !h || w > 8192 || h > 8192 || ((w | h) & 1)) return SequenceStatus::Invalid;
        if (r.read(1)) {
            const auto left = r.ue(), right = r.ue(), top = r.ue(), bottom = r.ue();
            if (!r.ok() || right >= w / 2 || bottom >= h / 2) return SequenceStatus::Invalid;
            // Iris copies from the top left. No origin adjustment here.
            if (left || top) return SequenceStatus::Unsupported;
            w -= right * 2;
            h -= bottom * 2;
        }
        if (!r.ok()) return SequenceStatus::Invalid;
        width = w;
        height = h;
        return SequenceStatus::Ok;
    }

    SequenceStatus avc(SequenceBits &r) {
        profile = uint8_t(r.read(8));
        depth = 8;
        r.read(8); // constraint flags
        level = uint8_t(r.read(8));
        if (!r.ok()) return SequenceStatus::Invalid;
        if (r.ue() > 31) return SequenceStatus::Invalid;
        if (!r.ok()) return SequenceStatus::Invalid;
        if (profile == 100) {
            const auto chromaFormat = r.ue();
            if (!r.ok()) return SequenceStatus::Invalid;
            if (chromaFormat != 1) return SequenceStatus::Unsupported;
            const auto luma = r.ue();
            if (!r.ok()) return SequenceStatus::Invalid;
            if (luma) return SequenceStatus::Unsupported;
            const auto chroma = r.ue();
            if (!r.ok()) return SequenceStatus::Invalid;
            if (chroma) return SequenceStatus::Unsupported;
            if (r.read(1) || r.read(1)) return SequenceStatus::Unsupported;
            if (!r.ok()) return SequenceStatus::Invalid;
        } else if (profile != 66 && profile != 77) return SequenceStatus::Unsupported;
        const auto frameNumBits = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (frameNumBits > 12) return SequenceStatus::Invalid;
        const auto order = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (!order) {
            const auto pocBits = r.ue();
            if (!r.ok()) return SequenceStatus::Invalid;
            if (pocBits > 12) return SequenceStatus::Invalid;
        } else if (order == 1) {
            r.read(1);
            r.ue(); r.ue(); // signed offsets consume the same code lengths
            const auto count = r.ue();
            if (!r.ok()) return SequenceStatus::Invalid;
            if (count > 255) return SequenceStatus::Invalid;
            for (unsigned i = 0; i < count; ++i) r.ue();
        } else if (order != 2) return SequenceStatus::Invalid;
        const auto refFrames = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (refFrames > 16) return SequenceStatus::Invalid;
        r.read(1);
        const auto x = r.ue(), y = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (x >= 256 || y >= 256) return SequenceStatus::Invalid;
        const auto frameMbsOnly = r.read(1);
        if (!r.ok()) return SequenceStatus::Invalid;
        if (!frameMbsOnly) return SequenceStatus::Unsupported;
        r.read(1);
        return crop(r, (x + 1) * 16, (y + 1) * 16);
    }

    SequenceStatus hevc(SequenceBits &r) {
        r.read(4);
        const auto layers = r.read(3);
        r.read(1);
        if (!r.ok()) return SequenceStatus::Invalid;
        if (layers > 6) return SequenceStatus::Invalid;
        const auto profileSpace = r.read(2);
        if (!r.ok()) return SequenceStatus::Invalid;
        if (profileSpace) return SequenceStatus::Unsupported;
        r.read(1);
        profile = uint8_t(r.read(5));
        const uint32_t compatible = r.read(32);
        if (!r.ok()) return SequenceStatus::Invalid;
        // Main Still Picture. Keep the original VPS/SPS intact for
        // Iris. Only negotiate the Main path when the SPS explicitly
        // declares Main compatibility, with a single temporal layer.
        if (profile == 3) {
            if (layers || !(compatible & (1u << 30))) return SequenceStatus::Unsupported;
            profile = 1;
        } else if (profile != 1 && profile != 2) return SequenceStatus::Unsupported;
        const auto source = r.read(2);
        if (!r.ok()) return SequenceStatus::Invalid;
        if (source == 1) return SequenceStatus::Unsupported; // interlaced only
        r.read(30); r.read(16);
        level = uint8_t(r.read(8));
        uint32_t flags[6] = {};
        for (unsigned i = 0; i < layers; ++i) flags[i] = r.read(2);
        if (layers) r.read(2 * (8 - layers));
        for (unsigned i = 0; i < layers; ++i) {
            if (flags[i] & 2) { r.read(32); r.read(32); r.read(24); }
            if (flags[i] & 1) r.read(8);
        }
        const auto spsId = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (spsId > 15) return SequenceStatus::Invalid;
        const auto chromaFormat = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (chromaFormat != 1) return SequenceStatus::Unsupported;
        const uint32_t w = r.ue(), h = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        const auto cropStatus = crop(r, w, h);
        if (cropStatus != SequenceStatus::Ok) return cropStatus;
        const auto luma = r.ue(), chroma = r.ue();
        if (!r.ok()) return SequenceStatus::Invalid;
        if (chroma != luma || (luma && (profile != 2 || luma != 2))) return SequenceStatus::Unsupported;
        depth = uint8_t(8 + luma);
        return SequenceStatus::Ok;
    }

    static SequenceStatus parseStatus(Codec codec, const Configuration &config, Sequence &out,
                                      uint32_t *spsProfile = nullptr) {
        if (spsProfile) *spsProfile = 0;
        const bool h = codec == Codec::HEVC;
        auto bytes = config.parameters;
        const auto len = config.lengthBytes;
        if ((!h && codec != Codec::AVC) || !bytes.data || !bytes.size || bytes.size > 4096 ||
            (len != 1 && len != 2 && len != 4)) return SequenceStatus::Invalid;
        Sequence seq{};
        bool haveSps = false, havePps = false, haveVps = !h;
        while (bytes.size) {
            if (bytes.size < len) return SequenceStatus::Invalid;
            uint32_t size = 0;
            for (unsigned i = 0; i < len; ++i) size = (size << 8) | bytes.data[i];
            bytes.data += len;
            bytes.size -= len;
            const unsigned header = h ? 2 : 1;
            if (size <= header || size > bytes.size || (bytes.data[0] & 0x80)) return SequenceStatus::Invalid;
            if (h && ((bytes.data[0] & 1) || bytes.data[1] != 1)) return SequenceStatus::Invalid;
            const unsigned type = h ? (bytes.data[0] >> 1) : (bytes.data[0] & 31);
            if (type == (h ? 33u : 7u)) {
                SequenceBits r(bytes.data + header, size - header);
                if (haveSps) return SequenceStatus::Invalid;
                const auto status = h ? seq.hevc(r) : seq.avc(r);
                if (spsProfile) *spsProfile = seq.profile;
                if (status != SequenceStatus::Ok) return status;
                haveSps = true;
            } else if (type == (h ? 34u : 8u)) havePps = true;
            else if (h && type == 32) haveVps = true;
            else if (type != (h ? 39u : 6u)) return SequenceStatus::Invalid;
            bytes.data += size;
            bytes.size -= size;
        }
        if (!haveSps || !havePps || !haveVps || seq.width != config.width ||
            ((seq.height + 15u) & ~15u) != config.codedHeight) return SequenceStatus::Invalid;
        out = seq;
        return SequenceStatus::Ok;
    }

    static bool parse(Codec codec, const Configuration &config, Sequence &out) {
        return parseStatus(codec, config, out) == SequenceStatus::Ok;
    }
};
}
