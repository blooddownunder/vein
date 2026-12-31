#include "app.h"
#include "service_status.h"
#include "wire.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <iphlpapi.h>
#include <netlistmgr.h>
#include <shellapi.h>
#include <stdio.h>
#include <windowsx.h>
#include <winsvc.h>
#include <ws2tcpip.h>

#define CLASS L"VeinApp"
#define PORT 4900
#define W 460
#define PAIR_HERE L"Create a code or link. Manage access for each device."
#define PAIR_AWAY L"Manage access now. Disconnect all viewers to create a code."
enum { WM_TRAY = WM_APP + 1, WM_DONE, WM_BYE };
enum { ID_NAME = 100, ID_LINE, ID_SHARE, ID_NET, ID_NETGO, ID_PAIRT, ID_PAIRL, ID_PAIR, ID_ADDRT, ID_ADDR, ID_NOTE, ID_OPEN, ID_QUIT, ID_VIEW, ID_UPDATE };

static struct {
    HINSTANCE me;
    HWND w, blood, name, line, share, net, netgo, pairt, pairl, pair, addrt, addr, note, view, update;
    Fonts f;
    HBRUSH ground, rule;
    int rules[3], lines;
    bool on, busy, seen, public_, active;
    ULONGLONG left;       // when the last client went
    wchar_t text[200], where[256];
    UINT taskbar;
    int ticks;
} A;

// ---------------------------------------------------------------------------
// Shared with the pairing window

const void *resource(int id, DWORD *len) {
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    *len = r ? SizeofResource(NULL, r) : 0;
    return r ? LockResource(LoadResource(NULL, r)) : NULL;
}

void fonts_make(Fonts *f, UINT dpi) {
    static bool loaded;
    if (!loaded) {
        for (int id = IDR_TEXT; id <= IDR_BOLD; id++) {
            DWORD len, n;
            const void *p = resource(id, &len);
            if (p) AddFontMemResourceEx((void *)p, len, NULL, &n);
        }
        loaded = true;
    }
    HFONT *all[] = {&f->title, &f->text, &f->small_, &f->bold};
    static const struct { int px, weight; const wchar_t *face; } kind[] = {{20, 400, L"OpenMono Kinky"}, {16, 400, L"OpenMono Kinky"}, {13, 400, L"OpenMono Kinky"}, {15, 700, L"OpenMono"}};
    for (int i = 0; i < 4; i++) {
        if (*all[i]) DeleteObject(*all[i]);
        *all[i] = CreateFontW(-MulDiv(kind[i].px, dpi, 96), 0, 0, 0, kind[i].weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, 0, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, kind[i].face);
    }
    f->dpi = dpi;
}

