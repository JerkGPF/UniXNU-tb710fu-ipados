#include <metal_stdlib>
using namespace metal;

struct NmYCbCrParams {
    uint width;
    uint height;
    uint flags;
    uint reserved;
};

kernel void nm_v2_ycbcr420_to_rgba(texture2d<float, access::sample> src [[texture(0)]],
                                   texture2d<float, access::write> dst [[texture(1)]],
                                   constant NmYCbCrParams &p [[buffer(0)]],
                                   uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    constexpr sampler s(coord::normalized, filter::linear, address::clamp_to_edge);
    const float2 uv = (float2(gid) + 0.5f) / float2(float(p.width), float(p.height));
    const float4 t = src.sample(s, uv);
    float y = t.r;
    float cb = t.g;
    float cr = t.b;
    const bool fullRange = (p.flags & 1u) != 0u;
    const bool tenBit = (p.flags & 2u) != 0u;
    if (tenBit) {
        if (!fullRange) {
            y = max((y - 64.0f / 1023.0f) * (1023.0f / 876.0f), 0.0f);
            cb = (cb - 512.0f / 1023.0f) * (1023.0f / 896.0f);
            cr = (cr - 512.0f / 1023.0f) * (1023.0f / 896.0f);
        } else {
            cb -= 0.5f;
            cr -= 0.5f;
        }
    } else {
        if (!fullRange) {
            y = max((y - 16.0f / 255.0f) * (255.0f / 219.0f), 0.0f);
            cb = (cb - 128.0f / 255.0f) * (255.0f / 224.0f);
            cr = (cr - 128.0f / 255.0f) * (255.0f / 224.0f);
        } else {
            cb -= 0.5f;
            cr -= 0.5f;
        }
    }
    float3 rgb;
    if ((p.flags & 4u) != 0u) {
        // 10-bit: BT.2020 non-constant luminance, then approximate BT.2020 -> BT.709 gamut.
        const float3 lrgb = float3(y + 1.4746f * cr,
                                   y - 0.164553f * cb - 0.571353f * cr,
                                   y + 1.8814f * cb);
        const float3 lin = pow(clamp(lrgb, 0.0f, 1.0f), float3(2.2f));
        const float3 m = float3(1.6605f * lin.r - 0.5876f * lin.g - 0.0728f * lin.b,
                                -0.1246f * lin.r + 1.1329f * lin.g - 0.0083f * lin.b,
                                -0.0182f * lin.r - 0.1006f * lin.g + 1.1187f * lin.b);
        rgb = pow(clamp(m, 0.0f, 1.0f), float3(1.0f / 2.2f));
    } else {
        // 8-bit: BT.709
        rgb = float3(y + 1.5748f * cr,
                     y - 0.187324f * cb - 0.468124f * cr,
                     y + 1.8556f * cb);
    }
    dst.write(float4(clamp(rgb, 0.0f, 1.0f), 1.0f), gid);
}
