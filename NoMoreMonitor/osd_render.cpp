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
 * 九宫格定位：把尺寸 bw×bh 放到 w×h 画布的 pos 位置，并应用像素微调。
 * pos: 0左上 1上 2右上 3左 4中 5右 6左下 7下 8右下
 * ox/oy: 像素微调；vshift: 额外向下偏移（日志行用）
 */
static void grid_place(int w, int h, REAL bw, REAL bh,
                       int pos, int ox, int oy, REAL vshift,
                       REAL* out_x, REAL* out_y) {
    if (pos < 0 || pos > 8) pos = 4;
    int hpos = pos % 3;   /* 0左 1中 2右 */
    int vpos = pos / 3;   /* 0上 1中 2下 */

    REAL x, y;
    if (hpos == 0)      x = (REAL)ox;
    else if (hpos == 1) x = ((REAL)w - bw) / 2.0f + (REAL)ox;
    else                x = (REAL)w - bw + (REAL)ox;

    if (vpos == 0)      y = (REAL)oy;
    else if (vpos == 1) y = ((REAL)h - bh) / 2.0f + (REAL)oy;
    else                y = (REAL)h - bh + (REAL)oy;

    y += vshift;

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

static void draw_text_at(Graphics* g, const wchar_t* text, int w, int h,
                         COLORREF color, int alpha, bool big,
                         int pos, int ox, int oy, int vshift,
                         int font_size, int letter_spacing) {
    if (!text || text[0] == L'\0') return;
    if (alpha <= 0) return;

    REAL size;
    if (big) {
        size = (font_size >= 16 && font_size <= 240) ? (REAL)font_size : 120.0f;
    }
    else {
        /* 日志行按主字号比例缩小，保持相对层次 */
        int log_size = font_size >= 16 ? (int)(font_size / 3) : 40;
        if (log_size < 16) log_size = 16;
        if (log_size > 72) log_size = 72;
        size = (REAL)log_size;
    }
    if (letter_spacing < -20) letter_spacing = -20;
    if (letter_spacing > 80) letter_spacing = 80;
    REAL spacing = (REAL)letter_spacing;

    FontFamily ff(L"Microsoft YaHei");
    Font font(&ff, size, FontStyleBold, UnitPixel);
    SolidBrush brush(Color((BYTE)alpha, GetRValue(color), GetGValue(color), GetBValue(color)));

    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);

    RectF layout(0.0f, 0.0f, (REAL)w, (REAL)h);
    RectF bounds;
    g->MeasureString(text, -1, &font, layout, &fmt, &bounds);
    REAL bw = bounds.Width + spacing * (REAL)(wcslen(text) > 0 ? wcslen(text) - 1 : 0);
    REAL bh = bounds.Height;
    if (bw <= 0.0f) bw = 1.0f;
    if (bh <= 0.0f) bh = 1.0f;

    REAL x, y;
    grid_place(w, h, bw, bh, pos, ox, oy, (REAL)vshift, &x, &y);

    if (spacing == 0.0f) {
        RectF dest(x, y, bw, bh);
        g->DrawString(text, -1, &font, dest, &fmt, &brush);
        return;
    }

    /* 有字距时逐字绘制 */
    REAL cx = x;
    for (const wchar_t* p = text; *p; ++p) {
        wchar_t ch[2] = { *p, L'\0' };
        g->DrawString(ch, 1, &font, PointF(cx, y), &brush);
        RectF cb;
        g->MeasureString(ch, 1, &font, layout, &fmt, &cb);
        cx += cb.Width + spacing;
    }
}