void window_size(HWND w, int cw, int ch) {
    UINT dpi = GetDpiForWindow(w);
    RECT r = {0, 0, MulDiv(cw, dpi, 96), MulDiv(ch, dpi, 96)};
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongW(w, GWL_STYLE), FALSE, 0, dpi);
    SetWindowPos(w, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// A window of fixed size in the middle of the main screen, with a dark title bar.
HWND window_make(HINSTANCE me, const wchar_t *cls, const wchar_t *title, WNDPROC proc, int cw, int ch) {
    WNDCLASSEXW c = {.cbSize = sizeof c, .lpfnWndProc = proc, .hInstance = me, .lpszClassName = cls, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                     .hbrBackground = CreateSolidBrush(GROUND), .hIcon = LoadIconW(me, MAKEINTRESOURCEW(IDI_VEIN))};
    RegisterClassExW(&c);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    HWND w = CreateWindowExW(0, cls, title, style, CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, NULL, NULL, me, NULL);
    if (!w) return NULL;
    BOOL dark = TRUE;
    COLORREF bar = GROUND, text = BONE;
    if (FAILED(DwmSetWindowAttribute(w, 20, &dark, sizeof dark))) DwmSetWindowAttribute(w, 19, &dark, sizeof dark);
    DwmSetWindowAttribute(w, 35, &bar, sizeof bar);     // Windows 11: the title bar has the colour of the window
    DwmSetWindowAttribute(w, 36, &text, sizeof text);
    window_size(w, cw, ch);
    MONITORINFO mi = {.cbSize = sizeof mi};
    RECT r;
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi);
    GetWindowRect(w, &r);
    int x = (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - (r.bottom - r.top)) / 2;
    SetWindowPos(w, NULL, x, max(y, mi.rcWork.top), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    return w;
}

LRESULT button_paint(const NMCUSTOMDRAW *d, const Fonts *f, Look look, bool on) {
    if (d->dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
    wchar_t t[64];
    HWND b = d->hdr.hwndFrom;
    RECT r;
    GetWindowTextW(b, t, 64);
    GetClientRect(b, &r);
    bool keys = !(SendMessageW(b, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    draw_button(d->hdc, r, look, t, look == STAMP ? f->bold : f->text, f->dpi / 96.0f, d->uItemState & CDIS_SELECTED, d->uItemState & CDIS_HOT, on, !IsWindowEnabled(b), keys && GetFocus() == b);
    return CDRF_SKIPDEFAULT;
}

static int port_of(void) {
    DWORD v = PORT, n = sizeof v;
    RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Port", RRF_RT_REG_DWORD, NULL, &v, &n);
    return (int)v;
}

int addresses(Address *out, int cap) {
    if (cap < 1) return 0;
    bool v4_only = false;
    wchar_t listen[INET6_ADDRSTRLEN];
    DWORD size = sizeof listen;
    if (!RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Listen", RRF_RT_REG_SZ, NULL, listen, &size)) {
        struct in_addr v4;
        struct in6_addr v6;
        bool six = InetPtonW(AF_INET6, listen, &v6) == 1;
        if (!six && InetPtonW(AF_INET, listen, &v4) != 1) return 0;
        v4_only = !six && v4.s_addr == INADDR_ANY;
        if (!v4_only) {
            swprintf(out[0], 64, six ? L"[%ls]" : L"%ls", listen);
            return 1;
        }
    }
    ULONG len = 32768;
    IP_ADAPTER_ADDRESSES *all = NULL;
    int found = 0;
    for (int i = 0; i < 3; i++) {
        all = HeapAlloc(GetProcessHeap(), 0, len);
        if (!all) break;
        ULONG e = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, all, &len);
        if (!e) break;
        HeapFree(GetProcessHeap(), 0, all);
        all = NULL;
        if (e != ERROR_BUFFER_OVERFLOW) break;
    }
    // Prefer the networks that lead somewhere. On each, prefer IPv4.
    for (int pass = 0; pass < 4; pass++) for (IP_ADAPTER_ADDRESSES *a = all; a && found < cap; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || (a->FirstGatewayAddress != NULL) != (pass < 2)) continue;
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u && found < cap; u = u->Next) {
            wchar_t s[64];
            SOCKADDR *ip = u->Address.lpSockaddr;
            if (!ip || u->DadState != IpDadStatePreferred) continue;
            if (pass % 2 == 0) {
                if (ip->sa_family != AF_INET || !InetNtopW(AF_INET, &((struct sockaddr_in *)ip)->sin_addr, s, 64) ||
                    !wcsncmp(s, L"169.254.", 8)) continue;
            } else {
                if (v4_only || ip->sa_family != AF_INET6) continue;
                struct in6_addr *v6 = &((struct sockaddr_in6 *)ip)->sin6_addr;
                wchar_t plain[INET6_ADDRSTRLEN];
                if (IN6_IS_ADDR_LINKLOCAL(v6) || IN6_IS_ADDR_UNSPECIFIED(v6) ||
                    !InetNtopW(AF_INET6, v6, plain, INET6_ADDRSTRLEN)) continue;
                swprintf(s, 64, L"[%ls]", plain);
            }
            bool repeated = false;
            for (int i = 0; i < found; i++) if (!wcscmp(out[i], s)) repeated = true;
            if (!repeated) wcscpy_s(out[found++], 64, s);
        }
    }
    if (all) HeapFree(GetProcessHeap(), 0, all);
    return found;
}

// ---------------------------------------------------------------------------
// The state of the service and the network

// The firewall rule is for private and domain networks. Windows calls a new network public until someone says otherwise.
static bool on_public_network(void) {
    static const CLSID cls = {0xDCB00C01, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
    static const IID iid = {0xDCB00000, 0x570F, 0x4A9B, {0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B}};
    static INetworkListManager *m;
    IEnumNetworks *e = NULL;
    INetwork *n = NULL;
    bool pub = false, other = false;
    if (!m && FAILED(CoCreateInstance(&cls, NULL, CLSCTX_ALL, &iid, (void **)&m))) return false;
    if (FAILED(m->lpVtbl->GetNetworks(m, NLM_ENUM_NETWORK_CONNECTED, &e))) return false;
    while (e->lpVtbl->Next(e, 1, &n, NULL) == S_OK) {
        NLM_NETWORK_CATEGORY c;
        VARIANT_BOOL net = VARIANT_FALSE;
        n->lpVtbl->get_IsConnectedToInternet(n, &net);
        if (net && SUCCEEDED(n->lpVtbl->GetCategory(n, &c))) c == NLM_NETWORK_CATEGORY_PUBLIC ? (pub = true) : (other = true);
        n->lpVtbl->Release(n);
    }
    e->lpVtbl->Release(e);
    return pub && !other;
}

static void tray(DWORD what, const wchar_t *say) {
    NOTIFYICONDATAW n = {.cbSize = sizeof n, .hWnd = A.w, .uID = 1, .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP, .uCallbackMessage = WM_TRAY};
    LoadIconMetric(A.me, MAKEINTRESOURCEW(A.seen ? IDI_VEIN : IDI_IDLE), LIM_SMALL, &n.hIcon);
    _snwprintf_s(n.szTip, 128, _TRUNCATE, L"Vein: %ls", A.text);
    if (say) {
        n.uFlags |= NIF_INFO;
        n.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_RESPECT_QUIET_TIME;
        LoadIconMetric(A.me, MAKEINTRESOURCEW(IDI_VEIN), LIM_LARGE, &n.hBalloonIcon);
        wcscpy_s(n.szInfoTitle, 64, L"Someone sees this screen");
        wcsncpy_s(n.szInfo, 256, say, _TRUNCATE);
    }
    Shell_NotifyIconW(what, &n);
    if (what == NIM_ADD) n.uVersion = NOTIFYICON_VERSION_4, Shell_NotifyIconW(NIM_SETVERSION, &n);
    if (n.hIcon) DestroyIcon(n.hIcon);
    if (n.hBalloonIcon) DestroyIcon(n.hBalloonIcon);
}

static void layout(void) {
    float s = A.f.dpi / 96.0f;
    #define AT(h, x, y, cw, ch) SetWindowPos(h, NULL, (int)((x) * s), (int)((y) * s), (int)((cw) * s), (int)((ch) * s), SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS)
    #define FONT(h, font) SendMessageW(h, WM_SETFONT, (WPARAM)(font), TRUE)
    FONT(A.name, A.f.title), FONT(A.line, A.f.small_), FONT(A.net, A.f.small_), FONT(A.pairt, A.f.text), FONT(A.pairl, A.f.small_);
    FONT(A.addrt, A.f.text), FONT(A.addr, A.f.text), FONT(A.note, A.f.small_);
    SendMessageW(A.addr, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    // On a small screen the picture at the top gives way.
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(A.w, MONITOR_DEFAULTTONEAREST), &mi);
    int tall = 22 * max(A.lines, 1), rest = 292 + tall + 40 + (A.public_ ? 54 : 0);
    int room = (int)((mi.rcWork.bottom - mi.rcWork.top) / s) - rest, top = min(220, max(150, room)), y = top + 18, in = W - 40;
    AT(A.blood, 0, 0, W, top);
    AT(A.name, 20, y, 320, 26), AT(A.line, 20, y + 28, in - 70, 18), AT(A.share, W - 20 - 54, y + 8, 54, 28);
    y += 62;
    ShowWindow(A.net, A.public_ ? SW_SHOWNA : SW_HIDE), ShowWindow(A.netgo, A.public_ ? SW_SHOWNA : SW_HIDE);
    if (A.public_) AT(A.net, 20, y, 292, 38), AT(A.netgo, W - 16 - 110, y, 110, 36), y += 54;
    A.rules[0] = y, y += 18;
    AT(A.pairt, 20, y, 290, 22), AT(A.pairl, 20, y + 24, 300, 36), AT(A.pair, W - 16 - 96, y + 6, 96, 42);
    y += 74;
    A.rules[1] = y, y += 18;
    AT(A.addrt, 20, y, 120, 22), AT(A.addr, 150, y, in - 130, tall);
    y += tall + 18;
    AT(A.note, 20, y, in, 38);
    AT(A.view, 20, y + 44, 225, 36), AT(A.update, 253, y + 44, 187, 36);
    window_size(A.w, W, y + 96);
    RedrawWindow(A.w, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    #undef AT
    #undef FONT
}

static void look(void) {
    wchar_t t[200] = L"Vein's service is missing. Install Vein again.", who[128] = L"", why[160] = L"", where[256];
    bool on = false, there = false, seen = false;
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT), s = m ? OpenServiceW(m, L"Vein", SERVICE_QUERY_STATUS) : NULL;
    SERVICE_STATUS st;
    if (s && QueryServiceStatus(s, &st)) {
        there = true;
        on = st.dwCurrentState == SERVICE_RUNNING || st.dwCurrentState == SERVICE_START_PENDING;
        DWORD n = sizeof who, up = 0, k = sizeof up;
        RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Client", RRF_RT_REG_SZ, NULL, who, &n);
        n = sizeof why;
        RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Error", RRF_RT_REG_SZ, NULL, why, &n);
        RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Port", RRF_RT_REG_DWORD, NULL, &up, &k);
        seen = on && up && who[0];
        if (!on) wcscpy_s(t, 200, L"Not shared");
        else if (seen) _snwprintf_s(t, 200, _TRUNCATE, L"Seen by %ls", who);
        else if (up) wcscpy_s(t, 200, L"Waiting for a client");
        else if (why[0]) _snwprintf_s(t, 200, _TRUNCATE, L"Not shared: %ls", why);
        else wcscpy_s(t, 200, L"Starting");
    }
    if (s) CloseServiceHandle(s);
    if (m) CloseServiceHandle(m);
    if (on != A.on) A.on = on, SendMessageW(A.share, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0), InvalidateRect(A.share, NULL, FALSE);
    if (there == !!(GetWindowLongW(A.share, GWL_STYLE) & WS_DISABLED) && !A.busy) EnableWindow(A.share, there), EnableWindow(A.pair, there);
    if (wcscmp(t, A.text)) {
        bool news = seen && !A.seen && GetTickCount64() - A.left > 60000;
        if (A.seen && !seen) A.left = GetTickCount64();
        if (seen != A.seen) SetWindowTextW(A.pairl, seen ? PAIR_AWAY : PAIR_HERE);
        A.seen = seen;
        wcscpy_s(A.text, 200, t);
        SetWindowTextW(A.line, t);
        InvalidateRect(A.line, NULL, TRUE);
        wchar_t say[160];
        _snwprintf_s(say, 160, _TRUNCATE, L"%ls is connected through Vein.", who);
        tray(NIM_MODIFY, news ? say : NULL);
    }
    blood_run(A.active && !A.seen && IsWindowVisible(A.w));
    if (A.ticks++ % 5) return;
    Address hosts[3];
    int n = addresses(hosts, 3), port = port_of();
    wchar_t suffix[16] = L"";
    if (port != PORT) swprintf(suffix, 16, L":%d", port);
    *where = 0;
    for (int i = 0; i < n; i++) {
        if (i) wcscat_s(where, 256, L"\r\n");
        wcscat_s(where, 256, hosts[i]);
        wcscat_s(where, 256, suffix);
    }
    bool pub = on_public_network(), moved = pub != A.public_ || max(n, 1) != max(A.lines, 1) || !A.ticks;
    if (!n) wcscpy_s(where, 256, L"No network");
    if (wcscmp(where, A.where)) wcscpy_s(A.where, 256, where), SetWindowTextW(A.addr, where);
    A.public_ = pub, A.lines = n;
    if (moved) layout();
}

// ---------------------------------------------------------------------------
// The window

static void CALLBACK ended(void *p, BOOLEAN late) {
    (void)late;
    PostMessageW(A.w, WM_DONE, 0, (LPARAM)p);
}

// Starts a program from this folder as administrator: Windows asks the user first.
static HANDLE elevated(const wchar_t *exe, const wchar_t *args, int show) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    if (exe) wcscpy_s(wcsrchr(path, L'\\') + 1, 32, exe);
    SHELLEXECUTEINFOW e = {.cbSize = sizeof e, .fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC, .hwnd = A.w, .lpVerb = L"runas", .lpFile = path, .lpParameters = args, .nShow = show};
    return ShellExecuteExW(&e) ? e.hProcess : NULL;
}

static void share(void) {
    if (A.busy) return;
    A.busy = true;
    EnableWindow(A.share, FALSE);
    HANDLE wait, p = elevated(L"vein-server.exe", A.on ? L"off" : L"on", SW_HIDE);
    if (!p || !RegisterWaitForSingleObject(&wait, p, ended, p, INFINITE, WT_EXECUTEONLYONCE)) PostMessageW(A.w, WM_DONE, 0, (LPARAM)p);
}

static void show(void) {
    ShowWindow(A.w, IsIconic(A.w) ? SW_RESTORE : SW_SHOWNORMAL);
    SetForegroundWindow(A.w);
    look();
}

static void menu(int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, A.text);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_OPEN, L"Open Vein");
    AppendMenuW(m, MF_STRING, ID_VIEW, L"Connect to another computer");
    AppendMenuW(m, MF_STRING, ID_PAIR, L"Pair and manage devices");
    AppendMenuW(m, MF_STRING, ID_UPDATE, L"Check for updates");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Hide this icon until the next sign-in");
    SetMenuDefaultItem(m, ID_OPEN, FALSE);
    SetForegroundWindow(A.w);
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, A.w, NULL);
    PostMessageW(A.w, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == A.taskbar && m) return tray(NIM_ADD, NULL), 0;
    switch (m) {
    case WM_CREATE:
        A.w = w;
        A.ground = CreateSolidBrush(GROUND), A.rule = CreateSolidBrush(RULE);
        fonts_make(&A.f, GetDpiForWindow(w));
        A.blood = blood_start(w);
        #define KID(cls, text, style, id) CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | (style), 0, 0, 1, 1, w, (HMENU)(INT_PTR)(id), A.me, NULL)
        A.name = KID(L"STATIC", L"Share this PC", 0, ID_NAME);
        A.line = KID(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, ID_LINE);
        A.share = KID(L"BUTTON", L"Share this PC", WS_TABSTOP | BS_CHECKBOX, ID_SHARE);
        A.net = KID(L"STATIC", L"Public network: Windows blocks Vein. If it is yours, make it private.", 0, ID_NET);
        A.netgo = KID(L"BUTTON", L"SETTINGS", WS_TABSTOP | BS_PUSHBUTTON, ID_NETGO);
        A.pairt = KID(L"STATIC", L"Pair a device", 0, ID_PAIRT);
        A.pairl = KID(L"STATIC", PAIR_HERE, 0, ID_PAIRL);
        A.pair = KID(L"BUTTON", L"PAIR", WS_TABSTOP | BS_PUSHBUTTON, ID_PAIR);
        A.addrt = KID(L"STATIC", L"Address", 0, ID_ADDRT);
        A.addr = KID(L"EDIT", L"", ES_READONLY | ES_MULTILINE | ES_RIGHT, ID_ADDR);
        A.note = KID(L"STATIC", L"Use Vein on networks you trust. Give each person and device their own invitation.", 0, ID_NOTE);
        A.view = KID(L"BUTTON", L"Open the viewer", WS_TABSTOP | BS_PUSHBUTTON, ID_VIEW);
        A.update = KID(L"BUTTON", L"Check for updates", WS_TABSTOP | BS_PUSHBUTTON, ID_UPDATE);
        A.taskbar = RegisterWindowMessageW(L"TaskbarCreated");
        A.left = GetTickCount64() - 120000;
        wcscpy_s(A.text, 200, L"Starting");
        tray(NIM_ADD, NULL);
        layout();
        SetTimer(w, 1, 1000, NULL);
        look();
        return 0;
    case WM_TIMER: look(); return 0;
    case WM_ACTIVATE:
        A.active = LOWORD(a) != WA_INACTIVE;
        blood_run(A.active && !A.seen);
        break;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)b;
        fonts_make(&A.f, HIWORD(a));
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT p;
        HDC dc = BeginPaint(w, &p);
        float s = A.f.dpi / 96.0f;
        for (int i = 0; i < 2; i++) {
            RECT r = {(int)(20 * s), (int)(A.rules[i] * s), (int)((W - 20) * s), (int)(A.rules[i] * s) + max(1, (int)s)};
            FillRect(dc, &r, A.rule);
        }
        EndPaint(w, &p);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HWND k = (HWND)b;
        SetTextColor((HDC)a, k == A.name || k == A.pairt || k == A.addr ? BONE : (k == A.line && A.seen) || k == A.net ? HOT : DIM);
        SetBkColor((HDC)a, GROUND);
        return (LRESULT)A.ground;
    }
    case WM_CTLCOLORBTN: return (LRESULT)A.ground;
    case WM_NOTIFY: {
        const NMHDR *n = (const NMHDR *)b;
        if (n->code == NM_CUSTOMDRAW && (n->hwndFrom == A.share || n->hwndFrom == A.pair || n->hwndFrom == A.netgo ||
                                         n->hwndFrom == A.view || n->hwndFrom == A.update))
            return button_paint((const NMCUSTOMDRAW *)b, &A.f, n->hwndFrom == A.share ? SWITCH : n->hwndFrom == A.pair ? STAMP : INK, A.on);
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(a)) {
        case ID_SHARE: share(); return 0;
        case ID_PAIR: {
            HANDLE p = elevated(NULL, L"--pair", SW_SHOWNORMAL);
            if (p) CloseHandle(p);
            return 0;
        }
        case ID_NETGO: ShellExecuteW(w, NULL, L"ms-settings:network-status", NULL, NULL, SW_SHOWNORMAL); return 0;
        case ID_VIEW: {
            wchar_t path[MAX_PATH];
            DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
            wchar_t *p = n && n < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
            if (!p || wcscpy_s(p + 1, MAX_PATH - (p + 1 - path), L"VeinViewer.exe") ||
                (INT_PTR)ShellExecuteW(w, L"open", path, NULL, NULL, SW_SHOWNORMAL) <= 32)
                MessageBoxW(w, L"Could not open Vein Remote. Reinstall the current Windows package.", L"Vein", MB_ICONERROR);
            return 0;
        }
        case ID_UPDATE:
            ShellExecuteW(w, L"open", L"https://github.com/blooddownunder/vein/releases/latest", NULL, NULL, SW_SHOWNORMAL);
            return 0;
        case ID_OPEN: show(); return 0;
        case ID_QUIT: DestroyWindow(w); return 0;
        case IDCANCEL: ShowWindow(w, SW_HIDE); blood_run(false); return 0;
        }
        break;
    case WM_DONE:
        if (b) CloseHandle((HANDLE)b);
        A.busy = false;
        EnableWindow(A.share, TRUE);
        InvalidateRect(A.share, NULL, FALSE);
        look();
        return 0;
    case WM_TRAY:
        if (LOWORD(b) == NIN_SELECT || LOWORD(b) == NIN_KEYSELECT || LOWORD(b) == NIN_BALLOONUSERCLICK) show();
        if (LOWORD(b) == WM_CONTEXTMENU) menu(GET_X_LPARAM(a), GET_Y_LPARAM(a));
        return 0;
    case WM_CLOSE: ShowWindow(w, SW_HIDE); blood_run(false); return 0;   // the icon stays
    case WM_BYE: DestroyWindow(w); return 0;
    case WM_DESTROY: tray(NIM_DELETE, NULL); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int WINAPI wWinMain(HINSTANCE me, HINSTANCE old, PWSTR args, int how) {
    (void)old, (void)how;
    A.me = me;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    HWND there = FindWindowW(CLASS, NULL);
    if (wcsstr(args, L"--quit")) {
        // From the installer, before it replaces the files.
        DWORD pid = 0;
        if (!there) return 0;
        GetWindowThreadProcessId(there, &pid);
        HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(there, WM_BYE, 0, 0);
        if (p) WaitForSingleObject(p, 5000);
        return 0;
    }
    INITCOMMONCONTROLSEX ic = {sizeof ic, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&ic);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (wcsstr(args, L"--pair")) return pair_window(me);
    if (there) {
        DWORD pid = 0;
        GetWindowThreadProcessId(there, &pid);
        AllowSetForegroundWindow(pid);
        if (!wcsstr(args, L"--tray")) PostMessageW(there, WM_COMMAND, ID_OPEN, 0);
        return 0;
    }
    wchar_t title[64];
    swprintf(title, 64, L"Vein %hs", VEIN_RELEASE);
    if (!window_make(me, CLASS, title, proc, W, 580)) return 1;
    if (!wcsstr(args, L"--tray")) show();
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) if (!IsDialogMessageW(A.w, &m)) TranslateMessage(&m), DispatchMessageW(&m);
    return 0;
}
