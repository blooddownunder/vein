// Vein.exe: the window and the tray icon of the Windows server. The service does the work; this shows and steers it.
#pragma once
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <stdbool.h>
#include <stdint.h>

#include "app_ids.h"

#define GROUND RGB(10, 10, 10)
#define RULE RGB(59, 26, 33)
#define RED RGB(220, 31, 58)
#define HOT RGB(255, 66, 88)
#define BONE RGB(245, 240, 235)
#define DIM RGB(168, 156, 158)

const void *resource(int id, DWORD *len);

// The moving picture at the top. It runs on its own thread and stands still while `on` is false.
HWND blood_start(HWND parent);
void blood_run(bool on);

// Buttons, drawn into `dc` at `scale` pixels per point.
typedef enum { STAMP, INK, SWITCH } Look;
void draw_button(HDC dc, RECT r, Look look, const wchar_t *text, HFONT font, float scale, bool down, bool hot, bool on, bool off, bool focus);

// The elevated window with the code for a phone.
int pair_window(HINSTANCE me);

// Shared by both windows
typedef struct { HFONT title, text, small_, bold; UINT dpi; } Fonts;
void fonts_make(Fonts *f, UINT dpi);
HWND window_make(HINSTANCE me, const wchar_t *cls, const wchar_t *title, WNDPROC proc, int w, int h);
void window_size(HWND w, int cw, int ch);
LRESULT button_paint(const NMCUSTOMDRAW *d, const Fonts *f, Look look, bool on);
int port_of(void);
// The addresses that others can use, best first, one per line.
int addresses(wchar_t *out, size_t cap, wchar_t *best, size_t best_cap);
