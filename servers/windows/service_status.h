// Read the live service's status. Options describe the next start and
// volatile registry values can outlive an unexpected service exit.
#pragma once
#include <winsvc.h>

#define STATUS_KEY L"SOFTWARE\\Vein\\Status"

static inline int sharing_port(void) {
    DWORD port = 0, size = sizeof port;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Port", RRF_RT_REG_DWORD, NULL, &port, &size) ||
        !port || port > 65535) return 0;
    SC_HANDLE manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE service = manager ? OpenServiceW(manager, L"Vein", SERVICE_QUERY_STATUS) : NULL;
    SERVICE_STATUS status;
    bool running = service && QueryServiceStatus(service, &status) && status.dwCurrentState == SERVICE_RUNNING;
    if (service) CloseServiceHandle(service);
    if (manager) CloseServiceHandle(manager);
    return running ? (int)port : 0;
}

static inline bool paired_elsewhere(void) {
    wchar_t who[128];
    DWORD size = sizeof who;
    LSTATUS result = RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Client", RRF_RT_REG_SZ, NULL, who, &size);
    return result != ERROR_FILE_NOT_FOUND && (result != ERROR_SUCCESS || who[0]);
}
