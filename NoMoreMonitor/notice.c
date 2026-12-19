#include "notice.h"
#include "messager.h"
#include "config.h"
#include "osd_render.h"
#include "config_panel.h"
#include "analysis.h"
#include "logger.h"
#include <shlobj.h>
#include "resource.h"

const wchar_t* notice_window_name = L"Lilith is all you need!";
const wchar_t* notice_class_name = L"YDS & Lilith";
HINSTANCE instacne;
HWND hwnd;
int current_ui_state = status_waiting;

/* ---- 桌面 Toast 弹窗（右上角贴边置顶：弹性入场、向右淡出、悬停暂停、无提示音） ---- */
#define TOAST_CLASS_NAME  L"NoMoreMonitor.Toast"
#define TOAST_TIMER_LIFE  3      /* 停留计时（时长 = g_config.toast_duration_ms） */
#define TOAST_TIMER_SLIDE 4      /* 弹性弹出动画 */
#define TOAST_TIMER_OUT   5      /* 向右淡出动画 */
#define TOAST_SLIDE_MS    420    /* 弹出动画时长(ms) */
#define TOAST_OUT_MS      300    /* 收回动画时长(ms) */
#define TOAST_OUT_FAST_MS 170    /* 被新弹窗挤掉时的快速收回时长(ms) */
#define TOAST_ANIM_TICK   12     /* 动画刷新间隔(ms)，真实位移由 GetTickCount 精确驱动 */

#define TOAST_TIMER_MOVE  6
#define TOAST_MOVE_MS     180
#define TOAST_STACK_GAP   12     /* 两个弹窗之间的纵向间距 */

/* 防截屏：WDA_EXCLUDEFROMCAPTURE 需 Win10 2004+，旧系统回退 WDA_MONITOR */
#ifndef WDA_NONE
#define WDA_NONE               0x00000000
#endif
#ifndef WDA_MONITOR
#define WDA_MONITOR            0x00000001
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

typedef struct Toast {
    HWND hwnd;
    ToastCard* card;
    int final_x;
    int top_y;
    int off_x;
    int start_x;
    int x;
    int y;
    int start_y;
    int target_y;
    DWORD anim_t0;
    DWORD move_t0;
    DWORD dismiss_ms;           /* 本次收回动画时长 */
    unsigned char start_alpha;
    unsigned char alpha;
    int state;                  /* 0 隐藏 1 弹出中 2 停留 3 收回中 */
    bool moving;
    bool hover;
    bool close_hover;
    bool protect_capture;       /* 是否排除在截屏/录屏之外 */
    bool persistent;            /* 常驻预览：不倒计时、不自动收回 */
    ULONGLONG life_t0;
    ULONGLONG life_remain;
    ULONGLONG life_total;
    ULONGLONG sequence;
} Toast;

/* 三个槽位：最多两个可见（入场/停留），第三个可容纳正在快速收回的旧弹窗 */
static Toast s_toasts[3] = { 0 };
static ULONGLONG s_toast_sequence = 0;

static ULONGLONG toast_remaining(const Toast* toast) {
    if (toast->state != 2 || toast->hover) return toast->life_remain;
    ULONGLONG elapsed = GetTickCount64() - toast->life_t0;
    return elapsed < toast->life_remain ? toast->life_remain - elapsed : 0;
}

static void toast_kill_timers(Toast* toast) {
    if (!toast->hwnd) return;
    KillTimer(toast->hwnd, TOAST_TIMER_LIFE);
    KillTimer(toast->hwnd, TOAST_TIMER_SLIDE);
    KillTimer(toast->hwnd, TOAST_TIMER_OUT);
    KillTimer(toast->hwnd, TOAST_TIMER_MOVE);
}

static void toast_present_frame(Toast* toast, int x, unsigned char alpha, bool close_hover) {
    toast->x = x;
    toast->alpha = alpha;
    toast->close_hover = close_hover;
    float remaining = toast->life_total ? (float)((double)toast_remaining(toast) / toast->life_total) : 0.0f;
    toast_present(toast->card, toast->hwnd, x, toast->y, alpha, close_hover, remaining);
}

