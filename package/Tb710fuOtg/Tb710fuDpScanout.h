/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * TB710FU (SM8650) DPU 10.0 INTF_0 -> mdss_dp0 mirror scanout pipeline.
 *
 * Uses strictly non-overlapping DPU blocks from the internal dual-DSI panel:
 *   Internal panel: CTL_0 (0x15000), LM_0/1 (0x44000/0x45000), PP_0/1 (0x69000/0x6a000),
 *                   INTF_1/2 (0x35000/0x36000), SSPP_VIG0/DMA0 (0x4000/0x24000).
 *   External DP0:   CTL_2 (0x17000), LM_2 (0x46000), PP_2 (0x6b000),
 *                   INTF_0 (0x34000), SSPP_DMA2 (0x28000).
 *
 * Reads the live console framebuffer from PE_current_console(&video) and mirrors
 * it (centered/cropped if monitor resolution differs from 3200x2000) to INTF_0.
 */
#pragma once

#include <pexpert/pexpert.h>

namespace DpScanout {

constexpr uint64_t kDpuBase  = 0x0ae01000ULL;
constexpr uint32_t kDpuBytes = 0x8f000u;

/* Non-overlapping SM8650 DPU 10.0 block offsets (from dpu_10_0_sm8650.h) */
constexpr uint32_t kSsppVig0  = 0x04000u;
constexpr uint32_t kSsppDma0  = 0x24000u;
constexpr uint32_t kSsppDma2  = 0x28000u;
constexpr uint32_t kCtl0      = 0x15000u;
constexpr uint32_t kCtl2      = 0x17000u;
constexpr uint32_t kIntf0     = 0x34000u;
constexpr uint32_t kLm0       = 0x44000u;
constexpr uint32_t kLm2       = 0x46000u;

/* SSPP registers */
constexpr uint32_t kSsppSrcSize      = 0x000u;
constexpr uint32_t kSsppSrcImgSize   = 0x004u;
constexpr uint32_t kSsppSrcXy        = 0x008u;
constexpr uint32_t kSsppOutSize      = 0x00cu;
constexpr uint32_t kSsppOutXy        = 0x010u;
constexpr uint32_t kSsppSrc0Addr     = 0x014u;
constexpr uint32_t kSsppSrcYstride0  = 0x024u;
constexpr uint32_t kSsppSrcFormat    = 0x030u;
constexpr uint32_t kSsppUnpackPat    = 0x034u;
constexpr uint32_t kSsppSrcOpMode    = 0x038u;

/* Layer Mixer registers */
constexpr uint32_t kLmOpMode         = 0x000u;
constexpr uint32_t kLmOutSize        = 0x004u;
constexpr uint32_t kLmBorderColor0   = 0x008u;
constexpr uint32_t kLmBorderColor1   = 0x010u;
constexpr uint32_t kLmBlend0Op       = 0x020u;
constexpr uint32_t kLmBlend0ConstAlp = 0x024u;

/* CTL registers (DPU 5.0+ ACTIVE_CFG layout) */
constexpr uint32_t kCtlLayer2        = 0x008u;
constexpr uint32_t kCtlTop           = 0x010u;
constexpr uint32_t kCtlFlush         = 0x018u;
constexpr uint32_t kCtlStart         = 0x01cu;
constexpr uint32_t kCtlLayer2Ext     = 0x048u;
constexpr uint32_t kCtlLayer2Ext2    = 0x078u;
constexpr uint32_t kCtlLayer2Ext3    = 0x0a8u;
constexpr uint32_t kCtlFetchPipeAct  = 0x0e0u;
constexpr uint32_t kCtlIntfActive    = 0x0f4u;
constexpr uint32_t kCtlIntfFlush     = 0x110u;

/* INTF_0 registers */
constexpr uint32_t kIntfTimingEn     = 0x000u;
constexpr uint32_t kIntfHsyncCtl     = 0x008u;
constexpr uint32_t kIntfVsyncPerF0   = 0x00cu;
constexpr uint32_t kIntfVsyncPwF0    = 0x014u;
constexpr uint32_t kIntfDispVStartF0 = 0x01cu;
constexpr uint32_t kIntfDispVEndF0   = 0x024u;
constexpr uint32_t kIntfActVStartF0  = 0x02cu;
constexpr uint32_t kIntfActVEndF0    = 0x034u;
constexpr uint32_t kIntfDispHctl     = 0x03cu;
constexpr uint32_t kIntfActHctl      = 0x040u;
constexpr uint32_t kIntfBorderColor  = 0x048u;
constexpr uint32_t kIntfUnderflowClr = 0x04cu;
constexpr uint32_t kIntfPolarityCtl  = 0x050u;
constexpr uint32_t kIntfFrameCount   = 0x0acu;
constexpr uint32_t kIntfMux          = 0x250u;

struct State {
    MmioRegion dpu;
    bool mapped;
    bool active;
    uint32_t fbW;
    uint32_t fbH;
    uint32_t fbStride;
    uint64_t fbPhys;
    uint32_t outW;
    uint32_t outH;
    uint32_t srcFmt;
    uint32_t unpackPat;
};

static State gScanout = {};

static inline uint32_t rd(uint32_t off) { return gScanout.dpu.va[off / 4u]; }
static inline void wr(uint32_t off, uint32_t v) { gScanout.dpu.va[off / 4u] = v; barrier(); }

static bool ensureMapped() {
    if (gScanout.mapped) return true;
    if (!mapMmio(gScanout.dpu, kDpuBase, kDpuBytes)) return false;
    gScanout.mapped = true;
    return true;
}

static uint32_t frameCount() {
    if (!gScanout.mapped || !gScanout.active) return 0u;
    return rd(kIntf0 + kIntfFrameCount);
}

static void stop() {
    if (!gScanout.mapped) return;
    if (!gScanout.active) return;

    /* Disable INTF_0 timing engine first so DP0 stops receiving active pixels */
    wr(kIntf0 + kIntfTimingEn, 0u);
    /* Detach DMA2 from LM_2 and clear CTL_2 active masks */
    wr(kCtl2 + kCtlLayer2, 0u);
    wr(kCtl2 + kCtlLayer2Ext, 0u);
    wr(kCtl2 + kCtlLayer2Ext2, 0u);
    wr(kCtl2 + kCtlLayer2Ext3, 0u);
    wr(kCtl2 + kCtlFetchPipeAct, 0u);
    wr(kCtl2 + kCtlIntfActive, 0u);
    wr(kCtl2 + kCtlIntfFlush, 1u << 0);
    wr(kCtl2 + kCtlFlush, (1u << 13) | (1u << 8) | (1u << 17) | (1u << 31));
    IODelay(2000);
    gScanout.active = false;
}

static bool start(uint32_t hActive, uint32_t hBlank, uint32_t hFront, uint32_t hSync,
                  uint32_t vActive, uint32_t vBlank, uint32_t vFront, uint32_t vSync,
                  bool hSyncNeg, bool vSyncNeg) {
    if (hActive < 640u || vActive < 480u) return false;
    if (!ensureMapped()) return false;

    PE_Video video = {};
    if (PE_current_console(&video) != 0 || !video.v_baseAddr || !video.v_rowBytes ||
        !video.v_width || !video.v_height) {
        return false;
    }

    const uint32_t fbW = (uint32_t)video.v_width;
    const uint32_t fbH = (uint32_t)video.v_height;
    const uint32_t fbStride = (uint32_t)video.v_rowBytes;
    const uint64_t fbPhys = (uint64_t)video.v_baseAddr;

    /* Stop any previous INTF_0 timing before reprogramming */
    wr(kIntf0 + kIntfTimingEn, 0u);
    IODelay(1000);

    /* Inherit exact pixel format & unpack pattern from active internal pipe if valid */
    uint32_t srcFmt = rd(kSsppVig0 + kSsppSrcFormat);
    uint32_t unpackPat = rd(kSsppVig0 + kSsppUnpackPat);
    if (srcFmt == 0u) {
        srcFmt = rd(kSsppDma0 + kSsppSrcFormat);
        unpackPat = rd(kSsppDma0 + kSsppUnpackPat);
    }
    if (srcFmt == 0u) {
        srcFmt = 0x000237ffu;   /* BGRA8888 linear fallback */
        unpackPat = 0x03020100u;
    }

    /* Center-crop or center-letterbox without needing QSEED scaling */
    const uint32_t copyW = (fbW < hActive) ? fbW : hActive;
    const uint32_t copyH = (fbH < vActive) ? fbH : vActive;
    const uint32_t srcX = (fbW > copyW) ? ((fbW - copyW) / 2u) : 0u;
    const uint32_t srcY = (fbH > copyH) ? ((fbH - copyH) / 2u) : 0u;
    const uint32_t outX = (hActive > copyW) ? ((hActive - copyW) / 2u) : 0u;
    const uint32_t outY = (vActive > copyH) ? ((vActive - copyH) / 2u) : 0u;

    /* 1. Program SSPP_DMA2 */
    wr(kSsppDma2 + kSsppSrcSize, (copyH << 16) | copyW);
    wr(kSsppDma2 + kSsppSrcImgSize, (fbH << 16) | fbW);
    wr(kSsppDma2 + kSsppSrcXy, (srcY << 16) | srcX);
    wr(kSsppDma2 + kSsppOutSize, (copyH << 16) | copyW);
    wr(kSsppDma2 + kSsppOutXy, (outY << 16) | outX);
    wr(kSsppDma2 + kSsppSrc0Addr, (uint32_t)(fbPhys & 0xffffffffULL));
    wr(kSsppDma2 + kSsppSrcYstride0, fbStride);
    wr(kSsppDma2 + kSsppSrcFormat, srcFmt);
    wr(kSsppDma2 + kSsppUnpackPat, unpackPat);
    wr(kSsppDma2 + kSsppSrcOpMode, 0u);

    /* 2. Program LM_2 (copy blend0 op from active LM_0 if populated) */
    uint32_t blendOp = rd(kLm0 + kLmBlend0Op);
    uint32_t blendAlp = rd(kLm0 + kLmBlend0ConstAlp);
    if (blendOp == 0u) {
        blendOp = 0x00000100u; /* opaque FG const alpha */
        blendAlp = 0x00ff00ffu;
    }
    wr(kLm2 + kLmOpMode, 0u);
    wr(kLm2 + kLmOutSize, (vActive << 16) | hActive);
    wr(kLm2 + kLmBorderColor0, 0u);
    wr(kLm2 + kLmBorderColor1, 0u);
    wr(kLm2 + kLmBlend0Op, blendOp);
    wr(kLm2 + kLmBlend0ConstAlp, blendAlp);

    /* 3. Program INTF_0 timing engine (connected to PINGPONG_2 via INTF_MUX=2) */
    const uint32_t hTotal = hActive + hBlank;
    const uint32_t vTotal = vActive + vBlank;
    const uint32_t hBack = (hBlank > hFront + hSync) ? (hBlank - hFront - hSync) : 16u;
    const uint32_t vBack = (vBlank > vFront + vSync) ? (vBlank - vFront - vSync) : 4u;
    const uint32_t hStart = hSync + hBack;
    const uint32_t vStart = vSync + vBack;

    wr(kIntf0 + kIntfMux, 2u); /* PP_2 -> INTF_0 */
    wr(kIntf0 + kIntfHsyncCtl, (hTotal << 16) | hSync);
    wr(kIntf0 + kIntfVsyncPerF0, vTotal * hTotal);
    wr(kIntf0 + kIntfVsyncPwF0, vSync * hTotal);
    wr(kIntf0 + kIntfDispVStartF0, vStart * hTotal);
    wr(kIntf0 + kIntfDispVEndF0, (vStart + vActive) * hTotal - 1u);
    wr(kIntf0 + kIntfActVStartF0, 0u);
    wr(kIntf0 + kIntfActVEndF0, 0u);
    wr(kIntf0 + kIntfDispHctl, ((hStart + hActive - 1u) << 16) | hStart);
    wr(kIntf0 + kIntfActHctl, 0u);
    wr(kIntf0 + kIntfBorderColor, 0u);
    wr(kIntf0 + kIntfUnderflowClr, 0u);
    wr(kIntf0 + kIntfPolarityCtl, (hSyncNeg ? 1u : 0u) | (vSyncNeg ? 2u : 0u));

    /* 4. Bind SSPP_DMA2 -> LM_2 (stage 0 = 2 << 15) + INTF_0 on CTL_2, flush & start */
    wr(kCtl2 + kCtlTop, 0u);
    wr(kCtl2 + kCtlLayer2, 2u << 15); /* DMA2 on STAGE_0 */
    wr(kCtl2 + kCtlLayer2Ext, 0u);
    wr(kCtl2 + kCtlLayer2Ext2, 0u);
    wr(kCtl2 + kCtlLayer2Ext3, 0u);
    wr(kCtl2 + kCtlFetchPipeAct, 1u << 2); /* DMA2 fetch pipe active */
    wr(kCtl2 + kCtlIntfActive, 1u << 0);   /* INTF_0 active */
    wr(kCtl2 + kCtlIntfFlush, 1u << 0);    /* INTF_0 flush */
    wr(kCtl2 + kCtlFlush, (1u << 13) | (1u << 8) | (1u << 17) | (1u << 31)); /* DMA2|LM2|CTL|INTF */
    wr(kCtl2 + kCtlStart, 1u);

    /* 5. Enable INTF_0 timing engine */
    wr(kIntf0 + kIntfTimingEn, 1u);

    gScanout.active = true;
    gScanout.fbW = fbW;
    gScanout.fbH = fbH;
    gScanout.fbStride = fbStride;
    gScanout.fbPhys = fbPhys;
    gScanout.outW = hActive;
    gScanout.outH = vActive;
    gScanout.srcFmt = srcFmt;
    gScanout.unpackPat = unpackPat;

    printf("TB710FU DP Scanout: INTF_0 active %ux%u <- fb %ux%u (pa=0x%llx fmt=0x%08x)\n",
           hActive, vActive, fbW, fbH, (unsigned long long)fbPhys, srcFmt);
    return true;
}

} // namespace DpScanout
