// Takes what plays on the default output, with WASAPI loopback.
#include "win.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <string.h>

static const GUID CLSID_Devices = {0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
static const GUID IID_Devices = {0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
static const GUID IID_Client = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}};
static const GUID IID_Capture = {0xc8adbd64, 0xe71e, 0x48a0, {0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17}};

// Plays until the output changes or the client goes.
static void play(IMMDeviceEnumerator *all) {
    IMMDevice *dev = NULL;
    IAudioClient *c = NULL;
    IAudioCaptureClient *cap = NULL;
    LPWSTR id = NULL;
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, AUDIO_RATE, AUDIO_RATE * 4, 4, 16, 0};
    HRESULT hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) hr = IMMDevice_GetId(dev, &id);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(dev, &IID_Client, CLSCTX_ALL, NULL, (void **)&c);
    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(c, AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, &f, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_SetEventHandle(c, ev);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(c, &IID_Capture, (void **)&cap);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(c);
    static HRESULT told;
    if (FAILED(hr) && hr != told) server_say("no sound: error %08lx", hr);
    told = hr;
    int16_t pcm[AUDIO_FRAMES * 2];
    uint32_t have = 0, generation = server_media_generation();
    bool playing = false;
    uint64_t heard = 0, look = now_us() + 1000000;
    while (SUCCEEDED(hr) && !WaitForSingleObject(win_on, 0)) {
        WaitForSingleObject(ev, 20);
        uint64_t now = now_us();
        BYTE *d;
        UINT32 n;
        DWORD fl;
        while ((hr = IAudioCaptureClient_GetBuffer(cap, &d, &n, &fl, NULL, NULL)) == S_OK) {
            uint32_t current = server_media_generation();
            if (generation != current) generation = current, have = 0, playing = false;
            for (UINT32 at = 0; at < n;) {
                uint32_t k = n - at < AUDIO_FRAMES - have ? n - at : AUDIO_FRAMES - have;
                if (fl & AUDCLNT_BUFFERFLAGS_SILENT) memset(pcm + have * 2, 0, k * 4);
                else memcpy(pcm + have * 2, d + at * 4, k * 4);
                at += k, have += k;
                if (have == AUDIO_FRAMES) server_sound_for(generation, pcm, 0), have = 0;
            }
            IAudioCaptureClient_ReleaseBuffer(cap, n);
            heard = now, playing = true;
        }
        // Windows gives nothing at all while nothing plays.
        if (playing && now - heard > 100000) server_sound_for(generation, NULL, AUDIO_END), playing = false, have = 0;
        if (now > look) {
            IMMDevice *other;
            LPWSTR oid;
            look = now + 1000000;
            if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &other))) break;
            bool same = SUCCEEDED(IMMDevice_GetId(other, &oid)) && !wcscmp(id, oid);
            CoTaskMemFree(oid);
            IMMDevice_Release(other);
            if (!same) break;
        }
    }
    if (playing) server_sound_for(generation, NULL, AUDIO_END);
    if (c) IAudioClient_Stop(c);
    RELEASE(cap);
    RELEASE(c);
    RELEASE(dev);
    CoTaskMemFree(id);
    CloseHandle(ev);
    if (FAILED(hr)) Sleep(1000);
}

static void *run(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    plat_exact();
    IMMDeviceEnumerator *all;
    while (FAILED(CoCreateInstance(&CLSID_Devices, NULL, CLSCTX_ALL, &IID_Devices, (void **)&all))) Sleep(5000);
    for (;;) {
        WaitForSingleObject(win_on, INFINITE);
        play(all);
    }
    return NULL;
}

void sound_start(void) {
    pthread_t t;
    pthread_create(&t, NULL, run, NULL);
}
