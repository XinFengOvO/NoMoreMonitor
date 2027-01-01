#include "osd_render.h"
#include "messager.h"
#include "img_loader.h"
#include <gdiplus.h>
#include <stdlib.h>
#include <wchar.h>

#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

static ULONG_PTR g_gdiplusToken = 0;
static bool g_osd_ready = false;

/* OSD 图片缓存：路径/缩放不变时复用已缩放/预乘的位图，避免淡出期间反复读盘解码 */
static wchar_t g_img_cache_path[MAX_PATH] = { 0 };
static unsigned char* g_img_cache_bgra = NULL;   /* 预乘 BGRA */
static int g_img_cache_w = 0;
static int g_img_cache_h = 0;
static int g_img_cache_scale = 0;

static void clear_img_cache(void) {
    if (g_img_cache_bgra) { free(g_img_cache_bgra); g_img_cache_bgra = NULL; }
    g_img_cache_path[0] = L'\0';
    g_img_cache_w = 0;
    g_img_cache_h = 0;
    g_img_cache_scale = 0;
}

bool osd_init(void) {
    SetProcessDPIAware();
    GdiplusStartupInput si;
    si.GdiplusVersion = 1;
    if (GdiplusStartup(&g_gdiplusToken, &si, NULL) != Ok) {
        return false;
    }
    g_osd_ready = true;
    return true;
}

void osd_shutdown(void) {
    if (g_osd_ready) {
        clear_img_cache();
        toast_cache_clear();
        GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
        g_osd_ready = false;
    }
}

/*
 * 居中定位：把尺寸 bw×bh 放到 w×h 画布正中央，并收敛到可视区域。
 */
static void grid_place(int w, int h, REAL bw, REAL bh, REAL* out_x, REAL* out_y) {
    REAL x = ((REAL)w - bw) / 2.0f;
    REAL y = ((REAL)h - bh) / 2.0f;

    /* 收敛到可视区域 */
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (x + bw > (REAL)w) x = (REAL)w - bw;
    if (y + bh > (REAL)h) y = (REAL)h - bh;
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;

    *out_x = x;
    *out_y = y;
}

static bool draw_image_fit(Graphics* g, const wchar_t* path, int w, int h, int scale_percent) {
    if (!path || path[0] == L'\0') return false;
    if (scale_percent < 10) scale_percent = 10;
    if (scale_percent > 400) scale_percent = 400;

    /* 路径/缩放变化才重新加载+缩放（重复渲染时直接复用缓存） */
    if (wcscmp(g_img_cache_path, path) != 0 || g_img_cache_scale != scale_percent ||
        g_img_cache_w <= 0 || g_img_cache_h <= 0) {
        clear_img_cache();

        int iw = 0, ih = 0;
        unsigned char* px = img_load_file(path, &iw, &ih);
        if (!px || iw <= 0 || ih <= 0) { img_free(px); return false; }

        /* 适配屏幕的基准缩放，再乘用户缩放比例 */
        double fit = ((double)w / iw) < ((double)h / ih) ? ((double)w / iw) : ((double)h / ih);
        double scale = fit * scale_percent / 100.0;
        if (scale < 1e-6) scale = 1e-6;
        int dw = (int)(iw * scale), dh = (int)(ih * scale);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;

        /* Catmull-Rom 锐化缩放（stb_image_resize2），比 GDI+ 双三次更清晰 */
        unsigned char* scaled = img_scale_rgba(px, &iw, &ih, dw, dh);
        if (scaled == px) { dw = iw; dh = ih; }   /* 缩放失败则回退原尺寸 */

        /* RGBA(直通 alpha) → 预乘 BGRA，供 GDI+ PixelFormat32bppPARGB 使用 */
        unsigned char* bgra = (unsigned char*)malloc((size_t)dw * dh * 4);
        if (!bgra) { img_free(scaled); return false; }
        for (int i = 0; i < dw * dh; i++) {
            int a = scaled[i * 4 + 3];
            bgra[i * 4 + 0] = (BYTE)(scaled[i * 4 + 2] * a / 255);  /* B */
            bgra[i * 4 + 1] = (BYTE)(scaled[i * 4 + 1] * a / 255);  /* G */
            bgra[i * 4 + 2] = (BYTE)(scaled[i * 4 + 0] * a / 255);  /* R */
            bgra[i * 4 + 3] = (BYTE)a;
        }
        img_free(scaled);

        wcsncpy_s(g_img_cache_path, _countof(g_img_cache_path), path, _TRUNCATE);
        g_img_cache_bgra = bgra;
        g_img_cache_w = dw;
        g_img_cache_h = dh;
        g_img_cache_scale = scale_percent;
    }

    /* 居中定位 */
    REAL fx, fy;
    grid_place(w, h, (REAL)g_img_cache_w, (REAL)g_img_cache_h, &fx, &fy);
    int dx = (int)(fx + 0.5f);
    int dy = (int)(fy + 0.5f);

    /* 已经缩放到目标尺寸，1:1 绘制，不再二次插值 */
    Bitmap bmp(g_img_cache_w, g_img_cache_h, g_img_cache_w * 4, PixelFormat32bppPARGB, g_img_cache_bgra);
    if (bmp.GetLastStatus() != Ok) return false;
    g->SetInterpolationMode(InterpolationModeNearestNeighbor);
    g->DrawImage(&bmp, dx, dy, g_img_cache_w, g_img_cache_h);
    return true;
}

