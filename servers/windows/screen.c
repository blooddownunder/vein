// Takes the screen with DXGI desktop duplication.
#include "win.h"
#include "cursor.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RECTS 256

typedef struct {
    RECT r[MAX_RECTS];
    UINT n;
    bool all;
} Damage;

static struct {
    int display;
    HANDLE taken;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutputDuplication *dup;
    // The server reads one while the next frame goes into the other.
    ID3D11Texture2D *tex[2];
    bool mapped[2];
    int back;
    UINT w, h;
    Damage last;
    uint8_t *meta, *shape;
    UINT meta_size, shape_size;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info;
    bool pointer, shape_new;
    uint32_t hot_x, hot_y;
} C;

HANDLE win_on;
RECT win_area;
pthread_mutex_t win_area_mu = SRWLOCK_INIT;

void screen_taken(void) { SetEvent(C.taken); }

bool win_follow_desktop(void) {
    static __declspec(thread) HDESK mine;
    HDESK d = OpenInputDesktop(0, FALSE, GENERIC_ALL);
    if (!d) return false;
    if (!SetThreadDesktop(d)) {
        CloseDesktop(d);
        return false;
    }
    if (mine) CloseDesktop(mine);
    mine = d;
    return true;
}

static void close_screen(void) {
    // The client keeps the last picture until the next one.
    server_lock();
    server_screen(NULL, 0, 0, 0);
    server_unlock();
    for (int i = 0; i < 2; i++) {
        if (C.mapped[i]) ID3D11DeviceContext_Unmap(C.ctx, (ID3D11Resource *)C.tex[i], 0);
        C.mapped[i] = false;
        RELEASE(C.tex[i]);
    }
    RELEASE(C.dup);
    RELEASE(C.ctx);
    RELEASE(C.dev);
}

// Calls `f` for every output that shows a part of the desktop, until it returns true.
static bool outputs(bool (*f)(IDXGIAdapter1 *a, IDXGIOutput *o, const DXGI_OUTPUT_DESC *d, int i, void *arg), void *arg) {
    IDXGIFactory1 *fac;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) return false;
    IDXGIAdapter1 *a;
    IDXGIOutput *o;
    int n = 0;
    bool done = false;
    for (UINT i = 0; !done && IDXGIFactory1_EnumAdapters1(fac, i, &a) == S_OK; i++) {
        for (UINT j = 0; !done && IDXGIAdapter1_EnumOutputs(a, j, &o) == S_OK; j++) {
            DXGI_OUTPUT_DESC d;
            if (SUCCEEDED(IDXGIOutput_GetDesc(o, &d)) && d.AttachedToDesktop) done = f(a, o, &d, ++n, arg);
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(fac);
    return done;
}

static bool print_output(IDXGIAdapter1 *a, IDXGIOutput *o, const DXGI_OUTPUT_DESC *d, int i, void *arg) {
    (void)o, (void)arg;
    DXGI_ADAPTER_DESC1 ad;
    IDXGIAdapter1_GetDesc1(a, &ad);
    const RECT *r = &d->DesktopCoordinates;
    printf("%d: %ldx%ld at %ld,%ld on %ls%s\n", i, r->right - r->left, r->bottom - r->top, r->left, r->top, ad.Description, !r->left && !r->top ? " (main)" : "");
    return false;
}

int screen_list(void) {
    outputs(print_output, NULL);
    return 0;
}

static bool open_output(IDXGIAdapter1 *a, IDXGIOutput *o, const DXGI_OUTPUT_DESC *d, int i, void *arg) {
    HRESULT *hr = arg;
    const RECT *r = &d->DesktopCoordinates;
    if (C.display ? i != C.display : r->left || r->top) return false;
    IDXGIOutput1 *o1 = NULL;
    *hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &C.dev, NULL, &C.ctx);
    if (SUCCEEDED(*hr)) *hr = IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput1, (void **)&o1);
    if (SUCCEEDED(*hr)) *hr = IDXGIOutput1_DuplicateOutput(o1, (IUnknown *)C.dev, &C.dup);
    RELEASE(o1);
    pthread_mutex_lock(&win_area_mu);
    win_area = *r;
    pthread_mutex_unlock(&win_area_mu);
    return true;
}

