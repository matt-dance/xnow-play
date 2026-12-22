// NV12 / P010 decoder surface to RGB. One file, two entry points.
cbuffer Convert : register(b0) {
    float4 rowR, rowG, rowB;   // xyz: YUV weights, w: offset
    float2 uvScale;            // visible size / surface size
    float2 chromaMax;          // keeps chroma filtering off the padding rows
};
Texture2DArray<float> luma : register(t0);
Texture2DArray<float2> chroma : register(t1);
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
