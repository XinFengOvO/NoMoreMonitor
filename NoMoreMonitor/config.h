#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#else
#include <stdbool.h>
#endif

/*
 * NoMoreMonitor 统一配置。
 *
 * 配置文件为与可执行文件同目录的 NoMoreMonitor.ini。
 * 宿主程序(NoMoreMonitor.exe) 与注入 DLL(NoMoreMonitor_Dll.dll) 位于同一目录，
 * 二者都通过本模块读取同一份配置：
 *   - EXE 读取 OSD 大字/颜色、桌面通知弹窗、图片、控制台文字；
 *   - DLL 读取 暂停秒数(pause_seconds) 与 倒计时文字(countdown_text)。
 */

typedef struct AppConfig {
    /* ---- 通用 ---- */
    int      pause_seconds;      /* 捕获开始前的倒计时秒数 */
    bool     show_image;         /* 是否显示图片 */
    bool     image_replace;      /* true: 图片替代文字; false: 图片叠加在文字下 */
    int      image_scale;        /* 图片显示缩放百分比，100=适配屏幕 */
    bool     advanced_mode;      /* 配置面板是否打开专业模式 */
    bool     auto_start;         /* 开机自启（写入当前用户 Run 启动项），默认开启 */
    int      ui_mode;            /* 提示模式：-1=尚未选择(首次启动询问), 0=仅通知, 1=巨幅文本+通知 */
    wchar_t  data_dir[MAX_PATH]; /* spy 数据目录，空串=与程序同目录 */

    /* ---- OSD 文字 ---- */
    wchar_t  start_text[128];
    wchar_t  watching_text[128];
    wchar_t  stop_text[128];
    wchar_t  countdown_text[128];  /* 倒计时文字，可用 %d 表示剩余秒数 */
    int      text_font_size;       /* 主状态文字字号(px)，默认 120 */
    int      letter_spacing;       /* 字间距(px)，可为负，默认 0 */

    /* ---- OSD 文字位置：0~8 九宫格(0左上 1上 2右上 3左 4中 5右 6左下 7下 8右下) ---- */
    int      text_position;
    int      text_offset_x;      /* 像素微调 */
    int      text_offset_y;

    /* ---- OSD 颜色 ---- */
    COLORREF start_color;
    COLORREF watching_color;
    COLORREF stop_color;
    COLORREF log_color;

    /* ---- 桌面通知弹窗 + 托盘 ---- */
    wchar_t  start_title[64];
    wchar_t  start_body[256];
    wchar_t  watching_title[64];
    wchar_t  watching_body[256];
    wchar_t  stop_title[64];
    wchar_t  stop_body[256];
    wchar_t  tray_tip[128];

    /* ---- Toast 外观 ---- */
    int      toast_duration_ms;  /* Toast 弹窗持续时间(毫秒)，默认 5000 */
    COLORREF toast_bg_color;        /* Toast 背景色（默认淡黄） */
    COLORREF toast_accent_color;    /* Toast 边框颜色（默认金色） */
    wchar_t  toast_image[MAX_PATH]; /* Toast 左侧小图，空串=默认警告图标 */

    /* ---- 图片路径(空串表示不显示) ---- */
    wchar_t  start_image[MAX_PATH];
    wchar_t  watching_image[MAX_PATH];
    wchar_t  stop_image[MAX_PATH];

    /* ---- 控制台 ---- */
    bool     show_console;         /* 是否显示控制台窗口 */
    wchar_t  console_color[8];     /* 控制台颜色(16 色属性，如 "0E") */
    wchar_t  console_title[256];
    wchar_t  console_mode_on[128];
    wchar_t  console_mode_off[128];
    wchar_t  console_waiting[128];
    wchar_t  console_target_appeared[128];
    wchar_t  console_running[128];
    wchar_t  console_target_closed[128];
    wchar_t  console_mission_completed[128];
    wchar_t  console_spy_start[128];
    wchar_t  console_spy_stop[128];
} AppConfig;

/* 宿主程序运行时使用的全局配置(EXE 启动时加载一次) */
extern AppConfig g_config;

/* 填入默认值 */
void config_defaults(AppConfig* c);

/* 生成配置文件完整路径(mod 同目录下 NoMoreMonitor\NoMoreMonitor.ini)；mod 传 NULL 用当前模块 */
void config_get_path(wchar_t* buf, size_t len, HMODULE mod);

/* 程序数据目录：<模块目录>\NoMoreMonitor（末尾无反斜杠） */
void config_get_data_dir(wchar_t* buf, size_t len, HMODULE mod);

/* 确保数据目录存在并设为隐藏 */
void config_ensure_data_dir(HMODULE mod);

/* 从配置文件读取到 c(先填默认值再覆盖)。mod 为 NULL 时使用 EXE 模块。 */
bool config_load(AppConfig* c, HMODULE mod);

/* 将 c 写入配置文件。mod 为 NULL 时使用 EXE 模块。 */
bool config_save(const AppConfig* c, HMODULE mod);

/* 立即把 g_config 中的控制台设置应用到当前控制台窗口（标题/颜色/显隐） */
void config_apply_console(void);

/* 开机自启：enable=true 写入当前用户 Run 启动项（EXE 绝对路径），false 删除该项 */
bool config_apply_autostart(bool enable);

/* 查询当前用户 Run 启动项中是否已存在本程序的自启项 */
bool config_autostart_enabled(void);

/* 控制台编码：UTF-8 代码页 + CJK 字体，避免中文变 ??? */
void con_init(void);

/* 控制台宽字符输出（WriteConsoleW，不依赖 locale，中文可正确显示） */
void con_printf(const wchar_t* fmt, ...);

/* 颜色 <-> "RRGGBB" 字符串 */
void color_to_hex(COLORREF color, wchar_t* out, size_t out_len);
COLORREF hex_to_color(const wchar_t* hex);

#ifdef __cplusplus
}
#endif