static void toast_hide(Toast* toast) {
    toast_kill_timers(toast);
    toast->state = 0;
    toast->moving = false;
    toast->hover = false;
    toast->close_hover = false;
    toast->persistent = false;
    if (toast->hwnd) {
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_CANCEL | TME_LEAVE, toast->hwnd, 0 };
        TrackMouseEvent(&tme);
        ShowWindow(toast->hwnd, SW_HIDE);
    }
    toast_release_card(toast->card);
    toast->card = NULL;
}

/* 按通知序号排列，纵向移动不改变横向动画和剩余时长。收回中的弹窗不参与堆叠。 */
static void toast_reflow(void) {
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        Toast* toast = &s_toasts[i];
        if (toast->state != 1 && toast->state != 2) continue;
        int rank = 0;
        for (int j = 0; j < (int)_countof(s_toasts); ++j) {
            if ((s_toasts[j].state == 1 || s_toasts[j].state == 2) &&
                s_toasts[j].sequence > toast->sequence) ++rank;
        }
        int target_y = toast->top_y + rank * (TOAST_H + TOAST_STACK_GAP);
        if (toast->target_y == target_y) continue;
        toast->start_y = toast->y;
        toast->target_y = target_y;
        toast->move_t0 = GetTickCount();
        toast->moving = toast->y != target_y;
        if (toast->moving) SetTimer(toast->hwnd, TOAST_TIMER_MOVE, TOAST_ANIM_TICK, NULL);
        else KillTimer(toast->hwnd, TOAST_TIMER_MOVE);
    }
}

static void toast_cleanup(void) {
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        Toast* toast = &s_toasts[i];
        toast_hide(toast);
        if (toast->hwnd) {
            DestroyWindow(toast->hwnd);
            toast->hwnd = NULL;
        }
    }
    toast_cache_clear();
}

/* 按配置的百分比位置计算停留终点；扣除阴影留白，使卡片视觉边缘距工作区恰好 TOAST_EDGE_MARGIN。
   toast_pos_x/y 为 0~100，100/0 即原来的右上角贴边。 */
static void toast_calc_positions(const AppConfig* cfg, int* final_x, int* final_y, int* off_x) {
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);

    int px = cfg ? cfg->toast_pos_x : 100;
    int py = cfg ? cfg->toast_pos_y : 0;
    if (px < 0) px = 0;
    if (px > 100) px = 100;
    if (py < 0) py = 0;
    if (py > 100) py = 100;

    /* 预留两张弹窗堆叠所需的高度，避免贴底时第二张跑出屏幕 */
    int span_x = (wa.right - wa.left) - TOAST_W - TOAST_EDGE_MARGIN * 2;
    int span_y = (wa.bottom - wa.top) - (TOAST_H * 2 + TOAST_STACK_GAP) - TOAST_EDGE_MARGIN * 2;
    if (span_x < 0) span_x = 0;
    if (span_y < 0) span_y = 0;

    *final_x = wa.left + TOAST_EDGE_MARGIN + span_x * px / 100 - TOAST_PAD_L;
    *final_y = wa.top + TOAST_EDGE_MARGIN + span_y * py / 100 - TOAST_PAD_T;

    /* 从近侧屏幕边缘滑入/收回，避免跨屏长距离飞行 */
    *off_x = (px >= 50) ? (wa.right + 12 - TOAST_PAD_L)
                        : (wa.left - 12 - TOAST_W - TOAST_PAD_L);
}

/* 位置设置变化时重新布局所有可见弹窗：横向立即跟随，纵向平滑过渡 */
static void toast_apply_layout(const AppConfig* cfg) {
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        Toast* toast = &s_toasts[i];
        if (toast->state == 0) continue;
        int final_x = 0, final_y = 0, off_x = 0;
        toast_calc_positions(cfg, &final_x, &final_y, &off_x);
        toast->final_x = final_x;
        toast->top_y = final_y;
        toast->off_x = off_x;
        if (toast->state == 2) toast->x = final_x;
    }
    toast_reflow();
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        Toast* toast = &s_toasts[i];
        if (toast->state == 0) continue;
        toast_present_frame(toast, toast->x, toast->alpha, toast->close_hover);
    }
}

