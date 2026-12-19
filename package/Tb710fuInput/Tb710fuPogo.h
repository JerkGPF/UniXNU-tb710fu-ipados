/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Original 3-pin Pogo Keyboard & Touchpad (QUP1_SE7 UART + owb_ppp).
 *
 * Hardware facts from TB710FU-Archlinux (deploy/pogo-pen/):
 *   - QUP1_SE7 (0x00A9C000), 921600 baud 8N1 half-duplex
 *   - GPIO62/63 = qup1_se7 (func 1), GPIO81 = plug (0=attached, 1=detached)
 *   - GPIO100 = tx-en (1=TX + 450 us delay, 0=RX), GPIO137 = uart-wake
 *   - owb_ppp framing: 7E FF [seed] [scrambled...] [crc8] 7E
 */
#ifndef TB710FU_POGO_H
#define TB710FU_POGO_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define TB710FU_POGO_PPP_FLAG1          0x7Eu
#define TB710FU_POGO_PPP_FLAG2          0xFFu
#define TB710FU_POGO_PPP_ESC            0x7Du
#define TB710FU_POGO_PPP_FLAG1_ESC      0x5Eu
#define TB710FU_POGO_PPP_ESC_ESC        0x5Du

#define TB710FU_POGO_EVT_KEYPRESS       0x11u
#define TB710FU_POGO_EVT_MMKEY          0x12u
#define TB710FU_POGO_EVT_TOUCH          0x13u
#define TB710FU_POGO_EVT_KB_DISABLE_STS 0x14u
#define TB710FU_POGO_EVT_SYNC_UPLINK    0x16u

/* Additional QUPv3 GENI UART register offsets (qcom_geni_serial.c / geni-se.h) */
#define TB710FU_GENI_UART_LOOPBACK_CFG  0x22Cu
#define TB710FU_GENI_UART_IO_MACRO_CTRL 0x240u
#define TB710FU_GENI_UART_TX_TRANS_CFG  0x25Cu
#define TB710FU_GENI_UART_TX_WORD_LEN   0x268u
#define TB710FU_GENI_UART_TX_STOP_LEN   0x26Cu
#define TB710FU_GENI_UART_TX_TRANS_LEN  0x270u
#define TB710FU_GENI_UART_RX_TRANS_CFG  0x280u
#define TB710FU_GENI_UART_RX_WORD_LEN   0x28Cu
#define TB710FU_GENI_UART_RX_STALE_CNT  0x294u
#define TB710FU_GENI_UART_TX_PARITY_CFG 0x2A4u
#define TB710FU_GENI_UART_RX_PARITY_CFG 0x2A8u
#define TB710FU_GENI_UART_MANUAL_RFR    0x2ACu
#define TB710FU_GENI_S_CMD0             0x630u
#define TB710FU_GENI_S_CMD_CTRL         0x634u

#define TB710FU_GENI_PROTO_UART         2u
#define TB710FU_GENI_UART_CTS_MASK      (1u << 1)
#define TB710FU_GENI_UART_MANUAL_RFR_EN (1u << 31)
#define TB710FU_GENI_UART_RFR_READY     (1u << 0)
#define TB710FU_GENI_UART_RFR_NOT_READY (1u << 1)
#define TB710FU_GENI_UART_START_TX      (1u << 27)
#define TB710FU_GENI_UART_START_READ    (1u << 27)
#define TB710FU_GENI_S_CMD_ABORT        (1u << 1)
#define TB710FU_GENI_S_CMD_DONE         (1u << 0)
#define TB710FU_GENI_S_CMD_ABORT_DONE   (1u << 5)

