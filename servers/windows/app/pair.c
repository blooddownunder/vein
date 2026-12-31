// Only an administrator can manage the service's private device list.
#include "app.h"
#include "devices.h"
#include "service_status.h"
#include "qrcodegen/qrcodegen.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { ID_TITLE = 100, ID_HOW, ID_CODE, ID_COPY, ID_NOTE, ID_NAME, ID_ROLE, ID_NEW, ID_LIST, ID_REVOKE, ID_DISCOVERY,
       ID_ADDRESS, ID_WHERE, MAX_ADDRESSES = 32 };
#define W 496
#define SIDE 252

static struct {
    Fonts f;
    HWND title, how, code, copy, note, name, role, create, list, revoke, discovery, where, addressList;
    char dir[MAX_PATH * 4], link[1400];
    Address address, hosts[MAX_ADDRESSES];
    int count;
    uint64_t ids[DEVICE_LIMIT + 1], pending, expires;
    int port;
    uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
    bool ok, protected;
} P;

static bool directory(void) {
    PWSTR dir;
    wchar_t path[MAX_PATH];
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &dir))) return false;
    int n = swprintf(path, MAX_PATH, L"%ls\\Vein", dir);
    CoTaskMemFree(dir);
    if (n < 0 || n >= MAX_PATH || GetFileAttributesW(path) & FILE_ATTRIBUTE_REPARSE_POINT) return false;
    return WideCharToMultiByte(CP_UTF8, 0, path, -1, P.dir, sizeof P.dir, NULL, NULL) > 0;
}

// Preserve an explicit choice when an adapter appears or Windows reorders
// the list. Never create or keep showing a code for a vanished address.
static bool update_addresses(void) {
    Address next[MAX_ADDRESSES] = {0};
    int n = addresses(next, MAX_ADDRESSES);
    if (n == P.count && !memcmp(next, P.hosts, n * sizeof(Address))) return n != 0;
    int old = (int)SendMessageW(P.addressList, CB_GETCURSEL, 0, 0), selected = -1;
    SendMessageW(P.addressList, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < n; i++) {
        if (old >= 0 && old < P.count && !wcscmp(P.hosts[old], next[i])) selected = i;
        SendMessageW(P.addressList, CB_ADDSTRING, 0, (LPARAM)next[i]);
    }
    if (!n) SendMessageW(P.addressList, CB_ADDSTRING, 0, (LPARAM)L"No network");
    SendMessageW(P.addressList, CB_SETCURSEL, selected < 0 ? 0 : selected, 0);
    EnableWindow(P.addressList, n > 1);
    P.count = n;
    memcpy(P.hosts, next, n * sizeof(Address));
    return selected >= 0;
}

static bool still_pending(void) {
    Devices all;
    if (!P.ok || (uint64_t)time(NULL) >= P.expires || paired_elsewhere() || sharing_port() != P.port ||
        !update_addresses()) return false;
    int row = (int)SendMessageW(P.addressList, CB_GETCURSEL, 0, 0);
    if (row < 0 || row >= P.count || wcscmp(P.hosts[row], P.address) || !devices_read(P.dir, &all)) return false;
    bool found = false;
    for (size_t i = 0; i < all.count; i++)
        if (all.items[i].id == P.pending && all.items[i].expires == P.expires) found = true;
    SecureZeroMemory(&all, sizeof all);
    return found;
}

static void refresh(void) {
    Devices all;
    int count = 0;
    SendMessageW(P.list, CB_RESETCONTENT, 0, 0);
    if (!devices_read(P.dir, &all)) {
        SetWindowTextW(P.note, L"Cannot read devices. Check the installation and run as administrator.");
        EnableWindow(P.revoke, FALSE);
        return;
    }
    if (!all.legacy_disabled) {
        SendMessageW(P.list, CB_ADDSTRING, 0, (LPARAM)L"Legacy shared key (all original clients)");
        P.ids[count++] = 0;
    }
    for (size_t i = 0; i < all.count; i++) {
        const Device *d = &all.items[i];
        wchar_t label[DEVICE_NAME] = L"", row[180], when[40] = L"pending";
        MultiByteToWideChar(CP_UTF8, 0, d->name, -1, label, DEVICE_NAME);
        time_t used = (time_t)d->last_used;
        struct tm local;
        if (used && !localtime_s(&local, &used)) wcsftime(when, 40, L"%Y-%m-%d %H:%M", &local);
        swprintf(row, 180, L"%ls - %ls - %ls [%04x]", label, d->control ? L"control" : L"view", when, (unsigned)(d->id & 0xffff));
        SendMessageW(P.list, CB_ADDSTRING, 0, (LPARAM)row);
        P.ids[count++] = d->id;
    }
    SecureZeroMemory(&all, sizeof all);
    SendMessageW(P.list, CB_SETCURSEL, count - 1, 0);
    EnableWindow(P.revoke, count != 0);
}

