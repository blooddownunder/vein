// The Windows desktop as a source for the Vein server.
#pragma once
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include "plat.h"
#include "server.h"

#define RELEASE(p) do { if (p) (p)->lpVtbl->Release(p), (p) = NULL; } while (0)

extern HANDLE win_on;      // set while a client is connected
extern RECT win_area;      // the shown screen, in desktop coordinates
extern pthread_mutex_t win_area_mu;

// Puts the calling thread on the desktop that has the input: the user's, the lock screen or a UAC prompt.
bool win_follow_desktop(void);

void screen_start(int display);
void screen_taken(void);
int screen_list(void);

void input_start(void);
void input_push(const WireEvent *e);
void input_release(void);

void sound_start(void);
void discovery_start(int port, const wchar_t *listen);

void clip_start(void);
void clip_put(uint32_t kind, uint8_t *data, uint32_t len);

// Presses Ctrl+Alt+Del, which only a service may do.
void win_sas(void);
