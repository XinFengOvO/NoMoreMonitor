#include "oneword.h"
#include "logger.h"
#include <winhttp.h>
#include <stdlib.h>

#pragma comment(lib, "winhttp.lib")

/* 解析 4 位十六进制（JSON \uXXXX） */
static bool decode_hex4(const wchar_t* p, unsigned* out) {
    unsigned v = 0;
    for (int i = 0; i < 4; ++i) {
        wchar_t h = p[i];
        v <<= 4;
        if (h >= L'0' && h <= L'9') v |= (unsigned)(h - L'0');
        else if (h >= L'a' && h <= L'f') v |= (unsigned)(h - L'a' + 10);
        else if (h >= L'A' && h <= L'F') v |= (unsigned)(h - L'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

/* 从 JSON 中取出 "hitokoto":"..." 的字符串值（兼容用户把地址换成默认 JSON 接口） */
static bool json_extract_hitokoto(const wchar_t* json, wchar_t* out, int cap) {
    const wchar_t* pat = L"\"hitokoto\"";
    const wchar_t* p = wcsstr(json, pat);
    if (!p) return false;
    p += wcslen(pat);
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') ++p;
    if (*p != L':') return false;
    ++p;
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') ++p;
    if (*p != L'"') return false;
    ++p;

    int n = 0;
    while (*p && *p != L'"') {
        wchar_t ch = *p++;
        if (ch == L'\\') {
            wchar_t esc = *p;
            if (!esc) break;
            ++p;
            if (esc == L'u') {
                unsigned cp = 0;
                if (!decode_hex4(p, &cp)) return false;
                p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == L'\\' && p[1] == L'u') {
                    unsigned lo = 0;
                    if (decode_hex4(p + 2, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                if (cp <= 0xFFFF) {
                    if (n < cap - 1) out[n++] = (wchar_t)cp;
                }
                else {
                    cp -= 0x10000;
                    if (n < cap - 1) out[n++] = (wchar_t)(0xD800 + (cp >> 10));
                    if (n < cap - 1) out[n++] = (wchar_t)(0xDC00 + (cp & 0x3FF));
                }
            }
            else if (esc == L'n' || esc == L'r' || esc == L't') {
                if (n < cap - 1) out[n++] = L' ';
            }
            else if (esc == L'b' || esc == L'f') {
                /* 退格/换页直接忽略 */
            }
            else {
                if (n < cap - 1) out[n++] = esc;   /* \" \\ \/ 等 */
            }
        }
        else {
            if (n < cap - 1) out[n++] = ch;
        }
    }
    out[n] = L'\0';
    return n > 0;
}

bool oneword_fetch(const wchar_t* api_url, wchar_t* out, int out_cap, DWORD timeout_ms) {
    if (!out || out_cap <= 0) return false;
    out[0] = L'\0';
    if (!api_url) return false;
    while (*api_url == L' ' || *api_url == L'\t') ++api_url;
    if (*api_url == L'\0') return false;

    if (timeout_ms < 500) timeout_ms = 500;
    if (timeout_ms > 20000) timeout_ms = 20000;

    /* 未写协议时默认按 https 处理，方便用户只填域名/路径 */
    wchar_t fixed_url[768] = { 0 };
    if (!wcsstr(api_url, L"://")) {
        swprintf_s(fixed_url, _countof(fixed_url), L"https://%ls", api_url);
        api_url = fixed_url;
    }

    URL_COMPONENTS uc;
    ZeroMemory(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = { 0 };
    wchar_t req_path[2048] = { 0 };
    uc.lpszHostName = host;
    uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = req_path;
    uc.dwUrlPathLength = _countof(req_path);

    bool ok = false;
    DWORD status = 0;
    DWORD last_err = 0;
    HINTERNET hSession = NULL;
    HINTERNET hConnect = NULL;
    HINTERNET hRequest = NULL;
    char* raw = NULL;
    wchar_t* wide = NULL;

    if (!WinHttpCrackUrl(api_url, 0, 0, &uc) || host[0] == L'\0') {
        last_err = GetLastError();
        goto done;
    }

    hSession = WinHttpOpen(L"NoMoreMonitor/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { last_err = GetLastError(); goto done; }

    /* 解析/连接/发送/读取都受 timeout_ms 限制，避免断网时线程长时间挂着 */
    WinHttpSetTimeouts(hSession, (int)timeout_ms, (int)timeout_ms,
                       (int)timeout_ms, (int)timeout_ms);

    hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { last_err = GetLastError(); goto done; }

    {
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        hRequest = WinHttpOpenRequest(hConnect, L"GET", req_path[0] ? req_path : L"/", NULL,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    }
    if (!hRequest) { last_err = GetLastError(); goto done; }

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        last_err = GetLastError();
        goto done;
    }
    if (!WinHttpReceiveResponse(hRequest, NULL)) {
        last_err = GetLastError();
        goto done;
    }

    {
        DWORD slen = sizeof(status);
        if (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX)) {
            last_err = GetLastError();
            goto done;
        }
        if (status != 200) goto done;
    }

    {
        wchar_t ct[128] = { 0 };
        DWORD ct_len = sizeof(ct);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                            ct, &ct_len, WINHTTP_NO_HEADER_INDEX);

        raw = (char*)malloc(4096);
        if (!raw) { last_err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
        DWORD total = 0;
        while (total < 4095) {
            DWORD got = 0;
            if (!WinHttpReadData(hRequest, raw + total, 4095 - total, &got)) {
                last_err = GetLastError();
                break;
            }
            if (got == 0) break;
            total += got;
        }
        if (total == 0) goto done;
        raw[total] = '\0';

        /* 编码：Content-Type 指明 gb2312/gbk/gb18030 时按 936 解码，否则按 UTF-8（失败退回 ANSI） */
        UINT cp = CP_UTF8;
        if (wcsstr(ct, L"gb") || wcsstr(ct, L"GB") || wcsstr(ct, L"GBK") || wcsstr(ct, L"gbk"))
            cp = 936;
        int wlen = MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
                                       raw, (int)total, NULL, 0);
        if (wlen <= 0) {
            cp = CP_ACP;
            wlen = MultiByteToWideChar(cp, 0, raw, (int)total, NULL, 0);
        }
        if (wlen <= 0) { last_err = GetLastError(); goto done; }

        wide = (wchar_t*)calloc((size_t)wlen + 2, sizeof(wchar_t));
        if (!wide) { last_err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
        MultiByteToWideChar(cp, cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, raw, (int)total, wide, wlen);
        wide[wlen] = L'\0';

        /* JSON 响应自动取 hitokoto 字段；纯文本则清理空白/控制字符 */
        if (wcsstr(wide, L"\"hitokoto\"")) {
            ok = json_extract_hitokoto(wide, out, out_cap);
        }
        else {
            int n = 0;
            bool pending_space = false;
            for (const wchar_t* p = wide; *p; ++p) {
                wchar_t ch = *p;
                if (ch == 0xFEFF || ch == L'\r') continue;
                if (ch == L'\n' || ch == L'\t') ch = L' ';
                if (ch == L' ') { if (n > 0) pending_space = true; continue; }
                if (ch < 0x20) continue;
                if (pending_space && n < out_cap - 1) { out[n++] = L' '; pending_space = false; }
                if (n < out_cap - 1) out[n++] = ch;
            }
            out[n] = L'\0';
            ok = n > 0;
        }
    }

done:
    if (ok) {
        log_info(L"一言获取成功: %ls", out);
    }
    else {
        log_warn(L"一言获取失败: %ls (status=%lu, err=%lu)", api_url, status, last_err);
    }
    if (wide) free(wide);
    if (raw) free(raw);
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    return ok;
}