static bool draw_image_fit(Graphics* g, const wchar_t* path, int w, int h, int scale_percent, int alpha,
                           int pos, int ox, int oy) {
    if (!path || path[0] == L'\0') return false;
    if (scale_percent < 10) scale_percent = 10;
    if (scale_percent > 400) scale_percent = 400;
    if (alpha <= 0) return false;

    /* 路径/缩放变化才重新加载+缩放（淡出期间反复渲染时直接复用缓存） */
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

    /* 与文字共用九宫格 + 像素微调，叠盖时图和字落在同一位置 */
    REAL fx, fy;
    grid_place(w, h, (REAL)g_img_cache_w, (REAL)g_img_cache_h, pos, ox, oy, 0.0f, &fx, &fy);
    int dx = (int)(fx + 0.5f);
    int dy = (int)(fy + 0.5f);

    /* 已经缩放到目标尺寸，1:1 绘制，不再二次插值；按 alpha 整体淡入淡出 */
    Bitmap bmp(g_img_cache_w, g_img_cache_h, g_img_cache_w * 4, PixelFormat32bppPARGB, g_img_cache_bgra);
    if (bmp.GetLastStatus() != Ok) return false;
    g->SetInterpolationMode(InterpolationModeNearestNeighbor);

    if (alpha >= 255) {
        g->DrawImage(&bmp, dx, dy, g_img_cache_w, g_img_cache_h);
    }
    else {
        ColorMatrix cm = { 0 };
        cm.m[0][0] = 1.0f;
        cm.m[1][1] = 1.0f;
        cm.m[2][2] = 1.0f;
        cm.m[3][3] = (REAL)alpha / 255.0f;
        cm.m[4][4] = 1.0f;
        ImageAttributes ia;
        ia.SetColorMatrix(&cm, ColorMatrixFlagsDefault, ColorAdjustTypeBitmap);
        Rect dest(dx, dy, g_img_cache_w, g_img_cache_h);
        g->DrawImage(&bmp, dest, 0, 0, g_img_cache_w, g_img_cache_h, UnitPixel, &ia);
    }
    return true;
}

