// SPDX-License-Identifier: BSD-2-Clause-Patent
// Kernel-side H4 Broadcom/Apple vendor-command compatibility shim for stock
// unmodified macOS bluetoothd + BlueTool over the WCN7850 GENI UART.
// Provenance: adapted from breezeczz/UniXNU-caihong package/PadBluetoothHciShim.inc.
//
// All standard Bluetooth Classic + LE Core HCI commands (OGF != 0x3f), ACL,
// SCO, and ISO packets pass transparently to the WCN7850 controller.
// Broadcom/Apple vendor-specific commands (OGF == 0x3f, opcodes 0xfc00..0xffff)
// and 0x0c5a/0x0c5b (Default Erroneous Data Reporting) are answered locally with
// Command Complete events so stock macOS bluetoothd initializes and operates
// the WCN7850 radio without userspace modifications.
#pragma once

#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include <stddef.h>
#include <stdint.h>

struct Tb710fuBtVscShim {
    uint8_t txBuf[2048];
    size_t txHave;
    size_t txNeed;
    size_t txStreamRemain;
    bool txStreamChunk;
    bool txReady;

    uint8_t rxBuf[1024];
    size_t rxHead;
    size_t rxLen;

    struct RxFramer {
        uint8_t hdr[7];
        size_t pos;
        size_t total;
        bool patchCmdMask;
    } rxFramer;
    bool cmdMaskPatched;

    static constexpr size_t kMaxLeConns = 8u;
    static constexpr uint64_t kPhyUpdateTimeoutNs = 2000000000ull; /* 2 s */
    struct LeConnState {
        uint16_t handle;
        bool inUse;
        bool remoteFeatKnown;
        bool remoteSupports2m;
        uint8_t curTxPhy;
        uint8_t curRxPhy;
        bool phyReqPending;
        uint64_t phyReqDeadlineNs;
    } leConns[kMaxLeConns];
    uint64_t curTimeNs;
    uint16_t lastSetPhyHandle;
    bool lastSetPhyPendingStatus;

    uint32_t vscCount;
    uint32_t vscUnique;
    uint16_t vscOpcodes[24];
    uint32_t stdErrors;
    uint32_t lastStdError;
    bool hasRandomAddress;
    uint32_t leSanitizeLogs;
    uint32_t leSanitizedCount;
    uint32_t scanEnableLogs;
    uint8_t lastScanEnable;

    // Reconnect forensics. A boot that never reconnects is indistinguishable from a boot that never
    // looked, unless the bridge counts what the host asked for and what the radio heard. These
    // counters are cheap (one compare per frame) and are printed as a single line when they change,
    // so the reconnect window stays readable in a 64 KiB console ring.
    uint32_t leScanEnableLogs;
    uint32_t leScanOn;          // last LE_Set_Scan_Enable value the host sent (0xff = never)
    uint32_t leAdvReports;      // LE Advertising Report events seen since the bridge went active
    uint32_t leAdvLogs;         // how many of them were printed with an address
    uint32_t classicConnects;   // Connection Complete (0x03) events, any status
    uint32_t classicConnectLogs;
    uint32_t connRequests;      // Connection Request (0x04) events: the device paged us
    uint32_t leConnects;        // LE Connection Complete (0x3e/0x01) events, any status
    uint32_t lePhyLogs;         // bounded PHY/event-mask diagnostic lines per bridge session
    uint32_t pairLogs;          // bounded classic pairing/authentication command and event lines
    uint8_t  peerAddr[6];       // peer of the last connection event, for the summary line
    uint8_t  peerAddrKind;      // 0 = BR/EDR, 1 = LE

    // Whole-frame capture for the events that decide a reconnect. filterRxByte only ever sees the
    // seven header bytes in RxFramer::hdr, and every address a reconnect needs lives past byte 6, so
    // the interesting events are copied out here and decoded once the frame is complete.
    uint8_t  evCap[64];
    uint8_t  evCapLen;

    void clearLeConns() {
        for (size_t i = 0; i < kMaxLeConns; ++i) leConns[i] = {};
        lastSetPhyHandle = 0;
        lastSetPhyPendingStatus = false;
    }

    LeConnState *findLeConn(uint16_t handle, bool create) {
        for (size_t i = 0; i < kMaxLeConns; ++i) {
            if (leConns[i].inUse && leConns[i].handle == handle) return &leConns[i];
        }
        if (!create) return nullptr;
        for (size_t i = 0; i < kMaxLeConns; ++i) {
            if (!leConns[i].inUse) {
                leConns[i] = {};
                leConns[i].handle = handle;
                leConns[i].inUse = true;
                leConns[i].curTxPhy = 1u;
                leConns[i].curRxPhy = 1u;
                return &leConns[i];
            }
        }
        return nullptr;
    }

