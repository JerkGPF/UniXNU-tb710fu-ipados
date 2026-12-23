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

// SM8650Q-AB fuses off 2 of 8 physical cores per unit (binning varies per device).
// Map physical MPIDR Aff1 ((mpidr >> 8) & 0xff) to the SM8650 EPSS domain:
//   0x000, 0x100 -> domain 0 (0x17d91000, A520 E-cores, hw slots=2)
//   0x200..0x400 -> domain 3 (0x17d94000, A720-high,    hw slots=3)
//   0x500, 0x600 -> domain 1 (0x17d92000, A720-low,     hw slots=2)
//   0x700        -> domain 2 (0x17d93000, Cortex-X4,    hw slots=1)
constexpr int sm8650DomainForMpidr(uint32_t mpidr) {
    const unsigned core = (mpidr >> 8) & 0xffu;
    if (core <= 1u) return 0;
    if (core <= 4u) return 3;
    if (core <= 6u) return 1;
    if (core == 7u) return 2;
    return -1;
}

// Battery/power-mode-aware CPU + GPU thermal envelopes (deci-degrees Celsius).
// Hard emergency cutoff (93.5 C, 1.5 C below 95 C silicon trip) is invariant.
struct ThermalPolicy {
    int gpuSoftTemp;     // start smooth GPU taper
    int gpuCoolTemp;     // enter GPU cooling cap
    int gpuResumeTemp;   // exit GPU cooling hysteresis
    int gpuHardCoolTemp; // emergency 231 MHz GPU floor
    unsigned gpuSoftFloor; // minimum OPP level during soft taper
    unsigned gpuCoolCap;   // maximum OPP level while cooling
    int cpuWarmTemp;     // apply kWarmCapKHz on CPU domains
    int cpuHotTemp;      // apply kHotCapKHz on CPU domains
};

constexpr ThermalPolicy thermalPolicies[] = {
    // Balanced (0): moderate envelope, matches conservative 84/91/86 C profile
    {840, 910, 860, 935, 6u, 4u, 880, 920},
    // Saver (1): cooler envelope for lower skin temp & battery preservation
    {780, 860, 810, 935, 4u, 3u, 820, 870},
    // Performance (2): sustained high-FPS gaming envelope (verified pl287 MCPE)
    {850, 925, 885, 935, 6u, 5u, 890, 930},
};

constexpr const ThermalPolicy &thermalPolicy(int mode) {
    return thermalPolicies[valid(mode) ? mode : Balanced];
}

constexpr unsigned cpuQuietPm = 250, cpuTopPm = 720, cpuQuietFastTicks = 16;

// GPU DCVS publishes the sample separately from the last known temperature.
// Invalid readings must revoke the extra vote without clearing existing caps.
struct CpuPeerThermal {
    uint64_t sampleMach;

    void update(uint64_t now, bool sampled, bool valid, bool cooling) {
        if (sampled || !valid || cooling)
            __atomic_store_n(&sampleMach, valid && !cooling ? now : 0ull, __ATOMIC_RELEASE);
    }
    bool ready(uint64_t now, uint64_t maxAge) const {
        const uint64_t sample = __atomic_load_n(&sampleMach, __ATOMIC_ACQUIRE);
        return sample && now >= sample && now - sample <= maxAge;
    }
};

// A new worker can occupy only part of its first sample while another
// performance domain is already saturated. Borrow the interaction floor for
// that edge only. A domain below cpuTopPm cannot itself be the >=800 pm peer.
struct CpuDomainActivity {
    unsigned quietTicks;

    unsigned update(int mode, unsigned domain, uint64_t busyPm, bool hotDomain,
                    bool screenOn, bool cooling) {
        const bool wasQuiet = quietTicks >= cpuQuietFastTicks;
        if (busyPm < cpuQuietPm) {
            if (!wasQuiet) ++quietTicks;
            return 0;
        }
        quietTicks = 0;
        if (!wasQuiet || !domain || !hotDomain || !screenOn || cooling ||
            mode == Saver || busyPm >= cpuTopPm) return 0;
        return policies[mode].cpuFloorKHz[domain];
    }
};

struct GpuTiming {
    unsigned idleFloor;
    uint64_t touchNs, displayWaitNs, highRateNs, fenceNs;
    uint64_t idlePollNs, downshiftNs, idleNs;
};

// Extended holds and the 366 MHz idle vote are opt-in while the panel is lit.
constexpr GpuTiming gpuTiming(int mode, bool screenOn, bool extended, bool cooling) {
    constexpr uint64_t ms = 1000000ull;
    if (mode == Performance && screenOn && extended && !cooling) {
        return {3u, 500 * ms, 250 * ms, 350 * ms, 350 * ms, 450 * ms, 250 * ms, 450 * ms};
    }
    return {1u, (mode == Saver ? 100 : 200) * ms, 180 * ms, (mode == Saver ? 100 : 220) * ms,
            150 * ms, 400 * ms, 120 * ms, 180 * ms};
}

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
        for (unsigned i = 0; i < count; ++i) {
            if (elapsedNs >= window - ageNs[i]) {
                count = i;
                break;
            }
            ageNs[i] += elapsedNs;
        }
        if (!delta) return false;
        if (delta >= 2 || count == 3 || (count && ageNs[0] <= 24000000ull)) {
            reset();
            return true;
        }
        for (unsigned i = count; i; --i) ageNs[i] = ageNs[i - 1];
        ageNs[0] = 0;
        ++count;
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
extern "C" bool tb710fu_a750_cpu_peer_ready(uint64_t now, uint64_t maxAge);
extern "C" void tb710fu_interaction_started(uint64_t now);
extern "C" void tb710fu_governor_wait(unsigned ms, uint64_t lastSample);