static void toast_start_life_timer(Toast* toast) {
    toast->life_t0 = GetTickCount64();
    if (!toast->hover) {
        SetTimer(toast->hwnd, TOAST_TIMER_LIFE, TOAST_ANIM_TICK, NULL);
    }
}

/* 退出动画：单调向右加速滑出屏幕边缘并平滑淡出。ms 决定快慢（被挤掉时更短） */
static void toast_dismiss_ex(Toast* toast, DWORD ms) {
    if (!toast->hwnd || toast->state == 0 || toast->state == 3) return;
    toast->life_remain = toast_remaining(toast);
    KillTimer(toast->hwnd, TOAST_TIMER_LIFE);
    KillTimer(toast->hwnd, TOAST_TIMER_SLIDE);
    KillTimer(toast->hwnd, TOAST_TIMER_MOVE);
    toast->moving = false;
    toast->start_x = toast->x;
    toast->start_alpha = toast->alpha;
    toast->dismiss_ms = ms > 0 ? ms : TOAST_OUT_MS;
    toast->anim_t0 = GetTickCount();
    toast->state = 3;
    SetTimer(toast->hwnd, TOAST_TIMER_OUT, TOAST_ANIM_TICK, NULL);
}

static void toast_dismiss(Toast* toast) {
    toast_dismiss_ex(toast, TOAST_OUT_MS);
}

/* 弹簧过冲曲线 easeOutBack(s=1.18)：快速从屏幕右侧滑入，轻微越过终点约 7px 后柔和回落定格 */
static float ease_out_back(float p) {
    const float c1 = 1.18f;
    const float c3 = c1 + 1.0f;
    float u = p - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

static LRESULT CALLBACK toast_wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Toast* toast = (Toast*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        const CREATESTRUCTW* create = (const CREATESTRUCTW*)lp;
        toast = (Toast*)create->lpCreateParams;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)toast);
        if (toast) toast->hwnd = h;
    }
    if (!toast) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_SETCURSOR:
        SetCursor(LoadCursor(NULL, toast->close_hover ? IDC_HAND : IDC_ARROW));
        return TRUE;
    case WM_MOUSEMOVE: {
        if (toast->state == 0) return 0;
        int cx = (int)(short)LOWORD(lp);
        int cy = (int)(short)HIWORD(lp);
        if (!toast->hover) {
            toast->life_remain = toast_remaining(toast);
            toast->hover = true;
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
            if (toast->state == 2) {
                KillTimer(h, TOAST_TIMER_LIFE);
                toast_present_frame(toast, toast->x, toast->alpha, toast->close_hover);
            }
        }
        bool hit_x = toast_hit_close(cx, cy);
        if (hit_x != toast->close_hover) {
            toast_present_frame(toast, toast->x, toast->alpha, hit_x);
            SetCursor(LoadCursor(NULL, hit_x ? IDC_HAND : IDC_ARROW));
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (!toast->hover) return 0;
        toast->hover = false;
        if (toast->state == 2) toast_start_life_timer(toast);
        if (toast->state != 0) toast_present_frame(toast, toast->x, toast->alpha, false);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        toast_dismiss(toast);
        return 0;
    case WM_TIMER:
        switch (wp) {
        case TOAST_TIMER_SLIDE: {
            if (toast->state != 1) return 0;
            DWORD elapsed = GetTickCount() - toast->anim_t0;
            float p = (float)elapsed / (float)TOAST_SLIDE_MS;
            if (p >= 1.0f) p = 1.0f;

            float ease = ease_out_back(p);
            int dist = toast->start_x - toast->final_x;
            int x = toast->start_x - (int)((float)dist * ease + (ease >= 0.0f ? 0.5f : -0.5f));

            /* 前 45% 行程同步完成透明度渐显，入场柔和不生硬 */
            float ap = p / 0.45f;
            if (ap > 1.0f) ap = 1.0f;
            float a_ease = 1.0f - (1.0f - ap) * (1.0f - ap);
            unsigned char alpha = (unsigned char)((float)toast->start_alpha +
                                  (255.0f - (float)toast->start_alpha) * a_ease + 0.5f);

            if (p >= 1.0f) {
                KillTimer(h, TOAST_TIMER_SLIDE);
                toast->state = 2;
                toast_start_life_timer(toast);
                x = toast->final_x;
                alpha = 255;
            }
            toast_present_frame(toast, x, alpha, toast->close_hover);
            return 0;
        }
        case TOAST_TIMER_LIFE:
            if (toast->state != 2 || toast->hover || toast->persistent) return 0;
            toast_present_frame(toast, toast->x, toast->alpha, toast->close_hover);
            if (toast_remaining(toast) == 0) toast_dismiss(toast);
            return 0;
        case TOAST_TIMER_OUT: {
            if (toast->state != 3) return 0;
            DWORD dur = toast->dismiss_ms > 0 ? toast->dismiss_ms : TOAST_OUT_MS;
            DWORD elapsed = GetTickCount() - toast->anim_t0;
            float p = (float)elapsed / (float)dur;
            if (p >= 1.0f) {
                toast_hide(toast);
                toast_reflow();
                return 0;
            }

            float ease = p * p;
            int dist = toast->off_x - toast->start_x;
            int x = toast->start_x + (int)((float)dist * ease + 0.5f);
            unsigned char alpha = (unsigned char)((float)toast->start_alpha * (1.0f - p * p) + 0.5f);
            toast_present_frame(toast, x, alpha, toast->close_hover);
            return 0;
        }
        case TOAST_TIMER_MOVE: {
            if (toast->state == 0 || !toast->moving) return 0;
            DWORD elapsed = GetTickCount() - toast->move_t0;
            float p = (float)elapsed / (float)TOAST_MOVE_MS;
            if (p >= 1.0f) p = 1.0f;
            float ease = p * p * (3.0f - 2.0f * p);
            float offset = (float)(toast->target_y - toast->start_y) * ease;
            toast->y = toast->start_y + (int)(offset + (offset >= 0.0f ? 0.5f : -0.5f));
            if (p >= 1.0f) {
                toast->y = toast->target_y;
                toast->moving = false;
                KillTimer(h, TOAST_TIMER_MOVE);
            }
            toast_present_frame(toast, toast->x, toast->alpha, toast->close_hover);
            return 0;
        }
        }
        break;
    case WM_CLOSE:
        toast_hide(toast);
        toast_reflow();
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        toast->hwnd = NULL;
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static bool toast_ensure_window(Toast* toast) {
    if (toast->hwnd) return true;

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = toast_wnd_proc;
    wc.hInstance = instacne;
    wc.lpszClassName = TOAST_CLASS_NAME;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&wc);

    /* WM_NCCREATE 绑定实例前保持隐藏状态，创建期间不访问卡片。 */
    toast->state = 0;
    toast->hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        TOAST_CLASS_NAME, L"",
        WS_POPUP,
        0, 0, TOAST_WIN_W, TOAST_WIN_H,
        NULL, NULL, instacne, toast);
    return toast->hwnd != NULL;
}

