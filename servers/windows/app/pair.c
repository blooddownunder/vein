// The code for a phone. This window runs as administrator, because only administrators may read the key.
#include "app.h"
#include "qrcodegen/qrcodegen.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

enum { ID_TITLE = 100, ID_HOW, ID_CODE, ID_COPY, ID_NOTE };
#define W 400
#define SIDE 272

static struct {
    Fonts f;
    HWND title, how, code, copy, note;
    char key[65];
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    bool ok;
} P;

static bool read_key(void) {
    PWSTR dir;
    wchar_t path[MAX_PATH];
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &dir))) return false;
    swprintf(path, MAX_PATH, L"%ls\\Vein\\key", dir);
    CoTaskMemFree(dir);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n = 0;
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = ReadFile(f, P.key, 64, &n, NULL) && n == 64 && strspn(P.key, "0123456789abcdefABCDEF") == 64;
    CloseHandle(f);
    return ok;
}

// vein://HOST:PORT?name=NAME&key=KEY
static bool make_code(void) {
    wchar_t all[256], best[64], name[256] = L"";
    char utf[768], enc[1024], link[1400];
    DWORD n = 256;
    if (!addresses(all, 256, best, 64)) return false;
    GetComputerNameExW(ComputerNameDnsHostname, name, &n);
    WideCharToMultiByte(CP_UTF8, 0, name, -1, utf, sizeof utf, NULL, NULL);
    char *o = enc;
    for (const char *c = utf; *c && o < enc + sizeof enc - 4; c++) {
        if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || strchr("-._~", *c)) *o++ = *c;
        else o += sprintf(o, "%%%02X", (unsigned char)*c);
    }
    *o = 0;
    snprintf(link, sizeof link, "vein://%ls:%d?name=%s&key=%s", best, port_of(), enc, P.key);
    static uint8_t tmp[qrcodegen_BUFFER_LEN_MAX];
    bool ok = qrcodegen_encodeText(link, tmp, P.qr, qrcodegen_Ecc_MEDIUM, 1, 40, qrcodegen_Mask_AUTO, true);
    SecureZeroMemory(link, sizeof link), SecureZeroMemory(tmp, sizeof tmp);
    return ok;
}

static bool copy_key(HWND w) {
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 65 * sizeof(wchar_t));
    if (!g || !OpenClipboard(w)) return false;
    wchar_t *t = GlobalLock(g);
    for (int i = 0; i < 65; i++) t[i] = P.key[i];
    GlobalUnlock(g);
    EmptyClipboard();
    bool ok = SetClipboardData(CF_UNICODETEXT, g) != NULL;
    // Not into the clipboard history, and not to other devices.
    HGLOBAL no = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (no) SetClipboardData(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), no);
    CloseClipboard();
    return ok;
}

static void layout(HWND w) {
    float s = P.f.dpi / 96.0f;
    #define AT(h, x, y, cw, ch) SetWindowPos(h, NULL, (int)((x) * s), (int)((y) * s), (int)((cw) * s), (int)((ch) * s), SWP_NOZORDER | SWP_NOACTIVATE)
    SendMessageW(P.title, WM_SETFONT, (WPARAM)P.f.title, TRUE);
    SendMessageW(P.how, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    SendMessageW(P.note, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    AT(P.title, 24, 18, W - 48, 30);
    AT(P.how, 24, 52, W - 48, 38);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    int side = max(170, min(SIDE, (int)((mi.rcWork.bottom - mi.rcWork.top) / s) - 268));
    AT(P.code, (W - side) / 2.0f, 104, side, side);
    AT(P.copy, (W - 130) / 2.0f, side + 120, 130, 40);
    AT(P.note, 24, side + 174, W - 48, 38);
    #undef AT
    window_size(w, W, side + 228);
}

static void draw_code(const DRAWITEMSTRUCT *d) {
    HBRUSH paper = CreateSolidBrush(BONE), dark = CreateSolidBrush(GROUND);
    FillRect(d->hDC, &d->rcItem, paper);
    int n = qrcodegen_getSize(P.qr), all = d->rcItem.right, px = all / (n + 8), x0 = (all - px * n) / 2;
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (qrcodegen_getModule(P.qr, x, y)) {
        RECT r = {x0 + x * px, x0 + y * px, x0 + x * px + px, x0 + y * px + px};
        FillRect(d->hDC, &r, dark);
    }
    DeleteObject(paper), DeleteObject(dark);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    static HBRUSH ground;
    switch (m) {
    case WM_CREATE: {
        ground = CreateSolidBrush(GROUND);
        HINSTANCE me = GetModuleHandleW(NULL);
        fonts_make(&P.f, GetDpiForWindow(w));
        #define KID(cls, text, style, id) CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | (style), 0, 0, 1, 1, w, (HMENU)(INT_PTR)(id), me, NULL)
        P.title = KID(L"STATIC", P.ok ? L"Pair a phone" : L"No code yet", 0, ID_TITLE);
        P.how = KID(L"STATIC", P.ok ? L"Point the camera of your iPhone at this code. Vein opens and adds this PC." : L"This PC is not on a network, or its key is missing.", 0, ID_HOW);
        P.code = KID(L"STATIC", L"Code for the phone", SS_OWNERDRAW | (P.ok ? 0 : SS_LEFT), ID_CODE);
        P.copy = KID(L"BUTTON", L"COPY KEY", WS_TABSTOP | BS_PUSHBUTTON | (P.key[0] ? 0 : WS_DISABLED), ID_COPY);
        P.note = KID(L"STATIC", L"This code holds the key. Anyone who has it can see and control this PC.", 0, ID_NOTE);
        if (!P.ok) ShowWindow(P.code, SW_HIDE);
        layout(w);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)b;
        fonts_make(&P.f, HIWORD(a));
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout(w);
        InvalidateRect(w, NULL, TRUE);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        SetTextColor((HDC)a, (HWND)b == P.title ? BONE : DIM);
        SetBkColor((HDC)a, GROUND);
        return (LRESULT)ground;
    case WM_CTLCOLORBTN: return (LRESULT)ground;
    case WM_DRAWITEM: draw_code((const DRAWITEMSTRUCT *)b); return TRUE;
    case WM_NOTIFY:
        if (((NMHDR *)b)->code == NM_CUSTOMDRAW && ((NMHDR *)b)->hwndFrom == P.copy) return button_paint((const NMCUSTOMDRAW *)b, &P.f, STAMP, false);
        break;
    case WM_COMMAND:
        if (LOWORD(a) == ID_COPY && copy_key(w)) SetWindowTextW(P.copy, L"COPIED"), SetTimer(w, 1, 2000, NULL);
        if (LOWORD(a) == IDCANCEL) DestroyWindow(w);
        return 0;
    case WM_TIMER: KillTimer(w, 1); SetWindowTextW(P.copy, L"COPY KEY"); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int pair_window(HINSTANCE me) {
    HWND w = FindWindowW(L"VeinPair", NULL);
    if (w) return SetForegroundWindow(w), 0;
    P.ok = read_key() && make_code();
    w = window_make(me, L"VeinPair", L"Vein: pair a phone", proc, W, 500);
    layout(w);
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    // Other programs that record or share the screen get an empty window.
    SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE);
    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) if (!IsDialogMessageW(w, &m)) TranslateMessage(&m), DispatchMessageW(&m);
    SecureZeroMemory(&P, sizeof P);
    return 0;
}