static bool make_code(int port) {
    wchar_t name[256] = L"";
    char utf[768], enc[1024], token[65], label[DEVICE_NAME];
    DWORD n = 256;
    wchar_t text[DEVICE_NAME];
    int row = (int)SendMessageW(P.addressList, CB_GETCURSEL, 0, 0);
    if (row < 0 || row >= P.count || !GetWindowTextW(P.name, text, DEVICE_NAME) ||
        !WideCharToMultiByte(CP_UTF8, 0, text, -1, label, sizeof label, NULL, NULL)) return false;
    bool control = SendMessageW(P.role, CB_GETCURSEL, 0, 0) == 0;
    Device d;
    if (!devices_invite(P.dir, label, control, &d)) return false;
    devices_hex(token, d.key);
    P.pending = d.id;
    P.expires = d.expires;
    P.port = port;
    wcscpy_s(P.address, 64, P.hosts[row]);
    SecureZeroMemory(&d, sizeof d);
    GetComputerNameExW(ComputerNameDnsHostname, name, &n);
    WideCharToMultiByte(CP_UTF8, 0, name, -1, utf, sizeof utf, NULL, NULL);
    char *o = enc;
    for (const char *c = utf; *c && o < enc + sizeof enc - 4; c++) {
        if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || strchr("-._~", *c)) *o++ = *c;
        else o += sprintf(o, "%%%02X", (unsigned char)*c);
    }
    *o = 0;
    snprintf(P.link, sizeof P.link, "vein://%ls:%d?name=%s&invite=%s&role=%s", P.address, port, enc, token, control ? "control" : "view");
    static uint8_t tmp[qrcodegen_BUFFER_LEN_MAX];
    bool ok = qrcodegen_encodeText(P.link, tmp, P.qr, qrcodegen_Ecc_MEDIUM, 1, 40, qrcodegen_Mask_AUTO, true);
    SecureZeroMemory(token, sizeof token), SecureZeroMemory(tmp, sizeof tmp);
    if (ok) {
        wchar_t note[160];
        swprintf(note, 160, L"%ls:%d - %ls. Scan or paste within five minutes. Keep it private.",
                 P.address, port, control ? L"Control" : L"View only");
        SetWindowTextW(P.note, note);
    } else {
        devices_revoke(P.dir, P.pending);
        SecureZeroMemory(P.link, sizeof P.link);
    }
    return ok;
}

static bool copy_link(HWND w) {
    if (!still_pending()) return false;
    UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    if (!exclude) return false;
    size_t n = strlen(P.link) + 1;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n * sizeof(wchar_t));
    HGLOBAL no = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    bool ok = false;
    if (!g || !no || !OpenClipboard(w)) goto done;
    wchar_t *t = GlobalLock(g);
    if (t) {
        for (size_t i = 0; i < n; i++) t[i] = P.link[i];
        GlobalUnlock(g);
        // Install the history and sync exclusion before putting any private
        // text on the clipboard. Windows takes ownership on each success.
        if (EmptyClipboard() && SetClipboardData(exclude, no)) {
            no = NULL;
            ok = SetClipboardData(CF_UNICODETEXT, g) != NULL;
        }
    }
    CloseClipboard();
done:
    if (no) GlobalFree(no);
    if (g && !ok) GlobalFree(g);
    return ok;
}