void osd_render(HWND hwnd, int state, const AppConfig* cfg) {
    if (!g_osd_ready || !hwnd || !cfg) return;

    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return;

    const wchar_t* image_path = NULL;

    switch (state) {
    case status_start:
        image_path = cfg->start_image;
        break;
    case status_watching:
        image_path = cfg->watching_image;
        break;
    case status_stop:
        image_path = cfg->stop_image;
        break;
    default:
        break;
    }

    Bitmap bmp(w, h, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 0));

    if (cfg->show_image) {
        draw_image_fit(&g, image_path, w, h, cfg->image_scale);
    }

    /* 通过 UpdateLayeredWindow 呈现(逐像素 alpha) */
    HBITMAP hbm = NULL;
    if (bmp.GetHBITMAP(Color(0, 0, 0, 0), &hbm) != Ok || hbm == NULL) {
        return;
    }

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HGDIOBJ hOld = SelectObject(hdcMem, hbm);

    POINT ptSrc = { 0, 0 };
    POINT ptDst = { 0, 0 };
    SIZE sz = { w, h };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };

    UpdateLayeredWindow(hwnd, hdcScreen, &ptDst, &sz, hdcMem, &ptSrc, 0, &bf, ULW_ALPHA);

    SelectObject(hdcMem, hOld);
    DeleteObject(hbm);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

/* ================= 桌面 Toast 弹窗绘制（按参考图一比一还原） ================= */

/* Toast 左侧图标缓存（预乘 BGRA，路径不变时复用，避免反复读盘解码） */
static wchar_t g_timg_path[MAX_PATH] = { 0 };
static unsigned char* g_timg_bgra = NULL;
static int g_timg_w = 0;
static int g_timg_h = 0;

struct ToastCard {
    HDC card_dc[2];
    HBITMAP card_bitmap[2];
    HDC frame_dc;
    HBITMAP frame_bitmap;
    DWORD* frame_pixels;
    DWORD progress_color;
    int card_w;
    int card_h;
    int win_w;
    int win_h;
    int close_x;
    int close_y;
    int close_size;
    REAL scale;
};

void toast_release_card(ToastCard* card) {
    if (!card) return;
    for (int i = 0; i < 2; ++i) {
        if (card->card_dc[i]) DeleteDC(card->card_dc[i]);
        if (card->card_bitmap[i]) DeleteObject(card->card_bitmap[i]);
    }
    if (card->frame_dc) DeleteDC(card->frame_dc);
    if (card->frame_bitmap) DeleteObject(card->frame_bitmap);
    free(card);
}

static void clear_toast_image(void) {
    if (g_timg_bgra) { free(g_timg_bgra); g_timg_bgra = NULL; }
    g_timg_path[0] = L'\0';
    g_timg_w = 0;
    g_timg_h = 0;
}

void toast_cache_clear(void) {
    clear_toast_image();
}

