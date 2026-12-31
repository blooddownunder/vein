// Blood 0.0.27 supports only cdylib on Windows and links the dynamic VC
// runtime. Select the static runtime for the shipping DLL, including the
// explicit CRT libraries Blood passes to Clang. Leave other invocations alone.
#include <process.h>
#include <stdlib.h>
#include <wchar.h>

static const wchar_t *runtime(const wchar_t *arg) {
    if (!wcscmp(arg, L"-fms-runtime-lib=dll")) return L"-fms-runtime-lib=static";
    if (!wcscmp(arg, L"-Wl,/NODEFAULTLIB:libcmt")) return L"-Wl,/NODEFAULTLIB:msvcrt";
    if (!wcscmp(arg, L"-lmsvcrt")) return L"-llibcmt";
    if (!wcscmp(arg, L"-lucrt")) return L"-llibucrt";
    if (!wcscmp(arg, L"-lvcruntime")) return L"-llibvcruntime";
    return arg;
}

// _wspawnvp joins arguments with spaces without quoting them.
static wchar_t *quote(const wchar_t *s) {
    wchar_t *start = calloc(wcslen(s) * 2 + 3, sizeof(wchar_t));
    if (!start) exit(1);
    wchar_t *out = start;
    *out++ = L'"';
    while (1) {
        size_t n = 0;
        while (*s == L'\\') { s++; n++; }
        if (!*s || *s == L'"') n = n * 2 + (*s == L'"');
        while (n--) *out++ = L'\\';
        if (!*s) break;
        *out++ = *s++;
    }
    *out = L'"';
    return start;
}

int wmain(int argc, wchar_t **argv) {
    argv[0] = L"clang.exe";
    for (int i = 1; i < argc; i++) argv[i] = quote(runtime(argv[i]));
    return (int)_wspawnvp(_P_WAIT, argv[0], (const wchar_t *const *)argv);
}
