// The masthead: Direct3D 11 on a child window, on its own thread.
#include "app.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <wincodec.h>

#define RELEASE(p) do { if (p) (p)->lpVtbl->Release(p), (p) = NULL; } while (0)

static struct {
    HWND w;
    HANDLE go;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain1 *chain;
    ID3D11RenderTargetView *rt;
    ID3D11ShaderResourceView *art;
    ID3D11Buffer *cb;
    UINT cw, ch;
    bool soft;            // no graphics card: the processor draws
} B;

static bool load_art(void) {
    IWICImagingFactory *f = NULL;
    IWICStream *s = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICBitmapSource *src = NULL;
    ID3D11Texture2D *t = NULL;
    DWORD len;
    UINT w = 0, h = 0;
    BYTE *px = NULL;
    const void *png = resource(IDR_LOGO, &len);
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateStream(f, &s)) && SUCCEEDED(IWICStream_InitializeFromMemory(s, (BYTE *)png, len)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(f, (IStream *)s, NULL, WICDecodeMetadataCacheOnDemand, &d)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &fr)) &&
        SUCCEEDED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, (IWICBitmapSource *)fr, &src)) &&
        SUCCEEDED(IWICBitmapSource_GetSize(src, &w, &h)) && (px = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)w * h * 4)) &&
        SUCCEEDED(IWICBitmapSource_CopyPixels(src, NULL, w * 4, w * h * 4, px))) {
        D3D11_TEXTURE2D_DESC td = {w, h, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SUBRESOURCE_DATA sd = {px, w * 4, 0};
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(B.dev, &td, &sd, &t))) ID3D11Device_CreateShaderResourceView(B.dev, (ID3D11Resource *)t, NULL, &B.art);
    }
    if (px) HeapFree(GetProcessHeap(), 0, px);
    RELEASE(t); RELEASE(src); RELEASE(fr); RELEASE(d); RELEASE(s); RELEASE(f);
    return B.art != NULL;
}

