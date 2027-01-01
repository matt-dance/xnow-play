// SPDX-License-Identifier: GPL-3.0-or-later
// NV12 / P010 decoder surface to RGB, plus SDR-to-HDR10 PQ overlay composition.
cbuffer Convert : register(b0) {
    float4 rowR, rowG, rowB;   // xyz: YUV weights, w: offset
    float2 uvScale;            // visible size / surface size
    float2 chromaMax;          // keeps chroma filtering off the padding rows
};
Texture2DArray<float> luma : register(t0);
Texture2DArray<float2> chroma : register(t1);
Texture2D<float4> overlayTex : register(t2);
SamplerState linearClamp : register(s0);
struct Vertex { float4 position : SV_POSITION; float2 uv : TEXCOORD0; };
Vertex VideoVS(uint id : SV_VertexID) {
    Vertex v;
    float2 corner = float2((id << 1) & 2, id & 2); // one triangle that covers the viewport
    v.position = float4(corner.x * 2 - 1, 1 - corner.y * 2, 0, 1);
    v.uv = corner * uvScale;
    return v;
}
float4 VideoPS(Vertex v) : SV_TARGET {
    float4 yuv = float4(luma.Sample(linearClamp, float3(v.uv, 0)),
                        chroma.Sample(linearClamp, float3(min(v.uv, chromaMax), 0)), 1);
    return float4(saturate(float3(dot(rowR, yuv), dot(rowG, yuv), dot(rowB, yuv))), 1);
}
Vertex OverlayVS(uint id : SV_VertexID) {
    Vertex v;
    float2 corner = float2((id << 1) & 2, id & 2);
    v.position = float4(corner.x * 2 - 1, 1 - corner.y * 2, 0, 1);
    v.uv = corner;
    return v;
}
float3 srgbToLinear(float3 c) {
    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 1e-7), 2.4);
}
float3 rec709To2020(float3 c) {
    return float3(
        dot(c, float3(0.6274040, 0.3292820, 0.0433136)),
        dot(c, float3(0.0690970, 0.9195400, 0.0113612)),
        dot(c, float3(0.0163916, 0.0880132, 0.8955950))
    );
}
float3 linearToPq(float3 l) {
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 4096.0 * 32.0;
    const float c3 = 2392.0 / 4096.0 * 32.0;
    float3 lm = pow(max(l, 1e-12), m1);
    return pow(max((c1 + c2 * lm) / (1.0 + c3 * lm), 1e-12), m2);
}
float4 OverlayPS(Vertex v) : SV_TARGET {
    float4 ov = overlayTex.Sample(linearClamp, v.uv);
    if (ov.a <= 0.0005) discard;
    float3 srgb = saturate(ov.rgb / max(ov.a, 1e-5));
    // ITU-R BT.2408 reference graphics white (203 nits) in 10,000-nit PQ space.
    float3 linear2020 = max(rec709To2020(srgbToLinear(srgb)), 0.0) * (203.0 / 10000.0);
    return float4(linearToPq(linear2020), ov.a);
}
