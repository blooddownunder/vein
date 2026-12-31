// vein-server.exe: shares this computer's screen. It runs by itself, or as a service that also shows the
// lock screen and UAC prompts. The service has no screen, so it starts a copy in the session of the user.
#include "win.h"
#include "devices.h"
#include "service_status.h"
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <winsvc.h>
#include <wtsapi32.h>

#define SERVICE L"Vein"
#define SAS_EVENT L"Global\\VeinCtrlAltDel"

static const char USAGE[] =
    "usage: vein-server [options]\n"
    "       vein-server install | uninstall | on | off | key | displays | doctor\n"
    "       vein-server devices | invite NAME [--view-only] | revoke ID\n"
    "\n"
    "  install          start with Windows, before anyone signs in (as administrator)\n"
    "  uninstall        take that back; the key stays\n"
    "  on, off          share this computer, or stop until \"on\" (as administrator)\n"
    "  key              print the legacy shared key (if enabled)\n"
    "  devices          list devices; run as administrator to manage the service\n"
    "  displays         list the screens\n"
    "\n"
    "  --port N         UDP port (4900)\n"
    "  --listen ADDR    listen on one address only\n"
    "  --display N      share this screen instead of the main one\n"
    "  --threads N      extra encoder threads\n"
    "  --key-file FILE  use this key\n"
    "  --stats          print rates every second\n";

// ---------------------------------------------------------------------------
// The key

static bool admin(void) { return IsUserAnAdmin(); }

// The service and administrators share one key. A user who runs the program by hand has another.
static bool key_path(wchar_t path[MAX_PATH], bool machine) {
    PWSTR dir;
    if (FAILED(SHGetKnownFolderPath(machine ? &FOLDERID_ProgramData : &FOLDERID_LocalAppData, 0, NULL, &dir))) return false;
    swprintf(path, MAX_PATH, L"%ls\\Vein", dir);
    CoTaskMemFree(dir);
    // Only the system and administrators may read it. For a user's own key, only that user's folder guards it.
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, FALSE};
    if (machine && !ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL)) return false;
    bool made = CreateDirectoryW(path, machine ? &sa : NULL);
    bool ok = made || GetLastError() == ERROR_ALREADY_EXISTS;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) ok = false;
    if (ok && !made && machine && admin()) {
        // Someone may have made the folder first, to read the key later. Take it over.
        PACL acl;
        BOOL has, def;
        PSID owner;
        SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
        if (GetSecurityDescriptorDacl(sa.lpSecurityDescriptor, &has, &acl, &def) &&
            AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &owner)) {
            ok = SetNamedSecurityInfoW(path, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, owner, NULL, acl, NULL) == ERROR_SUCCESS;
            FreeSid(owner);
        } else ok = false;
    }
    LocalFree(sa.lpSecurityDescriptor);
    if (!ok) return false;
    wcscat_s(path, MAX_PATH, L"\\key");
    return true;
}

static bool pairing_dir(const wchar_t *key, char out[MAX_PATH * 4]) {
    const wchar_t *slash = wcsrchr(key, L'\\');
    int n = slash ? WideCharToMultiByte(CP_UTF8, 0, key, (int)(slash - key), out, MAX_PATH * 4 - 1, NULL, NULL) : 0;
    out[n] = 0;
    return n > 0;
}

static bool key_read(const wchar_t *path, uint8_t key[VEIN_KEY]) {
    FILE *f = _wfopen(path, L"rb");
    char hex[VEIN_KEY * 2 + 1] = {0};
    if (!f) return false;
    size_t n = fread(hex, 1, VEIN_KEY * 2, f);
    fclose(f);
    if (n != VEIN_KEY * 2 || strspn(hex, "0123456789abcdefABCDEF") != n) return false;
    for (int i = 0; i < VEIN_KEY; i++) {
        unsigned v;
        sscanf_s(hex + i * 2, "%2x", &v);
        key[i] = (uint8_t)v;
    }
    return true;
}

static bool key_get(const wchar_t *path, uint8_t key[VEIN_KEY]) {
    if (key_read(path, key)) return true;
    // A file that is there but wrong stays as it is.
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    char hex[VEIN_KEY * 2 + 1];
    plat_random(key, VEIN_KEY);
    for (int i = 0; i < VEIN_KEY; i++) snprintf(hex + i * 2, 3, "%02x", key[i]);
    DWORD n;
    bool ok = WriteFile(f, hex, VEIN_KEY * 2, &n, NULL) && n == VEIN_KEY * 2;
    CloseHandle(f);
    return ok;
}