/* 圆角矩形路径（r 为圆角半径，内部自动转为 GDI+ AddArc 所需的直径 d = 2*r） */
static GraphicsPath* make_round_path(REAL x, REAL y, REAL w, REAL h, REAL r) {
    REAL d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    GraphicsPath* path = new GraphicsPath();
    if (d <= 0.5f) {
        path->AddRectangle(RectF(x, y, w, h));
        return path;
    }
    path->AddArc(x + w - d, y,         d, d, 270.0f, 90.0f);
    path->AddArc(x + w - d, y + h - d, d, d,   0.0f, 90.0f);
    path->AddArc(x,         y + h - d, d, d,  90.0f, 90.0f);
    path->AddArc(x,         y,         d, d, 180.0f, 90.0f);
    path->CloseFigure();
    return path;
}

/* Toast 左侧自定义图片（拉伸到图标槽位）；失败返回 false 由调用方画默认警告图标 */
static bool draw_toast_image(Graphics* g, const wchar_t* path, REAL x, REAL y, REAL side) {
    if (!path || path[0] == L'\0') return false;

    int side_i = (int)(side + 0.5f);
    if (side_i < 8) side_i = 8;

    if (wcscmp(g_timg_path, path) != 0 || !g_timg_bgra || g_timg_w != side_i || g_timg_h != side_i) {
        clear_toast_image();

        int iw = 0, ih = 0;
        unsigned char* px = img_load_file(path, &iw, &ih);
        if (!px || iw <= 0 || ih <= 0) { img_free(px); return false; }

        int dw = side_i, dh = side_i;
        unsigned char* scaled = img_scale_rgba(px, &iw, &ih, dw, dh);
        if (scaled == px) { dw = iw; dh = ih; }   /* 缩放失败回退原尺寸 */

        /* RGBA(直通) → 预乘 BGRA，供 GDI+ PixelFormat32bppPARGB 使用 */
        unsigned char* bgra = (unsigned char*)malloc((size_t)dw * dh * 4);
        if (!bgra) { img_free(scaled); return false; }
        for (int i = 0; i < dw * dh; i++) {
            int a = scaled[i * 4 + 3];
            bgra[i * 4 + 0] = (BYTE)(scaled[i * 4 + 2] * a / 255);
            bgra[i * 4 + 1] = (BYTE)(scaled[i * 4 + 1] * a / 255);
            bgra[i * 4 + 2] = (BYTE)(scaled[i * 4 + 0] * a / 255);
            bgra[i * 4 + 3] = (BYTE)a;
        }
        img_free(scaled);

        wcsncpy_s(g_timg_path, _countof(g_timg_path), path, _TRUNCATE);
        g_timg_bgra = bgra;
        g_timg_w = dw;
        g_timg_h = dh;
    }

    Bitmap ib(g_timg_w, g_timg_h, g_timg_w * 4, PixelFormat32bppPARGB, g_timg_bgra);
    if (ib.GetLastStatus() != Ok) return false;
    g->SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g->DrawImage(&ib, (INT)(x + 0.5f), (INT)(y + 0.5f), g_timg_w, g_timg_h);
    return true;
}

static void draw_warning_icon(Graphics* g, REAL cx, REAL cy) {
    const Color ink(255, 16, 15, 12);
    GraphicsPath outline;
    outline.AddBezier(cx - 1.8f, cy - 7.8f, cx - 1.0f, cy - 9.5f,
                      cx + 1.0f, cy - 9.5f, cx + 1.8f, cy - 7.8f);
    outline.AddLine(cx + 1.8f, cy - 7.8f, cx + 9.7f, cy + 6.5f);
    outline.AddBezier(cx + 9.7f, cy + 6.5f, cx + 10.6f, cy + 8.3f,
                      cx + 9.7f, cy + 9.0f, cx + 8.0f, cy + 9.0f);
    outline.AddLine(cx + 8.0f, cy + 9.0f, cx - 8.0f, cy + 9.0f);
    outline.AddBezier(cx - 8.0f, cy + 9.0f, cx - 9.7f, cy + 9.0f,
                      cx - 10.6f, cy + 8.3f, cx - 9.7f, cy + 6.5f);
    outline.CloseFigure();
    Pen pen(ink, 1.6f);
    pen.SetLineJoin(LineJoinRound);
    g->DrawPath(&pen, &outline);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g->DrawLine(&pen, cx, cy - 3.6f, cx, cy + 2.0f);
    SolidBrush dot(ink);
    g->FillEllipse(&dot, cx - 1.3f, cy + 4.0f, 2.6f, 2.6f);
}

