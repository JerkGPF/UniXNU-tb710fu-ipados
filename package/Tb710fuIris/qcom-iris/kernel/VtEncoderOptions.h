// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "VtProperty.h"
#include "IrisMedia.h"

namespace vtenc {
using namespace vtwire;
struct Field { const char *name, *type; };
enum Key { Rate, Limits, Period, Seconds, Fps, Temporal, Reorder, OpenGop, RealTime, Delay,
           Quality, Profile, Entropy, BaseRate, Efficiency, Priority, Primaries, Transfer, Matrix, Clean, Aspect, Count };
constexpr Field fields[] = {
    {"AverageBitRate","Number"}, {"DataRateLimits","Array"}, {"MaxKeyFrameInterval","Number"},
    {"MaxKeyFrameIntervalDuration","Number"}, {"ExpectedFrameRate","Number"},
    {"AllowTemporalCompression","Boolean"}, {"AllowFrameReordering","Boolean"}, {"AllowOpenGOP","Boolean"},
    {"RealTime","Boolean"}, {"MaxFrameDelayCount","Number"}, {"Quality","Number"},
    {"ProfileLevel","String"}, {"H264EntropyMode","String"}, {"BaseLayerFrameRate","Number"},
    {"MaximizePowerEfficiency","Boolean"}, {"Priority","Number"}, {"ColorPrimaries","String"},
    {"TransferFunction","String"}, {"YCbCrMatrix","String"}, {"CleanAperture","Dictionary"},
    {"PixelAspectRatio","Dictionary"}
};
static_assert(sizeof(fields) / sizeof(*fields) == Count);
constexpr const char *cleanKeys[] = {"Width", "Height", "HorizontalOffset", "VerticalOffset"};
constexpr const char *aspectKeys[] = {"HorizontalSpacing", "VerticalSpacing"};
inline Key lookup(const char *name, bool hevc) {
    for (unsigned i = 0; i < Count; ++i)
        if (!(hevc && i == Entropy) && !strcmp(name, fields[i].name)) return Key(i);
    return Count;
}
inline bool integer(Property v, uint32_t &out) {
    uint64_t q;
    if (!v.number(q) || (q & 65535)) return false;
    out = uint32_t(q >> 16);
    return true;
}
inline bool geometry(const Property &v, uint32_t *out, const char *const *names, unsigned n) {
    if (v.kind != 13 || v.count > n) return false;
    unsigned seen = 0;
    for (unsigned i = 0; i < v.count; ++i) {
        Property key, value;
        char name[32];
        if (!v.child(i,key) || !key.text(name,sizeof name) || !v.child(i+v.count,value)) return false;
        unsigned j = 0;
        while (j < n && strcmp(name,names[j])) ++j;
        if (j == n || (seen & (1u << j)) || !integer(value,out[j]) || out[j] > 65535) return false;
        seen |= 1u << j;
    }
    return (seen & 3) == 3 && out[0] && out[1];
}
inline bool put(IrisEncodeOptions &o, Key key, const Property &v, bool hevc) {
    uint64_t q = 0;
    char text[64];
    switch (key) {
    case Rate: return integer(v,o.bitrate) && o.bitrate && o.bitrate <= 160000000;
    case Limits: {
        Property bytes, seconds;
        if (v.kind != 10) return false;
        if (!v.count) { o.limitBytes = o.limitSeconds = o.peak = 0; return true; }
        if (v.count != 2 || !v.child(0,bytes) || !v.child(1,seconds) || !integer(bytes,o.limitBytes) ||
            !seconds.number(q) || !q || q > UINT32_MAX) return false;
        o.limitSeconds = uint32_t(q);
        const uint64_t peak = uint64_t(o.limitBytes) * 8 * 65536 / q;
        if (!peak || peak > 160000000) return false;
        o.peak = uint32_t(peak);
        return true;
    }
    case Period: return integer(v,o.interval) && o.interval <= INT32_MAX;
    case Seconds:
        if (!v.number(q) || q > UINT32_MAX) return false;
        o.durationQ16 = uint32_t(q); return true;
    case Fps:
        if (!v.number(q) || q < 65536 || q > 240u * 65536) return false;
        o.fpsQ16 = uint32_t(q); return true;
    case BaseRate:
        if (!v.number(q) || q > 240u * 65536) return false;
        o.baseFpsQ16 = uint32_t(q); return true;
    case Efficiency: o.efficient = v.count != 0; return v.kind == 0;
    case Priority:
        if (!v.number(q) || q > 65536) return false;
        o.priorityQ16 = uint32_t(q); return true;
    case Quality:
        if (!v.number(q) || q > 65536) return false;
        o.qualitySet = true; o.qualityQ16 = uint32_t(q); return true;
    case Temporal: o.temporal = v.count != 0; return v.kind == 0;
    case RealTime: o.realtime = v.count != 0; return v.kind == 0;
    case OpenGop: case Reorder:
        // A permission is not a requirement. Keep the requested policy for
        // readback; the current low-delay stream uses a closed GOP without B frames.
        if (v.kind != 0) return false;
        if (key == OpenGop) o.allowOpenGop = v.count != 0;
        else o.allowReorder = v.count != 0;
        return true;
    case Delay: return integer(v,o.delay) && o.delay <= INT32_MAX;
    case Profile:
        if (!v.text(text,sizeof text)) return false;
        if (hevc) return !strcmp(text,"HEVC_Main_AutoLevel");
        if (!strcmp(text,"H264_High_AutoLevel")) o.profile = 4;
        else if (!strcmp(text,"H264_Main_AutoLevel")) o.profile = 2;
        else if (!strcmp(text,"H264_Baseline_AutoLevel")) o.profile = 0;
        else return false;
        return true;
    case Entropy:
        if (!v.text(text,sizeof text)) return false;
        if (!strcmp(text,"CABAC")) o.entropy = 1;
        else if (!strcmp(text,"CAVLC")) o.entropy = 0;
        else return false;
        return true;
    case Primaries: case Transfer: case Matrix: {
        static constexpr struct { const char *name; uint8_t code[3]; } colors[] = {
            {"ITU_R_709_2",{1,1,1}}, {"ITU_R_2020",{9,14,9}}, {"P3_D65",{12,0,0}},
            {"SMPTE_C",{6,0,0}}, {"EBU_3213",{5,0,0}}, {"ITU_R_601_4",{0,0,6}},
            {"SMPTE_240M_1995",{0,7,7}}, {"sRGB",{0,13,0}}, {"Linear",{0,8,0}},
            {"SMPTE_ST_2084_PQ",{0,16,0}}, {"ITU_R_2100_HLG",{0,18,0}}
        };
        const unsigned i = key - Primaries;
        if (!v.text(o.colorName[i],sizeof o.colorName[i])) return false;
        for (const auto &c : colors) if (!strcmp(c.name,o.colorName[i])) {
            o.color[i] = c.code[i]; return o.color[i] != 0;
        }
        return false;
    }
    case Clean:
        o.clean[2] = o.clean[3] = 0;
        return geometry(v,o.clean,cleanKeys,4);
    case Aspect: return geometry(v,o.aspect,aspectKeys,2);
    default: return false;
    }
}
inline int get(Plist &p, const IrisEncodeOptions &o, Key k, bool hevc) {
    switch (k) {
    case Rate: return p.integer(o.peak && o.bitrate > o.peak ? o.peak : o.bitrate);
    case Limits: {
        const int items[] = {p.integer(o.limitBytes), p.fixed(o.limitSeconds)};
        return p.array(items,o.peak ? 2 : 0);
    }
    case Period: return p.integer(o.interval);
    case Seconds: return p.fixed(o.durationQ16);
    case Fps: return p.fixed(o.fpsQ16);
    case BaseRate: return p.fixed(o.baseFpsQ16 ? o.baseFpsQ16 : o.fpsQ16);
    case Efficiency: return p.boolean(o.efficient);
    case Priority: return p.fixed(o.priorityQ16);
    case Quality: return o.qualitySet ? p.fixed(o.qualityQ16) : -1;
    case Temporal: return p.boolean(o.temporal);
    case RealTime: return p.boolean(o.realtime);
    case Reorder: return p.boolean(o.allowReorder);
    case OpenGop: return p.boolean(o.allowOpenGop);
    case Delay: return p.integer(o.delay);
    case Profile: return p.string(hevc ? "HEVC_Main_AutoLevel" : o.profile == 4 ? "H264_High_AutoLevel" :
                                  o.profile == 2 ? "H264_Main_AutoLevel" : "H264_Baseline_AutoLevel");
    case Entropy: return p.string(o.entropy && o.profile ? "CABAC" : "CAVLC");
    case Primaries: case Transfer: case Matrix:
        return o.color[k-Primaries] ? p.string(o.colorName[k-Primaries]) : -1;
    case Clean: case Aspect: {
        const auto *values = k == Clean ? o.clean : o.aspect;
        if (!values[0]) return -1;
        int keys[4], items[4];
        const unsigned n = k == Clean ? 4 : 2;
        for (unsigned i = 0; i < n; ++i) {
            keys[i] = p.string(k == Clean ? cleanKeys[i] : aspectKeys[i]);
            items[i] = p.integer(values[i]);
        }
        return p.dict(keys,items,n);
    }
    default: return -1;
    }
}

// The caller holds the client lock. Publish a batch only after validating every value.
inline int configure(IrisEncodeOptions &options, bool hevc, bool batch, const uint8_t *m, uint32_t n) {
    IrisEncodeOptions pending = options;
    Property key, value;
    Param k, v;
    char name[96];
    if (!batch) {
        if (!param(m,n,cc(",key"),k) || !param(m,n,cc(",val"),v) ||
            !key.open(k.value,k.size) || !key.text(name,sizeof name) || !value.open(v.value,v.size)) return -12902;
        const Key field = lookup(name,hevc);
        if (field == Count) return -12900;
        if (!put(pending,field,value,hevc)) return -12902;
    } else {
        const uint8_t *at = m;
        Atom a;
        Property dict;
        bool found = false;
        while (next(at,m+n,a)) {
            if (a.type == cc("para") && a.size >= 8 && be32(a.body+4) == cc("=pls") &&
                dict.open(a.body+8,a.size-8) && dict.kind == 13) { found = true; break; }
        }
        if (!found || dict.count > Count) return -12902;
        uint32_t seen = 0;
        for (unsigned i = 0; i < dict.count; ++i) {
            if (!dict.child(i,key) || !key.text(name,sizeof name) || !dict.child(i+dict.count,value)) return -12902;
            const Key field = lookup(name,hevc);
            if (field == Count) return -12900;
            if ((seen & (1u << field)) || !put(pending,field,value,hevc)) return -12902;
            seen |= 1u << field;
        }
    }
    options = pending;
    return 0;
}
} // namespace vtenc
