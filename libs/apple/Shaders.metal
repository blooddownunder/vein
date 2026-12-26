#include <metal_stdlib>
using namespace metal;

struct Out { float4 at [[position]]; float2 uv; };

// `rect` is x, y, width, height in clip space, from the top left.
vertex Out quad_vertex(uint i [[vertex_id]], constant float4 &rect [[buffer(0)]]) {
    float2 uv = float2(i & 1, i >> 1);
    return {float4(rect.x + uv.x * rect.z, rect.y - uv.y * rect.w, 0, 1), uv};
}

fragment float4 screen_fragment(Out in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
    float2 size = float2(t.get_width(), t.get_height());
    if (max(fwidth(in.uv.x) * size.x, fwidth(in.uv.y) * size.y) > 0.99) return float4(t.sample(s, in.uv).rgb, 1);
    // Enlarged: Catmull-Rom keeps the edges of text sharp and smooth, where bilinear blurs them.
    // Nine bilinear samples stand for its sixteen pixels. After SampleTextureCatmullRom, Copyright (c) 2019 MJP, MIT.
    float2 at = in.uv * size, mid = floor(at - 0.5) + 0.5, f = at - mid;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2, p[3] = {(mid - 1) / size, (mid + w2 / w12) / size, (mid + 2) / size}, w[3] = {w0, w12, w3};
    float3 sum = 0;
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 3; x++) sum += t.sample(s, float2(p[x].x, p[y].y)).rgb * w[x].x * w[y].y;
    return float4(saturate(sum), 1);
}

fragment float4 cursor_fragment(Out in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
    return t.sample(s, in.uv);
}

// Exact tiles, and video (full-range BT.709) on the tiles marked in `owner`. One output pixel is one guest pixel.
fragment float4 compose_fragment(Out in [[stage_in]], texture2d<float> tiles [[texture(0)]], texture2d<float> luma [[texture(1)]],
                                 texture2d<float> chroma [[texture(2)]], const device uchar *owner [[buffer(0)]],
                                 constant uint &cols [[buffer(1)]], sampler s [[sampler(0)]]) {
    uint2 p = uint2(in.at.xy);
    if (!owner[(p.y / 16) * cols + p.x / 16]) return float4(tiles.read(p).rgb, 1);
    float y = luma.read(p).r;
    float2 c = chroma.sample(s, in.at.xy / 2 / float2(chroma.get_width(), chroma.get_height())).rg - 128.0 / 255;
    return float4(saturate(float3(y + 1.5748 * c.y, y - 0.1873 * c.x - 0.4681 * c.y, y + 1.8556 * c.x)), 1);
}