    void dropLeConn(uint16_t handle) {
        for (size_t i = 0; i < kMaxLeConns; ++i) {
            if (leConns[i].inUse && leConns[i].handle == handle) {
                leConns[i] = {};
            }
        }
        if (lastSetPhyPendingStatus && lastSetPhyHandle == handle) {
            lastSetPhyPendingStatus = false;
        }
    }

    void reset() {
        txHave = 0;
        txNeed = 0;
        txStreamRemain = 0;
        txStreamChunk = false;
        txReady = false;
        rxHead = 0;
        rxLen = 0;
        rxFramer = {};
        clearLeConns();
        hasRandomAddress = false;
        leSanitizedCount = 0;
        scanEnableLogs = 0;
        lastScanEnable = 0xff;
        leScanEnableLogs = 0;
        leScanOn = 0xffu;
        leAdvReports = 0;
        leAdvLogs = 0;
        classicConnects = 0;
        classicConnectLogs = 0;
        connRequests = 0;
        leConnects = 0;
        lePhyLogs = 0;
        pairLogs = 0;
        peerAddr[0] = peerAddr[1] = peerAddr[2] = 0;
        peerAddr[3] = peerAddr[4] = peerAddr[5] = 0;
        peerAddrKind = 0;
        evCapLen = 0;
    }

