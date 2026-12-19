#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 轻量运行日志：UTF-8 文本，写入 <dir>\NoMoreMonitor.log，带毫秒时间戳。
 * 超过 1MB 自动轮转为 NoMoreMonitor.log.old；未初始化时所有调用都是空操作。
 */
void log_init(const wchar_t* dir);
void log_shutdown(void);
void log_msg(const wchar_t* level, const wchar_t* fmt, ...);

#define log_info(...)  log_msg(L"INFO",  __VA_ARGS__)
#define log_warn(...)  log_msg(L"WARN",  __VA_ARGS__)
#define log_error(...) log_msg(L"ERROR", __VA_ARGS__)

/* 当前日志文件完整路径（未初始化时为空串） */
void log_path(wchar_t* buf, size_t len);

#ifdef __cplusplus
}
#endif