static const uint8_t kOwbKeyDict[64] = {
    0xB8, 0x02, 0xD9, 0x57, 0xC6, 0x48, 0xC2, 0x13, 0xD7, 0xA6, 0x30, 0xBF, 0x40, 0xD3, 0x07, 0xCE,
    0xC3, 0xAB, 0xFA, 0x51, 0x62, 0x18, 0xBD, 0x84, 0x7D, 0xCA, 0xE0, 0xCF, 0xF2, 0xAC, 0xBC, 0x12,
    0xF5, 0x14, 0xD0, 0x72, 0xDC, 0x1A, 0x50, 0x00, 0x00, 0x32, 0xD1, 0x7B, 0x33, 0xB6, 0x10, 0xDD,
    0x6A, 0x21, 0xEB, 0x7E, 0x52, 0x5B, 0x3D, 0x9F, 0x85, 0xCB, 0x1F, 0x66, 0x73, 0x96, 0xA1, 0x60,
};

struct tb710fu_pogo_state {
    Region se7;
    Region txPin;
    Region rxPin;
    Region plugPin;
    Region txEnPin;
    Region wakePin;
    bool mapped;
    bool uartReady;
    bool attached;
    bool txActive;
    uint32_t txSeq;
    uint8_t rxRaw[512];
    size_t rxRawLen;
    uint8_t prevTouchButtons;
    bool touchHavePrev;
    int32_t touchPrevX;
    int32_t touchPrevY;
    uint32_t rxFrames;
    uint32_t rxErrors;
    uint32_t txFrames;
};

static inline void pogo_txen_set(struct tb710fu_pogo_state *st, bool tx)
{
    if (st->txEnPin.va == 0u) return;
    wr32(st->txEnPin, 0x0004u, tx ? 2u : 0u);
    if (tx) IODelay(450);
}

static inline size_t pogo_ppp_encode(const uint8_t *payload, size_t len, uint8_t seed,
                                     uint8_t *out, size_t outCap)
{
    if (!payload || !out || len == 0u || len > 128u || outCap < (len * 2u + 8u)) return 0u;
    size_t pos = 0u;
    uint8_t crc = 0u;
    out[pos++] = TB710FU_POGO_PPP_FLAG1;
    out[pos++] = TB710FU_POGO_PPP_FLAG1;
    out[pos++] = TB710FU_POGO_PPP_FLAG2;

    auto emit_esc = [&](uint8_t b) {
        if (b == TB710FU_POGO_PPP_FLAG1) {
            out[pos++] = TB710FU_POGO_PPP_ESC;
            out[pos++] = TB710FU_POGO_PPP_FLAG1_ESC;
            crc = (uint8_t)(crc + TB710FU_POGO_PPP_ESC + TB710FU_POGO_PPP_FLAG1_ESC);
        } else if (b == TB710FU_POGO_PPP_ESC) {
            out[pos++] = TB710FU_POGO_PPP_ESC;
            out[pos++] = TB710FU_POGO_PPP_ESC_ESC;
            crc = (uint8_t)(crc + TB710FU_POGO_PPP_ESC + TB710FU_POGO_PPP_ESC_ESC);
        } else {
            out[pos++] = b;
            crc = (uint8_t)(crc + b);
        }
    };

    seed &= 0x7Fu;
    emit_esc(seed);
    for (size_t i = 0u; i < len; ++i) {
        emit_esc((uint8_t)(payload[i] ^ kOwbKeyDict[(seed + i) % 64u]));
    }
    if (crc == TB710FU_POGO_PPP_FLAG1) {
        out[pos++] = TB710FU_POGO_PPP_ESC;
        out[pos++] = TB710FU_POGO_PPP_FLAG1_ESC;
    } else if (crc == TB710FU_POGO_PPP_ESC) {
        out[pos++] = TB710FU_POGO_PPP_ESC;
        out[pos++] = TB710FU_POGO_PPP_ESC_ESC;
    } else {
        out[pos++] = crc;
    }
    out[pos++] = TB710FU_POGO_PPP_FLAG1;
    return pos;
}

