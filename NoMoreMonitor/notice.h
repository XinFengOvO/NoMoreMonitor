#pragma once
#include <Windows.h>
#include <shellapi.h>
#include <string.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#else
#include <stdbool.h>
#endif

extern const wchar_t* notice_class_name;
extern const wchar_t* notice_window_name;
#define WM_IPC_STATE (WM_APP + 1)
extern HWND hwnd;

extern bool g_use_osd;

bool notice_window_init();
void send_toast_notification(const wchar_t* title, const wchar_t* text);
struct AppConfig;
void notice_preview_toast(const struct AppConfig* config);
/* 防截屏对比：同时弹出“未开启/已开启防截屏”两张通知，便于截屏验证 */
void notice_preview_capture_test(const struct AppConfig* config);
void notice_cleanup_tray(void);
void notice_refresh_osd(void);   /* 立即按当前状态/配置重绘 OSD */

#ifdef __cplusplus
}
#endif