/* 弹窗缩放系数：配置 70~150%，100 = 1080p 基准 */
static REAL toast_scale_of(const AppConfig* cfg) {
    int pct = cfg ? cfg->toast_scale : 100;
    if (pct < 70) pct = 70;
    if (pct > 150) pct = 150;
    return (REAL)pct / 100.0f;
}

bool toast_hit_close(const ToastCard* card, int cx, int cy) {
    if (!card) return false;
    Rect r(card->close_x, card->close_y, card->close_size, card->close_size);
    return r.Contains(cx, cy);
}

void toast_card_size(const ToastCard* card, int* win_w, int* win_h, int* card_w, int* card_h) {
    if (win_w) *win_w = card ? card->win_w : TOAST_WIN_W;
    if (win_h) *win_h = card ? card->win_h : TOAST_WIN_H;
    if (card_w) *card_w = card ? card->card_w : TOAST_W;
    if (card_h) *card_h = card ? card->card_h : TOAST_H;
}

void toast_expected_size(const AppConfig* cfg, int* card_w, int* card_h) {
    REAL s = toast_scale_of(cfg);
    if (card_w) *card_w = (int)((REAL)TOAST_W * s + 0.5f);
    if (card_h) *card_h = (int)((REAL)TOAST_H * s + 0.5f);
}

