/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * TB710FU (SM8650) USB-C DisplayPort Alt-Mode controller driver (mdss_dp0 @ 0x0af54000).
 * Stage 1-3: PMIC GLINK AltMode reception -> QMP Combo DP PHY + DISP_CC DPTX0 clocks ->
 * MDSS DP0 AUX (DPCD + EDID) -> Link Training (CR + EQ) -> Mainlink Timing + Hardware BIST.
 */
#pragma once

#include "Tb710fuDpPhy.h"
#include "Tb710fuDpScanout.h"

namespace DpCtrl {

constexpr uint64_t kDpBase = 0x0af54000ULL;
constexpr uint32_t kDpBytes = 0x4000u;

/* Sub-block offsets within 0x0af54000 */
constexpr uint32_t kAhb = 0x0000u;
constexpr uint32_t kAux = 0x0200u;
constexpr uint32_t kLink = 0x1000u;
constexpr uint32_t kP0 = 0x2000u;

/* AHB registers */
constexpr uint32_t kRegHwVersion = 0x00u;
constexpr uint32_t kRegSwReset = 0x10u;
constexpr uint32_t kRegPhyCtrl = 0x14u;
constexpr uint32_t kRegClkCtrl = 0x18u;
constexpr uint32_t kRegIntrStatus = 0x20u;
constexpr uint32_t kRegIntrStatus2 = 0x24u;

/* AUX registers (relative to kAux) */
constexpr uint32_t kRegAuxCtrl = 0x30u;
constexpr uint32_t kRegAuxData = 0x34u;
constexpr uint32_t kRegAuxTransCtrl = 0x38u;
constexpr uint32_t kRegTimeoutCount = 0x3cu;
constexpr uint32_t kRegAuxLimits = 0x40u;
constexpr uint32_t kRegAuxPhyIntClr = 0x4cu;
constexpr uint32_t kRegAuxPhyIntSt = 0xbcu;

/* Link registers (relative to kLink) */
constexpr uint32_t kRegMainlinkCtrl = 0x00u;
constexpr uint32_t kRegStateCtrl = 0x04u;
constexpr uint32_t kRegConfigCtrl = 0x08u;
constexpr uint32_t kRegSwMvid = 0x10u;
constexpr uint32_t kRegSwNvid = 0x18u;
constexpr uint32_t kRegTotalHorVer = 0x1cu;
constexpr uint32_t kRegStartHorVer = 0x20u;
constexpr uint32_t kRegSyncWidthPol = 0x24u;
constexpr uint32_t kRegActiveHorVer = 0x28u;
constexpr uint32_t kRegMisc1Misc0 = 0x2cu;
constexpr uint32_t kRegValidBoundary = 0x30u;
constexpr uint32_t kRegValidBoundary2 = 0x34u;
constexpr uint32_t kRegLaneMapping = 0x38u;
constexpr uint32_t kRegMainlinkReady = 0x40u;
constexpr uint32_t kRegTu = 0x4cu;

/* P0 stream registers (relative to kP0) */
constexpr uint32_t kRegBistEnable = 0x00u;
constexpr uint32_t kRegTimingEngineEn = 0x10u;
constexpr uint32_t kRegIntfConfig = 0x14u;
constexpr uint32_t kRegIntfHsyncCtl = 0x18u;
constexpr uint32_t kRegIntfVsyncPerF0 = 0x1cu;
constexpr uint32_t kRegIntfVsyncPwF0 = 0x24u;
constexpr uint32_t kRegIntfDispVStartF0 = 0x2cu;
constexpr uint32_t kRegIntfDispVEndF0 = 0x34u;
constexpr uint32_t kRegIntfActVStartF0 = 0x3cu;
constexpr uint32_t kRegIntfActVEndF0 = 0x44u;
constexpr uint32_t kRegIntfDispHctl = 0x4cu;
constexpr uint32_t kRegIntfActHctl = 0x50u;
constexpr uint32_t kRegIntfPolCtl = 0x58u;
constexpr uint32_t kRegTpgMainCtrl = 0x60u;
constexpr uint32_t kRegTpgVideoCfg = 0x64u;

/* INTR_STATUS bits */
constexpr uint32_t kIntrAuxDone = 1u << 3;
constexpr uint32_t kIntrWrongAddr = 1u << 6;
constexpr uint32_t kIntrTimeout = 1u << 9;
constexpr uint32_t kIntrNackDefer = 1u << 12;
constexpr uint32_t kIntrWrongCnt = 1u << 15;
constexpr uint32_t kIntrI2cNack = 1u << 18;
constexpr uint32_t kIntrI2cDefer = 1u << 21;
constexpr uint32_t kIntrAuxErr = 1u << 27;
constexpr uint32_t kIntrAuxAll = kIntrAuxDone | kIntrWrongAddr | kIntrTimeout |
                                 kIntrNackDefer | kIntrWrongCnt | kIntrI2cNack |
                                 kIntrI2cDefer | kIntrAuxErr;

struct ModeTiming {
    uint32_t pclkKhz;
    uint32_t hActive, hBlank, hFront, hSync;
    uint32_t vActive, vBlank, vFront, vSync;
    uint32_t refreshHz;
    bool hSyncNeg, vSyncNeg;
    bool valid;
};

struct State {
    MmioRegion dp;
    IOLock *lock;
    bool started;
    bool mapped;
    bool workPending;
    bool retrainReq;
    bool bistWanted;
    bool bistActive;
    bool scanoutWanted;
    bool scanoutActive;

