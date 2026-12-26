// The top of the window: blood runs down from the edge, a drop falls, and its landing is the heartbeat.
// The same picture as `bleed` in libs/apple/Blood.metal.
cbuffer C : register(b0) { float2 size; float time; float scale; float4 logo; };   // points; pixels per point; x, y, w, h
Texture2D art : register(t0);
SamplerState smooth_ : register(s0);

float hash1(float n) { return frac(sin(n * 127.1) * 43758.5453); }
float smin(float a, float b, float k) {
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}
// smin and drop: after Inigo Quilez (iquilezles.org/articles, MIT). See THIRD-PARTY-NOTICES.md.
float drop(float2 p, float r, float tip, float h) {
    p = float2(abs(p.x), -p.y);
    h = max(h, r - tip + 0.01);
    float b = (r - tip) / h, a = sqrt(1 - b * b), k = dot(p, float2(-b, a));
    return k < 0 ? length(p) - r : k > a * h ? length(p - float2(0, h)) - tip : dot(p, float2(a, b)) - r;
}
float4 wet(float d, float2 g, float depth) {
    float t = saturate(-d / depth), e = 1 - t;
    float3 n = normalize(float3(g / max(length(g), 0.4) * e, sqrt(max(1 - e * e, 0.0)) + 0.05));
    float3 l = normalize(float3(-0.45, -0.75, 0.55));
    float light = max(dot(n, l), 0.0);
    float shine = pow(max(dot(reflect(-l, n), float3(0, 0, 1)), 0.0001), 26.0);
    float back = pow(max(dot(n, normalize(float3(0.5, 0.8, 0.25))), 0.0001), 3.0);
    float3 c = lerp(float3(0.30, 0.012, 0.045), float3(0.90, 0.115, 0.215), smoothstep(0.0, 0.85, light));
    c += float3(1.0, 0.80, 0.80) * shine * 0.85 + float3(0.75, 0.10, 0.18) * back * 0.45;
    float a = 1 - smoothstep(-0.5, 0.5, d);
    return float4(saturate(c) * a, a);
}
float bump(float s, float at, float w) { return exp(-((s - at) / w) * ((s - at) / w)); }
float beat(float s) { return 4 * bump(s, 12, 4) - 5 * bump(s, 22, 2) + 25 * bump(s, 28, 2.6) - 10 * bump(s, 34, 2.4) + 6 * bump(s, 52, 6); }
float4 trace(float y, float height, float slope, float bright) {
    float d = abs(y - height) / sqrt(1 + slope * slope);
    float core = 1 - smoothstep(0.5, 1.3, d), glow = exp(-d * 0.35) * 0.35 * bright, a = core * lerp(0.45, 1.0, bright);
    float3 c = lerp(float3(0.62, 0.10, 0.18), float3(1.0, 0.34, 0.42), bright);
    return float4(c * a + float3(0.86, 0.12, 0.23) * glow, max(a, glow));
}

static const float PERIOD = 3.2, GRAVITY = 1300;
float field(float2 p, float hero, float floorY) {
    float base = 9 + 4 * sin(p.x * 0.021 + 0.6) + 3 * sin(p.x * 0.047 + 2 + time * 0.25), d = p.y - base, cell = floor(p.x / 31);
    [unroll] for (int i = -1; i <= 1; i++) {
        float k = cell + i, x = (k + 0.5 + (hash1(k + 11) - 0.5) * 0.6) * 31, h = hash1(k + 3);
        float len = base + 3 + 58 * h * h * h * (0.86 + 0.14 * sin(time * (0.35 + 0.5 * hash1(k + 5)) + k)), r = lerp(2.4, 5.0, hash1(k + 7));
        if (abs(x - hero) >= 24) d = smin(d, drop(p - float2(x, len), r, r * 0.5, len), 10);
    }
    float hang = min(64.0, floorY * 0.34), since = frac(time / PERIOD) * PERIOD, start = PERIOD - sqrt(2 * (floorY - hang) / GRAVITY);
    float2 q = p - float2(hero, 0);
    if (since < start) {
        float u = smoothstep(0.0, 1.0, since / start), swell = u * u, y = lerp(base + 5, hang, swell), r = lerp(3.0, 8.0, u);
        d = smin(d, drop(q - float2(0, y), r, lerp(2.4, 1.0, swell), y), 9);
    } else {
        float t = since - start, y = hang + 0.5 * GRAVITY * t * t, back = lerp(hang - 14, base + 4, smoothstep(0.0, 0.28, t));
        d = smin(d, drop(q - float2(0, back), 1.8, 1.4, back), 9);
        d = min(d, drop(q - float2(0, min(y, floorY) - 7), 7.5, 0.8, 15 + 24 * t));
    }
    if (since < 0.6) {
        [unroll] for (int i = 0; i < 7; i++) {
            float vx = (i - 3.0) * 34 + 14 * (hash1(i + 31) - 0.5), vy = 150 + 120 * hash1(i + 41), y = floorY - vy * since + 450 * since * since;
            if (y < floorY) d = min(d, length(q - float2(vx * since, y)) - (2.9 - 1.6 * hash1(i + 51)) * (1 - since));
        }
        float2 e = (q - float2(0, floorY)) / float2(8 + 60 * since, 3.6 * (1 - since / 0.6) + 0.01);
        d = min(d, (length(e) - 1) * 3.0);
    }
    return d;
}

float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }

float4 ps(float4 at : SV_Position) : SV_Target {
    float2 p = at.xy / scale;
    float hero = size.x * 0.74, floorY = size.y - 14, d = 9;
    // Most of the window is far from any blood.
    [branch] if (p.y < 96 || abs(p.x - hero) < 130) d = field(p, hero, floorY);
    float4 o = 0;
    float behind = frac(time / PERIOD) * PERIOD * 250 - abs(p.x - hero);
    if (p.y > floorY - 34) {
        float y0 = beat(behind), y1 = beat(behind - 0.5);
        o = trace(p.y, floorY - y0, (y1 - y0) * 2, behind > 0 ? exp(-behind / 90) : 0);
    }
    [branch] if (d < 1) {
        float2 g = float2(field(p + float2(0.6, 0), hero, floorY), field(p + float2(0, 0.6), hero, floorY)) - d;
        float4 b = wet(d, g, 7);
        o = b + o * (1 - b.a);
    }
    float3 c = o.rgb + 10.0 / 255 * (1 - o.a);
    float2 u = (p - logo.xy) / logo.zw;
    if (all(u >= 0) && all(u <= 1)) c = max(c, art.SampleLevel(smooth_, u, 0).rgb);
    return float4(c, 1);
}
