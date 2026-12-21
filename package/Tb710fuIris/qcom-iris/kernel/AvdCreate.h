// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AvdWire.h"

namespace avd26 {
// 26C5035r arm64e. Both clear decoder factories must reach an actual
// allocation, not merely a named case which logs and returns nullptr.
// These are parser ABI identifiers, not a hardware detection mechanism.
constexpr bool parserAvailable(uint32_t type) {
    switch (type) {
        case 0x1a: case 0x12d: case 0x134: case 0x13c:
        case 0x190: case 0x191: case 0x192: case 0x194:
        case 0x1a0: case 0x1a1: case 0x1a8: case 0x1b0:
        case 0x1b1: case 0x1b8: case 0x1c0: case 0x1c8:
            return true;
        default: return false;
    }
}

// Output for the clear, single-view user-parser path only. The plug-in
// fills its own sequence properties after the IOConnect call. Do not
// populate them from a guess about an Apple device.
struct UserParserProfile {
    uint32_t deviceType, parameter22, deviceCount, property10;
    uint64_t maxInstructionEntryBytes;

    bool valid() const {
        if (!parserAvailable(deviceType) || !deviceCount || parameter22 || property10 > 1) return false;
        // Only Viola has a single FIFO size in this collection.
        return maxInstructionEntryBytes == (deviceType == 0x1a ? 0x100000u : 0x800000u);
    }
    // AVC and HEVC in 26C5035r use the large FIFO only above 2024
    // complete groups of 4096 coded pixels and only if available.
    uint64_t entryBytes(uint32_t width, uint32_t codedHeight) const {
        return (uint64_t(width) * codedHeight >> 12) > 2024 ? maxInstructionEntryBytes : 0x100000;
    }
};

struct CreateStorage {
    static constexpr unsigned slotSize = 0xe50, slots = 16;
    static constexpr unsigned ringSize = slots * slotSize, auxiliarySize = 252, controlSize = 60;
    uint64_t ringAddress, auxiliaryAddress, controlAddress;

    bool encode(const UserParserProfile &profile, Bytes request, uint8_t *reply, unsigned size,
                uint8_t *control, unsigned capacity) const {
        if (!request.matches(Method::Create) || !reply || size != shape(Method::Create).outputBytes ||
            !control || capacity < controlSize || !profile.valid() ||
            !ringAddress || !auxiliaryAddress || !controlAddress ||
            ringAddress == auxiliaryAddress || ringAddress == controlAddress ||
            controlAddress == auxiliaryAddress) return false;
        const auto *in = request.data;
        const uint32_t codec = word(in + 0x15c);
        if ((codec != 1 && codec != 2) || word(in + 0x11c) != 6 ||
            !word(in) || !word(in + 4)) return false;
        __builtin_memset(reply, 0, size);
        __builtin_memset(control, 0, controlSize);
        auto store = [reply](unsigned offset, auto value) {
            __builtin_memcpy(reply + offset, &value, sizeof value);
        };
        store(0x10, ringAddress);
        store(0x18, auxiliaryAddress);
        store(0x28, controlAddress);
        store(0x38, profile.entryBytes(word(in), word(in + 4)));
        store(0x40, profile.deviceType);
        store(0x44, profile.parameter22);
        store(0xb4, profile.deviceCount);
        store(0xb8, profile.property10);
        control[0] = uint8_t(codec);
        control[1] = in[0x11c];
        control[2] = 1;
        control[3] = in[0x1e];
        __builtin_memcpy(control + 4, in, 8);
        control[16] = in[0x13d] & 1;
        control[17] = word(in + 0x128) != 0;
        return true;
    }
};
}
