// The liquid parts of the look: dripping blood, the filling drop, the pulse line, the splash onto the screen.
#include <metal_stdlib>
#include <SwiftUI/SwiftUI_Metal.h>
using namespace metal;

static float hash1(float n) { return fract(sin(n * 127.1) * 43758.5453); }
static float hash2(float2 p) { return fract(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
static float noise(float2 p) {
    float2 i = floor(p), f = p - i;
    f = f * f * (3 - 2 * f);
    return mix(mix(hash2(i), hash2(i + float2(1, 0)), f.x), mix(hash2(i + float2(0, 1)), hash2(i + float2(1, 1)), f.x), f.y);
}
static float smin(float a, float b, float k) {
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

// smin and drop: after Inigo Quilez (iquilezles.org/articles, MIT). See THIRD-PARTY-NOTICES.md.
/// Distance to a drop: a circle of radius r at the origin, drawn out to a small tip h above it.
static float drop(float2 p, float r, float tip, float h) {
    p = float2(abs(p.x), -p.y);
    h = max(h, r - tip + 0.01);
    float b = (r - tip) / h, a = sqrt(1 - b * b), k = dot(p, float2(-b, a));
    if (k < 0) return length(p) - r;
    if (k > a * h) return length(p - float2(0, h)) - tip;
    return dot(p, float2(a, b)) - r;
}

/// Wet, rounded blood. d: distance (negative inside), g: which way is out, depth: how far in the edge stays round.
static half4 wet(float d, float2 g, float depth) {
    float t = clamp(-d / depth, 0.0, 1.0), e = 1 - t;
    float3 n = normalize(float3(g / max(length(g), 0.4) * e, sqrt(max(1 - e * e, 0.0)) + 0.05));
    float3 l = normalize(float3(-0.45, -0.75, 0.55));
    float light = max(dot(n, l), 0.0);
    float shine = pow(max(dot(reflect(-l, n), float3(0, 0, 1)), 0.0), 26.0);
    float back = pow(max(dot(n, normalize(float3(0.5, 0.8, 0.25))), 0.0), 3.0);
    float3 c = mix(float3(0.30, 0.012, 0.045), float3(0.90, 0.115, 0.215), smoothstep(0.0, 0.85, light));
    c += float3(1.0, 0.80, 0.80) * shine * 0.85 + float3(0.75, 0.10, 0.18) * back * 0.45;
    float a = 1 - smoothstep(-0.5, 0.5, d);
    return half4(half3(c) * a, a);
}

/// One heartbeat on a monitor, s points behind its front.
static float beat(float s) {
    #define BUMP(at, w) exp(-((s - at) / w) * ((s - at) / w))
    return 4 * BUMP(12.0, 4.0) - 5 * BUMP(22.0, 2.0) + 25 * BUMP(28.0, 2.6) - 10 * BUMP(34.0, 2.4) + 6 * BUMP(52.0, 6.0);
    #undef BUMP
}
static half4 trace(float y, float height, float slope, float bright) {
    float d = abs(y - height) / sqrt(1 + slope * slope);
    float core = 1 - smoothstep(0.5, 1.3, d), glow = exp(-d * 0.35) * 0.35 * bright;
    float a = core * mix(0.45, 1.0, bright);
    float3 c = mix(float3(0.62, 0.10, 0.18), float3(1.0, 0.34, 0.42), bright);
    return half4(half3(c * a + float3(0.86, 0.12, 0.23) * glow), max(a, glow));
}

// MARK: the top of the connection list

constant float PERIOD = 3.2, GRAVITY = 1300;

struct Fall { float hang, start, since; };
static Fall fall(float time, float floorY) {
    Fall f;
    f.hang = min(64.0, floorY * 0.34);
    f.since = fract(time / PERIOD) * PERIOD;                       // seconds since the last drop landed
    f.start = PERIOD - sqrt(2 * (floorY - f.hang) / GRAVITY);      // when the next one lets go
    return f;
}

static float bleedField(float2 p, float time, float hero, float floorY) {
    float base = 9 + 4 * sin(p.x * 0.021 + 0.6) + 3 * sin(p.x * 0.047 + 2 + time * 0.25);
    float d = p.y - base;
    const float s = 31;
    float cell = floor(p.x / s);
    for (int i = -1; i <= 1; i++) {
        float k = cell + i, x = (k + 0.5 + (hash1(k + 11) - 0.5) * 0.6) * s, h = hash1(k + 3);
        if (abs(x - hero) < 24) continue;
        float len = base + 3 + 58 * h * h * h * (0.86 + 0.14 * sin(time * (0.35 + 0.5 * hash1(k + 5)) + k));
        float r = mix(2.4, 5.0, hash1(k + 7));
        d = smin(d, drop(p - float2(x, len), r, r * 0.5, len), 10);
    }
    Fall f = fall(time, floorY);
    float2 q = p - float2(hero, 0);
    if (f.since < f.start) {
        float u = smoothstep(0.0, 1.0, f.since / f.start), swell = u * u;
        float y = mix(base + 5, f.hang, swell), r = mix(3.0, 8.0, u);
        d = smin(d, drop(q - float2(0, y), r, mix(2.4, 1.0, swell), y), 9);
    } else {
        float t = f.since - f.start, y = f.hang + 0.5 * GRAVITY * t * t;
        float back = mix(f.hang - 14, base + 4, smoothstep(0.0, 0.28, t));
        d = smin(d, drop(q - float2(0, back), 1.8, 1.4, back), 9);
        d = min(d, drop(q - float2(0, min(y, floorY) - 7), 7.5, 0.8, 15 + 24 * t));
    }
    float a = f.since;                                             // the splash
    if (a < 0.6) {
        for (int i = 0; i < 7; i++) {
            float vx = (float(i) - 3) * 34 + 14 * (hash1(i + 31) - 0.5), vy = 150 + 120 * hash1(i + 41);
            float y = floorY - vy * a + 0.5 * 900 * a * a;
            if (y < floorY) d = min(d, length(q - float2(vx * a, y)) - (2.9 - 1.6 * hash1(i + 51)) * (1 - a));
        }
        float w = 8 + 60 * a;
        float2 e = (q - float2(0, floorY)) / float2(w, 3.6 * (1 - a / 0.6) + 0.01);
        d = min(d, (length(e) - 1) * 3.0);
    }
    return d;
}

/// Blood runs down from the top edge. One drop lets go, lands on the line, and the landing is the heartbeat.
[[ stitchable ]] half4 bleed(float2 p, half4 color, float2 size, float time, float hero) {
    float floorY = size.y - 14;
    float d = bleedField(p, time, hero, floorY);
    half4 out = half4(0);
    float since = fall(time, floorY).since, q = abs(p.x - hero), front = since * 250;
    if (p.y > floorY - 34) {
        float y0 = beat(front - q), y1 = beat(front - q - 0.5);
        float behind = front - q, bright = behind > 0 ? exp(-behind / 90) : 0;
        out = trace(p.y, floorY - y0, (y1 - y0) * 2, bright);
    }
    if (d < 1) {
        const float e = 0.6;
        float2 g = float2(bleedField(p + float2(e, 0), time, hero, floorY), bleedField(p + float2(0, e), time, hero, floorY)) - d;
        half4 b = wet(d, g, 7);
        out = b + out * (1 - b.a);
    }
    return out;
}

/// The background: dark red moving very slowly under black, with a few faint drops sliding down it as on glass.
[[ stitchable ]] half4 tide(float2 p, half4 color, float2 size, float time) {
    float t = time * 0.05;
    float2 q = p / 210;
    float2 w = float2(noise(q + float2(t, -t * 0.6)), noise(q * 1.1 + float2(5.2 - t * 0.8, 1.3 + t * 0.5)));
    float v = noise(q * 0.9 + 2.2 * w + float2(0, -t)) * 0.65 + noise(q * 2.1 + 1.6 * w.yx + 9) * 0.35;
    float fold = smoothstep(0.26, 0.80, v), low = smoothstep(-0.1, 1.0, p.y / size.y);
    float3 c = float3(0.039) + float3(0.190, 0.008, 0.034) * fold * mix(0.6, 1.0, low);
    c += float3(0.045, 0.004, 0.010) * exp(-pow((v - 0.60) / 0.05, 2.0)) * low;   // where the folds catch the light
    const float s = 74;
    float k = floor(p.x / s), h = hash1(k + 61), x = (k + 0.25 + 0.5 * hash1(k + 71)) * s, long_ = size.y + 160;
    float run = time * (7 + 9 * h), y = fmod(run + 7 * sin(run * 0.045 + k) + hash1(k + 81) * long_, long_) - 80;
    float r = 2.2 + 2.6 * hash1(k + 91), d = drop(p - float2(x + 1.5 * sin(y * 0.03 + k), y), r, r * 0.3, r * 2.6);
    float trail = (1 - smoothstep(0.3, 1.4, abs(p.x - x - 1.5 * sin(p.y * 0.03 + k)))) * (p.y < y ? exp(-(y - p.y) / 70) : 0);
    c += float3(0.30, 0.02, 0.06) * trail * 0.35;
    if (d < 1) {
        float2 g = float2(drop(p + float2(0.6, 0) - float2(x + 1.5 * sin(y * 0.03 + k), y), r, r * 0.3, r * 2.6), drop(p + float2(0, 0.6) - float2(x + 1.5 * sin(y * 0.03 + k), y), r, r * 0.3, r * 2.6)) - d;
        half4 b = wet(d, g, r);
        c = mix(c, float3(b.rgb) * 0.55, float(b.a) * 0.8);
    }
    c += (hash2(p + fract(time)) - 0.5) * 0.008;                   // grain: no bands in the dark
    return half4(half3(c), 1);
}

// MARK: the drop that fills while a connection opens

[[ stitchable ]] half4 vial(float2 p, half4 color, float2 size, float time, float level, float alive) {
    float ph = fract(time / 1.1);
    float pulse = alive * (exp(-pow((ph - 0.08) / 0.05, 2.0)) + 0.6 * exp(-pow((ph - 0.27) / 0.06, 2.0)));
    float r = size.x * 0.235 * (1 + 0.045 * pulse), h = r * 1.72;
    float2 c = float2(size.x / 2, size.y / 2 + r * 0.42), q = p - c;
    float d = drop(q, r, r * 0.09, h);
    half4 out = half4(0);
    for (int i = 0; i < 2; i++) {                                  // rings, in the shape of the drop
        float a = fract(time / 1.1 - 0.08 - 0.5 * i), at = a * size.x * 0.24;
        float ring = (1 - smoothstep(0.4, 1.4, abs(d - at))) * (1 - a) * (1 - a) * 0.55 * alive * (d > 0 ? 1 : 0);
        out = max(out, half4(half3(0.86, 0.12, 0.23) * ring, ring));
    }
    float inside = 1 - smoothstep(-0.5, 0.5, d);
    half4 glass = half4(half3(0.115, 0.07, 0.08), 1) * inside;
    float edge = 1 - smoothstep(0.6, 1.8, abs(d + 1.2));
    glass = max(glass, half4(half3(0.42, 0.13, 0.19) * edge, edge) * inside);
    float top = r + 2 - level * (r + h + 4);                       // where the liquid ends
    float wave = alive * r * 0.055 * (sin(q.x * 6.5 / r + time * 3.1) + 0.6 * sin(q.x * 11 / r - time * 4.3));
    float under = q.y - (top + wave);
    float3 n = float3(q / (r * 1.04), 0);                          // the liquid, shaded as a ball
    n.z = sqrt(max(1 - dot(n.xy, n.xy), 0.04));
    float lit = max(dot(normalize(n), normalize(float3(-0.45, -0.6, 0.65))), 0.0);
    float3 body = mix(float3(0.26, 0.01, 0.04), float3(0.88, 0.115, 0.215), smoothstep(0.05, 0.95, lit));
    body += float3(0.55, 0.16, 0.18) * exp(-pow((under - 1.6) / 1.5, 2.0)) + float3(0.55, 0.06, 0.12) * exp(-pow((d + 2.0) / 2.0, 2.0)) * (q.y > 0 ? 0.6 : 0.0);
    float full = smoothstep(-0.5, 0.5, under) * inside;
    half4 fill = half4(half3(body) * full, full);
    glass = fill + glass * (1 - fill.a);
    float2 s = (q - float2(-r * 0.50, -r * 0.10)) / float2(r * 0.085, r * 0.36);   // the window's reflection
    float2x2 turn = float2x2(0.94, 0.34, -0.34, 0.94);
    float spark = (1 - smoothstep(0.3, 1.0, length(turn * s))) * 0.42 * inside;
    glass.rgb += half3(1.0, 0.86, 0.86) * spark * glass.a;
    return glass + out * (1 - glass.a);
}

/// A heart monitor. alive: 1 beats, 0 is a flat line.
[[ stitchable ]] half4 monitor(float2 p, half4 color, float2 size, float time, float alive) {
    const float every = 118;
    float head = fract(time / 2.6) * (size.x + 60), s = fmod(p.x + 40, every), k = alive * size.y / 64;
    float y0 = beat(s) * k, y1 = beat(s + 0.5) * k;
    float behind = head - p.x;
    if (behind < 0) behind += size.x + 60;
    float bright = exp(-behind / (size.x * 0.32));
    float gap = smoothstep(0.0, 26.0, size.x + 60 - behind);
    float ends = smoothstep(0.0, 40.0, p.x) * smoothstep(0.0, 40.0, size.x - p.x);
    return trace(p.y, size.y * 0.62 - y0, (y1 - y0) * 2, bright) * gap * ends;
}

/// The black cover bursts open onto the remote screen. at: 0 closed, 1 gone.
[[ stitchable ]] half4 burst(float2 p, half4 color, float2 size, float at) {
    float2 q = p - size / 2;
    float far = length(size) * 0.5, l = length(q), ang = atan2(q.y, q.x);
    float2 u = float2(cos(ang), sin(ang));
    float ragged = 0.62 + 0.36 * noise(u * 2.3 + 7) + 0.30 * pow(noise(u * 8.0 + 3), 3.0) + 0.07 * noise(u * 22);
    float edge = at * far * 1.85 * ragged, d = edge - l;           // more than 0: open
    float band = (26 + 70 * at) * (0.5 + noise(u * 5 + 1));
    half4 c = half4(0, 0, 0, 1);
    float in = -(d + 0);                                           // the wet rim lies just outside the hole
    float rim = abs(in - band * 0.5) - band * 0.5;
    if (at > 0) {
        half4 b = wet(rim, in < band * 0.5 ? -u : u, 12);
        c = b + c * (1 - b.a);
        float2 cell = floor(q / 26), o = (float2(hash2(cell), hash2(cell + 9)) - 0.5) * 14;   // flecks thrown ahead
        float2 f = q - (cell + 0.5) * 26 - o;
        float r = 5.5 * pow(hash2(cell + 21), 3.0) * smoothstep(band * 3.2, band, in);
        half4 fleck = wet(length(f) - r, f, 4) * (r > 0.6 ? 1 : 0);
        c = fleck + c * (1 - fleck.a);
    }
    return c * (1 - smoothstep(-0.6, 0.6, d));
}

/// Ragged ink edges for letters and labels.
[[ stitchable ]] float2 ink(float2 p, float amount, float seed) {
    float2 a = float2(noise(p * 0.16 + seed), noise(p * 0.13 + seed + 40)), b = float2(noise(p * 0.55 + seed + 80), noise(p * 0.5 + seed + 120));
    return p + ((a - 0.5) * 1.4 + (b - 0.5) * 0.6) * amount;
}