// ---------------------------------------------------------------------------
// What the window (app/app.c) shows. The key is gone after a restart of Windows, and only administrators write it.

#define SETTINGS L"SOFTWARE\\Vein"
static bool as_service;

static void report(const wchar_t *name, const wchar_t *text) {
    HKEY k;
    if (!as_service || RegCreateKeyExW(HKEY_LOCAL_MACHINE, STATUS_KEY, 0, NULL, REG_OPTION_VOLATILE, KEY_WRITE, NULL, &k, NULL)) return;
    if (text) RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)text, (DWORD)(wcslen(text) + 1) * sizeof *text);
    else RegDeleteValueW(k, name);
    RegCloseKey(k);
}

static void report_port(DWORD port) {
    if (port) RegSetKeyValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Port", REG_DWORD, &port, sizeof port);
    else {
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Port");
        report(L"Listen", NULL);
        report(L"Published", NULL);
    }
}

// Record the active binding, including an explicit IPv4-only listener.
// "Options" describes the next start and can include private file paths.
static const wchar_t *binding(const char *host) {
    static wchar_t address[INET6_ADDRSTRLEN];
    struct in_addr a;
    struct in6_addr b;
    if (!host) return NULL;
    if (inet_pton(AF_INET, host, &a) == 1)
        return InetNtopW(AF_INET, &a, address, INET6_ADDRSTRLEN);
    if (inet_pton(AF_INET6, host, &b) == 1 && !IN6_IS_ADDR_UNSPECIFIED(&b))
        return InetNtopW(AF_INET6, &b, address, INET6_ADDRSTRLEN);
    return NULL;
}

// ---------------------------------------------------------------------------
// The service

static HANDLE stop, changed;
static SERVICE_STATUS_HANDLE status;

static void tell(DWORD state) {
    SERVICE_STATUS s = {SERVICE_WIN32_OWN_PROCESS, state, 0, 0, 0, 0, 0};
    if (state == SERVICE_RUNNING) s.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE;
    SetServiceStatus(status, &s);
}

static DWORD WINAPI control(DWORD c, DWORD type, void *data, void *ctx) {
    (void)type, (void)data, (void)ctx;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) tell(SERVICE_STOP_PENDING), SetEvent(stop);
    if (c == SERVICE_CONTROL_SESSIONCHANGE) SetEvent(changed);
    return NO_ERROR;
}

// Starts this program in `session` with the rights of the service.
static HANDLE start_in(DWORD session, HANDLE job, HANDLE log) {
    HANDLE me, tok = NULL;
    PROCESS_INFORMATION p = {0};
    wchar_t exe[MAX_PATH], line[MAX_PATH + 64], extra[512] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    // Options such as --port, set by hand: HKLM\SOFTWARE\Vein, Options.
    DWORD n = sizeof extra;
    RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Options", RRF_RT_REG_SZ, NULL, extra, &n);
    wchar_t full[MAX_PATH + 640];
    swprintf(line, sizeof line / sizeof *line, L"\"%ls\" --machine", exe);
    swprintf(full, sizeof full / sizeof *full, L"%ls %ls", line, extra);
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &me)) return NULL;
    STARTUPINFOW si = {.cb = sizeof si, .lpDesktop = L"winsta0\\default", .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = log, .hStdError = log};
    if (DuplicateTokenEx(me, TOKEN_ALL_ACCESS, NULL, SecurityImpersonation, TokenPrimary, &tok) &&
        SetTokenInformation(tok, TokenSessionId, &session, sizeof session) &&
        CreateProcessAsUserW(tok, exe, full, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &p)) {
        AssignProcessToJobObject(job, p.hProcess);
        ResumeThread(p.hThread);
        CloseHandle(p.hThread);
    }
    if (tok) CloseHandle(tok);
    CloseHandle(me);
    return p.hProcess;
}