/* 按窗口设置是否排除在截屏/录屏之外。
   WDA_EXCLUDEFROMCAPTURE 在 Win10 的镜像/远程捕获里经常失效（远程端仍能看到内容），
   因此 Win10 一律用 WDA_MONITOR（捕获中呈黑块），Win11 才用排除捕获；远程会话同样用黑块。 */
static void toast_apply_capture_affinity(Toast* toast) {
    if (!toast->hwnd) return;
    if (!toast->protect_capture) {
        SetWindowDisplayAffinity(toast->hwnd, WDA_NONE);
        return;
    }

    static int s_os_build = -1;
    if (s_os_build < 0) {
        s_os_build = 0;
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll) {
            typedef LONG (WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
            RtlGetVersionFn fn = (RtlGetVersionFn)GetProcAddress(ntdll, "RtlGetVersion");
            OSVERSIONINFOW vi = { 0 };
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn && fn(&vi) == 0) s_os_build = (int)vi.dwBuildNumber;
        }
    }

    bool remote = GetSystemMetrics(SM_REMOTESESSION) != 0;
    bool win11 = s_os_build >= 22000;
    BOOL ok = FALSE;

    if (win11 && !remote) {
        ok = SetWindowDisplayAffinity(toast->hwnd, WDA_EXCLUDEFROMCAPTURE);
    }
    if (!ok) {
        /* Win10 / 远程会话：黑块，任何捕获方式都拿不到内容 */
        ok = SetWindowDisplayAffinity(toast->hwnd, WDA_MONITOR);
    }

    static int s_logged = 0;
    if (s_logged != (ok ? 1 : -1)) {
        s_logged = ok ? 1 : -1;
        if (ok) {
            log_info(L"防截屏已生效: %ls (build=%d, remote=%d)",
                     (win11 && !remote) ? L"排除捕获" : L"黑块", s_os_build, remote ? 1 : 0);
        }
        else {
            log_error(L"SetWindowDisplayAffinity 失败 (err=%lu)", GetLastError());
        }
    }
}