/* Windows 10 非分层窗口：直接按像素拷贝卡片，再补上进度条（无阴影留白可见，窗口已按圆角裁剪） */
void toast_paint(ToastCard* card, HDC dc, bool close_hover, float remaining) {
    if (!card || !dc) return;
    BitBlt(dc, 0, 0, card->win_w, card->win_h,
           card->card_dc[close_hover ? 1 : 0], 0, 0, SRCCOPY);
    if (remaining <= 0.0f) return;

    const REAL s = card->scale > 0.0f ? card->scale : 1.0f;
    const int inset = (int)(10.0f * s + 0.5f);
    const int left = TOAST_PAD_L + inset;
    const int width = card->card_w - inset * 2;
    const int filled = (int)(width * (remaining > 1.0f ? 1.0f : remaining) + 0.5f);
    const int top = TOAST_PAD_T + card->card_h - (int)(6.0f * s + 0.5f);
    const int bottom = TOAST_PAD_T + card->card_h - (int)(3.0f * s + 0.5f);
    if (filled <= 0 || bottom <= top) return;

    COLORREF c = RGB((card->progress_color >> 16) & 0xFF,
                     (card->progress_color >> 8) & 0xFF,
                     card->progress_color & 0xFF);
    RECT rc = { left, top, left + filled, bottom };
    HBRUSH br = CreateSolidBrush(c);
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

/*
 * 按参考图（HugoAura-Enhanced 警告卡片）风格还原并细化边框：
 *   - 卡片比例 360×78（1080p 基准），圆角半径 TOAST_RADIUS(12px * 缩放)
 *   - 边框改为 1.2px 半透主色描边 + 内侧 1px 柔和白色高光，替代原先粗重的 2px 实色金线
 *   - Win11 分层窗口：柔和多层环境投影（向下弥散在留白画布内，绝不硬截断，无发光光晕）
 *   - Win10 普通窗口（opaque=true）：不画投影、不透明底色，避免边缘预乘 alpha 发黑
 *   - 水平三栏全部垂直居中：[左侧圆角警告三角 ⚠️] + [深棕粗体标题 / 琥珀正文] + [右侧居中 × 按钮]
 */
static HBITMAP render_toast_card(const AppConfig* cfg,
                                const wchar_t* title, const wchar_t* body, bool close_hover,
                                bool opaque) {

    const REAL s = toast_scale_of(cfg);
    const int card_w = (int)((REAL)TOAST_W * s + 0.5f);
    const int card_h = (int)((REAL)TOAST_H * s + 0.5f);
    const int win_w = card_w + TOAST_PAD_L + TOAST_PAD_R;
    const int win_h = card_h + TOAST_PAD_T + TOAST_PAD_B;

    Bitmap bmp(win_w, win_h, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.SetSmoothingMode(SmoothingModeHighQuality);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(0, 0, 0, 0));

    const REAL px = (REAL)TOAST_PAD_L;
    const REAL py = (REAL)TOAST_PAD_T;
    const REAL pw = (REAL)card_w;
    const REAL ph = (REAL)card_h;
    const REAL rad = (REAL)TOAST_RADIUS * s;   /* 圆角随缩放同步，Win10 裁剪区域共用同一半径 */

    const COLORREF bg     = cfg->toast_bg_color;
    const COLORREF border = cfg->toast_accent_color;

    int lum = (GetRValue(bg) * 299 + GetGValue(bg) * 587 + GetBValue(bg) * 114) / 1000;
    bool light_bg = (lum > 128);

    if (opaque) {
        /* Win10 非分层窗口不画外投影（会被圆角区域裁掉），画布先铺不透明描边色：
           抗锯齿边缘像素的预乘 alpha 被 BitBlt 丢弃时会变暗，铺底色后边缘干净无黑边 */
        g.Clear(Color(255, GetRValue(border), GetGValue(border), GetBValue(border)));
    }
    else {
        /* 1. 多层高斯近似柔和投影（box-shadow: 0 4px 12px rgba(0,0,0,0.15)），完全落在 PAD 留白内 */
        static const struct { REAL dy; REAL expand; BYTE a; } layers[] = {
            { 5.5f, 5.0f,  7 },
            { 4.5f, 3.5f, 11 },
            { 3.5f, 2.0f, 15 },
            { 2.2f, 0.8f, 19 },
            { 1.0f, 0.0f, 16 },
        };
        for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
            REAL ex = layers[i].expand * s;
            REAL dy = layers[i].dy * s;
            GraphicsPath* sp = make_round_path(px - ex, py + dy - ex * 0.4f,
                                               pw + ex * 2.0f, ph + ex * 1.6f, rad + ex);
            SolidBrush sb(Color(layers[i].a, 0, 0, 0));
            g.FillPath(&sb, sp);
            delete sp;
        }
    }

    /* 2. 圆角卡片主体：底色 + 细腻细边框（1.2px 半透描边 + 1px 内侧高光），取代原先粗重的 2px 实色金线 */
    {
        GraphicsPath* fillPath = make_round_path(px, py, pw, ph, rad);
        SolidBrush fill(Color(255, GetRValue(bg), GetGValue(bg), GetBValue(bg)));
        g.FillPath(&fill, fillPath);
        delete fillPath;

        const REAL bw = (1.2f * s < 1.0f) ? 1.0f : 1.2f * s;
        const REAL inset = bw * 0.5f;   /* 描边外沿正好贴齐卡片边缘 */
        GraphicsPath* borderPath = make_round_path(px + inset, py + inset,
                                                   pw - inset * 2.0f, ph - inset * 2.0f,
                                                   rad - inset);
        Pen pen(Color(210, GetRValue(border), GetGValue(border), GetBValue(border)), bw);
        pen.SetLineJoin(LineJoinRound);
        g.DrawPath(&pen, borderPath);
        delete borderPath;

        /* 内侧 1px 高光：浅底用柔白提亮，深底用低透明白，形成细腻的双层边缘 */
        const REAL hi_inset = inset + bw + 0.35f * s;
        GraphicsPath* hiPath = make_round_path(px + hi_inset, py + hi_inset,
                                               pw - hi_inset * 2.0f, ph - hi_inset * 2.0f,
                                               rad - hi_inset);
        Pen hiPen(Color(light_bg ? 120 : 34, 255, 255, 255), 1.0f * s);
        g.DrawPath(&hiPen, hiPath);
        delete hiPath;
    }

    /* 3. 文字与按钮配色：精准还原参考图 #856404（标题）、#9D802C（正文）、#B59C54（关闭 ×） */
    Color titleCol = light_bg ? Color(255, 55, 43, 18) : Color(255, 255, 251, 236);
    Color bodyCol  = light_bg ? Color(255, 87, 70, 34) : Color(255, 236, 228, 205);
    Color closeCol = light_bg ? Color(255, 63, 47, 12) : Color(255, 255, 255, 247);

    /* 4. 左侧图标槽位：垂直居中（内边距/图标均随缩放） */
    const REAL side = 30.0f * s;
    REAL ix = px + 20.0f * s;
    REAL iy = py + (ph - side) * 0.5f;
    bool img_ok = draw_toast_image(&g, cfg->toast_image, ix, iy, side);
    if (!img_ok) draw_warning_icon(&g, ix + side * 0.5f, iy + side * 0.5f);

    /* 5. 中间标题 + 正文双行紧凑排版，整体在卡片高度内垂直居中 */
    FontFamily ff(L"Microsoft YaHei UI");
    FontFamily ffFallback(L"Microsoft YaHei");
    const FontFamily* useFF = ff.IsAvailable() ? &ff : &ffFallback;

    /* 右侧关闭按钮矩形（随缩放，供文字区与点击热区共用同一套公式） */
    const REAL close_size = 30.0f * s;
    const REAL close_x = px + pw - (30.0f + 14.0f) * s;
    const REAL close_y = py + ph * 0.5f - close_size * 0.5f;

    const REAL tx = ix + side + 10.0f * s;
    const REAL text_max_w = close_x - tx - 2.0f;

    bool has_title = (title && title[0] != L'\0');
    bool has_body  = (body && body[0] != L'\0');

    Font fTitle(useFF, 19.0f * s, FontStyleBold, UnitPixel);

    StringFormat fmtLine;
    fmtLine.SetAlignment(StringAlignmentNear);
    fmtLine.SetLineAlignment(StringAlignmentNear);
    fmtLine.SetFormatFlags(StringFormatFlagsNoWrap);
    fmtLine.SetTrimming(StringTrimmingEllipsisCharacter);

    /* 副文自适应字号：先按基准 15px 排版，若宽度超出可用区域则逐步缩小字号（最小约 9px 基准），
       让最多 15 个字（由调用方截断）始终完整显示，不再出现省略号 */
    REAL body_px = 15.0f * s;
    REAL body_w = 0.0f;
    if (has_body) {
        const REAL min_px = 9.0f * s;
        for (int i = 0; i < 14; ++i) {
            Font probe(useFF, body_px, FontStyleRegular, UnitPixel);
            RectF bb(0, 0, 0, 0);
            g.MeasureString(body, -1, &probe, RectF(0, 0, 4096.0f, 60.0f * s), &fmtLine, &bb);
            body_w = bb.Width;
            if (body_w <= text_max_w || body_px <= min_px) break;
            body_px *= 0.94f;
            if (body_px < min_px) body_px = min_px;
        }
    }
    Font fBody(useFF, body_px, FontStyleRegular, UnitPixel);

    /* 测量实际行高以实现真正的视觉垂直居中 */
    RectF bTitle(0, 0, 0, 0), bBody(0, 0, 0, 0);
    if (has_title) g.MeasureString(title, -1, &fTitle, RectF(0, 0, text_max_w, 40.0f), &fmtLine, &bTitle);
    if (has_body)  g.MeasureString(body,  -1, &fBody,  RectF(0, 0, 4096.0f * s, 60.0f * s), &fmtLine, &bBody);

    const REAL gap = (has_title && has_body) ? 4.0f * s : 0.0f;
    const REAL total_h = (has_title ? 26.0f * s : 0.0f) + gap + (has_body ? 22.0f * s : 0.0f);
    REAL cur_y = (REAL)(int)(py + (ph - total_h) * 0.5f - 1.0f);

    if (has_title) {
        SolidBrush b(titleCol);
        RectF layout(tx, cur_y, text_max_w, 28.0f * s);
        g.DrawString(title, -1, &fTitle, layout, &fmtLine, &b);
        cur_y += 26.0f * s + gap;
    }
    if (has_body) {
        SolidBrush b(bodyCol);
        /* 字号缩小后仍在 22px 行高内垂直居中，避免文字上飘 */
        REAL line_h = 22.0f * s;
        REAL body_y = cur_y;
        if (body_px < 15.0f * s && bBody.Height > 0.0f) {
            REAL off = (line_h - bBody.Height) * 0.5f;
            if (off > 0.0f) body_y += off;
        }
        RectF layout(tx, body_y, text_max_w, line_h);
        g.DrawString(body, -1, &fBody, layout, &fmtLine, &b);
    }

    /* 6. 右侧垂直居中的关闭按钮 ×（精确交叉线段绘制，比字体符号更干净锐利，悬停带微底纹） */
    {
        RectF close_rect(close_x, close_y, close_size, close_size);
        REAL cx_btn = close_rect.X + close_rect.Width * 0.5f;
        REAL cy_btn = close_rect.Y + close_rect.Height * 0.5f;
        if (close_hover) {
            SolidBrush hoverBg(light_bg ? Color(28, 133, 100, 4) : Color(36, 255, 255, 255));
            g.FillEllipse(&hoverBg, close_rect);
        }
        REAL arm = 5.2f * s;   /* × 总宽高约 10px（基准尺寸） */
        Pen xPen(closeCol, 2.0f * s);
        xPen.SetStartCap(LineCapRound);
        xPen.SetEndCap(LineCapRound);
        g.DrawLine(&xPen, cx_btn - arm, cy_btn - arm, cx_btn + arm, cy_btn + arm);
        g.DrawLine(&xPen, cx_btn + arm, cy_btn - arm, cx_btn - arm, cy_btn + arm);
    }

    HBITMAP hbm = NULL;
    bmp.GetHBITMAP(Color(0, 0, 0, 0), &hbm);
    return hbm;
}

