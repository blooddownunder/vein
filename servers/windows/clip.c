// The Windows clipboard: text and pictures, both ways.
#include "win.h"
#include <stdlib.h>
#include <string.h>
#include <wincodec.h>

static HWND win;
static UINT png, no_monitor;
static uint32_t reading; // owned by the clipboard window thread
typedef struct { uint32_t kind, len; uint8_t *data; } Clip;

static bool open_clip(void) {
    // Another program may hold it for a moment.
    for (int i = 0; i < 20; i++) {
        if (OpenClipboard(win)) return true;
        Sleep(10);
    }
    return false;
}

static IWICImagingFactory *wic(void) {
    static IWICImagingFactory *f;
    if (!f) CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f);
    return f;
}

static bool wanted(uint32_t kind, const uint8_t *d, size_t len) {
    if (!len || len > CLIP_MAX) return false;
    server_lock();
    server_clip(reading, kind, d, (uint32_t)len);
    server_unlock();
    return true;
}

static bool take_text(void) {
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *w = h ? GlobalLock(h) : NULL;
    if (!w) return false;
    int wn = (int)wcsnlen(w, GlobalSize(h) / 2), n = WideCharToMultiByte(CP_UTF8, 0, w, wn, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s) {
        WideCharToMultiByte(CP_UTF8, 0, w, wn, s, n, NULL, NULL);
        size_t k = 0;
        for (int i = 0; i < n; i++)
            if (s[i] != '\r' || i + 1 == n || s[i + 1] != '\n') s[k++] = s[i];
        wanted(CLIP_TEXT, (uint8_t *)s, k);
        free(s);
    }
    GlobalUnlock(h);
    return true;
}

static bool take_png(void) {
    HANDLE h = GetClipboardData(png);
    const uint8_t *p = h ? GlobalLock(h) : NULL;
    if (!p) return false;
    bool ok = wanted(CLIP_PNG, p, GlobalSize(h));
    GlobalUnlock(h);
    return ok;
}