/* 当前可见（入场/停留）的弹窗数量，收回中的不计数 */
static int toast_visible_count(void) {
    int n = 0;
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        if (s_toasts[i].state == 1 || s_toasts[i].state == 2) ++n;
    }
    return n;
}

static Toast* toast_oldest_visible(void) {
    Toast* oldest = NULL;
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        Toast* t = &s_toasts[i];
        if (t->state != 1 && t->state != 2) continue;
        if (!oldest || t->sequence < oldest->sequence) oldest = t;
    }
    return oldest;
}

static Toast* toast_show(const AppConfig* config, const wchar_t* title, const wchar_t* body,
                         bool protect_capture, bool persistent) {
    ToastCard* card = toast_prepare_card(config, title ? title : L"", body ? body : L"");
    if (!card) {
        log_error(L"弹窗卡片渲染失败（标题: %ls）", title ? title : L"");
        return NULL;
    }

    /* 选槽：优先空闲槽位；没有空闲槽时回收最早的一个（通常是刚收回完的） */
    Toast* toast = NULL;
    for (int i = 0; i < (int)_countof(s_toasts); ++i) {
        if (s_toasts[i].state == 0) {
            toast = &s_toasts[i];
            break;
        }
    }
    if (!toast) {
        toast = &s_toasts[0];
        for (int i = 0; i < (int)_countof(s_toasts); ++i) {
            if (s_toasts[i].sequence < toast->sequence) toast = &s_toasts[i];
        }
    }
    if (!toast_ensure_window(toast)) {
        log_error(L"弹窗窗口创建失败 (err=%lu)", GetLastError());
        toast_release_card(card);
        return NULL;
    }

    /* 已有两个可见弹窗时，最旧的一个走一遍快速收回动画，而不是瞬间消失 */
    Toast* oldest = toast_oldest_visible();
    if (toast_visible_count() >= 2 && oldest && oldest != toast) {
        toast_dismiss_ex(oldest, TOAST_OUT_FAST_MS);
    }

    toast_hide(toast);
    toast->card = card;
    toast->protect_capture = protect_capture;
    toast->persistent = persistent;
    toast_apply_capture_affinity(toast);
    toast_calc_positions(config, &toast->final_x, &toast->top_y, &toast->off_x);
    toast->start_x = toast->off_x;
    toast->y = toast->top_y;
    toast->start_y = toast->y;
    toast->target_y = toast->y;
    toast->start_alpha = 0;
    if (persistent) {
        /* 常驻预览：没有倒计时，进度条留空 */
        toast->life_total = 0;
        toast->life_remain = 0;
    }
    else {
        toast->life_total = config->toast_duration_ms > 0 ? (ULONGLONG)config->toast_duration_ms : 1;
        toast->life_remain = toast->life_total;
    }
    toast->life_t0 = 0;
    toast->sequence = ++s_toast_sequence;
    toast->anim_t0 = GetTickCount();
    toast->state = 1;

    toast_reflow();
    toast_present_frame(toast, toast->start_x, toast->start_alpha, false);
    ShowWindow(toast->hwnd, SW_SHOWNOACTIVATE);
    SetTimer(toast->hwnd, TOAST_TIMER_SLIDE, TOAST_ANIM_TICK, NULL);
    log_info(L"弹窗显示: %ls | %ls (防截屏=%d, 常驻=%d)",
             title ? title : L"", body ? body : L"",
             protect_capture ? 1 : 0, persistent ? 1 : 0);
    return toast;
}