static inline int pogo_ppp_decode_frame(const uint8_t *frame, size_t len,
                                        uint8_t *outPayload, size_t outCap)
{
    if (!frame || !outPayload || len <= 5u) return -1;
    size_t head = 0u;
    while (head + 2u < len) {
        if (frame[head] == TB710FU_POGO_PPP_FLAG1 && frame[head + 1u] == TB710FU_POGO_PPP_FLAG2)
            break;
        ++head;
    }
    if (head + 2u >= len) return -1;
    head += 2u;

    size_t endFlag = head;
    while (endFlag < len && frame[endFlag] != TB710FU_POGO_PPP_FLAG1) ++endFlag;
    if (endFlag >= len || endFlag <= head + 1u) return -1;

    uint8_t crcCal = 0u;
    size_t tail = 0u;
    if (frame[endFlag - 1u] == TB710FU_POGO_PPP_ESC) return -1;
    if (endFlag >= head + 2u && frame[endFlag - 2u] == TB710FU_POGO_PPP_ESC) {
        if (frame[endFlag - 1u] == TB710FU_POGO_PPP_FLAG1_ESC) crcCal = TB710FU_POGO_PPP_FLAG1;
        else if (frame[endFlag - 1u] == TB710FU_POGO_PPP_ESC_ESC) crcCal = TB710FU_POGO_PPP_ESC;
        else return -1;
        tail = endFlag - 2u;
    } else {
        crcCal = frame[endFlag - 1u];
        tail = endFlag - 1u;
    }
    if (tail <= head) return -1;

    uint8_t raw[256];
    size_t rawLen = 0u;
    uint8_t crcSum = 0u;
    for (size_t i = head; i < tail;) {
        if (rawLen >= sizeof(raw)) return -1;
        if (frame[i] == TB710FU_POGO_PPP_ESC) {
            if (i + 1u >= tail) return -1;
            if (frame[i + 1u] == TB710FU_POGO_PPP_FLAG1_ESC) {
                raw[rawLen++] = TB710FU_POGO_PPP_FLAG1;
                crcSum = (uint8_t)(crcSum + TB710FU_POGO_PPP_ESC + TB710FU_POGO_PPP_FLAG1_ESC);
            } else if (frame[i + 1u] == TB710FU_POGO_PPP_ESC_ESC) {
                raw[rawLen++] = TB710FU_POGO_PPP_ESC;
                crcSum = (uint8_t)(crcSum + TB710FU_POGO_PPP_ESC + TB710FU_POGO_PPP_ESC_ESC);
            } else {
                return -1;
            }
            i += 2u;
        } else {
            crcSum = (uint8_t)(crcSum + frame[i]);
            raw[rawLen++] = frame[i++];
        }
    }
    if (crcSum != crcCal || rawLen < 2u || (rawLen - 1u) > outCap) return -1;

    const uint8_t seed = raw[0];
    const size_t payLen = rawLen - 1u;
    for (size_t i = 0u; i < payLen; ++i) {
        outPayload[i] = (uint8_t)(raw[1u + i] ^ kOwbKeyDict[(seed + i) % 64u]);
    }
    return (int)payLen;
}