static bool open_screen(void) {
    static HRESULT told;
    HRESULT hr = DXGI_ERROR_NOT_FOUND;
    win_follow_desktop();
    outputs(open_output, &hr);
    if (FAILED(hr)) {
        if (hr != told) server_say("cannot take the screen: error %08lx%s", hr, hr == E_ACCESSDENIED ? ", needs the service for this desktop" : "");
        told = hr;
        close_screen();
        return false;
    }
    told = 0;
    DXGI_OUTDUPL_DESC d;
    IDXGIOutputDuplication_GetDesc(C.dup, &d);
    // The picture comes without the rotation of the screen.
    if (d.Rotation > DXGI_MODE_ROTATION_IDENTITY) server_say("this screen is turned, and shows sideways");
    if (d.ModeDesc.Width != C.w || d.ModeDesc.Height != C.h) server_say("screen %ux%u", d.ModeDesc.Width, d.ModeDesc.Height);
    C.w = d.ModeDesc.Width, C.h = d.ModeDesc.Height;
    if (C.w > SERVER_MAX_DIM || C.h > SERVER_MAX_DIM) return close_screen(), false;
    D3D11_TEXTURE2D_DESC t = {.Width = C.w, .Height = C.h, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
                              .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    for (int i = 0; i < 2; i++)
        if (FAILED(ID3D11Device_CreateTexture2D(C.dev, &t, NULL, &C.tex[i]))) return close_screen(), false;
    C.last.all = true;
    C.pointer = false, C.shape_new = false;
    return true;
}

// Fills `d` with what changed in this frame.
static void changes(const DXGI_OUTDUPL_FRAME_INFO *info, Damage *d) {
    d->n = 0, d->all = !info->TotalMetadataBufferSize;
    if (d->all) return;
    if (info->TotalMetadataBufferSize > C.meta_size) {
        free(C.meta);
        C.meta_size = info->TotalMetadataBufferSize;
        C.meta = malloc(C.meta_size);
        if (!C.meta) abort();
    }
    UINT n;
    if (FAILED(IDXGIOutputDuplication_GetFrameMoveRects(C.dup, C.meta_size, (DXGI_OUTDUPL_MOVE_RECT *)C.meta, &n))) return (void)(d->all = true);
    for (UINT i = 0; i < n / sizeof(DXGI_OUTDUPL_MOVE_RECT); i++) {
        if (d->n == MAX_RECTS) return (void)(d->all = true);
        d->r[d->n++] = ((DXGI_OUTDUPL_MOVE_RECT *)C.meta)[i].DestinationRect;
    }
    if (FAILED(IDXGIOutputDuplication_GetFrameDirtyRects(C.dup, C.meta_size, (RECT *)C.meta, &n))) return (void)(d->all = true);
    for (UINT i = 0; i < n / sizeof(RECT); i++) {
        if (d->n == MAX_RECTS) return (void)(d->all = true);
        d->r[d->n++] = ((RECT *)C.meta)[i];
    }
}

static void copy(ID3D11Texture2D *from, const Damage *d) {
    ID3D11Resource *to = (ID3D11Resource *)C.tex[C.back];
    for (UINT i = 0; i < d->n; i++) {
        const RECT *r = &d->r[i];
        if (r->left < 0 || r->top < 0 || r->right > (LONG)C.w || r->bottom > (LONG)C.h || r->left >= r->right || r->top >= r->bottom) continue;
        D3D11_BOX b = {(UINT)r->left, (UINT)r->top, 0, (UINT)r->right, (UINT)r->bottom, 1};
        ID3D11DeviceContext_CopySubresourceRegion(C.ctx, to, 0, b.left, b.top, 0, (ID3D11Resource *)from, 0, &b);
    }
}

static bool show(IDXGIResource *res, const DXGI_OUTDUPL_FRAME_INFO *info) {
    static Damage now;
    ID3D11Texture2D *from;
    if (FAILED(IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&from))) return false;
    changes(info, &now);
    // This buffer missed the last frame.
    if (C.last.all || now.all) {
        ID3D11DeviceContext_CopyResource(C.ctx, (ID3D11Resource *)C.tex[C.back], (ID3D11Resource *)from);
    } else {
        copy(from, &C.last);
        copy(from, &now);
    }
    ID3D11Texture2D_Release(from);
    IDXGIOutputDuplication_ReleaseFrame(C.dup);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(C.ctx, (ID3D11Resource *)C.tex[C.back], 0, D3D11_MAP_READ, 0, &m))) return false;
    C.mapped[C.back] = true;
    ResetEvent(C.taken);
    server_lock();
    server_idle();
    server_screen(m.pData, C.w, C.h, m.RowPitch);
    if (now.all) server_damage(0, 0, C.w, C.h);
    for (UINT i = 0; !now.all && i < now.n; i++) {
        const RECT *r = &now.r[i];
        server_damage((uint32_t)r->left, (uint32_t)r->top, (uint32_t)(r->right - r->left), (uint32_t)(r->bottom - r->top));
    }
    server_frame();
    server_unlock();
    C.back = !C.back;
    if (C.mapped[C.back]) ID3D11DeviceContext_Unmap(C.ctx, (ID3D11Resource *)C.tex[C.back], 0);
    C.mapped[C.back] = false;
    C.last = now;
    return true;
}