static void take_bitmap(void) {
    HBITMAP b = GetClipboardData(CF_BITMAP);
    IWICImagingFactory *f = wic();
    if (!b || !f) return;
    IWICBitmap *bmp = NULL;
    IStream *st = NULL;
    IWICBitmapEncoder *enc = NULL;
    IWICBitmapFrameEncode *fr = NULL;
    HRESULT hr = IWICImagingFactory_CreateBitmapFromHBITMAP(f, b, NULL, WICBitmapIgnoreAlpha, &bmp);
    if (SUCCEEDED(hr)) hr = CreateStreamOnHGlobal(NULL, TRUE, &st);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatPng, NULL, &enc);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(enc, st, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(enc, &fr, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(fr, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_WriteSource(fr, (IWICBitmapSource *)bmp, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(fr);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(enc);
    HGLOBAL g;
    STATSTG stat;
    if (SUCCEEDED(hr) && SUCCEEDED(GetHGlobalFromStream(st, &g)) && SUCCEEDED(IStream_Stat(st, &stat, STATFLAG_NONAME))) {
        const uint8_t *p = GlobalLock(g);
        if (p) wanted(CLIP_PNG, p, (size_t)stat.cbSize.QuadPart), GlobalUnlock(g);
    }
    RELEASE(fr);
    RELEASE(enc);
    RELEASE(st);
    RELEASE(bmp);
}

static void changed(void) {
    reading = server_clip_session();
    if (!reading || GetClipboardOwner() == win || !open_clip()) return;
    // Password managers mark what must not leave this program.
    if (no_monitor && !IsClipboardFormatAvailable(no_monitor)) {
        if (!take_text() && !take_png()) take_bitmap();
    }
    CloseClipboard();
}

static HGLOBAL global(const void *d, size_t n) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
    void *p = g ? GlobalLock(g) : NULL;
    if (!p) return NULL;
    memcpy(p, d, n);
    GlobalUnlock(g);
    return g;
}

static HGLOBAL text(const Clip *c) {
    // Windows text has \r\n and ends with a zero.
    char *s = malloc((size_t)c->len * 2 + 1);
    if (!s) return NULL;
    size_t n = 0;
    for (uint32_t i = 0; i < c->len; i++) {
        if (c->data[i] == '\n' && (!i || c->data[i - 1] != '\r')) s[n++] = '\r';
        if (c->data[i]) s[n++] = (char)c->data[i];
    }
    s[n++] = 0;
    int w = MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0);
    HGLOBAL g = w > 0 ? GlobalAlloc(GMEM_MOVEABLE, (size_t)w * 2) : NULL;
    wchar_t *p = g ? GlobalLock(g) : NULL;
    if (p) MultiByteToWideChar(CP_UTF8, 0, s, (int)n, p, w), GlobalUnlock(g);
    free(s);
    return g;
}

// A picture as CF_DIB, for the many programs that do not know PNG.
static HGLOBAL dib(const Clip *c) {
    IWICImagingFactory *f = wic();
    if (!f) return NULL;
    IWICStream *st = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICBitmapSource *px = NULL;
    HGLOBAL g = NULL;
    UINT w = 0, h = 0;
    HRESULT hr = IWICImagingFactory_CreateStream(f, &st);
    if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromMemory(st, c->data, c->len);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateDecoderFromStream(f, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec);
    if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(dec, 0, &fr);
    if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)fr, &px);
    if (SUCCEEDED(hr)) hr = IWICBitmapSource_GetSize(px, &w, &h);
    if (SUCCEEDED(hr) && w && h && w <= 16384 && h <= 16384) {
        size_t n = (size_t)w * h * 4;
        g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + n);
        BITMAPINFOHEADER *b = g ? GlobalLock(g) : NULL;
        if (b) {
            *b = (BITMAPINFOHEADER){sizeof *b, (LONG)w, (LONG)h, 1, 32, BI_RGB, (DWORD)n, 0, 0, 0, 0};
            uint8_t *rows = (uint8_t *)(b + 1);
            // The rows of a DIB go from the bottom up.
            for (UINT y = 0; y < h && SUCCEEDED(hr); y++) {
                WICRect r = {0, (INT)y, (INT)w, 1};
                hr = IWICBitmapSource_CopyPixels(px, &r, w * 4, w * 4, rows + (size_t)(h - 1 - y) * w * 4);
            }
            GlobalUnlock(g);
            if (FAILED(hr)) g = GlobalFree(g);
        }
    }
    RELEASE(px);
    RELEASE(fr);
    RELEASE(dec);
    RELEASE(st);
    return g;
}

static void put(const Clip *c, uint32_t session) {
    HGLOBAL a = c->kind == CLIP_TEXT ? text(c) : dib(c), b = c->kind == CLIP_PNG ? global(c->data, c->len) : NULL;
    if ((a || b) && open_clip()) {
        if (session == server_clip_session() && EmptyClipboard()) {
            if (a && SetClipboardData(c->kind == CLIP_TEXT ? CF_UNICODETEXT : CF_DIB, a)) a = NULL;
            if (b && SetClipboardData(png, b)) b = NULL;
        }
        CloseClipboard();
    }
    if (a) GlobalFree(a);
    if (b) GlobalFree(b);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_CLIPBOARDUPDATE) return changed(), 0;
    if (m == WM_APP) {
        Clip *c = (Clip *)lp;
        if (wp && wp == server_clip_session()) put(c, (uint32_t)wp);
        free(c->data), free(c);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static void *run(void *arg) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    png = RegisterClipboardFormatW(L"PNG");
    no_monitor = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    WNDCLASSW c = {.lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"VeinClipboard"};
    RegisterClassW(&c);
    win = CreateWindowW(c.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, c.hInstance, NULL);
    SetEvent(arg);
    if (!win || !AddClipboardFormatListener(win)) return server_say("no clipboard: error %lu", GetLastError()), NULL;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    return NULL;
}

void clip_put(uint32_t kind, uint8_t *data, uint32_t len) {
    Clip *c = malloc(sizeof *c);
    if (!c) abort();
    *c = (Clip){kind, len, data};
    if (!win || !PostMessageW(win, WM_APP, server_clip_session(), (LPARAM)c)) free(data), free(c);
}

void clip_start(void) {
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    pthread_t t;
    pthread_create(&t, NULL, run, ready);
    WaitForSingleObject(ready, 5000);
    CloseHandle(ready);
}