void osd_render(HWND hwnd, int state, const AppConfig* cfg, const wchar_t* log_text, float text_alpha) {
    if (!g_osd_ready || !hwnd || !cfg) return;

    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return;

    const wchar_t* state_text = NULL;
    COLORREF state_color = RGB(255, 255, 255);
    const wchar_t* image_path = NULL;

    switch (state) {
    case status_start:
        state_text = cfg->start_text;
        state_color = cfg->start_color;
        image_path = cfg->start_image;
        break;
    case status_watching:
        state_text = cfg->watching_text;
        state_color = cfg->watching_color;
        image_path = cfg->watching_image;
        break;
    case status_stop:
        state_text = cfg->stop_text;
        state_color = cfg->stop_color;
        image_path = cfg->stop_image;
        break;
    default:
        break;
    }

    Bitmap bmp(w, h, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(0, 0, 0, 0));

    int alpha = (int)(text_alpha * 255.0f + 0.5f);
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;

    bool has_image = false;
    if (cfg->show_image && alpha > 0) {
        has_image = draw_image_fit(&g, image_path, w, h, cfg->image_scale, alpha,
                                   cfg->text_position, cfg->text_offset_x, cfg->text_offset_y);
    }

    bool draw_text = !(has_image && cfg->image_replace);
    if (draw_text && state_text && state_text[0] != L'\0' && state != status_waiting) {
        draw_text_at(&g, state_text, w, h, state_color, alpha, true,
                     cfg->text_position, cfg->text_offset_x, cfg->text_offset_y, 0,
                     cfg->text_font_size, cfg->letter_spacing);
    }

    if (log_text && log_text[0] != L'\0') {
        draw_text_at(&g, log_text, w, h, cfg->log_color, 255, false,
                     cfg->text_position, cfg->text_offset_x, cfg->text_offset_y, 250,
                     cfg->text_font_size, cfg->letter_spacing);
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

static const Rect toast_close_rect(TOAST_PAD_L + TOAST_W - 25 - 14,
                                   TOAST_PAD_T + TOAST_H / 2 - 14, 28, 28);

bool toast_hit_close(int cx, int cy) {
    return toast_close_rect.Contains(cx, cy);
}

/*
 * 按参考图（HugoAura-Enhanced 警告卡片）一比一像素级还原：
 *   - 卡片比例 327×70，圆角半径 9px，边缘 2px 明亮金黄实线（#FFC107）
 *   - 柔和多层环境投影（向下弥散在留白画布内，绝不硬截断，无发光光晕）
 *   - 水平三栏全部垂直居中：[左侧圆角警告三角 ⚠️] + [深棕粗体标题 / 琥珀正文] + [右侧居中 × 按钮]
 */
static HBITMAP render_toast_card(const AppConfig* cfg,
                                const wchar_t* title, const wchar_t* body, bool close_hover) {

    Bitmap bmp(TOAST_WIN_W, TOAST_WIN_H, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.SetSmoothingMode(SmoothingModeHighQuality);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(0, 0, 0, 0));

    const REAL px = (REAL)TOAST_PAD_L;
    const REAL py = (REAL)TOAST_PAD_T;
    const REAL pw = (REAL)TOAST_W;
    const REAL ph = (REAL)TOAST_H;
    const REAL rad = 9.0f;   /* 真实圆角半径 9px（对应参考图 140px 高下的 18px 直径） */

    const COLORREF bg     = cfg->toast_bg_color;
    const COLORREF border = cfg->toast_accent_color;

    /* 1. 多层高斯近似柔和投影（box-shadow: 0 4px 12px rgba(0,0,0,0.15)），完全落在 PAD 留白内 */
    {
        static const struct { REAL dy; REAL expand; BYTE a; } layers[] = {
            { 5.5f, 5.0f,  7 },
            { 4.5f, 3.5f, 11 },
            { 3.5f, 2.0f, 15 },
            { 2.2f, 0.8f, 19 },
            { 1.0f, 0.0f, 16 },
        };
        for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
            REAL ex = layers[i].expand;
            GraphicsPath* sp = make_round_path(px - ex, py + layers[i].dy - ex * 0.4f,
                                               pw + ex * 2.0f, ph + ex * 1.6f, rad + ex);
            SolidBrush sb(Color(layers[i].a, 0, 0, 0));
            g.FillPath(&sb, sp);
            delete sp;
        }
    }

    /* 2. 圆角卡片主体：淡暖黄底（#FFF3CD）+ 2px 金黄内缩边框（#FFC107） */
    {
        GraphicsPath* fillPath = make_round_path(px, py, pw, ph, rad);
        SolidBrush fill(Color(255, GetRValue(bg), GetGValue(bg), GetBValue(bg)));
        g.FillPath(&fill, fillPath);
        delete fillPath;

        const REAL bw = 2.0f;
        GraphicsPath* borderPath = make_round_path(px + bw * 0.5f, py + bw * 0.5f,
                                                   pw - bw, ph - bw, rad - bw * 0.5f);
        Pen pen(Color(255, GetRValue(border), GetGValue(border), GetBValue(border)), bw);
        g.DrawPath(&pen, borderPath);
        delete borderPath;
    }

    /* 3. 文字与按钮配色：精准还原参考图 #856404（标题）、#9D802C（正文）、#B59C54（关闭 ×） */
    int lum = (GetRValue(bg) * 299 + GetGValue(bg) * 587 + GetBValue(bg) * 114) / 1000;
    bool light_bg = (lum > 128);
    Color titleCol = light_bg ? Color(255, 55, 43, 18) : Color(255, 255, 251, 236);
    Color bodyCol  = light_bg ? Color(255, 87, 70, 34) : Color(255, 236, 228, 205);
    Color closeCol = light_bg ? Color(255, 63, 47, 12) : Color(255, 255, 255, 247);

    /* 4. 左侧图标槽位：垂直居中（参考图左内边距 20px，图标 26px） */
    const REAL side = 26.0f;
    REAL ix = px + 18.0f;
    REAL iy = py + (ph - side) * 0.5f;
    bool img_ok = draw_toast_image(&g, cfg->toast_image, ix, iy, side);
    if (!img_ok) draw_warning_icon(&g, ix + side * 0.5f, iy + side * 0.5f);

    /* 5. 中间标题 + 正文双行紧凑排版，整体在卡片高度内垂直居中 */
    FontFamily ff(L"Microsoft YaHei UI");
    FontFamily ffFallback(L"Microsoft YaHei");
    const FontFamily* useFF = ff.IsAvailable() ? &ff : &ffFallback;

    const REAL tx = ix + side + 9.0f;
    const REAL text_max_w = toast_close_rect.X - tx - 2.0f;

    bool has_title = (title && title[0] != L'\0');
    bool has_body  = (body && body[0] != L'\0');

    Font fTitle(useFF, 17.0f, FontStyleBold, UnitPixel);
    Font fBody(useFF, 14.0f, FontStyleRegular, UnitPixel);

    StringFormat fmtLine;
    fmtLine.SetAlignment(StringAlignmentNear);
    fmtLine.SetLineAlignment(StringAlignmentNear);
    fmtLine.SetFormatFlags(StringFormatFlagsNoWrap);
    fmtLine.SetTrimming(StringTrimmingEllipsisCharacter);

    /* 测量实际行高以实现真正的视觉垂直居中 */
    RectF bTitle(0, 0, 0, 0), bBody(0, 0, 0, 0);
    if (has_title) g.MeasureString(title, -1, &fTitle, RectF(0, 0, text_max_w, 40.0f), &fmtLine, &bTitle);
    if (has_body)  g.MeasureString(body,  -1, &fBody,  RectF(0, 0, text_max_w, 40.0f), &fmtLine, &bBody);

    const REAL gap = (has_title && has_body) ? 3.0f : 0.0f;
    const REAL total_h = (has_title ? 24.0f : 0.0f) + gap + (has_body ? 20.0f : 0.0f);
    REAL cur_y = (REAL)(int)(py + (ph - total_h) * 0.5f - 1.0f);

    if (has_title) {
        SolidBrush b(titleCol);
        RectF layout(tx, cur_y, text_max_w, 26.0f);
        g.DrawString(title, -1, &fTitle, layout, &fmtLine, &b);
        cur_y += 24.0f + gap;
    }
    if (has_body) {
        SolidBrush b(bodyCol);
        RectF layout(tx, cur_y, text_max_w, 20.0f);
        g.DrawString(body, -1, &fBody, layout, &fmtLine, &b);
    }

    /* 6. 右侧垂直居中的关闭按钮 ×（精确交叉线段绘制，比字体符号更干净锐利，悬停带微底纹） */
    {
        REAL cx_btn = toast_close_rect.X + toast_close_rect.Width * 0.5f;
        REAL cy_btn = toast_close_rect.Y + toast_close_rect.Height * 0.5f;
        if (close_hover) {
            SolidBrush hoverBg(light_bg ? Color(28, 133, 100, 4) : Color(36, 255, 255, 255));
            g.FillEllipse(&hoverBg, toast_close_rect);
        }
        REAL arm = 4.5f;   /* × 总宽高 9px，等比对应参考图 140px 高下的 17px */
        Pen xPen(closeCol, 1.8f);
        xPen.SetStartCap(LineCapRound);
        xPen.SetEndCap(LineCapRound);
        g.DrawLine(&xPen, cx_btn - arm, cy_btn - arm, cx_btn + arm, cy_btn + arm);
        g.DrawLine(&xPen, cx_btn + arm, cy_btn - arm, cx_btn - arm, cy_btn + arm);
    }

    HBITMAP hbm = NULL;
    bmp.GetHBITMAP(Color(0, 0, 0, 0), &hbm);
    return hbm;
}

ToastCard* toast_prepare_card(const AppConfig* cfg, const wchar_t* title, const wchar_t* body) {
    if (!g_osd_ready || !cfg) return NULL;
    ToastCard* card = (ToastCard*)calloc(1, sizeof(ToastCard));
    if (!card) return NULL;
    for (int i = 0; i < 2; ++i) {
        card->card_bitmap[i] = render_toast_card(cfg, title, body, i != 0);
        card->card_dc[i] = CreateCompatibleDC(NULL);
        if (!card->card_bitmap[i] || !card->card_dc[i] ||
            !SelectObject(card->card_dc[i], card->card_bitmap[i])) {
            toast_release_card(card);
            return NULL;
        }
    }
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = TOAST_WIN_W;
    bi.bmiHeader.biHeight = -TOAST_WIN_H;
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
    BitBlt(card->frame_dc, 0, 0, TOAST_WIN_W, TOAST_WIN_H,
           card->card_dc[close_hover ? 1 : 0], 0, 0, SRCCOPY);
    GdiFlush();
    const int left = TOAST_PAD_L + 10;
    const int width = TOAST_W - 20;
    const int filled = (int)(width * remaining + 0.5f);
    for (int py = TOAST_PAD_T + TOAST_H - 6; py < TOAST_PAD_T + TOAST_H - 3; ++py) {
        for (int px = 0; px < filled; ++px) {
            card->frame_pixels[py * TOAST_WIN_W + left + px] = card->progress_color;
        }
    }
    POINT src = { 0, 0 };
    POINT dst = { x, y };
    SIZE size = { TOAST_WIN_W, TOAST_WIN_H };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd, NULL, &dst, &size, card->frame_dc, &src, 0, &blend, ULW_ALPHA);
}
