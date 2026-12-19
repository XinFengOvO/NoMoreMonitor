#include "logger.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <wchar.h>

#define LOG_MAX_BYTES (1024 * 1024)   /* 超过 1MB 轮转 */

static wchar_t s_path[MAX_PATH] = { 0 };
static HANDLE  s_file = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION s_cs;
static bool    s_cs_ready = false;
static bool    s_ready = false;

void log_path(wchar_t* buf, size_t len) {
    if (!buf || len == 0) return;
    buf[0] = L'\0';
    if (s_ready) wcsncpy_s(buf, len, s_path, _TRUNCATE);
}

static void open_file(void) {
    s_file = CreateFileW(s_path,
                         FILE_APPEND_DATA | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* 超过上限就把当前日志改名为 .old（覆盖旧的 .old），再重新打开 */
static void rotate_if_needed(void) {
    if (s_file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size = { 0 };
    if (!GetFileSizeEx(s_file, &size)) return;
    if (size.QuadPart < LOG_MAX_BYTES) return;

    CloseHandle(s_file);
    s_file = INVALID_HANDLE_VALUE;

    wchar_t old_path[MAX_PATH];
    swprintf_s(old_path, _countof(old_path), L"%s.old", s_path);
    MoveFileExW(s_path, old_path, MOVEFILE_REPLACE_EXISTING);
    open_file();
}

void log_init(const wchar_t* dir) {
    if (!dir || !dir[0]) return;

    if (!s_cs_ready) {
        InitializeCriticalSection(&s_cs);
        s_cs_ready = true;
    }

    EnterCriticalSection(&s_cs);
    if (s_ready) {
        LeaveCriticalSection(&s_cs);
        return;
    }
    swprintf_s(s_path, _countof(s_path), L"%s\\NoMoreMonitor.log", dir);
    open_file();
    s_ready = (s_file != INVALID_HANDLE_VALUE);
    LeaveCriticalSection(&s_cs);
}

void log_shutdown(void) {
    if (!s_cs_ready) return;
    EnterCriticalSection(&s_cs);
    if (s_file != INVALID_HANDLE_VALUE) {
        CloseHandle(s_file);
        s_file = INVALID_HANDLE_VALUE;
    }
    s_ready = false;
    LeaveCriticalSection(&s_cs);
}

void log_msg(const wchar_t* level, const wchar_t* fmt, ...) {
    if (!s_ready || !s_cs_ready) return;

    wchar_t line[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);

    int prefix = swprintf_s(line, _countof(line),
                            L"[%04d-%02d-%02d %02d:%02d:%02d.%03d] [%s] ",
                            st.wYear, st.wMonth, st.wDay,
                            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                            level ? level : L"INFO");
    if (prefix < 0) return;

    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf_s(line + prefix, _countof(line) - prefix, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)wcslen(line + prefix);

    int total = prefix + n;
    if (total + 2 < (int)_countof(line)) {
        line[total++] = L'\r';
        line[total++] = L'\n';
        line[total] = L'\0';
    }

    char utf8[2048];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, total, utf8, sizeof(utf8) - 1, NULL, NULL);
    if (bytes <= 0) return;

    EnterCriticalSection(&s_cs);
    rotate_if_needed();
    if (s_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(s_file, utf8, (DWORD)bytes, &written, NULL);
    }
    LeaveCriticalSection(&s_cs);
}