static inline bool pogo_uart_vote_and_config_clocks(void)
{
    Region gcc{};
    if (!map_region(TB710FU_GCC_BASE, 0x60000u, gcc)) {
        return false;
    }

    /* Vote QUP1 wrapper common clocks + SE7 vote bit (0x152010 bit 16) */
    (void)tb710fu_qup1_vote_update(TB710FU_GCC_WRAP1_COMMON, TB710FU_GCC_WRAP1_COMMON);
    const uint32_t vote2Before = rd32(gcc, 0x52010u);
    wr32(gcc, 0x52010u, vote2Before | TB710FU_GCC_SE7_VOTE_MASK);

    /* Configure gcc_qupv3_wrap1_s7_clk_src to 14.7456 MHz (921600 * 16):
     * P_GCC_GPLL0_OUT_EVEN (src=6, 300 MHz), div=1 (hid_div=1), M=768, N=15625. */
    const uint32_t cmd = TB710FU_GCC_SE7_RCG_CMD;
    const uint32_t mVal = 768u;
    const uint32_t nVal = 15625u;
    const uint32_t notNMinusM = (~(nVal - mVal)) & 0xFFFFu;
    const uint32_t not2D = (~nVal) & 0xFFFFu;
    wr32(gcc, cmd + 0x08u, mVal);
    wr32(gcc, cmd + 0x0Cu, notNMinusM);
    wr32(gcc, cmd + 0x10u, not2D);
    uint32_t cfg = rd32(gcc, cmd + 0x04u);
    cfg &= ~((0x7u << 8) | 0x1Fu | (3u << 12));
    cfg |= (6u << 8) | 1u | (2u << 12); /* src=6, div=1, dual-edge MND */
    wr32(gcc, cmd + 0x04u, cfg);
    wr32(gcc, cmd, rd32(gcc, cmd) | 1u);
    for (unsigned i = 0u; i < 100u; ++i) {
        if ((rd32(gcc, cmd) & 1u) == 0u) break;
        IODelay(5);
    }

    bool running = false;
    for (unsigned retry = 0u; retry < 25u; ++retry) {
        const uint32_t cbcr = rd32(gcc, TB710FU_GCC_SE7_CBCR);
        if (cbcr != UINT32_MAX && (cbcr & TB710FU_GCC_BRANCH_OFF) == 0u) {
            running = true;
            break;
        }
        IOSleep(1);
    }
    gcc.keep->release();
    return running;
}

static inline bool pogo_uart_init_hw(struct tb710fu_pogo_state *st)
{
    if (!pogo_uart_vote_and_config_clocks()) {
        TB710FU_LOG("pogo: SE7 clock did not start; Pogo UART disabled\n");
        return false;
    }
    if (!map_region(TB710FU_SE7_BASE, TB710FU_SE7_BYTES, st->se7)) {
        TB710FU_LOG("pogo: SE7 MMIO did not map\n");
        return false;
    }

    const uint32_t fwRev = rd32(st->se7, TB710FU_GENI_FW_REVISION_RO);
    const uint32_t proto = (fwRev >> TB710FU_GENI_FW_PROTO_SHIFT) & 0xFFu;
    if (proto != TB710FU_GENI_PROTO_UART) {
        TB710FU_LOG("pogo: SE7 proto=%u (expected UART=2); Pogo UART disabled\n", proto);
        return false;
    }

    /* Abort any stale RX command */
    wr32(st->se7, TB710FU_GENI_S_CMD_CTRL, TB710FU_GENI_S_CMD_ABORT);
    for (unsigned i = 0u; i < 100u; ++i) {
        if ((rd32(st->se7, TB710FU_GENI_S_CMD_CTRL) & TB710FU_GENI_S_CMD_ABORT) == 0u) break;
        IODelay(10);
    }
    wr32(st->se7, TB710FU_GENI_S_IRQ_CLEAR, TB710FU_GENI_S_CMD_DONE | TB710FU_GENI_S_CMD_ABORT_DONE);
    wr32(st->se7, TB710FU_GENI_FORCE_DEFAULT, TB710FU_GENI_FORCE_DEFAULT_BIT);

    /* FIFO mode, 8-bit 4-bytes/word packing, 921600 8N1 (14.7456 MHz / (16 * 1)) */
    wr32(st->se7, TB710FU_GENI_DMA_MODE_EN, 0u);
    wr32(st->se7, TB710FU_GENI_TX_PACKING_CFG0, 0x000F8206u); /* 4x 8-bit LSB-first */
    wr32(st->se7, TB710FU_GENI_TX_PACKING_CFG1, 0u);
    wr32(st->se7, TB710FU_GENI_RX_PACKING_CFG0, 0x000F8206u);
    wr32(st->se7, TB710FU_GENI_RX_PACKING_CFG1, 0u);
    wr32(st->se7, TB710FU_GENI_CLK_SEL, 0u);
    wr32(st->se7, TB710FU_GENI_SER_M_CLK_CFG, (1u << 4) | 1u);
    wr32(st->se7, TB710FU_GENI_SER_S_CLK_CFG, (1u << 4) | 1u);
    wr32(st->se7, TB710FU_GENI_UART_LOOPBACK_CFG, 0u);
    wr32(st->se7, TB710FU_GENI_UART_TX_TRANS_CFG, TB710FU_GENI_UART_CTS_MASK);
    wr32(st->se7, TB710FU_GENI_UART_TX_PARITY_CFG, 0u);
    wr32(st->se7, TB710FU_GENI_UART_RX_TRANS_CFG, 0u);
    wr32(st->se7, TB710FU_GENI_UART_RX_PARITY_CFG, 0u);
    wr32(st->se7, TB710FU_GENI_UART_TX_WORD_LEN, 8u);
    wr32(st->se7, TB710FU_GENI_UART_RX_WORD_LEN, 8u);
    wr32(st->se7, TB710FU_GENI_UART_TX_STOP_LEN, 0u);
    wr32(st->se7, TB710FU_GENI_UART_RX_STALE_CNT, 160u);
    wr32(st->se7, TB710FU_GENI_RX_WATERMARK, 2u);
    wr32(st->se7, TB710FU_GENI_RX_RFR_WATERMARK, 14u);
    wr32(st->se7, TB710FU_GENI_UART_MANUAL_RFR,
         TB710FU_GENI_UART_MANUAL_RFR_EN | TB710FU_GENI_UART_RFR_READY);
    wr32(st->se7, TB710FU_GENI_S_CMD0, TB710FU_GENI_UART_START_READ);
    st->uartReady = true;
    TB710FU_LOG("pogo: SE7 UART 921600 ready (fwRev=0x%08x)\n", fwRev);
    return true;
}