    void sanitizeStandardCmd(uint16_t opcode, uint8_t *params, uint8_t plen) {
        if ((opcode >> 10) == 1u && pairLogs < 64u) {
            ++pairLogs;
            printf("TB710FU BT shim: link ctrl cmd op=0x%04x plen=%u p0=%02x p1=%02x p2=%02x p3=%02x p4=%02x p5=%02x\n",
                   opcode, plen, plen > 0 ? params[0] : 0u, plen > 1 ? params[1] : 0u,
                   plen > 2 ? params[2] : 0u, plen > 3 ? params[3] : 0u,
                   plen > 4 ? params[4] : 0u, plen > 5 ? params[5] : 0u);
        }
        // Only a successful LE Set Random Address completion establishes
        // the scanner address. 0x2035 only changes an advertising set.
        if (opcode == 0x200bu && plen == 7u) {
            const uint8_t origOat = params[5];
            if (!hasRandomAddress && (origOat == 0x01u || origOat == 0x03u)) {
                params[5] = uint8_t(origOat & ~0x01u);
                ++leSanitizedCount;
                if (leSanitizeLogs < 8u) {
                    ++leSanitizeLogs;
                    printf("TB710FU BT shim: sanitized 0x200b oat %u->%u\n", origOat, params[5]);
                }
            }
        } else if (opcode == 0x200cu && plen == 2u) {
            if (params[0] > 1u) params[0] = 1u;
            if (params[1] > 1u) params[1] = 1u;
            leScanOn = params[0];
            if (leScanEnableLogs < 8u) {
                ++leScanEnableLogs;
                printf("TB710FU BT shim: 0x200c LE_Set_Scan_Enable=%u filter_dups=%u\n",
                       params[0], params[1]);
            }
        } else if (opcode == 0x2041u && plen >= 3u) {
            if (!hasRandomAddress && (params[0] == 0x01u || params[0] == 0x03u)) {
                params[0] = uint8_t(params[0] & ~0x01u);
                ++leSanitizedCount;
            }
        } else if (opcode == 0x2006u && plen == 15u) {
            if (!hasRandomAddress && (params[5] == 0x01u || params[5] == 0x03u)) {
                params[5] = uint8_t(params[5] & ~0x01u);
                ++leSanitizedCount;
            }
        } else if (opcode == 0x200du && plen == 25u) {
            if (!hasRandomAddress && (params[12] == 0x01u || params[12] == 0x03u)) {
                params[12] = uint8_t(params[12] & ~0x01u);
                ++leSanitizedCount;
            }
        } else if (opcode == 0x2043u && plen >= 10u) {
            if (!hasRandomAddress && (params[1] == 0x01u || params[1] == 0x03u)) {
                params[1] = uint8_t(params[1] & ~0x01u);
                ++leSanitizedCount;
            }
        } else if (opcode == 0x2001u && plen == 8u) {
            /* Ensure LE PHY Update Complete (bit 11 = 0x0800) stays enabled so WCN7850
             * always delivers 0x3e/0x0c events for native LE 2M PHY negotiation. */
            params[1] = uint8_t(params[1] | 0x08u);
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT shim: 0x2001 LE_Set_Event_Mask=%02x%02x%02x%02x%02x%02x%02x%02x\n",
                       params[7], params[6], params[5], params[4],
                       params[3], params[2], params[1], params[0]);
            }
        } else if (opcode == 0x2031u && plen == 3u) {
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT shim: 0x2031 LE_Set_Default_PHY all=0x%02x tx=0x%02x rx=0x%02x\n",
                       params[0], params[1], params[2]);
            }
        } else if (opcode == 0x2032u && plen == 7u) {
            const uint16_t handle = uint16_t(params[0]) | (uint16_t(params[1]) << 8);
            const uint8_t origAll = params[2], origTx = params[3], origRx = params[4];
            LeConnState *c = findLeConn(handle, true);
            /* Keep LE 2M PHY enabled whenever the peer supports it (or remote features
             * are not yet known). Only strip 2M for peers confirmed not to support 2M. */
            if (c && c->remoteFeatKnown && !c->remoteSupports2m) {
                params[3] = uint8_t(params[3] & ~0x02u);
                params[4] = uint8_t(params[4] & ~0x02u);
                if (!(params[2] & 0x01u) && params[3] == 0u) params[3] = 0x01u;
                if (!(params[2] & 0x02u) && params[4] == 0u) params[4] = 0x01u;
            }
            if (c) {
                c->phyReqPending = true;
                c->phyReqDeadlineNs = curTimeNs + kPhyUpdateTimeoutNs;
                lastSetPhyHandle = handle;
                lastSetPhyPendingStatus = true;
            }
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT shim: 0x2032 LE_Set_PHY handle=0x%04x all=0x%02x tx=0x%02x->0x%02x rx=0x%02x->0x%02x peer2m=%d\n",
                       handle, origAll, origTx, params[3], origRx, params[4],
                       (c && c->remoteFeatKnown) ? (int)c->remoteSupports2m : -1);
            }
        } else if (opcode == 0x0c1au && plen == 1u) {
            lastScanEnable = params[0];
            if (scanEnableLogs < 32u) {
                ++scanEnableLogs;
                printf("TB710FU BT shim: 0x0c1a Write_Scan_Enable=0x%02x (#%u)\n",
                       params[0], scanEnableLogs);
            }
        } else if (opcode == 0x0c01u && plen == 8u) {
            printf("TB710FU BT shim: 0x0c01 Set_Event_Mask=%02x%02x%02x%02x%02x%02x%02x%02x\n",
                   params[7], params[6], params[5], params[4], params[3], params[2], params[1], params[0]);
        } else if (opcode == 0x0c05u && plen >= 1u) {
            printf("TB710FU BT shim: 0x0c05 Set_Event_Filter plen=%u type=0x%02x cond=0x%02x\n",
                   plen, params[0], plen >= 2u ? params[1] : 0u);
        } else if (opcode == 0x0c18u && plen == 2u) {
            const uint16_t to = uint16_t(params[0]) | (uint16_t(params[1]) << 8);
            printf("TB710FU BT shim: 0x0c18 Write_Page_Timeout=0x%04x\n", to);
        } else if (opcode == 0x0c1cu && plen == 4u) {
            const uint16_t origInt = uint16_t(params[0]) | (uint16_t(params[1]) << 8);
            const uint16_t origWin = uint16_t(params[2]) | (uint16_t(params[3]) << 8);
            /* macOS bluetoothd sets low-duty 0x0800/0x0012 (0.88%) and relies on Apple Broadcom
             * VSCs for fast Classic HID reconnect. On WCN7850 those VSCs are intercepted while LE
             * scan competes on 2.4 GHz, so widen Page Scan to 320 ms / 15 ms (~4.7% duty) with
             * Interlaced Page Scan (0x0c47) to keep reconnect fast at ~3x lower idle RF power. */
            uint16_t newInt = origInt;
            uint16_t newWin = origWin;
            if (newInt > 0x0200u) newInt = 0x0200u;
            if (newWin < 0x0018u) newWin = 0x0018u;
            if (newWin > newInt) newWin = newInt;
            params[0] = uint8_t(newInt & 0xffu);
            params[1] = uint8_t((newInt >> 8) & 0xffu);
            params[2] = uint8_t(newWin & 0xffu);
            params[3] = uint8_t((newWin >> 8) & 0xffu);
            printf("TB710FU BT shim: 0x0c1c Write_Page_Scan_Activity interval=0x%04x->0x%04x window=0x%04x->0x%04x\n",
                   origInt, newInt, origWin, newWin);
        } else if (opcode == 0x0c47u && plen == 1u) {
            const uint8_t origType = params[0];
            if (origType == 0x00u) params[0] = 0x01u; /* Interlaced Page Scan */
            printf("TB710FU BT shim: 0x0c47 Write_Page_Scan_Type %u->%u\n", origType, params[0]);
        } else if ((opcode == 0x0405u || opcode == 0x0409u || opcode == 0x040bu || opcode == 0x040cu) && plen >= 6u) {
            printf("TB710FU BT shim: tx classic cmd 0x%04x peer=%02x:%02x:%02x:%02x:%02x:%02x\n",
                   opcode, params[5], params[4], params[3], params[2], params[1], params[0]);
        }
    }

    // One line per reconnect-relevant event, decoded from the whole frame. Everything printed here is
    // an address, a status or a counter: no key material is ever copied out of the controller.
    // Layout (HCI 4.x): ev[0]=type(0x04) ev[1]=event ev[2]=plen ev[3..]=payload, so a field named
    // "first" in the spec sits at index 3, not 2. Getting that off by one turns every address into
    // the previous field, which is exactly the kind of evidence a reconnect hunt cannot afford.
    void noteEvent(const uint8_t *ev, size_t len) {
        if (len < 4u) return;
        const uint8_t event = ev[1];
        if (event == 0x0eu && len >= 7u && ev[6] == 0) {
            const uint16_t op = uint16_t(ev[4]) | (uint16_t(ev[5]) << 8);
            if (op == 0x2005u) hasRandomAddress = true;
            if (op == 0x0c03u) {
                hasRandomAddress = false;
                clearLeConns();
            }
        }
        /* Extended Inquiry Result (0x2f) fires continuously during discovery and used to
         * consume the whole pair-event budget before the user pressed Pair, hiding every
         * authentication event. Log only connection/pairing events here. */
        if ((event == 0x05u || event == 0x07u || event == 0x09u || event == 0x0au ||
             event == 0x0bu || event == 0x0cu || event == 0x0du || event == 0x16u ||
             event == 0x17u || event == 0x19u || event == 0x1bu || event == 0x1du ||
             event == 0x1fu || event == 0x22u || event == 0x23u || event == 0x2bu ||
             event == 0x2cu || event == 0x30u || event == 0x31u ||
             event == 0x36u || event == 0x3bu || event == 0x3cu) && pairLogs < 240u) {
            uint8_t d[12] = {};
            const size_t n = len > 3u ? (len - 3u < sizeof(d) ? len - 3u : sizeof(d)) : 0u;
            for (size_t i = 0; i < n; ++i) d[i] = ev[3u + i];
            ++pairLogs;
            printf("TB710FU BT: pair event=0x%02x len=%u p0=%02x p1=%02x p2=%02x p3=%02x p4=%02x p5=%02x p6=%02x p7=%02x p8=%02x p9=%02x p10=%02x p11=%02x\n",
                   event, (unsigned)len, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10], d[11]);
        }
        if (event == 0x05u && len >= 7u && ev[3] == 0x00u) {
            /* Disconnection Complete: status, handle(2), reason */
            const uint16_t handle = uint16_t(ev[4]) | (uint16_t(ev[5]) << 8);
            dropLeConn(handle);
        }
        if (event == 0x03u && len >= 14u) {
            /* Connection Complete: status, handle(2), bdaddr(6), link_type, encryption_enabled */
            ++classicConnects;
            peerAddrKind = 0u;
            for (unsigned i = 0; i < 6u; ++i) peerAddr[i] = ev[6u + i];
            if (classicConnectLogs < 4u) {
                ++classicConnectLogs;
                printf("TB710FU BT: conn complete status=0x%02x peer=%02x:%02x:%02x:%02x:%02x:%02x "
                       "link=%u encr=%u count=%u\n", ev[3], peerAddr[5], peerAddr[4], peerAddr[3],
                       peerAddr[2], peerAddr[1], peerAddr[0], ev[12], ev[13], classicConnects);
            }
        } else if (event == 0x3eu && len >= 4u) {
            const uint8_t sub = ev[3];
            if (sub == 0x01u && len >= 22u) {
                /* LE Connection Complete: status, handle(2), role, peer_addr_type, peer(6), ... */
                ++leConnects;
                peerAddrKind = 1u;
                for (unsigned i = 0; i < 6u; ++i) peerAddr[i] = ev[9u + i];
                if (ev[4] == 0x00u) {
                    const uint16_t handle = uint16_t(ev[5]) | (uint16_t(ev[6]) << 8);
                    dropLeConn(handle);
                    (void)findLeConn(handle, true);
                }
                printf("TB710FU BT: le conn complete status=0x%02x role=%u oat=%u "
                       "peer=%02x:%02x:%02x:%02x:%02x:%02x count=%u\n", ev[4], ev[7], ev[8],
                       peerAddr[5], peerAddr[4], peerAddr[3], peerAddr[2], peerAddr[1], peerAddr[0],
                       leConnects);
            } else if (sub == 0x02u && len >= 14u) {
                /* LE Advertising Report: num, event_type, addr_type, addr(6), data_len, data, rssi */
                ++leAdvReports;
                if (leAdvLogs < 4u) {
                    const size_t dlen = ev[13];
                    const size_t rssiAt = 14u + dlen;
                    const int rssi = rssiAt < len ? (int)(int8_t)ev[rssiAt] : 0;
                    ++leAdvLogs;
                    printf("TB710FU BT: le adv report n=%u type=%u oat=%u "
                           "peer=%02x:%02x:%02x:%02x:%02x:%02x rssi=%d count=%u\n",
                           ev[4], ev[5], ev[6], ev[12], ev[11], ev[10], ev[9], ev[8], ev[7], rssi,
                           leAdvReports);
                }
            } else if (sub == 0x04u && len >= 15u) {
                /* LE Read Remote Features Complete: status, handle(2), features(8) */
                const uint16_t handle = uint16_t(ev[5]) | (uint16_t(ev[6]) << 8);
                if (ev[4] == 0x00u) {
                    LeConnState *c = findLeConn(handle, true);
                    if (c) {
                        c->remoteFeatKnown = true;
                        c->remoteSupports2m = (ev[8] & 0x01u) != 0u;
                    }
                }
                if (lePhyLogs < 16u) {
                    ++lePhyLogs;
                    printf("TB710FU BT: le remote features status=0x%02x handle=0x%04x f0=0x%02x f1=0x%02x\n",
                           ev[4], handle, ev[7], ev[8]);
                }
            } else if (sub == 0x0cu && len >= 9u) {
                /* LE PHY Update Complete: status, handle(2), tx_phy, rx_phy */
                const uint16_t handle = uint16_t(ev[5]) | (uint16_t(ev[6]) << 8);
                LeConnState *c = findLeConn(handle, true);
                if (c) {
                    c->phyReqPending = false;
                    if (ev[4] == 0x00u) {
                        if (ev[7] != 0u) c->curTxPhy = ev[7];
                        if (ev[8] != 0u) c->curRxPhy = ev[8];
                    }
                }
                if (lePhyLogs < 16u) {
                    ++lePhyLogs;
                    printf("TB710FU BT: le phy update status=0x%02x handle=0x%04x tx=%u rx=%u\n",
                           ev[4], handle, ev[7], ev[8]);
                }
            } else if ((sub == 0x0au || sub == 0x29u) && len >= 22u) {
                /* LE Enhanced Connection Complete v1 (0x0a) / v2 (0x29):
                 * status, handle(2), role, peer_addr_type, peer(6), ... */
                ++leConnects;
                peerAddrKind = 1u;
                for (unsigned i = 0; i < 6u; ++i) peerAddr[i] = ev[9u + i];
                if (ev[4] == 0x00u) {
                    const uint16_t handle = uint16_t(ev[5]) | (uint16_t(ev[6]) << 8);
                    dropLeConn(handle);
                    (void)findLeConn(handle, true);
                }
                printf("TB710FU BT: le enh conn complete sub=0x%02x status=0x%02x role=%u oat=%u "
                       "peer=%02x:%02x:%02x:%02x:%02x:%02x count=%u\n", sub, ev[4], ev[7], ev[8],
                       peerAddr[5], peerAddr[4], peerAddr[3], peerAddr[2], peerAddr[1], peerAddr[0],
                       leConnects);
            }
        } else if (event == 0x0fu && len >= 7u && ev[5] == 0x32u && ev[6] == 0x20u) {
            if (lastSetPhyPendingStatus) {
                if (ev[3] != 0x00u) {
                    LeConnState *c = findLeConn(lastSetPhyHandle, false);
                    if (c) c->phyReqPending = false;
                }
                lastSetPhyPendingStatus = false;
            }
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT: CS op=0x2032 status=0x%02x\n", ev[3]);
            }
        } else if (event == 0x0eu && len >= 7u && ev[4] == 0x31u && ev[5] == 0x20u) {
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT: CC op=0x2031 status=0x%02x\n", ev[6]);
            }
        } else if (event == 0x0eu && len >= 13u && ev[4] == 0x09u && ev[5] == 0x10u) {
            printf("TB710FU BT: Read_BD_ADDR status=0x%02x addr=%02x:%02x:%02x:%02x:%02x:%02x\n",
                   ev[6], ev[12], ev[11], ev[10], ev[9], ev[8], ev[7]);
        } else if (event == 0x0eu && len >= 7u && ev[5] == 0x0cu &&
                   (ev[4] == 0x1au || ev[4] == 0x1cu || ev[4] == 0x47u)) {
            printf("TB710FU BT: CC op=0x0c%02x status=0x%02x\n", ev[4], ev[6]);
        } else if (event == 0x17u && len >= 9u) {
            printf("TB710FU BT: link key request peer=%02x:%02x:%02x:%02x:%02x:%02x\n",
                   ev[8], ev[7], ev[6], ev[5], ev[4], ev[3]);
        } else if (event == 0x18u && len >= 26u) {
            printf("TB710FU BT: link key notify peer=%02x:%02x:%02x:%02x:%02x:%02x type=%u\n",
                   ev[8], ev[7], ev[6], ev[5], ev[4], ev[3], ev[25]);
        } else if (event == 0x04u && len >= 13u) {
            /* Connection Request: the *inbound* half of a reconnect, and the one event the old shim
             * never printed. Without it "the host never asked" and "the device asked and we never
             * answered" look identical in a boot log, and those two have opposite fixes. Payload has
             * no status: bdaddr(6), class_of_device(3), link_type(1). */
            ++connRequests;
            for (unsigned i = 0; i < 6u; ++i) peerAddr[i] = ev[3u + i];
            peerAddrKind = 0u;
            printf("TB710FU BT: conn REQUEST peer=%02x:%02x:%02x:%02x:%02x:%02x cod=0x%02x%02x%02x "
                   "link=%u count=%u\n", peerAddr[5], peerAddr[4], peerAddr[3], peerAddr[2],
                   peerAddr[1], peerAddr[0], ev[11], ev[10], ev[9], ev[12], connRequests);
        } else if (event == 0x06u && len >= 6u) {
            printf("TB710FU BT: auth complete status=0x%02x handle=0x%02x%02x\n",
                   ev[3], ev[5], ev[4]);
        } else if (event == 0x08u && len >= 7u) {
            printf("TB710FU BT: encryption change status=0x%02x handle=0x%02x%02x enabled=%u\n",
                   ev[3], ev[5], ev[4], ev[6]);
        }
    }

    // One line that answers "did the host even ask?" without a full packet trace: what the host
    // enabled, and what came back. Printed when the bridge goes idle, so a boot log always ends with
    // the state the reconnect window left behind.
    void printSummary() const {
        printf("TB710FU BT: reconnect summary scan=0x%02x page_scan=0x%02x adv=%u classic_conn=%u conn_req=%u "
               "le_conn=%u vsc=%u sanitized=%u\n", (unsigned)leScanOn, (unsigned)lastScanEnable,
               leAdvReports, classicConnects, connRequests, leConnects, vscCount, leSanitizedCount);
    }

    uint8_t filterRxByte(RxFramer &f, uint8_t b, bool logPatch) {
        if (f.pos == 0) {
            f.hdr[0] = b;
            f.patchCmdMask = false;
            switch (b) {
            case 0x04: f.pos = 1; f.total = 3; break;
            case 0x03: f.pos = 1; f.total = 4; break;
            case 0x02:
            case 0x05: f.pos = 1; f.total = 5; break;
            default:   f.pos = 0; f.total = 0; break;
            }
            // A command-complete payload is longer than hdr[]; keep the head of every event frame so
            // noteEvent can read a peer address once the length is known. Only the pass that logs
            // (logPatch) records: forwardRealRx() also runs this over a copy of the framer to learn
            // how much the tty will take, and that speculative pass runs past the bytes the real pass
            // has consumed. Letting it touch evCap would zero the capture of a frame that straddles
            // two chunks, which is most of them at 3 Mbaud.
            if (logPatch) {
                evCapLen = (f.hdr[0] == 0x04u) ? 1u : 0u;
                if (evCapLen) evCap[0] = b;
            }
            return b;
        }
        // Gated on logPatch as well as on evCapLen: forwardRealRx() runs this same function over a
        // copy of the framer to learn how much the tty will take, and that speculative pass must not
        // append into the capture buffer the real pass is still filling.
        if (logPatch && evCapLen && evCapLen < sizeof(evCap)) evCap[evCapLen++] = b;
        if (f.pos < sizeof(f.hdr)) f.hdr[f.pos] = b;
        if (logPatch && f.hdr[0] == 0x04) {
            const uint8_t event = f.hdr[1];
            if ((event == 0x03 || event == 0x06 || event == 0x08) && f.pos == 3)
                printf("TB710FU BT: hci event=0x%02x status=0x%02x\n", event, b);
            if (event == 0x3e && f.pos == 4 &&
                (f.hdr[3] == 0x01 || f.hdr[3] == 0x0a || f.hdr[3] == 0x29))
                printf("TB710FU BT: hci LE event=0x%02x status=0x%02x\n", f.hdr[3], b);
            if (event == 0x05 && f.pos == 6)
                printf("TB710FU BT: hci disconnect status=0x%02x reason=0x%02x\n", f.hdr[3], b);
        }
        if (f.hdr[0] == 0x04 && f.pos == 2) {
            f.total = 3u + b;
        } else if (f.hdr[0] == 0x03 && f.pos == 3) {
            f.total = 4u + b;
        } else if (f.hdr[0] == 0x02 && f.pos == 4) {
            f.total = 5u + (size_t(f.hdr[3]) | (size_t(b) << 8));
        } else if (f.hdr[0] == 0x05 && f.pos == 4) {
            f.total = 5u + ((size_t(f.hdr[3]) | (size_t(b) << 8)) & 0x3fffu);
        } else if (f.hdr[0] == 0x04 && f.pos == 6) {
            if (f.hdr[1] == 0x0e && f.hdr[2] == 0x44 &&
                f.hdr[4] == 0x02 && f.hdr[5] == 0x10 && b == 0x00) {
                f.patchCmdMask = true;
            }
        } else if (f.patchCmdMask && f.pos == 25) {
            const uint8_t orig = b;
            b |= 0x0cu;
            if (logPatch && !cmdMaskPatched) {
                cmdMaskPatched = true;
                printf("TB710FU BT shim: patched Read_Local_Supported_Commands[18]: 0x%02x -> 0x%02x\n",
                       orig, b);
            }
        }
        ++f.pos;
        if (f.pos >= f.total) {
            if (logPatch && evCapLen >= 3u) noteEvent(evCap, evCapLen);
            f.pos = 0;
            f.total = 0;
            f.patchCmdMask = false;
            // Only the logging pass owns the capture. The speculative pass in forwardRealRx runs on a
            // copy of the framer but shares this buffer, and clearing it there would throw away the
            // head of a frame whose tail has not been read yet.
            if (logPatch) evCapLen = 0;
        }
        return b;
    }

    bool tickPhyTimeouts(uint64_t nowNs) {
        curTimeNs = nowNs;
        /* Never inject a synthetic event mid-H4-frame from the UART. */
        if (rxFramer.pos != 0) return false;
        bool injected = false;
        for (size_t i = 0; i < kMaxLeConns; ++i) {
            LeConnState &c = leConns[i];
            if (!c.inUse || !c.phyReqPending || nowNs < c.phyReqDeadlineNs) continue;
            const uint8_t txPhy = c.curTxPhy ? c.curTxPhy : 1u;
            const uint8_t rxPhy = c.curRxPhy ? c.curRxPhy : 1u;
            const uint8_t ev[9] = {
                0x04u, 0x3eu, 0x06u, 0x0cu, 0x00u,
                uint8_t(c.handle & 0xffu), uint8_t((c.handle >> 8) & 0xffu),
                txPhy, rxPhy
            };
            if (!enqueueRx(ev, sizeof(ev))) break;
            c.phyReqPending = false;
            injected = true;
            if (lePhyLogs < 16u) {
                ++lePhyLogs;
                printf("TB710FU BT shim: synthesized LE_PHY_Update_Complete handle=0x%04x tx=%u rx=%u (2s watchdog)\n",
                       c.handle, txPhy, rxPhy);
            }
        }
        return injected;
    }

    size_t forwardRealRx(const uint8_t *p, size_t n, size_t (*deliver)(const uint8_t *, size_t)) {
        size_t totalAccepted = 0;
        while (totalAccepted < n) {
            uint8_t tmp[256];
            const size_t chunk = (n - totalAccepted) < sizeof(tmp) ? (n - totalAccepted) : sizeof(tmp);
            RxFramer trial = rxFramer;
            for (size_t i = 0; i < chunk; ++i)
                tmp[i] = filterRxByte(trial, p[totalAccepted + i], false);
            const size_t took = deliver(tmp, chunk);
            for (size_t i = 0; i < took; ++i)
                (void)filterRxByte(rxFramer, p[totalAccepted + i], true);
            totalAccepted += took;
            if (took < chunk) break;
        }
        return totalAccepted;
    }

    static bool isConnectionCommand(uint16_t opcode) {
        return opcode == 0x0405u || opcode == 0x0409u ||
               opcode == 0x200du || opcode == 0x2043u;
    }

    size_t rxSpace() const { return sizeof(rxBuf) - rxLen; }

    bool enqueueRx(const uint8_t *data, size_t len) {
        if (len > rxSpace()) return false;
        for (size_t i = 0; i < len; ++i)
            rxBuf[(rxHead + rxLen + i) % sizeof(rxBuf)] = data[i];
        rxLen += len;
        return true;
    }

    void drainRx(size_t (*deliver)(const uint8_t *, size_t)) {
        while (rxLen) {
            const size_t contig = sizeof(rxBuf) - rxHead;
            const size_t chunk = rxLen < contig ? rxLen : contig;
            const size_t took = deliver(rxBuf + rxHead, chunk);
            if (!took) break;
            rxHead = (rxHead + took) % sizeof(rxBuf);
            rxLen -= took;
        }
    }

    void recordVsc(uint16_t opcode, uint8_t plen) {
        ++vscCount;
        bool seen = false;
        for (uint32_t i = 0; i < vscUnique; ++i) {
            if (vscOpcodes[i] == opcode) { seen = true; break; }
        }
        if (!seen) {
            if (vscUnique < sizeof(vscOpcodes) / sizeof(vscOpcodes[0]))
                vscOpcodes[vscUnique++] = opcode;
            printf("TB710FU BT shim: intercepted VSC 0x%04x plen=%u (count=%u)\n",
                   opcode, plen, vscCount);
        }
    }

    bool handleVsc(uint16_t opcode, const uint8_t *params, uint8_t plen) {
        (void)params;
        recordVsc(opcode, plen);
        uint8_t ev[32];
        size_t evLen = 0;
        ev[0] = 0x04;
        ev[1] = 0x0e;
        ev[3] = 0x01;
        ev[4] = uint8_t(opcode & 0xff);
        ev[5] = uint8_t((opcode >> 8) & 0xff);
        ev[6] = 0x00;

        switch (opcode) {
        case 0x0c5a:
            ev[2] = 5;
            ev[7] = 0x01;
            evLen = 8;
            break;
        case 0x0c5b:
            ev[2] = 4;
            evLen = 7;
            break;
        case 0xfc79:
            ev[2] = 10;
            ev[7] = 0x85; /* BCM4355 (v77 up-to-date in BlueTool) */
            ev[8] = 0x01;
            ev[9] = 0x00;
            ev[10] = 0x01;
            ev[11] = 0x01;
            ev[12] = 0x00;
            evLen = 13;
            break;
        case 0xfc5a:
            ev[2] = 12;
            for (unsigned i = 7; i < 15; ++i) ev[i] = 0;
            ev[7] = 0x85;
            ev[8] = 0x01;
            evLen = 15;
            break;
        case 0xfc01:
            ev[2] = 4;
            evLen = 7;
            break;
        default:
            ev[6] = 0x01; /* HCI Unknown Command */
            ev[2] = 4;
            evLen = 7;
            break;
        }
        return enqueueRx(ev, evLen);
    }

    static size_t headerSize(uint8_t type) {
        switch (type) {
        case 0x01: case 0x03: return 4;
        case 0x02: case 0x05: return 5;
        default: return 0;
        }
    }

    static size_t frameTotal(const uint8_t *hdr) {
        switch (hdr[0]) {
        case 0x01: case 0x03: return 4u + hdr[3];
        case 0x02: return 5u + (size_t(hdr[3]) | (size_t(hdr[4]) << 8));
        case 0x05: return 5u + ((size_t(hdr[3]) | (size_t(hdr[4]) << 8)) & 0x3fffu);
        default: return 0;
        }
    }

    int pullFrame(uint32_t (*take)(uint8_t *, uint32_t)) {
        if (txReady) return 1;
        // A short TTY read can leave the first chunk partially assembled.
        // Do not overwrite it with continuation bytes.
        if (txStreamRemain > 0 && txHave == 0) {
            const size_t want = txStreamRemain < sizeof(txBuf) ? txStreamRemain : sizeof(txBuf);
            const size_t got = take(txBuf, uint32_t(want));
            if (!got) return 0;
            txHave = got;
            txNeed = got;
            txStreamRemain -= got;
            txStreamChunk = true;
            txReady = true;
            return 1;
        }
        for (unsigned iter = 0; iter < 4; ++iter) {
            if (txHave == 0) {
                uint8_t type = 0;
                if (!take(&type, 1u)) return 0;
                const size_t hdr = headerSize(type);
                if (!hdr) {
                    txBuf[0] = type;
                    txHave = 1;
                    txNeed = 1;
                    txStreamChunk = false;
                    txReady = true;
                    return 1;
                }
                txBuf[0] = type;
                txHave = 1;
                txNeed = hdr;
                txStreamChunk = false;
            }
            const size_t hdr = headerSize(txBuf[0]);
            if (txHave < hdr) {
                const size_t got = take(txBuf + txHave, uint32_t(hdr - txHave));
                txHave += got;
                if (txHave < hdr) return 0;
                txNeed = frameTotal(txBuf);
                if (!txNeed) {
                    txReady = true;
                    return 1;
                }
                if (txNeed > sizeof(txBuf)) {
                    /* Stream oversized ACL/ISO frames in bounded chunks so the H4 framing stays
                     * synchronized instead of leaving payload bytes to be parsed as headers. */
                    txStreamRemain = txNeed - sizeof(txBuf);
                    txNeed = sizeof(txBuf);
                }
            }
            if (txHave < txNeed) {
                const size_t got = take(txBuf + txHave, uint32_t(txNeed - txHave));
                txHave += got;
                if (txHave < txNeed) return 0;
            }
            if (txStreamRemain == 0 && txBuf[0] == 0x01 && txNeed >= 4) {
                const uint16_t opcode = uint16_t(txBuf[1]) | (uint16_t(txBuf[2]) << 8);
                if ((opcode >> 10) == 0x3fu || opcode == 0x0c5au || opcode == 0x0c5bu) {
                    // Real and synthesized events share a stream. Finish any partial real frame first.
                    if (rxFramer.pos != 0) return 0;
                    if (handleVsc(opcode, txBuf + 4, txBuf[3])) {
                        txHave = 0;
                        txNeed = 0;
                        return 2;
                    }
                    return 0;
                }
                sanitizeStandardCmd(opcode, txBuf + 4, txBuf[3]);
            }
            txReady = true;
            return 1;
        }
        return 0;
    }

    void consumeForwarded() {
        txHave = 0;
        txNeed = 0;
        txStreamChunk = false;
        txReady = false;
    }
};