static HANDLE open_log(void) {
    wchar_t path[MAX_PATH];
    if (!key_path(path, true)) return NULL;
    wcscpy_s(wcsrchr(path, L'\\') + 1, 16, L"log.txt");
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    WIN32_FILE_ATTRIBUTE_DATA d;
    bool big = GetFileAttributesExW(path, GetFileExInfoStandard, &d) && d.nFileSizeLow > 1 << 20;
    return CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, big ? CREATE_ALWAYS : OPEN_ALWAYS, 0, NULL);
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv) {
    (void)argc, (void)argv;
    status = RegisterServiceCtrlHandlerExW(SERVICE, control, NULL);
    stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE sas = CreateEventW(NULL, FALSE, FALSE, SAS_EVENT), job = CreateJobObjectW(NULL, NULL), log = open_log(), child = NULL;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION l = {.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE};
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &l, sizeof l);
    HMODULE lib = LoadLibraryExW(L"sas.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    VOID(WINAPI *send_sas)(BOOL) = lib ? (VOID(WINAPI *)(BOOL))(void *)GetProcAddress(lib, "SendSAS") : NULL;
    DWORD in = 0xffffffff;
    as_service = true;
    report_port(0), report(L"Error", NULL), report(L"Client", NULL);
    tell(SERVICE_RUNNING);
    for (;;) {
        DWORD now = WTSGetActiveConsoleSessionId();
        if (child && (now != in || !WaitForSingleObject(child, 0))) {
            TerminateProcess(child, 0);
            WaitForSingleObject(child, 5000);
            CloseHandle(child);
            child = NULL;
            report_port(0), report(L"Client", NULL);
        }
        if (!child && now != 0xffffffff) child = start_in(now, job, log), in = now;
        HANDLE on[] = {stop, sas, changed, child};
        DWORD t = GetTickCount(), r = WaitForMultipleObjects(child ? 4 : 3, on, FALSE, child ? INFINITE : 1000);
        if (r == WAIT_OBJECT_0) break;
        if (r == WAIT_OBJECT_0 + 1 && send_sas) send_sas(FALSE);
        // Do not spin when it cannot start.
        if (r == WAIT_OBJECT_0 + 3 && GetTickCount() - t < 1000) Sleep(1000);
    }
    CloseHandle(job);
    if (child) WaitForSingleObject(child, 5000);
    report_port(0), report(L"Client", NULL);
    tell(SERVICE_STOPPED);
}

void win_sas(void) {
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, SAS_EVENT);
    if (!e) return;
    SetEvent(e);
    CloseHandle(e);
}

static int fail(const char *what) {
    fprintf(stderr, "vein-server: %s: error %lu\n", what, GetLastError());
    return 1;
}

static int run_hidden(const wchar_t *cmd) {
    wchar_t line[1024], sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(line, 1024, L"\"%ls\\netsh.exe\" %ls", sys, cmd);
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION p;
    DWORD code = 1;
    if (!CreateProcessW(NULL, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &p)) return 1;
    WaitForSingleObject(p.hProcess, INFINITE);
    GetExitCodeProcess(p.hProcess, &code);
    CloseHandle(p.hProcess), CloseHandle(p.hThread);
    return (int)code;
}

// Lets a service press Ctrl+Alt+Del. A policy that someone else set stays.
#define POLICY L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"
#define SAS_POLICY L"SoftwareSASGeneration"
static void allow_sas(bool on) {
    DWORD v = 1, ours = 0, n = sizeof v;
    if (on) {
        if (!RegGetValueW(HKEY_LOCAL_MACHINE, POLICY, SAS_POLICY, RRF_RT_REG_DWORD, NULL, &v, &n)) return;
        v = 1;
        if (!RegSetKeyValueW(HKEY_LOCAL_MACHINE, POLICY, SAS_POLICY, REG_DWORD, &v, sizeof v)) RegSetKeyValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"SetSasPolicy", REG_DWORD, &v, sizeof v);
    } else if (!RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"SetSasPolicy", RRF_RT_REG_DWORD, NULL, &ours, &n) && ours) {
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, POLICY, SAS_POLICY);
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"SetSasPolicy");
    }
}

// Off stays off when Windows starts, and through an update.
static bool is_off(void) {
    DWORD v = 0, n = sizeof v;
    return !RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Off", RRF_RT_REG_DWORD, NULL, &v, &n) && v;
}

static SC_HANDLE open_service(void) {
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    return m ? OpenServiceW(m, SERVICE, SERVICE_ALL_ACCESS) : NULL;
}

