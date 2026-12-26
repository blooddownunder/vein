// Buttons with ragged ink edges, and the switch.
#include "app.h"
#include <math.h>

static float hash(float x, float y) {
    float s = sinf(x * 127.1f + y * 311.7f) * 43758.5453f;
    return s - floorf(s);
}
static float noise(float x, float y) {
    float ix = floorf(x), iy = floorf(y), fx = x - ix, fy = y - iy;
    fx = fx * fx * (3 - 2 * fx), fy = fy * fy * (3 - 2 * fy);
    float a = hash(ix, iy), b = hash(ix + 1, iy), c = hash(ix, iy + 1), d = hash(ix + 1, iy + 1);
    a += (b - a) * fx, c += (d - c) * fx;
    return a + (c - a) * fy;
}
// Moves a point, for ragged edges: `ink` in libs/apple/Blood.metal.
static void ink(float *x, float *y, float amount, float seed) {
    float px = *x, py = *y;
    *x += ((noise(px * 0.16f + seed, py * 0.16f + seed) - 0.5f) * 1.4f + (noise(px * 0.55f + seed + 80, py * 0.55f + seed + 80) - 0.5f) * 0.6f) * amount;
    *y += ((noise(px * 0.13f + seed + 40, py * 0.13f + seed + 40) - 0.5f) * 1.4f + (noise(px * 0.5f + seed + 120, py * 0.5f + seed + 120) - 0.5f) * 0.6f) * amount;
}
// Distance to a box with round corners, more than 0 outside.
static float box(float x, float y, float cx, float cy, float hw, float hh, float r) {
    float dx = fabsf(x - cx) - hw + r, dy = fabsf(y - cy) - hh + r, ox = max(dx, 0), oy = max(dy, 0);
    return sqrtf(ox * ox + oy * oy) + min(max(dx, dy), 0) - r;
}
static void over(float c[3], COLORREF f, float a) {
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    c[0] += (GetRValue(f) - c[0]) * a, c[1] += (GetGValue(f) - c[1]) * a, c[2] += (GetBValue(f) - c[2]) * a;
}

void draw_button(HDC dc, RECT r, Look look, const wchar_t *text, HFONT font, float s, bool down, bool hot, bool on, bool off, bool focus) {
    int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFO bi = {{sizeof bi.bmiHeader, w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0}, {{0}}};
    DWORD *px;
    HDC m = CreateCompatibleDC(dc);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!bm) return (void)DeleteDC(m);
    HGDIOBJ was = SelectObject(m, bm);
    float W = w / s, H = h / s;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        float x = (i + 0.5f) / s, y = (j + 0.5f) / s, c[3] = {10, 10, 10}, qx = x, qy = y;
        if (look == STAMP) {
            ink(&qx, &qy, 3.2f, 9);
            over(c, off ? RGB(90, 70, 74) : down ? RED : hot ? RGB(255, 96, 114) : HOT, 0.5f - box(qx, qy, W / 2, H / 2, W / 2 - 4, H / 2 - 4, 0) * s);
        } else if (look == INK) {
            ink(&qx, &qy, 3, 21);
            over(c, hot ? HOT : RED, 0.5f - box(qx, qy, W / 2, H - 7, W / 2 - 5, 1.25f, 0) * s);
        } else {
            float at = on ? W - H / 2 : H / 2;
            over(c, on ? HOT : hot ? RGB(66, 62, 63) : RGB(48, 46, 47), 0.5f - box(x, y, W / 2, H / 2, W / 2 - 2, H / 2 - 2, H / 2 - 2) * s);
            over(c, off ? DIM : RGB(255, 255, 255), 0.5f - box(x, y, at, H / 2, H / 2 - 4, H / 2 - 4, H / 2 - 4) * s);
        }
        if (focus) over(c, BONE, 0.75f - fabsf(box(x, y, W / 2, H / 2, W / 2 - 0.75f, H / 2 - 0.75f, look == SWITCH ? H / 2 - 0.75f : 2)) * s);
        px[j * w + i] = (DWORD)(c[0] + 0.5f) << 16 | (DWORD)(c[1] + 0.5f) << 8 | (DWORD)(c[2] + 0.5f);
    }
    if (look != SWITCH) {
        RECT t = {0, 0, w, h - (look == INK ? (int)(4 * s) : 0)};
        HGDIOBJ f = SelectObject(m, font);
        SetBkMode(m, TRANSPARENT);
        SetTextColor(m, look == STAMP ? GROUND : off ? DIM : down ? HOT : BONE);
        SetTextCharacterExtra(m, (int)(0.6f * s + 0.5f));
        DrawTextW(m, text, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(m, f);
    }
    BitBlt(dc, r.left, r.top, w, h, m, 0, 0, SRCCOPY);
    SelectObject(m, was);
    DeleteObject(bm);
    DeleteDC(m);
}
