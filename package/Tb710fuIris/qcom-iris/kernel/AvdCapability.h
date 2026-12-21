// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdCreate.h"
#include "AvdReplay.h"

namespace avd26 {
// 26C5035r user parser configuration, independent of the Iris silicon
// revision. Mode 6, one decoder device, one fixed 1 MiB instruction size.
// The Iris backend consumes the compressed sample, never VP instructions.
constexpr UserParserProfile irisParser{0x1a, 0, 1, 0, 0x100000};

struct Capability {
    Codec codec;
    uint32_t profile, level;
    bool accepts(Codec format, uint32_t id, unsigned bits, unsigned signalLevel) const {
        return codec == format && profile == id && signalLevel && signalLevel <= level &&
               (bits == 8 || (format == Codec::HEVC && id == 2 && bits == 10));
    }
};

// Limit the experiment to the levels covered by the 1080p AVC and
// 2160p HEVC clips. A profile ID alone never enables another codec.
constexpr Capability capabilities[] = {
    {Codec::AVC, 66, 40}, {Codec::AVC, 77, 40}, {Codec::AVC, 100, 40},
    {Codec::HEVC, 1, 150}, {Codec::HEVC, 2, 150}
};
inline bool canDecode(Codec codec, uint32_t id, unsigned bits, unsigned level,
                      uint32_t width, uint32_t height) {
    if (width < 96 || height < 96 || width > 4096 || height > 4096) return false;
    const uint64_t area = uint64_t((width + 15) & ~15u) * ((height + 15) & ~15u);
    if (area > (codec == Codec::AVC ? 8192ull * 256 : 8912896ull)) return false;
    for (const auto &cap : capabilities)
        if (cap.accepts(codec, id, bits, level)) return true;
    return false;
}
}