static bool halt(SC_HANDLE s) {
    SERVICE_STATUS st = {0};
    ControlService(s, SERVICE_CONTROL_STOP, &st);
    for (int i = 0; i < 100 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) Sleep(100);
    return st.dwCurrentState == SERVICE_STOPPED;
}

static int turn(bool on) {
    if (!admin()) return fputs("vein-server: run this as administrator\n", stderr), 1;
    SC_HANDLE s = open_service();
    if (!s) return fail("Vein is not installed");
    DWORD v = 1;
    if (on) RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Off");
    else RegSetKeyValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Off", REG_DWORD, &v, sizeof v);
    ChangeServiceConfigW(s, SERVICE_NO_CHANGE, on ? SERVICE_AUTO_START : SERVICE_DEMAND_START, SERVICE_NO_CHANGE, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    if (on && !StartServiceW(s, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) return fail("cannot start the service");
    if (!on && !halt(s)) return fail("cannot stop the service");
    return 0;
}

// Ends the windows of all users, so that the installer can replace the files.
static void end_windows(void) {
    wchar_t mine[MAX_PATH], path[MAX_PATH];
    DWORD size = GetModuleFileNameW(NULL, mine, MAX_PATH);
    if (!size || size >= MAX_PATH) return;
    wchar_t *file = wcsrchr(mine, L'\\');
    if (!file) return;
    file++;
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e = {.dwSize = sizeof e};
    for (BOOL ok = Process32FirstW(all, &e); ok; ok = Process32NextW(all, &e)) {
        if (_wcsicmp(e.szExeFile, L"Vein.exe") && _wcsicmp(e.szExeFile, L"VeinViewer.exe")) continue;
        if (wcscpy_s(file, MAX_PATH - (file - mine), e.szExeFile)) continue;
        HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, e.th32ProcessID);
        DWORD n = MAX_PATH;
        if (p && QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, mine)) TerminateProcess(p, 0), WaitForSingleObject(p, 5000);
        if (p) CloseHandle(p);
    }
    CloseHandle(all);
}

// From the installer, which runs as the system: shows the icon to the user at the screen, without waiting for the next sign-in.
static void start_window(void) {
    HANDLE user;
    wchar_t exe[MAX_PATH], line[MAX_PATH + 16];
    PROCESS_INFORMATION p;
    STARTUPINFOW si = {.cb = sizeof si, .lpDesktop = L"winsta0\\default"};
    void *env = NULL;
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy_s(wcsrchr(exe, L'\\') + 1, 16, L"Vein.exe");
    swprintf(line, MAX_PATH + 16, L"\"%ls\" --tray", exe);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES || !WTSQueryUserToken(WTSGetActiveConsoleSessionId(), &user)) return;
    CreateEnvironmentBlock(&env, user, FALSE);
    if (CreateProcessAsUserW(user, exe, line, NULL, NULL, FALSE, CREATE_UNICODE_ENVIRONMENT, env, NULL, &si, &p)) CloseHandle(p.hThread), CloseHandle(p.hProcess);
    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(user);
}

// Before an update: everything stops, and the settings stay.
static int pause_all(void) {
    if (!admin()) return 1;
    SC_HANDLE s = open_service();
    if (s) halt(s);
    end_windows();
    return 0;
}

