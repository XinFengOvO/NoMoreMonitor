#pragma once
#include <windows.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 GDI+，宿主程序启动时调用一次 */
bool osd_init(void);

/* 反初始化 GDI+ */
void osd_shutdown(void);

/*
 * 把当前状态渲染到 OSD 分层窗口。
 * state : status_waiting / status_start / status_watching / status_stop
 * log_text : 附加日志行(倒计时等)，可为 NULL/空串
 * text_alpha : 主状态文字的透明度 0.0f ~ 1.0f(用于 stop 淡出)
 */
void osd_render(HWND hwnd, int state, const AppConfig* cfg, const wchar_t* log_text, float text_alpha);

/* ================= 桌面 Toast 弹窗（右上角置顶，分层窗口逐像素 alpha） ================= */

/* 卡片本体尺寸，不含阴影留白。 */
#define TOAST_W           327
#define TOAST_H           70
/* 阴影画布四周留白（左/上/右/下），防止圆角底部柔和投影被窗口边界硬截断 */
#define TOAST_PAD_L       10
#define TOAST_PAD_T       6
#define TOAST_PAD_R       10
#define TOAST_PAD_B       16
/* 分层窗口总尺寸（含柔和阴影留白，圆角及阴影外像素完全透明） */
#define TOAST_WIN_W       (TOAST_W + TOAST_PAD_L + TOAST_PAD_R)
#define TOAST_WIN_H       (TOAST_H + TOAST_PAD_T + TOAST_PAD_B)
/* 弹窗卡片边缘与屏幕右/上边缘的视觉间距（还原参考图 20px） */
#define TOAST_EDGE_MARGIN 20

typedef struct ToastCard ToastCard;

/* 创建含普通和悬停状态的卡片，失败返回 NULL。调用方负责释放。 */
ToastCard* toast_prepare_card(const AppConfig* cfg, const wchar_t* title, const wchar_t* body);
void toast_release_card(ToastCard* card);
/* remaining 为剩余时长比例（0~1），一次提交进度、位置和整窗透明度。 */
void toast_present(ToastCard* card, HWND hwnd, int x, int y, unsigned char alpha, bool close_hover, float remaining);

/* 判断窗口客户区坐标 (cx, cy) 是否落在右侧 × 关闭按钮热区内 */
bool toast_hit_close(int cx, int cy);

/* 释放 Toast 图片缓存（退出时调用） */
void toast_cache_clear(void);

#ifdef __cplusplus
}
#endif