    /* AltMode state from PMIC GLINK */
    uint8_t port;
    uint8_t orientation; /* 0=normal, 1=reverse, 2=none */
    uint8_t muxCtrl;
    uint16_t svid;
    uint8_t pinAssignment;
    uint8_t hpdState;
    uint8_t hpdIrq;
    uint32_t altNotifyCount;

    /* Hardware & link state */
    uint32_t hwVersion;
    int stage; /* 0=idle, 1=aux, 2=dpcd, 3=edid, 4=trained, 5=video/bist, <0=error */
    int lastErr;
    uint8_t dpcd[16];
    uint8_t edid[128];
    bool edidValid;
    char monitorName[16];
    ModeTiming mode;
    uint32_t trainedRateMbps;
    uint32_t trainedLanes;
    uint8_t swingLvl;
    uint8_t preLvl;
};

static State gDp = {};
static struct sysctl_oid gDpStatusOid;
static struct sysctl_oid gDpBistOid;
static struct sysctl_oid gDpRetrainOid;
static struct sysctl_oid gDpScanoutOid;

static inline uint32_t rd(uint32_t off) { return gDp.dp.va[off / 4u]; }
static inline void wr(uint32_t off, uint32_t v) { gDp.dp.va[off / 4u] = v; barrier(); }

static void auxClearHwIrq() {
    (void)rd(kAux + kRegAuxPhyIntSt);
    wr(kAux + kRegAuxPhyIntClr, 0x1fu);
    wr(kAux + kRegAuxPhyIntClr, 0x9fu);
    wr(kAux + kRegAuxPhyIntClr, 0x00u);
    /* Ack any latched AUX bits in REG_DP_INTR_STATUS (ack bit is status bit << 1) */
    const uint32_t st = rd(kAhb + kRegIntrStatus) & kIntrAuxAll;
    if (st) wr(kAhb + kRegIntrStatus, st << 1);
}

static void auxResetAndEnable() {
    wr(kAux + kRegAuxCtrl, 0x02u);
    IODelay(1100);
    wr(kAux + kRegAuxCtrl, 0x00u);
    wr(kAux + kRegTimeoutCount, 0xffffu);
    wr(kAux + kRegAuxLimits, 0xffffu);
    wr(kAux + kRegAuxCtrl, 0x01u);
    auxClearHwIrq();
}

static int auxTransferOnce(bool native, bool isRead, uint32_t addr, uint8_t *buf, uint32_t size,
                           bool noSendAddr, bool noSendStop) {
    if (!gDp.mapped || size == 0u || size > 16u) return -22;
    uint8_t hdr[4];
    hdr[0] = (uint8_t)(((addr >> 16) & 0x0fu) | (isRead ? 0x10u : 0x00u));
    hdr[1] = (uint8_t)((addr >> 8) & 0xffu);
    hdr[2] = (uint8_t)(addr & 0xffu);
    hdr[3] = (uint8_t)((size - 1u) & 0xffu);

    const uint32_t txLen = isRead ? 0u : size;
    for (uint32_t i = 0; i < 4u + txLen; ++i) {
        const uint8_t b = (i < 4u) ? hdr[i] : buf[i - 4u];
        uint32_t reg = ((uint32_t)b << 8) & 0xff00u;
        if (i == 0u) reg |= 0x80000000u; /* INDEX_WRITE, index=0 */
        wr(kAux + kRegAuxData, reg);
    }

    wr(kAux + kRegAuxTransCtrl, 0u);
    auxClearHwIrq();

    uint32_t ctrl = 0x200u; /* GO */
    if (!native) {
        ctrl |= 0x100u; /* I2C */
        if (noSendAddr) ctrl |= 0x400u;
        if (noSendStop) ctrl |= 0x800u;
    }
    wr(kAux + kRegAuxTransCtrl, ctrl);

    uint32_t st = 0u;
    for (unsigned i = 0; i < 500u; ++i) {
        st = rd(kAhb + kRegIntrStatus) & kIntrAuxAll;
        if (st) break;
        IODelay(100);
    }
    wr(kAux + kRegAuxTransCtrl, ctrl & ~0x200u);
    if (st) wr(kAhb + kRegIntrStatus, st << 1);

    if (!st || (st & kIntrTimeout)) return -60;
    if (st & (kIntrAuxErr | kIntrWrongAddr | kIntrWrongCnt)) {
        auxClearHwIrq();
        return -5;
    }
    if (st & (kIntrNackDefer | kIntrI2cDefer)) return -11; /* retryable DEFER */
    if (st & kIntrI2cNack) return -6;
    if (!(st & kIntrAuxDone)) return -5;

    if (isRead) {
        wr(kAux + kRegAuxData, 0x80000001u); /* INDEX_WRITE | READ */
        (void)rd(kAux + kRegAuxData);        /* discard first dummy read */
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t d = rd(kAux + kRegAuxData);
            buf[i] = (uint8_t)((d >> 8) & 0xffu);
        }
    }
    return (int)size;
}