static int install(void) {
    if (!admin()) return fputs("vein-server: run this as administrator\n", stderr), 1;
    wchar_t exe[MAX_PATH], bin[MAX_PATH + 16], path[MAX_PATH], cmd[900];
    uint8_t key[VEIN_KEY];
    if (!key_path(path, true) || !key_get(path, key)) return fail("cannot make the key");
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(bin, sizeof bin / sizeof *bin, L"\"%ls\" service", exe);
    SC_HANDLE m = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!m) return fail("cannot reach the service manager");
    SC_HANDLE s = CreateServiceW(m, SERVICE, L"Vein remote desktop", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, bin, NULL, NULL, NULL, NULL, NULL);
    if (!s && GetLastError() == ERROR_SERVICE_EXISTS) {
        s = OpenServiceW(m, SERVICE, SERVICE_ALL_ACCESS);
        if (s) ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, bin, NULL, NULL, NULL, NULL, NULL, NULL);
    }
    if (!s) return fail("cannot add the service");
    SERVICE_DESCRIPTIONW d = {L"Shares this computer's screen with Vein clients that have its key."};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &d);
    SC_ACTION again[] = {{SC_ACTION_RESTART, 2000}, {SC_ACTION_RESTART, 2000}, {SC_ACTION_RESTART, 10000}};
    SERVICE_FAILURE_ACTIONSW fa = {86400, NULL, NULL, 3, again};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);
    run_hidden(L"advfirewall firewall delete rule name=\"Vein\"");
    swprintf(cmd, 900, L"advfirewall firewall add rule name=\"Vein\" dir=in action=allow protocol=UDP program=\"%ls\" profile=private,domain", exe);
    if (run_hidden(cmd)) fputs("vein-server: could not open the firewall; allow this program by hand\n", stderr);
    allow_sas(true);
    start_window();
    if (is_off()) return turn(false);
    if (!StartServiceW(s, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) return fail("cannot start the service");
    puts("Vein starts with Windows now. Open Vein and choose Pair to invite each device.");
    return 0;
}

static int uninstall(void) {
    if (!admin()) return fputs("vein-server: run this as administrator\n", stderr), 1;
    end_windows();
    RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Off");
    SC_HANDLE s = open_service();
    if (!s) return fail("Vein is not installed");
    halt(s);
    if (!DeleteService(s)) return fail("cannot remove the service");
    run_hidden(L"advfirewall firewall delete rule name=\"Vein\"");
    allow_sas(false);
    puts("Vein no longer starts with Windows.");
    return 0;
}

// ---------------------------------------------------------------------------
// The program

static void connected(bool on, const char *who) {
    wchar_t w[128];
    if (on) SetEvent(win_on);
    else ResetEvent(win_on);
    if (!MultiByteToWideChar(CP_UTF8, 0, who ? who : "", -1, w, 128)) w[0] = 0;
    report(L"Client", on ? w : NULL);
}

static uint64_t taken(uint64_t now) {
    (void)now;
    screen_taken();
    return UINT64_MAX;
}