/* 托盘右键菜单项(固定文字，不进配置) */
#define IDM_SETTINGS 0x1001  /* 设置... 完整面板 */
#define IDM_ANALYSIS 0x1003  /* 分析    GDI+ 图表 */
#define IDM_EXIT     0x1004  /* 退出 */

/* NOTIFYICON_VERSION_4 通知事件（部分旧 SDK 未定义时兜底） */
#ifndef NIN_SELECT
#define NIN_SELECT     (WM_USER + 0)
#define NINF_KEY       0x1
#define NIN_KEYSELECT  (NIN_SELECT | NINF_KEY)
#endif
#ifndef NIN_POPUPMENU
#define NIN_POPUPMENU  (WM_USER + 6)
#endif

static void notice_render(void) {
    if (!hwnd) return;
    osd_render(hwnd, current_ui_state, &g_config);
}

void notice_refresh_osd(void) {
    notice_render();
}

void send_toast_notification(const wchar_t* title, const wchar_t* text) {
    /* 桌面 Toast 弹窗：右上角置顶滑入、停留时长可配置、无任何提示音；
       也不再走系统通知中心/托盘气泡（会带系统提示音且可能被专注助手吞掉） */
    toast_show(&g_config, title, text, true, false);
}

/* 正文优先使用配置的正文（设置面板里的「正文」）；留空时退回当前时间 */
static void toast_show_event(const AppConfig* config, const wchar_t* title, const wchar_t* body) {
    wchar_t line[256];
    if (body && body[0] != L'\0') {
        wcscpy_s(line, _countof(line), body);
    }
    else {
        SYSTEMTIME now;
        GetLocalTime(&now);
        swprintf_s(line, _countof(line), L"%02d:%02d:%02d",
                   now.wHour, now.wMinute, now.wSecond);
    }
    toast_show(config, title, line, true, false);
}

static Toast* s_preview_toast = NULL;

/* 设置面板实时预览：enable=true 保证有一张常驻弹窗并按 config 位置摆放；
   enable=false 收回预览（保存/取消面板时调用）。 */
void notice_preview_position(const AppConfig* config, bool enable) {
    if (enable) {
        if (!config) return;
        if (!s_preview_toast || s_preview_toast->state == 0 || s_preview_toast->state == 3) {
            s_preview_toast = toast_show(config, L"弹窗位置预览", L"调整位置后保存即可记住", true, true);
        }
        else {
            toast_apply_layout(config);
        }
        return;
    }
    if (s_preview_toast) {
        /* 面板关闭后消息循环即退出，动画会卡住，这里直接隐藏 */
        toast_hide(s_preview_toast);
        toast_reflow();
        s_preview_toast = NULL;
    }
}

void notice_preview_toast(const AppConfig* config) {
    /* 预览用配置里的「开始正文」，没填则显示当前时间 */
    toast_show_event(config, config && config->start_title[0] ? config->start_title : L"测试弹窗",
                     config ? config->start_body : L"");
}

void notice_preview_capture_test(const AppConfig* config) {
    SYSTEMTIME now;
    wchar_t body[96];
    GetLocalTime(&now);
    swprintf_s(body, _countof(body), L"%02d:%02d:%02d",
               now.wHour, now.wMinute, now.wSecond);
    /* 同时弹一关一开两张：新窗置顶，截屏里只会留下“未开启防截屏”那张 */
    toast_show(config, L"未开启防截屏", body, false, false);
    toast_show(config, L"已开启防截屏", body, true, false);
}