static void hide_code(void) {
    ShowWindow(P.code, SW_HIDE);
    EnableWindow(P.copy, FALSE);
    SetWindowTextW(P.copy, L"COPY LINK");
    SecureZeroMemory(P.link, sizeof P.link);
    SecureZeroMemory(P.qr, sizeof P.qr);
    P.ok = false;
}

static void layout(HWND w) {
    float s = P.f.dpi / 96.0f;
    #define AT(h, x, y, cw, ch) SetWindowPos(h, NULL, (int)((x) * s), (int)((y) * s), (int)((cw) * s), (int)((ch) * s), SWP_NOZORDER | SWP_NOACTIVATE)
    SendMessageW(P.title, WM_SETFONT, (WPARAM)P.f.title, TRUE);
    SendMessageW(P.how, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    SendMessageW(P.note, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    SendMessageW(P.where, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    SendMessageW(P.addressList, WM_SETFONT, (WPARAM)P.f.small_, TRUE);
    AT(P.title, 24, 14, W - 48, 30);
    AT(P.how, 24, 48, W - 48, 34);
    AT(P.where, 24, 90, 78, 24);
    AT(P.addressList, 104, 86, 368, 200);
    AT(P.name, 24, 120, 172, 30);
    AT(P.role, 204, 120, 136, 130);
    AT(P.create, 348, 118, 124, 34);
    MONITORINFO mi = {.cbSize = sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    int side = max(158, min(SIDE, (int)((mi.rcWork.bottom - mi.rcWork.top) / s) - 410));
    AT(P.code, (W - side) / 2.0f, 164, side, side);
    AT(P.copy, (W - 154) / 2.0f, side + 174, 154, 38);
    AT(P.note, 24, side + 220, W - 48, 40);
    AT(P.list, 24, side + 272, 328, 194);
    AT(P.revoke, 360, side + 270, 112, 32);
    AT(P.discovery, 24, side + 314, W - 48, 28);
    #undef AT
    window_size(w, W, side + 354);
}

static void draw_code(const DRAWITEMSTRUCT *d) {
    if (!P.ok) return;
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
        P.title = KID(L"STATIC", L"Devices and access", 0, ID_TITLE);
        P.how = KID(L"STATIC", L"Name a phone or laptop, choose its access and create a single-use invitation.", 0, ID_HOW);
        P.where = KID(L"STATIC", L"Address", 0, ID_WHERE);
        P.addressList = KID(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, ID_ADDRESS);
        P.count = -1;
        update_addresses();
        P.name = KID(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | WS_BORDER, ID_NAME);
        SendMessageW(P.name, EM_SETCUEBANNER, TRUE, (LPARAM)L"Device name");
        SendMessageW(P.name, EM_SETLIMITTEXT, DEVICE_NAME - 1, 0);
        P.role = KID(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, ID_ROLE);
        SendMessageW(P.role, CB_ADDSTRING, 0, (LPARAM)L"Control");
        SendMessageW(P.role, CB_ADDSTRING, 0, (LPARAM)L"View only");
        SendMessageW(P.role, CB_SETCURSEL, 0, 0);
        P.create = KID(L"BUTTON", L"Create", WS_TABSTOP | BS_PUSHBUTTON, ID_NEW);
        P.code = KID(L"STATIC", L"Single-use Vein invitation", SS_OWNERDRAW, ID_CODE);
        P.copy = KID(L"BUTTON", L"COPY LINK", WS_TABSTOP | BS_PUSHBUTTON | WS_DISABLED, ID_COPY);
        P.note = KID(L"STATIC", L"Manage individual devices below. Revoking the shared key disconnects all legacy clients.", 0, ID_NOTE);
        P.list = KID(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, ID_LIST);
        P.revoke = KID(L"BUTTON", L"Revoke", WS_TABSTOP | BS_PUSHBUTTON, ID_REVOKE);
        P.discovery = KID(L"BUTTON", L"Discoverable on this LAN", WS_TABSTOP | BS_AUTOCHECKBOX, ID_DISCOVERY);
        DWORD on = 0, size = sizeof on;
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Vein", L"Discoverable", RRF_RT_REG_DWORD, NULL, &on, &size);
        SendMessageW(P.discovery, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(P.list, CB_SETDROPPEDWIDTH, 460, 0);
        SetTimer(w, 2, 500, NULL);
        hide_code();
        refresh();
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
        if (LOWORD(a) == ID_COPY) {
            if (copy_link(w)) SetWindowTextW(P.copy, L"COPIED"), SetTimer(w, 1, 2000, NULL);
            else SetWindowTextW(P.note, L"Could not copy privately. Try again or scan the code.");
        }
        if (P.ok && ((LOWORD(a) == ID_ROLE && HIWORD(a) == CBN_SELCHANGE) ||
                     (LOWORD(a) == ID_ADDRESS && HIWORD(a) == CBN_SELCHANGE) ||
                     (LOWORD(a) == ID_NAME && HIWORD(a) == EN_CHANGE))) {
            hide_code();
            SetWindowTextW(P.note, L"Create a new code for this device. Revoke unused invitations below.");
        }
        if (LOWORD(a) == ID_NEW) {
            hide_code();
            int port = sharing_port();
            if (!P.protected) SetWindowTextW(P.note, L"Windows cannot hide this window from screen capture. Try again at the PC.");
            else if (!port) SetWindowTextW(P.note, L"Turn on sharing in Vein before creating an invitation.");
            else if (paired_elsewhere()) SetWindowTextW(P.note, L"Disconnect all viewers before showing another invitation.");
            else if (!update_addresses()) SetWindowTextW(P.note, L"Check the network address and try Create again.");
            else if ((P.ok = make_code(port))) {
                ShowWindow(P.code, SW_SHOW);
                EnableWindow(P.copy, TRUE);
                InvalidateRect(P.code, NULL, TRUE);
                refresh();
            } else SetWindowTextW(P.note, L"Check your network, device name (1-63 bytes) and 32-device limit.");
        }
        if (LOWORD(a) == ID_REVOKE) {
            int index = (int)SendMessageW(P.list, CB_GETCURSEL, 0, 0);
            if (index < 0 || index > DEVICE_LIMIT) break;
            uint64_t id = P.ids[index];
            if (MessageBoxW(w, id ? L"Disconnect this device and revoke its access?" : L"Disable the shared key for all legacy devices?",
                            L"Vein", MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONWARNING) == IDOK) {
                hide_code();
                SetWindowTextW(P.note, devices_revoke(P.dir, id) ? L"Access revoked." : L"Device expired or already removed.");
                refresh();
            }
        }
        if (LOWORD(a) == ID_DISCOVERY) {
            DWORD on = SendMessageW(P.discovery, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Vein", L"Discoverable", REG_DWORD, &on, sizeof on)) {
                SendMessageW(P.discovery, BM_SETCHECK, on ? BST_UNCHECKED : BST_CHECKED, 0);
                SetWindowTextW(P.note, L"Cannot change discovery. Check administrator permissions.");
            }
        }
        if (LOWORD(a) == IDCANCEL) DestroyWindow(w);
        return 0;
    case WM_TIMER:
        if (a == 1) { KillTimer(w, 1); SetWindowTextW(P.copy, L"COPY LINK"); }
        if (!P.ok && !SendMessageW(P.addressList, CB_GETDROPPEDSTATE, 0, 0)) update_addresses();
        if (P.ok && !still_pending()) {
            hide_code();
            SetWindowTextW(P.note, L"Invitation hidden. Make a new one for another device.");
            refresh();
        }
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

int pair_window(HINSTANCE me) {
    HWND w = FindWindowW(L"VeinPair", NULL);
    if (w) return SetForegroundWindow(w), 0;
    if (!IsUserAnAdmin() || !directory()) return 1;
    w = window_make(me, L"VeinPair", L"Vein: devices and access", proc, W, 580);
    if (!w) return 1;
    layout(w);
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    // Other programs that record or share the screen get an empty window.
    P.protected = SetWindowDisplayAffinity(w, WDA_EXCLUDEFROMCAPTURE) || SetWindowDisplayAffinity(w, WDA_MONITOR);
    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) if (!IsDialogMessageW(w, &m)) TranslateMessage(&m), DispatchMessageW(&m);
    SecureZeroMemory(&P, sizeof P);
    return 0;
}