int wmain(int argc, wchar_t **argv) {
    ServerConfig c = {.port = VEIN_PORT, .hz = 60, .workers = -1, .lossy = 0, .input = input_push, .input_release = input_release,
                      .clip = clip_put, .taken = taken, .connected = connected};
    static char host[64];
    const wchar_t *file = NULL;
    wchar_t path[MAX_PATH];
    char directory[MAX_PATH * 4];
    int display = 0;
    bool machine = false;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 && (!wcscmp(argv[1], L"devices") || !wcscmp(argv[1], L"invite") || !wcscmp(argv[1], L"revoke"))) {
        bool list = !wcscmp(argv[1], L"devices"), invite = !wcscmp(argv[1], L"invite");
        bool view = invite && argc == 4 && !wcscmp(argv[3], L"--view-only");
        char arg[DEVICE_NAME] = "";
        if (argc != (list ? 2 : view ? 4 : 3) || (invite && argv[2][0] == '-') ||
            (!list && !WideCharToMultiByte(CP_UTF8, 0, argv[2], -1, arg, sizeof arg, NULL, NULL)))
            return fputs(USAGE, stderr), 2;
        if (invite && admin() && (!sharing_port() || paired_elsewhere()))
            return fputs("Turn on sharing and disconnect viewers before inviting another device.\n", stderr), 1;
        if (!key_path(path, admin()) || !pairing_dir(path, directory)) return fail("cannot read device list");
        return devices_command(directory, list ? "devices" : invite ? "invite" : "revoke", arg, !view);
    }
    if (argc == 2) {
        if (!wcscmp(argv[1], L"--version")) return puts(VEIN_RELEASE), 0;
        if (!wcscmp(argv[1], L"--help")) return fputs(USAGE, stdout), 0;
        if (!wcscmp(argv[1], L"doctor")) {
            DWORD up = (DWORD)sharing_port(), size, discovery = 0, published = 0;
            wchar_t why[256] = L"", listen[INET6_ADDRSTRLEN] = L"";
            size = sizeof why;
            RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Error", RRF_RT_REG_SZ, NULL, why, &size);
            printf("Vein %s: %s, UDP %lu. %ls\n", VEIN_RELEASE, up ? "sharing" : "stopped", up, why);
            size = sizeof listen;
            if (up && !RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Listen", RRF_RT_REG_SZ, NULL, listen, &size))
                printf("Listening on %ls.\n", listen);
            size = sizeof discovery;
            RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"Discoverable", RRF_RT_REG_DWORD, NULL, &discovery, &size);
            size = sizeof published;
            RegGetValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Published", RRF_RT_REG_DWORD, NULL, &published, &size);
            printf("Discovery: %s.\n", !up ? "inactive" : published ? (discovery ? "published" : "stopping") :
                   discovery ? "waiting for DNS-SD; use the invitation address if the PC does not appear" : "off");
            if (!up) puts("Open Vein in Start and turn on sharing.");
            puts("Check the Private network profile and the Windows Firewall Vein rule. Use a new invitation for each device.");
            return up ? 0 : 1;
        }
        if (!wcscmp(argv[1], L"service")) {
            SERVICE_TABLE_ENTRYW t[] = {{SERVICE, service_main}, {NULL, NULL}};
            return StartServiceCtrlDispatcherW(t) ? 0 : fail("only Windows starts this");
        }
        if (!wcscmp(argv[1], L"install")) return install();
        if (!wcscmp(argv[1], L"uninstall")) return uninstall();
        if (!wcscmp(argv[1], L"on")) return turn(true);
        if (!wcscmp(argv[1], L"off")) return turn(false);
        if (!wcscmp(argv[1], L"pause")) return pause_all();
        if (!wcscmp(argv[1], L"displays")) return screen_list();
        if (!wcscmp(argv[1], L"key")) {
            if (!key_path(path, admin()) || !key_get(path, c.psk)) return fail("cannot read the key");
            Devices a;
            if (!pairing_dir(path, directory) || !devices_read(directory, &a) || a.legacy_disabled)
                return fputs("Shared key disabled or unavailable. Use Pair in Vein.\n", stderr), 1;
            for (int i = 0; i < VEIN_KEY; i++) printf("%02x", c.psk[i]);
            puts("");
            return 0;
        }
    }
    for (int i = 1; i < argc; i++) {
        const wchar_t *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!wcscmp(a, L"--machine")) machine = as_service = true;
        else if (!wcscmp(a, L"--stats")) c.stats = true;
        else if (!v) return fputs(USAGE, stderr), 2;
        else if (i++, !wcscmp(a, L"--port")) c.port = _wtoi(v);
        else if (!wcscmp(a, L"--listen")) snprintf(host, sizeof host, "%ls", v), c.host = host;
        else if (!wcscmp(a, L"--display")) display = _wtoi(v);
        else if (!wcscmp(a, L"--threads")) c.workers = _wtoi(v);
        else if (!wcscmp(a, L"--key-file")) file = v;
        else return fputs(USAGE, stderr), 2;
    }
    if (c.port < 1 || c.port > 65535) return fputs(USAGE, stderr), 2;
    if (!file || machine) {
        if (!key_path(path, machine)) return fail("no place for the key");
        if (!pairing_dir(path, directory)) return fail("no private device directory");
        c.devices = directory;
        if (!file) file = path;
    }
    if (!key_get(file, c.psk)) return fail("cannot read or make the key");
    setvbuf(stderr, NULL, _IONBF, 0);
    win_on = CreateEventW(NULL, TRUE, FALSE, NULL);
    char why[256];
    clip_start();
    input_start();
    screen_start(display);
    sound_start();
    if (!server_start(&c, why, sizeof why)) {
        wchar_t w[256];
        swprintf(w, 256, L"%hs", why);
        report(L"Error", w);
        return fprintf(stderr, "vein-server: %s\n", why), 1;
    }
    report(L"Error", NULL), report(L"Client", NULL);
    if (as_service) {
        const wchar_t *listen = binding(c.host);
        report(L"Listen", listen);
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, STATUS_KEY, L"Published");
        report_port((DWORD)c.port);
        discovery_start(c.port, listen && wcscmp(listen, L"0.0.0.0") ? listen : NULL);
    }
    // Keep the screen on while someone looks at it.
    for (;;) {
        WaitForSingleObject(win_on, INFINITE);
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
        while (!WaitForSingleObject(win_on, 0)) Sleep(1000);
        SetThreadExecutionState(ES_CONTINUOUS);
    }
}