static inline void pogo_uart_write_raw(struct tb710fu_pogo_state *st, const uint8_t *data, size_t len)
{
    if (!st->uartReady || !data || len == 0u) return;
    pogo_txen_set(st, true);
    wr32(st->se7, TB710FU_GENI_M_IRQ_CLEAR, TB710FU_GENI_M_CMD_DONE);
    wr32(st->se7, TB710FU_GENI_UART_TX_TRANS_LEN, (uint32_t)len);
    wr32(st->se7, TB710FU_GENI_M_CMD0, TB710FU_GENI_UART_START_TX);

    for (size_t i = 0u; i < len; i += 4u) {
        uint32_t word = 0u;
        const size_t chunk = (len - i) < 4u ? (len - i) : 4u;
        for (size_t b = 0u; b < chunk; ++b) {
            word |= (uint32_t)data[i + b] << (8u * b);
        }
        for (unsigned spin = 0u; spin < 500u; ++spin) {
            if ((rd32(st->se7, TB710FU_GENI_TX_FIFO_STATUS) & TB710FU_GENI_TX_FIFO_WC_MASK) < 14u)
                break;
            IODelay(10);
        }
        wr32(st->se7, TB710FU_GENI_TX_FIFO, word);
    }
    for (unsigned spin = 0u; spin < 2000u; ++spin) {
        if ((rd32(st->se7, TB710FU_GENI_M_IRQ_STATUS) & TB710FU_GENI_M_CMD_DONE) != 0u) {
            wr32(st->se7, TB710FU_GENI_M_IRQ_CLEAR, TB710FU_GENI_M_CMD_DONE);
            break;
        }
        IODelay(10);
    }
    IODelay(200);
    pogo_txen_set(st, false);
}

