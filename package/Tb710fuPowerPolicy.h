// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// Values are the macOS LowPowerMode preference (pmset powermode).
namespace TbPower {
enum Mode : int { Balanced = 0, Saver = 1, Performance = 2 };

struct Policy {
    unsigned cpuFloorKHz[4]; // EPSS domains, not logical CPU numbers
    unsigned l3FloorKHz;
    unsigned gpuFloor;
    unsigned interactionMs;
    unsigned idleGpuMs;
    unsigned idleCpuMs;
};

constexpr Policy policies[] = {
    {{1459200, 1920000, 2169600, 1920000}, 1344000, 6, 300, 16, 16},
    {{ 998400, 1344000, 1555200, 1344000},  960000, 4, 120, 40, 16},
    {{1459200, 2112000, 2419200, 2112000}, 1536000, 7, 400,  8,  8},
};
constexpr unsigned saverCapKHz[] = {1689600, 2112000, 2419200, 2112000};

constexpr bool valid(int mode) { return mode >= Balanced && mode <= Performance; }

// Only the leading edge of a confirmed interaction can start a warm-up.
// A continuous animation must not keep the performance floor indefinitely.
struct FrameStartup {
    uint64_t remainingNs;
    bool active;

    bool update(int mode, bool screenOn, bool interacting, uint64_t elapsedNs) {
        if (!screenOn || mode != Balanced) {
            remainingNs = 0;
            active = false;
            return false;
        }
        remainingNs = elapsedNs >= remainingNs ? 0 : remainingNs - elapsedNs;
        if (interacting && !active && !remainingNs)
            remainingNs = policies[Performance].interactionMs * 1000000ull;
        active = interacting;
        return remainingNs != 0;
    }
};

// Newest first. Consume each burst once so steady traffic keeps the same
// renewal cadence. Ages include polls where the fence query was unavailable.
struct SubmitWindow {
    uint64_t ageNs[3];
    unsigned count;

    void reset() { count = 0; }

    bool update(uint64_t elapsedNs, uint32_t delta) {
        constexpr uint64_t window = 250000000ull;
        for (unsigned i = 0; i < count; ) {
            if (elapsedNs >= window || elapsedNs >= window - ageNs[i]) {
                ageNs[i] = ageNs[count - 1];
                --count;
            } else {
                ageNs[i] += elapsedNs;
                ++i;
            }
        }
        if (!delta) return false;
        // Two submissions in one poll (or two within 12 ms) mean >80 fps. A
        // single 60 Hz compositor frame must not pin the CPU at the frame floor
        // for the rest of the session (SpringBoard submits at 60 Hz forever).
        if (delta >= 2u || (count && ageNs[0] <= 12000000ull)) {
            count = 0;
            return true;
        }
        if (count < 3u) ++count;
        for (unsigned i = count; i > 1u; --i) ageNs[i - 1] = ageNs[i - 2];
        ageNs[0] = 0;
        return false;
    }
};

// Count consecutive busy samples in the same performance domain. A short
// migrating background task must not unlock maximum L3 / DDR bandwidth.
struct SustainedLoad {
    unsigned ticks[4];
    bool update(const uint64_t busy[4]) {
        bool hot = false;
        for (unsigned d = 1; d < 4; ++d) {
            if (busy[d] < 800) ticks[d] = 0;
            else if (ticks[d] < 6) ++ticks[d];
            hot |= ticks[d] == 6;
        }
        return hot;
    }
};
} // namespace TbPower

extern "C" int tb710fu_power_mode(void);
extern "C" void tb710fu_interaction_started(uint64_t now);
extern "C" void tb710fu_governor_wait(unsigned ms, uint64_t lastSample);