static ID3DBlob *compile(const char *entry, const char *target) {
    DWORD len;
    const void *src = resource(IDR_BLEED, &len);
    ID3DBlob *code = NULL, *err = NULL;
    D3DCompile(src, len, "bleed", NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (err) OutputDebugStringA(ID3D10Blob_GetBufferPointer(err));
    RELEASE(err);
    return code;
}

static void close_gpu(void) {
    RELEASE(B.rt); RELEASE(B.art); RELEASE(B.cb); RELEASE(B.chain); RELEASE(B.ctx); RELEASE(B.dev);
    B.cw = B.ch = 0;
}

static bool open_gpu(void) {
    static ID3DBlob *vc, *pc;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11SamplerState *sam = NULL;
    IDXGIDevice *dx = NULL;
    IDXGIAdapter *ad = NULL;
    IDXGIFactory2 *fa = NULL;
    if (!vc) vc = compile("vs", "vs_4_0");
    if (!pc) pc = compile("ps", "ps_4_0");
    if (!vc || !pc) return false;
    static const D3D_DRIVER_TYPE kinds[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    static const D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    for (int i = 0; i < 2 && !B.dev; i++) B.soft = i, D3D11CreateDevice(NULL, kinds[i], NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 2, D3D11_SDK_VERSION, &B.dev, NULL, &B.ctx);
    if (!B.dev) return false;
    DXGI_SWAP_CHAIN_DESC1 sc = {.Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
    D3D11_BUFFER_DESC bd = {32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SAMPLER_DESC sd = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxLOD = 0};
    bool ok = SUCCEEDED(ID3D11Device_QueryInterface(B.dev, &IID_IDXGIDevice, (void **)&dx)) && SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad)) &&
              SUCCEEDED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&fa)) &&
              SUCCEEDED(IDXGIFactory2_CreateSwapChainForHwnd(fa, (IUnknown *)B.dev, B.w, &sc, NULL, NULL, &B.chain)) &&
              SUCCEEDED(ID3D11Device_CreateVertexShader(B.dev, ID3D10Blob_GetBufferPointer(vc), ID3D10Blob_GetBufferSize(vc), NULL, &vs)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(B.dev, ID3D10Blob_GetBufferPointer(pc), ID3D10Blob_GetBufferSize(pc), NULL, &ps)) &&
              SUCCEEDED(ID3D11Device_CreateBuffer(B.dev, &bd, NULL, &B.cb)) && SUCCEEDED(ID3D11Device_CreateSamplerState(B.dev, &sd, &sam)) && load_art();
    if (ok) {
        ID3D11DeviceContext_VSSetShader(B.ctx, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(B.ctx, ps, NULL, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(B.ctx, 0, 1, &B.cb);
        ID3D11DeviceContext_PSSetShaderResources(B.ctx, 0, 1, &B.art);
        ID3D11DeviceContext_PSSetSamplers(B.ctx, 0, 1, &sam);
        ID3D11DeviceContext_IASetPrimitiveTopology(B.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }
    RELEASE(vs); RELEASE(ps); RELEASE(sam); RELEASE(dx); RELEASE(ad); RELEASE(fa);
    if (!ok) close_gpu();
    return ok;
}

static HRESULT frame(float time) {
    RECT r;
    GetClientRect(B.w, &r);
    UINT w = (UINT)max(r.right, 1), h = (UINT)max(r.bottom, 1);
    if (w != B.cw || h != B.ch) {
        ID3D11Texture2D *back = NULL;
        ID3D11DeviceContext_OMSetRenderTargets(B.ctx, 0, NULL, NULL);
        RELEASE(B.rt);
        HRESULT hr = IDXGISwapChain1_ResizeBuffers(B.chain, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr) || FAILED(hr = IDXGISwapChain1_GetBuffer(B.chain, 0, &IID_ID3D11Texture2D, (void **)&back))) return hr;
        ID3D11Device_CreateRenderTargetView(B.dev, (ID3D11Resource *)back, NULL, &B.rt);
        RELEASE(back);
        B.cw = w, B.ch = h;
    }
    float s = GetDpiForWindow(B.w) / 96.0f, c[8] = {w / s, h / s, time, s, 18, h / s - 141, 280, 97};
    D3D11_VIEWPORT v = {0, 0, (float)w, (float)h, 0, 1};
    ID3D11DeviceContext_UpdateSubresource(B.ctx, (ID3D11Resource *)B.cb, 0, NULL, c, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(B.ctx, 1, &B.rt, NULL);
    ID3D11DeviceContext_RSSetViewports(B.ctx, 1, &v);
    ID3D11DeviceContext_Draw(B.ctx, 3, 0);
    return IDXGISwapChain1_Present(B.chain, 2, 0);
}

static DWORD WINAPI run(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    // Time stands still with the picture, so that it goes on where it stopped.
    double at = 1.9;
    for (;;) {
        BOOL moves = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &moves, 0);
        RECT r;
        GetClientRect(B.w, &r);
        if ((!moves || WaitForSingleObject(B.go, 0)) && B.rt && r.right == (LONG)B.cw && r.bottom == (LONG)B.ch) {
            // Nothing is sent to the screen while the picture stands still: someone may be watching it over the network.
            if (moves) WaitForSingleObject(B.go, 500);
            else Sleep(500);
            continue;
        }
        QueryPerformanceCounter(&t0);
        HRESULT hr = B.dev || open_gpu() ? frame((float)at) : E_FAIL;
        if (FAILED(hr)) {
            close_gpu();
            Sleep(2000);
            continue;
        }
        if (hr == DXGI_STATUS_OCCLUDED) Sleep(250);
        if (B.soft) Sleep(50);
        QueryPerformanceCounter(&t);
        double dt = (double)(t.QuadPart - t0.QuadPart) / f.QuadPart;
        if (dt < 0.012) Sleep((DWORD)(33 - dt * 1000)), dt = 0.033;
        at += min(dt, 0.1);
        if (at > 3.2 * 4000) at -= 3.2 * 4000;
    }
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_PAINT) ValidateRect(w, NULL);
    return DefWindowProcW(w, m, a, b);
}

HWND blood_start(HWND parent) {
    WNDCLASSW c = {.lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"VeinBlood"};
    RegisterClassW(&c);
    B.go = CreateEventW(NULL, TRUE, FALSE, NULL);
    B.w = CreateWindowExW(0, c.lpszClassName, NULL, WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, parent, NULL, c.hInstance, NULL);
    CloseHandle(CreateThread(NULL, 0, run, NULL, 0, NULL));
    return B.w;
}

void blood_run(bool on) { on ? SetEvent(B.go) : ResetEvent(B.go); }