static int auxDpcdRead(uint32_t addr, uint8_t *buf, uint32_t size) {
    for (int retry = 0; retry < 7; ++retry) {
        const int rc = auxTransferOnce(true, true, addr, buf, size, false, false);
        if (rc >= 0) return rc;
        if (rc != -11 && rc != -60) return rc;
        IODelay(1000);
    }
    return -11;
}

static int auxDpcdWrite(uint32_t addr, const uint8_t *buf, uint32_t size) {
    uint8_t tmp[16];
    if (size > sizeof(tmp)) return -22;
    memcpy(tmp, buf, size);
    for (int retry = 0; retry < 7; ++retry) {
        const int rc = auxTransferOnce(true, false, addr, tmp, size, false, false);
        if (rc >= 0) return rc;
        if (rc != -11 && rc != -60) return rc;
        IODelay(1000);
    }
    return -11;
}

static bool readEdidBlock0(uint8_t out[128]) {
    uint8_t offset = 0u;
    int rc = -1;
    for (int retry = 0; retry < 7; ++retry) {
        rc = auxTransferOnce(false, false, 0x50u, &offset, 1u, false, true);
        if (rc >= 0) break;
        IODelay(1000);
    }
    if (rc < 0) return false;
    for (uint32_t pos = 0; pos < 128u; pos += 16u) {
        const bool last = (pos + 16u >= 128u);
        rc = -1;
        for (int retry = 0; retry < 7; ++retry) {
            rc = auxTransferOnce(false, true, 0x50u, out + pos, 16u, pos > 0u, !last);
            if (rc >= 0) break;
            IODelay(1000);
        }
        if (rc < 0) return false;
    }
    static constexpr uint8_t kHdr[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    if (memcmp(out, kHdr, 8) != 0) return false;
    uint8_t sum = 0;
    for (int i = 0; i < 128; ++i) sum = (uint8_t)(sum + out[i]);
    return sum == 0u;
}

static void parseEdid(const uint8_t e[128], ModeTiming &m, char nameOut[16]) {
    memset(&m, 0, sizeof(m));
    strlcpy(nameOut, "DP-Monitor", 16);

    /* Monitor name descriptor in bytes 54..125 */
    for (int off = 54; off <= 108; off += 18) {
        if (e[off] == 0 && e[off + 1] == 0 && e[off + 2] == 0 && e[off + 3] == 0xfc) {
            int j = 0;
            for (int k = 0; k < 13 && j < 15; ++k) {
                char c = (char)e[off + 5 + k];
                if (c == '\n' || c == '\r' || c == '\0') break;
                if (c >= 32 && c < 127) nameOut[j++] = c;
            }
            while (j > 0 && nameOut[j - 1] == ' ') --j;
            if (j > 0) nameOut[j] = '\0';
        }
    }

    /* First Detailed Timing Descriptor at byte 54 */
    const uint32_t pclk10k = (uint32_t)e[54] | ((uint32_t)e[55] << 8);
    if (pclk10k > 0u) {
        m.pclkKhz = pclk10k * 10u;
        m.hActive = (uint32_t)e[56] | (((uint32_t)e[58] & 0xf0u) << 4);
        m.hBlank = (uint32_t)e[57] | (((uint32_t)e[58] & 0x0fu) << 8);
        m.vActive = (uint32_t)e[59] | (((uint32_t)e[61] & 0xf0u) << 4);
        m.vBlank = (uint32_t)e[60] | (((uint32_t)e[61] & 0x0fu) << 8);
        m.hFront = (uint32_t)e[62] | (((uint32_t)e[65] & 0xc0u) << 2);
        m.hSync = (uint32_t)e[63] | (((uint32_t)e[65] & 0x30u) << 4);
        m.vFront = ((uint32_t)e[64] >> 4) | (((uint32_t)e[65] & 0x0cu) << 2);
        m.vSync = ((uint32_t)e[64] & 0x0fu) | (((uint32_t)e[65] & 0x03u) << 4);
        m.hSyncNeg = (e[71] & 0x02u) == 0u;
        m.vSyncNeg = (e[71] & 0x04u) == 0u;
        const uint64_t totalPx = (uint64_t)(m.hActive + m.hBlank) * (uint64_t)(m.vActive + m.vBlank);
        if (m.hActive >= 640u && m.vActive >= 480u && totalPx > 0u) {
            m.refreshHz = (uint32_t)(((uint64_t)m.pclkKhz * 1000ULL + totalPx / 2ULL) / totalPx);
            m.valid = true;
        }
    }
}

static bool crDone(const uint8_t st[6], uint32_t lanes) {
    for (uint32_t i = 0; i < lanes; ++i) {
        const uint8_t b = (st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu;
        if ((b & 0x01u) == 0u) return false;
    }
    return true;
}

static bool eqDone(const uint8_t st[6], uint32_t lanes) {
    if ((st[2] & 0x01u) == 0u) return false; /* INTERLANE_ALIGN_DONE */
    for (uint32_t i = 0; i < lanes; ++i) {
        const uint8_t b = (st[i / 2u] >> ((i & 1u) * 4u)) & 0x0fu;
        if ((b & 0x07u) != 0x07u) return false;
    }
    return true;
}

static void extractAdjust(const uint8_t st[6], uint32_t lanes, uint8_t &vOut, uint8_t &pOut) {
    uint8_t v = 0u, p = 0u;
    for (uint32_t i = 0; i < lanes; ++i) {
        const uint8_t adj = (st[4u + (i / 2u)] >> ((i & 1u) * 4u)) & 0x0fu;
        const uint8_t lv = adj & 0x03u;
        const uint8_t lp = (adj >> 2) & 0x03u;
        if (lv > v) v = lv;
        if (lp > p) p = lp;
    }
    if (v + p > 3u) p = (uint8_t)(3u - v);
    vOut = v;
    pOut = p;
}

static bool trainLink(uint32_t linkRateMbps, uint32_t lanes, bool reverse, bool enhanced, bool tps3) {
    if (!DpPhy::configureLink(linkRateMbps, lanes, reverse)) {
        gDp.lastErr = -101;
        return false;
    }

    /* Reset & enable DP mainlink controller */
    wr(kLink + kRegMainlinkCtrl, 0x02u);
    IODelay(1000);
    wr(kLink + kRegMainlinkCtrl, 0x00u);
    wr(kLink + kRegLaneMapping, 0xe4u); /* 0->0, 1->1, 2->2, 3->3 */

    uint32_t cfg = ((lanes - 1u) << 4) | (1u << 8); /* 8 bpc */
    if (enhanced) cfg |= 0x40u;
    wr(kLink + kRegConfigCtrl, cfg);
    wr(kLink + kRegMainlinkCtrl, 0x01u);

    /* Wake sink (SET_POWER = D0) */
    const uint8_t d0 = 0x01u;
    (void)auxDpcdWrite(0x00600u, &d0, 1u);
    IODelay(2000);

    /* Write LINK_BW_SET & LANE_COUNT_SET */
    uint8_t linkCfg[2];
    linkCfg[0] = (uint8_t)(linkRateMbps / 270u); /* 0x06=1.62, 0x0a=2.7, 0x14=5.4, 0x1e=8.1 */
    linkCfg[1] = (uint8_t)(lanes | (enhanced ? 0x80u : 0x00u));
    if (auxDpcdWrite(0x00100u, linkCfg, 2u) < 0) {
        gDp.lastErr = -102;
        return false;
    }

    /* Stage 1: Clock Recovery (TPS1) */
    wr(kLink + kRegStateCtrl, 0x01u); /* TPS1 */
    uint8_t v = 0u, p = 0u;
    uint8_t st[6] = {};
    bool okCr = false;
    for (int iter = 0; iter < 5; ++iter) {
        DpPhy::setSwingPre(linkRateMbps, v, p);
        uint8_t train[5];
        train[0] = 0x21u; /* SCRAMBLING_DISABLE | TPS1 */
        const uint8_t laneByte = (uint8_t)(v | (v == 3u ? 0x04u : 0u) | (p << 3) | (p == 3u ? 0x20u : 0u));
        for (uint32_t i = 0; i < lanes; ++i) train[1u + i] = laneByte;
        if (auxDpcdWrite(0x00102u, train, 1u + lanes) < 0) {
            gDp.lastErr = -103;
            return false;
        }
        IODelay(1000);
        if (auxDpcdRead(0x00202u, st, 6u) < 0) {
            gDp.lastErr = -104;
            return false;
        }
        if (crDone(st, lanes)) {
            okCr = true;
            break;
        }
        extractAdjust(st, lanes, v, p);
    }
    if (!okCr) {
        gDp.lastErr = -105;
        return false;
    }

    /* Stage 2: Channel Equalization (TPS2 or TPS3) */
    const uint32_t eqPatHw = (tps3 && linkRateMbps >= 5400u) ? 0x04u : 0x02u;
    const uint8_t eqPatDpcd = (tps3 && linkRateMbps >= 5400u) ? 0x23u : 0x22u;
    wr(kLink + kRegStateCtrl, eqPatHw);
    bool okEq = false;
    for (int iter = 0; iter < 6; ++iter) {
        DpPhy::setSwingPre(linkRateMbps, v, p);
        uint8_t train[5];
        train[0] = eqPatDpcd;
        const uint8_t laneByte = (uint8_t)(v | (v == 3u ? 0x04u : 0u) | (p << 3) | (p == 3u ? 0x20u : 0u));
        for (uint32_t i = 0; i < lanes; ++i) train[1u + i] = laneByte;
        if (auxDpcdWrite(0x00102u, train, 1u + lanes) < 0) {
            gDp.lastErr = -106;
            return false;
        }
        IODelay(4000);
        if (auxDpcdRead(0x00202u, st, 6u) < 0) {
            gDp.lastErr = -107;
            return false;
        }
        if (!crDone(st, lanes)) {
            gDp.lastErr = -108;
            return false;
        }
        if (eqDone(st, lanes)) {
            okEq = true;
            break;
        }
        extractAdjust(st, lanes, v, p);
    }
    if (!okEq) {
        gDp.lastErr = -109;
        return false;
    }

    /* End training: send normal idle / video mode */
    const uint8_t patOff = 0x00u;
    (void)auxDpcdWrite(0x00102u, &patOff, 1u);
    wr(kLink + kRegStateCtrl, 0x00u);
    wr(kLink + kRegStateCtrl, 0x100u); /* PUSH_IDLE */

    gDp.trainedRateMbps = linkRateMbps;
    gDp.trainedLanes = lanes;
    gDp.swingLvl = v;
    gDp.preLvl = p;
    return true;
}

static bool configureVideoOutput(const ModeTiming &m, bool enableBist, bool enableScanout) {
    if (!m.valid || gDp.trainedRateMbps == 0u || gDp.trainedLanes == 0u) return false;
    if (!DpPhy::configurePixelClock(m.pclkKhz, gDp.trainedRateMbps)) {
        gDp.lastErr = -120;
        return false;
    }

    const uint32_t hTotal = m.hActive + m.hBlank;
    const uint32_t vTotal = m.vActive + m.vBlank;
    const uint32_t hBack = (m.hBlank > m.hFront + m.hSync) ? (m.hBlank - m.hFront - m.hSync) : 16u;
    const uint32_t vBack = (m.vBlank > m.vFront + m.vSync) ? (m.vBlank - m.vFront - m.vSync) : 4u;
    const uint32_t hStart = m.hSync + hBack;
    const uint32_t vStart = m.vSync + vBack;

    /* Program DP link MSA timing registers */
    wr(kLink + kRegTotalHorVer, hTotal | (vTotal << 16));
    wr(kLink + kRegStartHorVer, hStart | (vStart << 16));
    const uint32_t pol = (m.hSyncNeg ? 0x8000u : 0u) | (m.vSyncNeg ? 0x80000000u : 0u);
    wr(kLink + kRegSyncWidthPol, m.hSync | (m.vSync << 16) | pol);
    wr(kLink + kRegActiveHorVer, m.hActive | (m.vActive << 16));
    wr(kLink + kRegMisc1Misc0, (1u << 5) | 0x01u); /* 8bpc RGB synchronous clock */

    /* Software MVID / NVID (NVID = 0x8000, MVID = pclk * 0x8000 / lclk) */
    const uint32_t lclkKhz = gDp.trainedRateMbps * 100u; /* symbol rate in kHz (Mbps * 1000 / 10) */
    const uint32_t nvid = 0x8000u;
    const uint32_t mvid = (uint32_t)(((uint64_t)m.pclkKhz * (uint64_t)nvid) / (uint64_t)lclkKhz);
    wr(kLink + kRegSwMvid, mvid);
    wr(kLink + kRegSwNvid, nvid);

    /* Transfer Unit (TU = 64) & valid boundary */
    const uint64_t bpp = 24ULL;
    uint32_t validSym = (uint32_t)(((uint64_t)m.pclkKhz * bpp * 64ULL) /
                                   ((uint64_t)lclkKhz * 8ULL * (uint64_t)gDp.trainedLanes));
    if (validSym < 1u) validSym = 1u;
    if (validSym > 63u) validSym = 63u;
    wr(kLink + kRegTu, 64u);
    wr(kLink + kRegValidBoundary, validSym | (validSym << 16));
    wr(kLink + kRegValidBoundary2, 0u);

    /* Reset P0 TPG/BIST before switching output mode */
    wr(kP0 + kRegTimingEngineEn, 0u);
    wr(kP0 + kRegTpgMainCtrl, 0u);
    wr(kP0 + kRegBistEnable, 0u);

    if (enableBist) {
        DpScanout::stop();
        gDp.scanoutActive = false;
        wr(kP0 + kRegIntfHsyncCtl, (hTotal << 16) | m.hSync);
        wr(kP0 + kRegIntfVsyncPerF0, vTotal * hTotal);
        wr(kP0 + kRegIntfVsyncPwF0, m.vSync * hTotal);
        wr(kP0 + kRegIntfDispVStartF0, vStart * hTotal);
        wr(kP0 + kRegIntfDispVEndF0, (vStart + m.vActive) * hTotal - 1u);
        wr(kP0 + kRegIntfActVStartF0, 0u);
        wr(kP0 + kRegIntfActVEndF0, 0u);
        wr(kP0 + kRegIntfDispHctl, ((hStart + m.hActive - 1u) << 16) | hStart);
        wr(kP0 + kRegIntfActHctl, 0u);
        wr(kP0 + kRegIntfPolCtl, (m.hSyncNeg ? 1u : 0u) | (m.vSyncNeg ? 2u : 0u));
        wr(kP0 + kRegIntfConfig, 0u);
        wr(kP0 + kRegTpgVideoCfg, 0x05u); /* BPP_8BIT | RGB */
        wr(kP0 + kRegBistEnable, 0x01u);
        wr(kP0 + kRegTimingEngineEn, 0x01u);
        wr(kP0 + kRegTpgMainCtrl, 0x100u); /* CHECKERED_RECT_PATTERN */
        wr(kLink + kRegStateCtrl, 0x80u);  /* SEND_VIDEO */
        gDp.bistActive = true;
        gDp.stage = 5;
    } else if (enableScanout) {
        gDp.bistActive = false;
        if (DpScanout::start(m.hActive, m.hBlank, m.hFront, m.hSync,
                             m.vActive, m.vBlank, m.vFront, m.vSync,
                             m.hSyncNeg, m.vSyncNeg)) {
            wr(kLink + kRegStateCtrl, 0x80u); /* SEND_VIDEO from DPU INTF_0 */
            gDp.scanoutActive = true;
            gDp.stage = 5;
        } else {
            wr(kLink + kRegStateCtrl, 0x100u); /* PUSH_IDLE */
            gDp.scanoutActive = false;
            gDp.stage = 4;
            gDp.lastErr = -121;
            return false;
        }
    } else {
        DpScanout::stop();
        wr(kLink + kRegStateCtrl, 0x100u); /* PUSH_IDLE */
        gDp.bistActive = false;
        gDp.scanoutActive = false;
        gDp.stage = 4;
    }
    return true;
}

static void runBringupLocked() {
    const bool dpPlugged = (gDp.svid == 0xff01u && gDp.hpdState != 0u && gDp.muxCtrl != 0u);
    if (!dpPlugged) {
        if (gDp.stage > 0) {
            DpScanout::stop();
            if (gDp.mapped) {
                wr(kP0 + kRegTpgMainCtrl, 0u);
                wr(kP0 + kRegTimingEngineEn, 0u);
                wr(kP0 + kRegBistEnable, 0u);
                wr(kLink + kRegMainlinkCtrl, 0u);
            }
            DpPhy::powerOff();
            gDp.stage = 0;
            gDp.lastErr = 0;
            gDp.edidValid = false;
            gDp.bistActive = false;
            gDp.scanoutActive = false;
            gDp.trainedRateMbps = 0;
            gDp.trainedLanes = 0;
            printf("TB710FU DP: disconnected\n");
        }
        return;
    }

    if (!gDp.mapped) {
        if (!mapMmio(gDp.dp, kDpBase, kDpBytes)) {
            gDp.stage = -1;
            gDp.lastErr = -12;
            return;
        }
        gDp.mapped = true;
    }

    const bool reverse = (gDp.orientation == 1u);
    /* Pin assignment C(3)/E(5) = 4 lanes DP-only; D(4)/F(6) = 2 lanes USB3+DP */
    const bool dpOnly4Lane = (gDp.muxCtrl == 2u) || (gDp.pinAssignment == 3u) || (gDp.pinAssignment == 5u);

    if (!DpPhy::initAux(reverse, dpOnly4Lane)) {
        gDp.stage = -2;
        gDp.lastErr = -19;
        return;
    }
    gDp.hwVersion = rd(kAhb + kRegHwVersion);
    wr(kAhb + kRegSwReset, 1u);
    IODelay(1000);
    wr(kAhb + kRegSwReset, 0u);
    auxResetAndEnable();
    gDp.stage = 1;

    if (auxDpcdRead(0x00000u, gDp.dpcd, 16u) < 0) {
        gDp.stage = -3;
        gDp.lastErr = -60;
        printf("TB710FU DP: DPCD read failed (hw=0x%08x)\n", gDp.hwVersion);
        return;
    }
    gDp.stage = 2;

    gDp.edidValid = readEdidBlock0(gDp.edid);
    if (gDp.edidValid) {
        parseEdid(gDp.edid, gDp.mode, gDp.monitorName);
        gDp.stage = 3;
    } else {
        /* Fallback safe 1080p60 CVT timing if EDID read fails */
        memset(&gDp.mode, 0, sizeof(gDp.mode));
        gDp.mode.pclkKhz = 148500u;
        gDp.mode.hActive = 1920u; gDp.mode.hBlank = 280u; gDp.mode.hFront = 88u; gDp.mode.hSync = 44u;
        gDp.mode.vActive = 1080u; gDp.mode.vBlank = 45u; gDp.mode.vFront = 4u; gDp.mode.vSync = 5u;
        gDp.mode.refreshHz = 60u;
        gDp.mode.valid = true;
        strlcpy(gDp.monitorName, "Fallback1080p", sizeof(gDp.monitorName));
    }

    uint32_t maxLanes = gDp.dpcd[2] & 0x1fu;
    if (maxLanes > (dpOnly4Lane ? 4u : 2u)) maxLanes = dpOnly4Lane ? 4u : 2u;
    if (maxLanes != 4u && maxLanes != 2u) maxLanes = 2u;
    const bool enhanced = (gDp.dpcd[2] & 0x80u) != 0u;
    const bool tps3 = (gDp.dpcd[2] & 0x40u) != 0u;
    uint32_t maxRate = (uint32_t)gDp.dpcd[1] * 270u;
    if (maxRate > 5400u) maxRate = 5400u; /* cap at HBR2 for stability */
    if (maxRate != 5400u && maxRate != 2700u && maxRate != 1620u) maxRate = 2700u;

    /* Try descending link rates: maxRate -> 2700 -> 1620 */
    const uint32_t rates[3] = {maxRate, 2700u, 1620u};
    bool trained = false;
    for (int r = 0; r < 3 && !trained; ++r) {
        if (rates[r] > maxRate) continue;
        if (r > 0 && rates[r] == rates[r - 1]) continue;
        trained = trainLink(rates[r], maxLanes, reverse, enhanced, tps3);
    }
    if (!trained) {
        gDp.stage = -4;
        printf("TB710FU DP: link training failed err=%d (dpcd=%02x.%02x.%02x)\n",
               gDp.lastErr, gDp.dpcd[0], gDp.dpcd[1], gDp.dpcd[2]);
        return;
    }

    gDp.stage = 4;
    gDp.lastErr = 0;
    printf("TB710FU DP: trained %ux%uMbps '%s' %ux%u@%uHz (edid=%d)\n",
           gDp.trainedLanes, gDp.trainedRateMbps, gDp.monitorName,
           gDp.mode.hActive, gDp.mode.vActive, gDp.mode.refreshHz, gDp.edidValid ? 1 : 0);

    if (gDp.bistWanted || gDp.scanoutWanted) {
        (void)configureVideoOutput(gDp.mode, gDp.bistWanted, gDp.scanoutWanted);
    }
}

static void dpWorker(void *, wait_result_t) {
    for (;;) {
        IOLockLock(gDp.lock);
        while (!gDp.workPending) {
            IOLockSleep(gDp.lock, &gDp.workPending, THREAD_UNINT);
        }
        gDp.workPending = false;
        const bool retrain = gDp.retrainReq;
        gDp.retrainReq = false;
        if (retrain || gDp.stage < 4 || gDp.hpdState == 0u) {
            runBringupLocked();
        } else if (gDp.stage >= 4 &&
                   (gDp.bistWanted != gDp.bistActive ||
                    (!gDp.bistWanted && gDp.scanoutWanted != gDp.scanoutActive))) {
            (void)configureVideoOutput(gDp.mode, gDp.bistWanted, gDp.scanoutWanted);
        }
        IOLockUnlock(gDp.lock);
    }
}

static int dpStatusSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req) {
    char buf[448];
    IOLockLock(gDp.lock);
    snprintf(buf, sizeof(buf),
             "stage=%d err=%d hw=0x%08x alt=(cnt=%u port=%u orient=%u mux=%u svid=0x%04x pin=%u hpd=%u irq=%u) "
             "phy=(aux=%d pll=%d dp4=%d) dpcd=(%02x,%02x,%02x) "
             "edid=(ok=%d name=%s mode=%ux%u@%u pclk=%ukHz) "
             "link=(%ux%uMbps sw=%u pre=%u) bist=%d scanout=(en=%d active=%d frames=%u fb=%ux%u)",
             gDp.stage, gDp.lastErr, gDp.hwVersion,
             gDp.altNotifyCount, gDp.port, gDp.orientation, gDp.muxCtrl, gDp.svid,
             gDp.pinAssignment, gDp.hpdState, gDp.hpdIrq,
             DpPhy::gPhy.auxReady ? 1 : 0, DpPhy::gPhy.pllReady ? 1 : 0, DpPhy::gPhy.dpOnly4Lane ? 1 : 0,
             gDp.dpcd[0], gDp.dpcd[1], gDp.dpcd[2],
             gDp.edidValid ? 1 : 0, gDp.monitorName[0] ? gDp.monitorName : "none",
             gDp.mode.hActive, gDp.mode.vActive, gDp.mode.refreshHz, gDp.mode.pclkKhz,
             gDp.trainedLanes, gDp.trainedRateMbps, gDp.swingLvl, gDp.preLvl,
             gDp.bistActive ? 1 : 0,
             gDp.scanoutWanted ? 1 : 0, gDp.scanoutActive ? 1 : 0,
             DpScanout::frameCount(), DpScanout::gScanout.fbW, DpScanout::gScanout.fbH);
    IOLockUnlock(gDp.lock);
    return sysctl_handle_string(oid, buf, sizeof(buf), req);
}

static int dpScanoutSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req) {
    int val = gDp.scanoutWanted ? 1 : 0;
    const int err = sysctl_handle_int(oid, &val, 0, req);
    if (err || !req->newptr) return err;
    IOLockLock(gDp.lock);
    gDp.scanoutWanted = (val != 0);
    gDp.workPending = true;
    IOLockWakeup(gDp.lock, &gDp.workPending, false);
    IOLockUnlock(gDp.lock);
    return 0;
}

