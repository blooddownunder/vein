// Optional Windows DNS-SD publisher. The worker shares the service lifetime.
#include "win.h"
#include <windns.h>
#include <stdio.h>

static HANDLE completed;
static DWORD result;
static __typeof__(&DnsServiceFreeInstance) free_instance;
static const wchar_t *binding;

static void WINAPI done(DWORD status, void *context, PDNS_SERVICE_INSTANCE instance) {
    (void)context;
    if (instance) free_instance(instance);
    result = status;
    SetEvent(completed);
}

static DWORD WINAPI publish(void *context) {
    // Allow older Windows 10 installations without the DNS-SD APIs.
    HMODULE dll = LoadLibraryExW(L"dnsapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return 1;
#define DNS(name) (__typeof__(&name))(void *)GetProcAddress(dll, #name)
    __typeof__(&DnsServiceConstructInstance) make = DNS(DnsServiceConstructInstance);
    __typeof__(&DnsServiceRegister) add = DNS(DnsServiceRegister);
    __typeof__(&DnsServiceDeRegister) remove = DNS(DnsServiceDeRegister);
    free_instance = DNS(DnsServiceFreeInstance);
    if (!make || !add || !remove || !free_instance) return 1;
    wchar_t host[256], address[280], name[300], version[32];
    DWORD len = 256;
    if (!GetComputerNameExW(ComputerNameDnsHostname, host, &len)) return 1;
    swprintf(name, 300, L"%ls._vein._udp.local", host);
    swprintf(address, 280, L"%ls.local", host);
    MultiByteToWideChar(CP_UTF8, 0, VEIN_RELEASE, -1, version, 32);
    const wchar_t *keys[] = {L"version", L"address"}, *values[] = {version, binding};
    DNS_SERVICE_REGISTER_REQUEST r = {.Version = 1, .pRegisterCompletionCallback = done};
    r.pServiceInstance = make(name, address, NULL, NULL, (WORD)(uintptr_t)context, 0, 0, binding ? 2 : 1, keys, values);
    completed = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!completed || !r.pServiceInstance) return 1;
    bool published = false;
    for (;;) {
        DWORD on = 0, size = sizeof on;
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Vein", L"Discoverable", RRF_RT_REG_DWORD, NULL, &on, &size);
        if (!!on != published) {
            DWORD code = on ? add(&r, NULL) : remove(&r, NULL);
            if (code == DNS_REQUEST_PENDING && WaitForSingleObject(completed, INFINITE) == WAIT_OBJECT_0 && result == ERROR_SUCCESS) {
                published = !!on;
                RegSetKeyValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Vein\\Status", L"Published", REG_DWORD, &on, sizeof on);
            } else Sleep(10000);
        }
        Sleep(2000);
    }
}

void discovery_start(int port, const wchar_t *listen) {
    binding = listen;
    HANDLE t = CreateThread(NULL, 0, publish, (void *)(uintptr_t)port, 0, NULL);
    if (t) CloseHandle(t);
}
