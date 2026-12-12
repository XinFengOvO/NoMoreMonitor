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

bool notice_window_init();
void send_toast_notification(const wchar_t* title, const wchar_t* text);
struct AppConfig;
void notice_preview_toast(const struct AppConfig* config);
/* 防截屏对比：同时弹出“未开启/已开启防截屏”两张通知，便于截屏验证 */
void notice_preview_capture_test(const struct AppConfig* config);
/* 弹窗位置实时预览：enable=true 显示/更新常驻预览弹窗；false 收回 */
void notice_preview_position(const struct AppConfig* config, bool enable);
void notice_cleanup_tray(void);
void notice_refresh_osd(void);   /* 立即按当前状态/配置重绘 OSD */

#ifdef __cplusplus
}
#endif
