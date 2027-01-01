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
 * 把当前状态对应的图片渲染到 OSD 分层窗口(居中显示，不绘制任何文字)。
 * state : status_waiting / status_start / status_watching / status_stop
 */
void osd_render(HWND hwnd, int state, const AppConfig* cfg);

/* ================= 桌面 Toast 弹窗（右上角置顶，分层窗口逐像素 alpha） ================= */

/* 卡片本体尺寸，不含阴影留白。按 1080p 基准放大，保证 100% 缩放下文字易读。 */
#define TOAST_W           360
#define TOAST_H           78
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
/* 卡片圆角半径（100% 缩放基准像素，随缩放同步）；Win10 圆角裁剪区域与绘制共用该值，避免半径不一致削到边框 */
#define TOAST_RADIUS      12

typedef struct ToastCard ToastCard;

/* 创建含普通和悬停状态的卡片，失败返回 NULL。调用方负责释放。
   opaque=true 用于 Win10 非分层窗口：不画外投影、画布铺不透明底色，避免抗锯齿边缘发黑。 */
ToastCard* toast_prepare_card(const AppConfig* cfg, const wchar_t* title, const wchar_t* body, bool opaque);
void toast_release_card(ToastCard* card);
/* remaining 为剩余时长比例（0~1），一次提交进度、位置和整窗透明度。 */
void toast_present(ToastCard* card, HWND hwnd, int x, int y, unsigned char alpha, bool close_hover, float remaining);

/* 卡片尺寸（已经按配置缩放）：card_w/h 为卡片本体，win_w/h 为含阴影留白的窗口尺寸 */
void toast_card_size(const ToastCard* card, int* win_w, int* win_h, int* card_w, int* card_h);

/* 按配置计算期望的卡片本体尺寸（不创建卡片，用于判断是否需要重建） */
void toast_expected_size(const AppConfig* cfg, int* card_w, int* card_h);

/* 非分层窗口（Windows 10 路径）绘制：把卡片与进度条画到客户区，(0,0) 为窗口左上角 */
void toast_paint(ToastCard* card, HDC dc, bool close_hover, float remaining);

/* 判断窗口客户区坐标 (cx, cy) 是否落在右侧 × 关闭按钮热区内 */
bool toast_hit_close(const ToastCard* card, int cx, int cy);

/* 释放 Toast 图片缓存（退出时调用） */
void toast_cache_clear(void);

#ifdef __cplusplus
}
#endif