ToastCard* toast_prepare_card(const AppConfig* cfg, const wchar_t* title, const wchar_t* body, bool opaque) {
    if (!g_osd_ready || !cfg) return NULL;
    ToastCard* card = (ToastCard*)calloc(1, sizeof(ToastCard));
    if (!card) return NULL;
    for (int i = 0; i < 2; ++i) {
        card->card_bitmap[i] = render_toast_card(cfg, title, body, i != 0, opaque);
        card->card_dc[i] = CreateCompatibleDC(NULL);
        if (!card->card_bitmap[i] || !card->card_dc[i] ||
            !SelectObject(card->card_dc[i], card->card_bitmap[i])) {
            toast_release_card(card);
            return NULL;
        }
    }
    REAL s = toast_scale_of(cfg);
    card->scale = s;
    card->card_w = (int)((REAL)TOAST_W * s + 0.5f);
    card->card_h = (int)((REAL)TOAST_H * s + 0.5f);
    card->win_w = card->card_w + TOAST_PAD_L + TOAST_PAD_R;
    card->win_h = card->card_h + TOAST_PAD_T + TOAST_PAD_B;
    card->close_size = (int)(30.0f * s + 0.5f);
    card->close_x = TOAST_PAD_L + card->card_w - (int)((30.0f + 14.0f) * s + 0.5f);
    card->close_y = TOAST_PAD_T + card->card_h / 2 - card->close_size / 2;

    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = card->win_w;
    bi.bmiHeader.biHeight = -card->win_h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    card->frame_bitmap = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS,
                                         (void**)&card->frame_pixels, NULL, 0);
    card->frame_dc = CreateCompatibleDC(NULL);
    if (!card->frame_bitmap || !card->frame_pixels || !card->frame_dc ||
        !SelectObject(card->frame_dc, card->frame_bitmap)) {
        toast_release_card(card);
        return NULL;
    }
    COLORREF accent = cfg->toast_accent_color;
    card->progress_color = 0xff000000u | ((DWORD)GetRValue(accent) << 16) |
                           ((DWORD)GetGValue(accent) << 8) | GetBValue(accent);
    return card;
}

