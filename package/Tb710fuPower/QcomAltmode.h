/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Qualcomm PMIC GLINK USB-C AltMode (owner 32780 / PMIC_GLINK_OWNER_USBC_PAN) codec.
 * Follows Linux drivers/soc/qcom/pmic_glink_altmode.c (SM8650 / SC8280XP & SC8180XP).
 * Pure message codec: no I/O, no waits.
 */
#ifndef QCOM_ALTMODE_H
#define QCOM_ALTMODE_H
#include <stdint.h>
#include <string.h>

#define QCOM_ALTMODE_OWNER 32780u /* PMIC_GLINK_OWNER_USBC_PAN */
#define QCOM_ALTMODE_REQ_BYTES 24u
#define QCOM_ALTMODE_DP_SVID 0xff01u

enum {
    kAltmodeOpSc8180xNotify = 0x13u,
    kAltmodeOpWriteReq = 0x15u,
    kAltmodeOpNotify = 0x16u,
};

enum {
    kAltmodeCmdPanEn = 0x10u,
    kAltmodeCmdPanAck = 0x11u,
};

enum {
    kAltmodeMuxNoConn = 0u,
    kAltmodeMuxUsb3Only = 1u,
    kAltmodeMuxDp4Ln = 2u,
    kAltmodeMuxUsb3Dp = 3u,
    kAltmodeMuxTunneling = 4u,
};

struct QcomAltmode {
    uint32_t enabled;
    uint32_t acks;
    uint32_t notifies;
    uint8_t port;
    uint8_t orientation; /* 0=normal(CC1), 1=reverse(CC2), >=2=none */
    uint8_t mux_ctrl;
    uint8_t pin_assignment; /* 0=none, 1..6 = A..F */
    uint8_t hpd_state;
    uint8_t hpd_irq;
    uint16_t svid;
};

static inline void altmode_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t altmode_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t altmode_write_request(uint8_t out[QCOM_ALTMODE_REQ_BYTES], uint32_t cmd, uint32_t arg) {
    memset(out, 0, QCOM_ALTMODE_REQ_BYTES);
    altmode_put32(out + 0, QCOM_ALTMODE_OWNER);
    altmode_put32(out + 4, 1u); /* PMIC_GLINK_REQ_RESP */
    altmode_put32(out + 8, kAltmodeOpWriteReq);
    altmode_put32(out + 12, cmd);
    altmode_put32(out + 16, arg);
    altmode_put32(out + 20, 0u);
    return QCOM_ALTMODE_REQ_BYTES;
}

static inline uint32_t altmode_enable_request(uint8_t out[QCOM_ALTMODE_REQ_BYTES]) {
    return altmode_write_request(out, kAltmodeCmdPanEn, 0u);
}

static inline uint32_t altmode_ack_request(uint8_t out[QCOM_ALTMODE_REQ_BYTES], uint32_t port) {
    return altmode_write_request(out, kAltmodeCmdPanAck, port);
}

/* Parse an incoming PMIC_GLINK_OWNER_USBC_PAN message.
 * Sets *changed = 1 if an AltMode notification arrived.
 * Returns bytes written to out (24 for ALTMODE_PAN_ACK, or 0 if no reply needed). */
static inline uint32_t altmode_receive(struct QcomAltmode *a, const uint8_t *data, uint32_t length,
                                       uint8_t out[QCOM_ALTMODE_REQ_BYTES], int *changed) {
    if (changed) *changed = 0;
    if (!a || !data || length < 12u || altmode_get32(data) != QCOM_ALTMODE_OWNER) return 0u;
    const uint32_t raw_op = altmode_get32(data + 8u);
    const uint16_t opcode = (uint16_t)(raw_op & 0xffu);
    const uint16_t svid_hdr = (uint16_t)(raw_op >> 16u);

    if (opcode == kAltmodeOpWriteReq) {
        a->acks++;
        a->enabled = 1u;
        return 0u;
    }

    if (opcode == kAltmodeOpNotify && length >= 32u) {
        /* SM8650 / SC8280XP struct usbc_notify:
         * +12: port_idx, +13: orientation, +14: mux_ctrl, +15: res,
         * +16: vid (le16), +18: svid (le16), +20..27: extended_data (dp: byte0 [5:0]=pin, [6]=hpd_state, [7]=hpd_irq) */
        const uint8_t port = data[12];
        const uint8_t orient = data[13];
        const uint8_t mux = data[14];
        const uint16_t svid = svid_hdr ? svid_hdr : (uint16_t)((uint16_t)data[18] | ((uint16_t)data[19] << 8));
        a->port = port;
        a->orientation = orient;
        a->mux_ctrl = mux;
        a->svid = svid;
        if (svid == QCOM_ALTMODE_DP_SVID) {
            const uint8_t dp0 = data[20];
            a->pin_assignment = (uint8_t)(dp0 & 0x3fu);
            a->hpd_state = (uint8_t)((dp0 >> 6) & 1u);
            a->hpd_irq = (uint8_t)((dp0 >> 7) & 1u);
        } else {
            a->pin_assignment = 0u;
            a->hpd_state = 0u;
            a->hpd_irq = 0u;
        }
        a->notifies++;
        if (changed) *changed = 1;
        return altmode_ack_request(out, port);
    }

    if (opcode == kAltmodeOpSc8180xNotify && length >= 24u) {
        const uint32_t n = altmode_get32(data + 12u);
        const uint8_t port = (uint8_t)(n & 0xffu);
        const uint8_t orient = (uint8_t)((n >> 8) & 0xffu);
        const uint8_t mux = (uint8_t)((n >> 16) & 0xffu);
        a->port = port;
        a->orientation = orient;
        a->mux_ctrl = mux;
        a->svid = (mux == 2u) ? QCOM_ALTMODE_DP_SVID : 0u;
        a->pin_assignment = (uint8_t)((n >> 24) & 0x3fu);
        a->hpd_state = (uint8_t)((n >> 30) & 1u);
        a->hpd_irq = (uint8_t)((n >> 31) & 1u);
        a->notifies++;
        if (changed) *changed = 1;
        return altmode_ack_request(out, port);
    }

    return 0u;
}

#endif