static int dpBistSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req) {
    int val = gDp.bistWanted ? 1 : 0;
    const int err = sysctl_handle_int(oid, &val, 0, req);
    if (err || !req->newptr) return err;
    IOLockLock(gDp.lock);
    gDp.bistWanted = (val != 0);
    gDp.workPending = true;
    IOLockWakeup(gDp.lock, &gDp.workPending, false);
    IOLockUnlock(gDp.lock);
    return 0;
}

static int dpRetrainSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *req) {
    int val = 0;
    const int err = sysctl_handle_int(oid, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val != 0) {
        IOLockLock(gDp.lock);
        gDp.retrainReq = true;
        gDp.workPending = true;
        IOLockWakeup(gDp.lock, &gDp.workPending, false);
        IOLockUnlock(gDp.lock);
    }
    return 0;
}

static void start() {
    if (gDp.started) return;
    gDp.lock = IOLockAlloc();
    if (!gDp.lock) return;
    strlcpy(gDp.monitorName, "none", sizeof(gDp.monitorName));
    gDp.scanoutWanted = true;
    gDp.started = true;

    gDpStatusOid.oid_parent = &sysctl__kern_children;
    gDpStatusOid.oid_number = OID_AUTO;
    gDpStatusOid.oid_kind = int(CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gDpStatusOid.oid_name = "tb710fu_dp_status";
    gDpStatusOid.oid_handler = dpStatusSysctl;
    gDpStatusOid.oid_fmt = "A";
    gDpStatusOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gDpStatusOid);

    gDpBistOid.oid_parent = &sysctl__kern_children;
    gDpBistOid.oid_number = OID_AUTO;
    gDpBistOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_KERN | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gDpBistOid.oid_name = "tb710fu_dp_bist";
    gDpBistOid.oid_handler = dpBistSysctl;
    gDpBistOid.oid_fmt = "I";
    gDpBistOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gDpBistOid);

    gDpRetrainOid.oid_parent = &sysctl__kern_children;
    gDpRetrainOid.oid_number = OID_AUTO;
    gDpRetrainOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_KERN | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gDpRetrainOid.oid_name = "tb710fu_dp_retrain";
    gDpRetrainOid.oid_handler = dpRetrainSysctl;
    gDpRetrainOid.oid_fmt = "I";
    gDpRetrainOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gDpRetrainOid);

    gDpScanoutOid.oid_parent = &sysctl__kern_children;
    gDpScanoutOid.oid_number = OID_AUTO;
    gDpScanoutOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_KERN | CTLFLAG_LOCKED | CTLFLAG_OID2);
    gDpScanoutOid.oid_name = "tb710fu_dp_scanout";
    gDpScanoutOid.oid_handler = dpScanoutSysctl;
    gDpScanoutOid.oid_fmt = "I";
    gDpScanoutOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gDpScanoutOid);

    thread_t th = nullptr;
    if (kernel_thread_start(dpWorker, nullptr, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
    }
    printf("TB710FU DP: Alt-Mode controller ready (kern.tb710fu_dp_status)\n");
}

} // namespace DpCtrl