// Turns a Windows pointer into 64x64 BGRA with premultiplied alpha.
static bool pointer_shape(uint32_t out[CURSOR_SIDE * CURSOR_SIDE]) {
    const DXGI_OUTDUPL_POINTER_SHAPE_INFO *s = &C.shape_info;
    uint32_t w = s->Width, h = s->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME ? s->Height / 2 : s->Height;
    if (!w || !h || w > 512 || h > 512) return false;
    uint32_t *px = calloc((size_t)w * h, 4);
    uint8_t *flip = calloc(w, h); // pixels that invert what is below
    if (!px || !flip) abort();
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t *p = &px[y * w + x], v;
            if (s->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
                uint8_t bit = (uint8_t)(0x80 >> (x & 7));
                bool keep = C.shape[y * s->Pitch + x / 8] & bit, xor = C.shape[(y + h) * s->Pitch + x / 8] & bit;
                *p = keep ? 0 : xor ? 0xffffffff : 0xff000000;
                flip[y * w + x] = keep && xor;
                continue;
            }
            memcpy(&v, C.shape + y * s->Pitch + x * 4, 4);
            uint32_t a = v >> 24;
            if (s->Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
                flip[y * w + x] = a && v & 0xffffff;
                *p = a ? 0 : v | 0xff000000;
            } else {
                *p = a << 24 | (v >> 16 & 255) * a / 255 << 16 | (v >> 8 & 255) * a / 255 << 8 | (v & 255) * a / 255;
            }
        }
    // The client cannot invert. Black with a white edge shows on everything.
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            if (!flip[y * w + x]) continue;
            px[y * w + x] = 0xff000000;
            for (int k = 0; k < 9; k++) {
                uint32_t i = x + (uint32_t)(k % 3) - 1, j = y + (uint32_t)(k / 3) - 1;
                if (i < w && j < h && !flip[j * w + i] && !px[j * w + i]) px[j * w + i] = 0xffffffff;
            }
        }
    C.hot_x = (uint32_t)s->HotSpot.x, C.hot_y = (uint32_t)s->HotSpot.y;
    cursor_fit(px, w, h, &C.hot_x, &C.hot_y, out);
    free(px), free(flip);
    return true;
}

static void pointer(const DXGI_OUTDUPL_FRAME_INFO *info) {
    static uint32_t img[CURSOR_SIDE * CURSOR_SIDE];
    if (info->PointerShapeBufferSize) {
        if (info->PointerShapeBufferSize > C.shape_size) {
            free(C.shape);
            C.shape_size = info->PointerShapeBufferSize;
            C.shape = malloc(C.shape_size);
            if (!C.shape) abort();
        }
        UINT need;
        if (SUCCEEDED(IDXGIOutputDuplication_GetFramePointerShape(C.dup, C.shape_size, C.shape, &need, &C.shape_info)) && pointer_shape(img)) C.shape_new = true;
    }
    if (!info->LastMouseUpdateTime.QuadPart) return;
    bool on = info->PointerPosition.Visible;
    server_lock();
    if (C.shape_new || on != C.pointer) server_cursor(on ? (const uint8_t *)img : NULL, C.hot_x, C.hot_y);
    if (on) server_cursor_at(info->PointerPosition.Position.x + (int32_t)C.hot_x, info->PointerPosition.Position.y + (int32_t)C.hot_y);
    server_unlock();
    C.pointer = on, C.shape_new = false;
}

static void *run(void *arg) {
    (void)arg;
    plat_exact();
    for (;;) {
        if (WaitForSingleObject(win_on, 0)) {
            // Nobody looks: let the GPU rest.
            if (C.dup) close_screen();
            WaitForSingleObject(win_on, INFINITE);
        }
        if (!C.dup && !open_screen()) {
            plat_nap(200000);
            continue;
        }
        DXGI_OUTDUPL_FRAME_INFO info;
        IDXGIResource *res = NULL;
        HRESULT hr = IDXGIOutputDuplication_AcquireNextFrame(C.dup, 100, &info, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) {
            // Another mode, a full-screen game, or the lock screen.
            close_screen();
            continue;
        }
        pointer(&info);
        bool ok = true, drawn = info.LastPresentTime.QuadPart != 0;
        if (drawn) ok = show(res, &info);
        else IDXGIOutputDuplication_ReleaseFrame(C.dup);
        IDXGIResource_Release(res);
        if (!ok) close_screen();
        // Windows joins the changes while nothing asks for them, so the next frame is always the newest.
        else if (drawn) WaitForSingleObject(C.taken, 50);
    }
    return NULL;
}

void screen_start(int display) {
    C.display = display;
    C.taken = CreateEventW(NULL, FALSE, FALSE, NULL);
    pthread_t t;
    pthread_create(&t, NULL, run, NULL);
}
