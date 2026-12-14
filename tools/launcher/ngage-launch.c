/*
 * Windows launcher for the N-Gage toolchain commands.
 *
 * The same executable is installed as bin\ngage-cc.exe, bin\ngage-c++.exe,
 * bin\ngage-g++2.exe, ...  It runs
 *     <root>\python-runtime\python.exe -E -s <root>\python\ngage\launch.py <command> <args...>
 * (falling back to python.exe on PATH) and returns its exit code.
 * Arguments are re-quoted with the MSVC command-line rules.
 *
 * Build: x86_64-w64-mingw32-gcc -O2 -municode ngage-launch.c -o ngage-cc.exe
 */
/* clang/MSVC: the plain wcscpy/wcsncpy calls are bounded by the buffer sizes below */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static void append_quoted(wchar_t **buf, size_t *len, size_t *cap, const wchar_t *arg)
{
    size_t need = wcslen(arg) * 2 + 4;
    int quote = (*arg == 0) || wcspbrk(arg, L" \t\n\v\"") != NULL;
    const wchar_t *p;
    if (*len + need + 1 > *cap) {
        *cap = (*len + need + 1) * 2;
        *buf = (wchar_t *)realloc(*buf, *cap * sizeof(wchar_t));
    }
    if (*len)
        (*buf)[(*len)++] = L' ';
    if (!quote) {
        wcscpy(*buf + *len, arg);
        *len += wcslen(arg);
        return;
    }
    (*buf)[(*len)++] = L'"';
    for (p = arg;; ++p) {
        size_t bs = 0;
        while (*p == L'\\') {
            ++p;
            ++bs;
        }
        if (*p == 0) {
            while (bs--) { (*buf)[(*len)++] = L'\\'; (*buf)[(*len)++] = L'\\'; }
            break;
        }
        if (*p == L'"') {
            while (bs--) { (*buf)[(*len)++] = L'\\'; (*buf)[(*len)++] = L'\\'; }
            (*buf)[(*len)++] = L'\\';
            (*buf)[(*len)++] = L'"';
        } else {
            while (bs--)
                (*buf)[(*len)++] = L'\\';
            (*buf)[(*len)++] = *p;
        }
    }
    (*buf)[(*len)++] = L'"';
    (*buf)[*len] = 0;
}

int wmain(int argc, wchar_t **argv)
{
    wchar_t self[MAX_PATH * 2], root[MAX_PATH * 2], python[MAX_PATH * 2], script[MAX_PATH * 2], cmd_name[260];
    wchar_t *slash, *dot, *cmd = NULL;
    size_t len = 0, cap = 0;
    int i;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;

    GetModuleFileNameW(NULL, self, MAX_PATH * 2);
    slash = wcsrchr(self, L'\\');
    wcsncpy(cmd_name, slash ? slash + 1 : self, 259);
    cmd_name[259] = 0;
    dot = wcsrchr(cmd_name, L'.');
    if (dot && _wcsicmp(dot, L".exe") == 0)
        *dot = 0;
    /* root = parent of bin\ */
    wcscpy(root, self);
    if ((slash = wcsrchr(root, L'\\')) != NULL) *slash = 0;
    if ((slash = wcsrchr(root, L'\\')) != NULL) *slash = 0;

    swprintf(python, MAX_PATH * 2, L"%ls\\python-runtime\\python.exe", root);
    if (GetFileAttributesW(python) == INVALID_FILE_ATTRIBUTES)
        wcscpy(python, L"python.exe");
    swprintf(script, MAX_PATH * 2, L"%ls\\python\\ngage\\launch.py", root);

    append_quoted(&cmd, &len, &cap, python);
    append_quoted(&cmd, &len, &cap, L"-E");
    append_quoted(&cmd, &len, &cap, L"-s");
    append_quoted(&cmd, &len, &cap, script);
    append_quoted(&cmd, &len, &cap, cmd_name);
    for (i = 1; i < argc; ++i)
        append_quoted(&cmd, &len, &cap, argv[i]);

    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        fwprintf(stderr, L"%ls: cannot start %ls (error %lu)\n", cmd_name, python, GetLastError());
        return 127;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