static void show_tray_menu(void) {
    POINT pt;
    GetCursorPos(&pt);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"设置...");
    AppendMenuW(menu, MF_STRING, IDM_ANALYSIS, L"分析");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出");

    SetForegroundWindow(hwnd);
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                             pt.x, pt.y, 0, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);   /* 让弹出菜单正确关闭 */
    DestroyMenu(menu);

    switch (cmd) {
    case IDM_SETTINGS:
        config_panel_show(instacne, &g_config);
        notice_render();

        /* 刷新托盘提示文字 */
        {
            NOTIFYICONDATA nid = { 0 };
            nid.cbSize = sizeof(NOTIFYICONDATA);
            nid.hWnd = hwnd;
            nid.uID = 1;
            nid.uFlags = NIF_TIP;
            wcscpy_s(nid.szTip, _countof(nid.szTip), g_config.tray_tip);
            Shell_NotifyIcon(NIM_MODIFY, &nid);
        }
        break;

    case IDM_ANALYSIS:
        analysis_show(instacne);
        break;

    case IDM_EXIT:
        toast_cleanup();
        notice_cleanup_tray();
        PostQuitMessage(0);
        break;
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_IPC_STATE: {
        int incoming_state = (int)wParam;

        /* status_log（倒计时等附加日志）已不再渲染，直接忽略 */
        if (incoming_state != status_log) {
            current_ui_state = incoming_state;

            if (current_ui_state == status_start) {
                toast_show_event(&g_config, g_config.start_title, g_config.start_body);
            }
            else if (current_ui_state == status_watching) {
                toast_show_event(&g_config, g_config.watching_title, g_config.watching_body);
            }
            else if (current_ui_state == status_stop) {
                toast_show_event(&g_config, g_config.stop_title, g_config.stop_body);
            }
        }

        notice_render();
        return 0;
    }

    case WM_APP + 2: {
        /* 改用 NOTIFYICON_VERSION_3：v4 下鼠标滑过图标也会发 NIN_SELECT，
           导致菜单自动弹出；v3 回调的 lParam 就是鼠标消息，滑过只发 WM_MOUSEMOVE。 */
        UINT evt = LOWORD(lParam);
        if (evt == WM_LBUTTONUP || evt == WM_RBUTTONUP) {
            show_tray_menu();
        }
        return 0;
    }

    case WM_DESTROY: {
        toast_cleanup();
        NOTIFYICONDATA nid = { 0 };
        nid.cbSize = sizeof(NOTIFYICONDATA);
        nid.hWnd = hwnd;
        nid.uID = 1;
        Shell_NotifyIcon(NIM_DELETE, &nid);
        notice_cleanup_tray();
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

void notice_cleanup_tray(void) {
    if (!hwnd) return;
    NOTIFYICONDATA nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATA);
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIcon(NIM_DELETE, &nid);
}

bool notice_window_init() {
    SetCurrentProcessExplicitAppUserModelID(L"Lilith.Awesome.Notice.App");

    if (!osd_init()) {
        con_printf(L"[!]can't init GDI+ (OSD renderer)\n");
        log_error(L"GDI+ 初始化失败，OSD/弹窗无法渲染");
        return false;
    }

    instacne = GetModuleHandle(NULL);
    WNDCLASSW window_class = { 0 };
    window_class.hInstance = instacne;
    window_class.lpfnWndProc = wnd_proc;
    window_class.lpszClassName = notice_class_name;
    window_class.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassW(&window_class);

    hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        notice_class_name, notice_window_name,
        WS_POPUP | WS_VISIBLE,
        0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) - 1,
        NULL, NULL, instacne, NULL);

    if (hwnd == NULL) {
        con_printf(L"[!]can't create a window which are used to notice user\n");
        log_error(L"主通知窗口创建失败 (err=%lu)", GetLastError());
        return false;
    }

    NOTIFYICONDATA nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATA);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = WM_APP + 2;
    HICON hTrayIcon = (HICON)LoadImageW(
        instacne,
        MAKEINTRESOURCEW(IDI_ICON1),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR
    );

    if (hTrayIcon) {
        nid.hIcon = hTrayIcon;
    }
    else {
        nid.hIcon = LoadIcon(instacne, MAKEINTRESOURCE(IDI_ICON1));
    }

    wcscpy_s(nid.szTip, _countof(nid.szTip), g_config.tray_tip);

    if (!Shell_NotifyIcon(NIM_ADD, &nid)) {
        con_printf(L"[!]Shell_NotifyIcon NIM_ADD failed: %lu\n", GetLastError());
        log_error(L"托盘图标添加失败 (err=%lu)", GetLastError());
        return false;
    }

    nid.uVersion = NOTIFYICON_VERSION;   /* v3：滑过图标不发选择事件 */
    Shell_NotifyIcon(NIM_SETVERSION, &nid);

    notice_render();
    return true;
}