void toast_present(ToastCard* card, HWND hwnd, int x, int y, unsigned char alpha, bool close_hover, float remaining) {
    if (!hwnd || !card) return;
    if (remaining < 0.0f) remaining = 0.0f;
    if (remaining > 1.0f) remaining = 1.0f;
    BitBlt(card->frame_dc, 0, 0, card->win_w, card->win_h,
           card->card_dc[close_hover ? 1 : 0], 0, 0, SRCCOPY);
    GdiFlush();
    const REAL s = card->scale > 0.0f ? card->scale : 1.0f;
    const int inset = (int)(10.0f * s + 0.5f);
    const int left = TOAST_PAD_L + inset;
    const int width = card->card_w - inset * 2;
    const int filled = (int)(width * remaining + 0.5f);
    const int bar_bottom = TOAST_PAD_T + card->card_h - (int)(3.0f * s + 0.5f);
    const int bar_top = TOAST_PAD_T + card->card_h - (int)(6.0f * s + 0.5f);
    for (int py = bar_top; py < bar_bottom; ++py) {
        for (int px = 0; px < filled; ++px) {
            card->frame_pixels[py * card->win_w + left + px] = card->progress_color;
        }
    }
    POINT src = { 0, 0 };
    POINT dst = { x, y };
    SIZE size = { card->win_w, card->win_h };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd, NULL, &dst, &size, card->frame_dc, &src, 0, &blend, ULW_ALPHA);
}