static inline size_t pogo_uart_read_bytes(struct tb710fu_pogo_state *st, uint8_t *buf, size_t cap)
{
    if (!st->uartReady || !buf || cap == 0u) return 0u;
    const uint32_t sIrq = rd32(st->se7, TB710FU_GENI_S_IRQ_STATUS);
    if (sIrq != 0u) wr32(st->se7, TB710FU_GENI_S_IRQ_CLEAR, sIrq);

    const uint32_t status = rd32(st->se7, TB710FU_GENI_RX_FIFO_STATUS);
    const uint32_t wc = status & TB710FU_GENI_RX_WC_MASK;
    if (wc == 0u) return 0u;

    const bool lastPartial = (status & TB710FU_GENI_RX_LAST) != 0u;
    const uint32_t lastValid = (status >> TB710FU_GENI_RX_LAST_VALID_SHIFT) & TB710FU_GENI_RX_LAST_VALID_MASK;
    size_t got = 0u;
    for (uint32_t w = 0u; w < wc; ++w) {
        const uint32_t word = rd32(st->se7, TB710FU_GENI_RX_FIFO);
        const uint32_t bytesInWord = (w + 1u == wc && lastPartial && lastValid != 0u) ? lastValid : 4u;
        for (uint32_t b = 0u; b < bytesInWord; ++b) {
            if (got < cap) buf[got++] = (uint8_t)((word >> (8u * b)) & 0xFFu);
        }
    }
    return got;
}

static inline bool pogo_init(struct tb710fu_pogo_state *st)
{
    memset(st, 0, sizeof(*st));
    if (!map_region(TB710FU_TLMM_BASE + (uint64_t)TB710FU_GPIO_POGO_TX * TB710FU_TLMM_GPIO_STRIDE,
                    TB710FU_TLMM_GPIO_STRIDE, st->txPin) ||
        !map_region(TB710FU_TLMM_BASE + (uint64_t)TB710FU_GPIO_POGO_RX * TB710FU_TLMM_GPIO_STRIDE,
                    TB710FU_TLMM_GPIO_STRIDE, st->rxPin) ||
        !map_region(TB710FU_TLMM_BASE + (uint64_t)TB710FU_GPIO_POGO_PLUG * TB710FU_TLMM_GPIO_STRIDE,
                    TB710FU_TLMM_GPIO_STRIDE, st->plugPin) ||
        !map_region(TB710FU_TLMM_BASE + (uint64_t)TB710FU_GPIO_POGO_TX_EN * TB710FU_TLMM_GPIO_STRIDE,
                    TB710FU_TLMM_GPIO_STRIDE, st->txEnPin) ||
        !map_region(TB710FU_TLMM_BASE + (uint64_t)TB710FU_GPIO_POGO_WAKE * TB710FU_TLMM_GPIO_STRIDE,
                    TB710FU_TLMM_GPIO_STRIDE, st->wakePin)) {
        TB710FU_LOG("pogo: TLMM GPIOs did not map\n");
        return false;
    }

    /* GPIO62/63 -> qup1_se7 (func 1, pull-up) */
    wr32(st->txPin, 0x0000u, (TB710FU_FUNC_QUP1_SE7 << TB710FU_TLMM_MUX_SHIFT) | 3u);
    wr32(st->rxPin, 0x0000u, (TB710FU_FUNC_QUP1_SE7 << TB710FU_TLMM_MUX_SHIFT) | 3u);
    /* GPIO81 plug-detect: input, pull-up (0=attached, 1=detached) */
    wr32(st->plugPin, 0x0000u, 3u);
    /* GPIO137 uart-wake: input, pull-up */
    wr32(st->wakePin, 0x0000u, 3u);
    /* GPIO100 tx-en: GPIO output low (RX mode) */
    wr32(st->txEnPin, 0x0004u, 0u);
    wr32(st->txEnPin, 0x0000u, (1u << 9) | (3u << 6));

    st->mapped = true;
    st->attached = (rd32(st->plugPin, 0x0004u) & 1u) == 0u;
    (void)pogo_uart_init_hw(st);
    TB710FU_LOG("pogo: GPIO81 initial=%s uart=%u\n",
                st->attached ? "attached" : "detached", st->uartReady ? 1u : 0u);
    return true;
}

#endif /* TB710FU_POGO_H */
