/*
 * Native Direct2D + DirectWrite + WIC renderer for sMon on Windows.
 *
 * Mirrors the visual layout, typography, colors, sparklines, arc gauge,
 * progress bars, and glass cards of src/render.c without Cairo/Pango/GTK.
 *
 * NOTE: MinGW COM ABI rule — never call COM methods that return structs by
 * value (e.g. GetSize, GetPixelSize, GetPixelFormat). Pass explicit sizes.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "render_win.h"
#include "../platform.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define OUTER_PAD 10.0
#define CARD_GAP 8.0
#define CARD_RADIUS 11.0
#define CARD_PAD_X 12.0
#define CARD_PAD_Y 10.0
#define HEADER_H 22.0

typedef enum {
    ALIGN_LEFT = 0,
    ALIGN_CENTER,
    ALIGN_RIGHT
} TextAlign;

struct SmonWinRenderer {
    ID2D1Factory *d2d_factory;
    IDWriteFactory *dwrite_factory;
    IWICImagingFactory *wic_factory;
    IDWriteTypography *tnum_typography;
    ID2D1StrokeStyle *round_stroke;
};

template <typename T>
static void safe_release(T **ptr) {
    if (ptr && *ptr) {
        (*ptr)->Release();
        *ptr = NULL;
    }
}

static D2D1_COLOR_F to_d2d_color(SmonRGBA c, double alpha_scale) {
    D2D1_COLOR_F out;
    out.r = (FLOAT)c.r;
    out.g = (FLOAT)c.g;
    out.b = (FLOAT)c.b;
    out.a = (FLOAT)(c.a * alpha_scale);
    return out;
}

static D2D1_COLOR_F make_color(double r, double g, double b, double a) {
    D2D1_COLOR_F out;
    out.r = (FLOAT)r;
    out.g = (FLOAT)g;
    out.b = (FLOAT)b;
    out.a = (FLOAT)a;
    return out;
}

static D2D1_POINT_2F pt2f(double x, double y) {
    D2D1_POINT_2F p;
    p.x = (FLOAT)x;
    p.y = (FLOAT)y;
    return p;
}

static D2D1_RECT_F rectf(double x, double y, double w, double h) {
    D2D1_RECT_F r;
    r.left = (FLOAT)x;
    r.top = (FLOAT)y;
    r.right = (FLOAT)(x + w);
    r.bottom = (FLOAT)(y + h);
    return r;
}

static D2D1_ROUNDED_RECT rrect(double x, double y, double w, double h, double rad) {
    if (rad > w * 0.5) rad = w * 0.5;
    if (rad > h * 0.5) rad = h * 0.5;
    if (rad < 0.0) rad = 0.0;
    D2D1_ROUNDED_RECT rr;
    rr.rect = rectf(x, y, w, h);
    rr.radiusX = (FLOAT)rad;
    rr.radiusY = (FLOAT)rad;
    return rr;
}

static int utf8_to_wide(const char *src, wchar_t *dst, int dst_cap) {
    if (!src || !*src || !dst || dst_cap <= 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, dst_cap);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, src, -1, dst, dst_cap);
    }
    return n;
}

/* Public formatting and height calculation functions */

extern "C" void format_bytes_rate(double bps, char *out, unsigned long n) {
    if (bps < 0.0) bps = 0.0;
    if (bps < 1024.0) {
        snprintf(out, n, "%.0f B/s", bps);
    } else if (bps < 1024.0 * 1024.0) {
        double kb = bps / 1024.0;
        snprintf(out, n, kb >= 100.0 ? "%.0f KB/s" : "%.1f KB/s", kb);
    } else if (bps < 1024.0 * 1024.0 * 1024.0) {
        double mb = bps / (1024.0 * 1024.0);
        snprintf(out, n, mb >= 100.0 ? "%.0f MB/s" : "%.1f MB/s", mb);
    } else {
        double gb = bps / (1024.0 * 1024.0 * 1024.0);
        snprintf(out, n, "%.2f GB/s", gb);
    }
}

/* Format byte-per-second throughput as SI decimal bits-per-second (bps/Kbps/Mbps/Gbps) */
extern "C" void format_bits_rate(double bytes_per_sec, char *out, unsigned long n) {
    if (bytes_per_sec < 0.0) bytes_per_sec = 0.0;
    double bits = bytes_per_sec * 8.0;
    if (bits < 1000.0) {
        snprintf(out, n, "%.0f bps", bits);
    } else if (bits < 1000.0 * 1000.0) {
        double kb = bits / 1000.0;
        snprintf(out, n, kb >= 100.0 ? "%.0f Kbps" : "%.1f Kbps", kb);
    } else if (bits < 1000.0 * 1000.0 * 1000.0) {
        double mb = bits / (1000.0 * 1000.0);
        snprintf(out, n, mb >= 100.0 ? "%.0f Mbps" : "%.1f Mbps", mb);
    } else {
        double gb = bits / (1000.0 * 1000.0 * 1000.0);
        snprintf(out, n, "%.2f Gbps", gb);
    }
}

extern "C" void format_bytes_size(double bytes, char *out, unsigned long n) {
    if (bytes < 0.0) bytes = 0.0;
    const double kb = 1024.0;
    const double mb = kb * 1024.0;
    const double gb = mb * 1024.0;
    const double tb = gb * 1024.0;
    if (bytes < kb) {
        snprintf(out, n, "%.0f B", bytes);
    } else if (bytes < mb) {
        snprintf(out, n, "%.0f KB", bytes / kb);
    } else if (bytes < gb) {
        double v = bytes / mb;
        snprintf(out, n, v >= 100.0 ? "%.0f MB" : "%.1f MB", v);
    } else if (bytes < tb) {
        double v = bytes / gb;
        snprintf(out, n, v >= 100.0 ? "%.0f GB" : "%.1f GB", v);
    } else {
        snprintf(out, n, "%.2f TB", bytes / tb);
    }
}

static void format_uptime(double sec, char *out, size_t n) {
    unsigned long s = (sec > 0.0) ? (unsigned long)sec : 0;
    unsigned long days = s / 86400;
    unsigned long hrs = (s % 86400) / 3600;
    unsigned long mins = (s % 3600) / 60;
    if (days > 0) {
        snprintf(out, n, "up %lud %luh", days, hrs);
    } else if (hrs > 0) {
        snprintf(out, n, "up %luh %lum", hrs, mins);
    } else {
        snprintf(out, n, "up %lum", mins);
    }
}

static SmonRGBA threshold_color(double pct, SmonRGBA normal, const SmonTheme *t,
                                double warn_at, double crit_at) {
    if (pct >= crit_at) return t->crit_color;
    if (pct >= warn_at) return t->warn_color;
    return normal;
}

static int calc_cpu_rows(int num_cores) {
    if (num_cores <= 0) return 0;
    int cols = (num_cores <= 8) ? num_cores : 8;
    if (cols < 1) cols = 1;
    return (num_cores + cols - 1) / cols;
}

static double calc_cpu_card_h(const SmonMetrics *m) {
    int rows = calc_cpu_rows(m->num_cores);
    double cores_h = rows > 0 ? (double)rows * 17.0 + (double)(rows - 1) * 4.0 + 6.0 : 0.0;
    return CARD_PAD_Y * 2.0 + 20.0 + 44.0 + 6.0 + cores_h;
}

static bool gpu_has_bottom_stats(const SmonMetrics *m) {
    return m->gpu_temp_c > 0.0 ||
           m->gpu_clock_mhz > 0 ||
           m->gpu_power_w > 0.0 ||
           m->gpu_fan_pct >= 0;
}

static double calc_gpu_card_h(const SmonMetrics *m) {
    if (!m->gpu_available) {
        return CARD_PAD_Y * 2.0 + 18.0;
    }
    bool has_vram = m->gpu_vram_total_bytes > 0;
    bool has_bot = gpu_has_bottom_stats(m);
    double extra = 0.0;
    if (has_vram || has_bot) {
        extra += 5.0;
        if (has_vram) extra += 20.0;
        if (has_bot) extra += 16.0;
    }
    return CARD_PAD_Y * 2.0 + 20.0 + 40.0 + extra;
}

static void format_gpu_short_name(const char *full, char *out, size_t n) {
    static const char *const prefixes[] = {
        "NVIDIA GeForce ",
        "NVIDIA ",
        "AMD Radeon ",
        "AMD ",
        "Intel(R) "
    };
    const char *s = full ? full : "";
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t plen = strlen(prefixes[i]);
        if (smon_strncasecmp(s, prefixes[i], plen) == 0) {
            s += plen;
            break;
        }
    }
    snprintf(out, n, "%s", (*s != '\0') ? s : (full ? full : "GPU"));
}

static double calc_mem_card_h(void) {
    return CARD_PAD_Y * 2.0 + 20.0 + 58.0;
}

static double calc_swap_card_h(void) {
    return CARD_PAD_Y * 2.0 + 18.0 + 8.0 + 20.0 + 6.0;
}

static double calc_disk_card_h(const SmonMetrics *m, const SmonConfig *cfg) {
    int mounts = m->mount_count;
    if (mounts > cfg->max_mounts) mounts = cfg->max_mounts;
    double mounts_h = mounts > 0 ? (10.0 + (double)mounts * 18.0) : 0.0;
    return CARD_PAD_Y * 2.0 + 20.0 + 40.0 + mounts_h;
}

static double calc_net_card_h(void) {
    return CARD_PAD_Y * 2.0 + 20.0 + 40.0 + 18.0 + 4.0;
}

extern "C" int render_calc_height(const SmonMetrics *m, const SmonConfig *cfg) {
    double h = OUTER_PAD * 2.0 + HEADER_H;
    if (cfg->show_cpu) h += CARD_GAP + calc_cpu_card_h(m);
    if (cfg->show_gpu) h += CARD_GAP + calc_gpu_card_h(m);
    if (cfg->show_mem) h += CARD_GAP + calc_mem_card_h();
    if (cfg->show_swap) h += CARD_GAP + calc_swap_card_h();
    if (cfg->show_disk) h += CARD_GAP + calc_disk_card_h(m, cfg);
    if (cfg->show_net) h += CARD_GAP + calc_net_card_h();
    return (int)ceil(h);
}

/* Direct2D drawing primitives */

static void draw_glass_card(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                            double x, double y, double w, double h,
                            double rad, const SmonTheme *t, double opacity) {
    ID2D1SolidColorBrush *brush = NULL;
    if (FAILED(rt->CreateSolidColorBrush(make_color(0, 0, 0, 1), &brush))) return;

    /* 2-layer soft outer shadow */
    for (int i = 2; i >= 1; i--) {
        double spread = (double)i * 1.4;
        D2D1_ROUNDED_RECT sr = rrect(x - spread * 0.3, y + (double)i * 1.1,
                                     w + spread * 0.6, h + spread * 0.5, rad + spread * 0.5);
        brush->SetColor(to_d2d_color(t->shadow_color, opacity * (i == 2 ? 0.25 : 0.45)));
        rt->FillRoundedRectangle(&sr, brush);
    }

    /* Translucent card fill */
    D2D1_ROUNDED_RECT card_rr = rrect(x, y, w, h, rad);
    brush->SetColor(make_color(t->card_bg.r, t->card_bg.g, t->card_bg.b, opacity));
    rt->FillRoundedRectangle(&card_rr, brush);

    /* Subtle top-down glass sheen */
    D2D1_GRADIENT_STOP stops[2];
    stops[0].position = 0.0f;
    stops[0].color = to_d2d_color(t->card_highlight, 0.7);
    stops[1].position = 1.0f;
    stops[1].color = to_d2d_color(t->card_highlight, 0.0);

    ID2D1GradientStopCollection *gsc = NULL;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                                 D2D1_EXTEND_MODE_CLAMP, &gsc))) {
        D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lgp;
        lgp.startPoint = pt2f(x, y);
        lgp.endPoint = pt2f(x, y + h * 0.45);
        ID2D1LinearGradientBrush *lgb = NULL;
        if (SUCCEEDED(rt->CreateLinearGradientBrush(&lgp, NULL, gsc, &lgb))) {
            rt->FillRoundedRectangle(&card_rr, lgb);
            lgb->Release();
        }
        gsc->Release();
    }

    /* Crisp 1px border */
    brush->SetColor(to_d2d_color(t->card_border, 1.0));
    rt->DrawRoundedRectangle(&card_rr, brush, 1.0f, NULL);

    /* Delicate top inner highlight */
    ID2D1RoundedRectangleGeometry *clip_geom = NULL;
    if (SUCCEEDED(r->d2d_factory->CreateRoundedRectangleGeometry(
            rrect(x + 1.0, y + 1.0, w - 2.0, h - 2.0, rad - 1.0), &clip_geom))) {
        D2D1_LAYER_PARAMETERS lp;
        lp.contentBounds = rectf(x, y, w, h);
        lp.geometricMask = clip_geom;
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.maskTransform = D2D1::Matrix3x2F::Identity();
        lp.opacity = 1.0f;
        lp.opacityBrush = NULL;
        lp.layerOptions = D2D1_LAYER_OPTIONS_NONE;

        ID2D1Layer *layer = NULL;
        if (SUCCEEDED(rt->CreateLayer(NULL, &layer))) {
            rt->PushLayer(&lp, layer);
            brush->SetColor(to_d2d_color(t->card_highlight, 1.0));
            rt->DrawLine(pt2f(x + rad * 0.6, y + 1.0),
                         pt2f(x + w - rad * 0.6, y + 1.0), brush, 1.0f, NULL);
            rt->PopLayer();
            layer->Release();
        }
        clip_geom->Release();
    }

    brush->Release();
}

/* Parse "Sans [Bold] <pt>" and render crisp grayscale-AA DirectWrite text with tabular figures */
static void draw_dwrite_text(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                             double x, double y, double max_w,
                             const char *text, const char *font_str,
                             SmonRGBA color, TextAlign align) {
    if (!text || !*text) return;

    wchar_t wtext[512];
    int wlen = utf8_to_wide(text, wtext, (int)(sizeof(wtext) / sizeof(wtext[0])));
    if (wlen <= 1) return;
    wlen -= 1; /* exclude NUL */

    bool bold = (strstr(font_str, "Bold") != NULL);
    double pt = 8.5;
    const char *p = font_str + strlen(font_str);
    while (p > font_str && *(p - 1) != ' ') p--;
    double parsed = strtod(p, NULL);
    if (parsed > 0.0) pt = parsed;
    FLOAT dip_size = (FLOAT)(pt * (96.0 / 72.0));

    IDWriteTextFormat *fmt = NULL;
    if (FAILED(r->dwrite_factory->CreateTextFormat(
            L"Segoe UI",
            NULL,
            bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            dip_size,
            L"tr-TR",
            &fmt))) {
        return;
    }

    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    IDWriteInlineObject *ellipsis = NULL;
    if (max_w > 0.0) {
        if (align == ALIGN_RIGHT) fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        else if (align == ALIGN_CENTER) fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        else fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

        if (SUCCEEDED(r->dwrite_factory->CreateEllipsisTrimmingSign(fmt, &ellipsis))) {
            DWRITE_TRIMMING trim;
            trim.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            trim.delimiter = 0;
            trim.delimiterCount = 0;
            fmt->SetTrimming(&trim, ellipsis);
        }
    } else {
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    FLOAT layout_w = (max_w > 0.0) ? (FLOAT)max_w : 2048.0f;
    IDWriteTextLayout *layout = NULL;
    if (SUCCEEDED(r->dwrite_factory->CreateTextLayout(wtext, (UINT32)wlen, fmt,
                                                      layout_w, 128.0f, &layout))) {
        if (r->tnum_typography) {
            DWRITE_TEXT_RANGE range = {0, (UINT32)wlen};
            layout->SetTypography(r->tnum_typography, range);
        }

        double draw_x = x;
        if (max_w <= 0.0) {
            DWRITE_TEXT_METRICS tm;
            if (SUCCEEDED(layout->GetMetrics(&tm))) {
                if (align == ALIGN_RIGHT) draw_x = x - (double)tm.widthIncludingTrailingWhitespace;
                else if (align == ALIGN_CENTER) draw_x = x - (double)tm.widthIncludingTrailingWhitespace * 0.5;
            }
        }

        ID2D1SolidColorBrush *brush = NULL;
        if (SUCCEEDED(rt->CreateSolidColorBrush(to_d2d_color(color, 1.0), &brush))) {
            /* Match Pango's tight vertical placement */
            rt->DrawTextLayout(pt2f(draw_x, y - 1.5), layout, brush,
                               D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
            brush->Release();
        }
        layout->Release();
    }

    safe_release(&ellipsis);
    fmt->Release();
}

static double clamp_y(double val, double min_y, double max_y) {
    if (val < min_y) return min_y;
    if (val > max_y) return max_y;
    return val;
}

static void draw_sparkline(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                           double x, double y, double w, double h,
                           const RingBuf *buf, double max_val,
                           SmonRGBA stroke_color, double fill_alpha,
                           bool draw_grid, bool draw_dot, const SmonTheme *t) {
    ID2D1SolidColorBrush *brush = NULL;
    if (FAILED(rt->CreateSolidColorBrush(make_color(0, 0, 0, 1), &brush))) return;

    if (draw_grid) {
        D2D1_ROUNDED_RECT bg_rr = rrect(x, y, w, h, 5.0);
        brush->SetColor(to_d2d_color(t->track_bg, 0.35));
        rt->FillRoundedRectangle(&bg_rr, brush);

        brush->SetColor(to_d2d_color(t->grid_line, 1.0));
        for (int g = 1; g <= 3; g++) {
            double gy = y + h * ((double)g / 4.0);
            rt->DrawLine(pt2f(x + 2.0, gy), pt2f(x + w - 2.0, gy), brush, 0.75f, NULL);
        }
    }

    if (!buf || buf->count < 2 || max_val <= 0.0) {
        brush->SetColor(to_d2d_color(stroke_color, 0.35));
        rt->DrawLine(pt2f(x + 2.0, y + h - 2.0), pt2f(x + w - 2.0, y + h - 2.0),
                     brush, 1.25f, r->round_stroke);
        brush->Release();
        return;
    }

    const int n = buf->count;
    double px[SMON_HISTORY_LEN];
    double py[SMON_HISTORY_LEN];

    const double pad_top = 3.0;
    const double pad_bot = 2.0;
    const double usable_h = (h > pad_top + pad_bot + 2.0) ? (h - pad_top - pad_bot) : h;
    const double min_y = y + pad_top;
    const double max_y = y + h - pad_bot;

    double step_x = w / (double)(SMON_HISTORY_LEN - 1);
    int offset = SMON_HISTORY_LEN - n;

    for (int i = 0; i < n; i++) {
        double v = ring_get(buf, i);
        double frac = v / max_val;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        px[i] = x + (double)(offset + i) * step_x;
        py[i] = max_y - frac * usable_h;
    }

    /* Build stroke geometry (open Catmull-Rom cubic Bezier) and fill geometry (closed to baseline) */
    ID2D1PathGeometry *stroke_geom = NULL;
    ID2D1PathGeometry *fill_geom = NULL;
    r->d2d_factory->CreatePathGeometry(&stroke_geom);
    if (fill_alpha > 0.0) {
        r->d2d_factory->CreatePathGeometry(&fill_geom);
    }

    if (stroke_geom) {
        ID2D1GeometrySink *ssink = NULL;
        if (SUCCEEDED(stroke_geom->Open(&ssink))) {
            ssink->BeginFigure(pt2f(px[0], py[0]), D2D1_FIGURE_BEGIN_HOLLOW);
            for (int i = 0; i < n - 1; i++) {
                double p0x = (i > 0) ? px[i - 1] : px[i];
                double p0y = (i > 0) ? py[i - 1] : py[i];
                double p1x = px[i];
                double p1y = py[i];
                double p2x = px[i + 1];
                double p2y = py[i + 1];
                double p3x = (i + 2 < n) ? px[i + 2] : px[i + 1];
                double p3y = (i + 2 < n) ? py[i + 2] : py[i + 1];

                D2D1_BEZIER_SEGMENT seg;
                seg.point1 = pt2f(p1x + (p2x - p0x) / 6.0,
                                  clamp_y(p1y + (p2y - p0y) / 6.0, min_y, max_y));
                seg.point2 = pt2f(p2x - (p3x - p1x) / 6.0,
                                  clamp_y(p2y - (p3y - p1y) / 6.0, min_y, max_y));
                seg.point3 = pt2f(p2x, p2y);
                ssink->AddBezier(&seg);
            }
            ssink->EndFigure(D2D1_FIGURE_END_OPEN);
            ssink->Close();
            ssink->Release();
        }
    }

    if (fill_geom) {
        ID2D1GeometrySink *fsink = NULL;
        if (SUCCEEDED(fill_geom->Open(&fsink))) {
            fsink->BeginFigure(pt2f(px[0], py[0]), D2D1_FIGURE_BEGIN_FILLED);
            for (int i = 0; i < n - 1; i++) {
                double p0x = (i > 0) ? px[i - 1] : px[i];
                double p0y = (i > 0) ? py[i - 1] : py[i];
                double p1x = px[i];
                double p1y = py[i];
                double p2x = px[i + 1];
                double p2y = py[i + 1];
                double p3x = (i + 2 < n) ? px[i + 2] : px[i + 1];
                double p3y = (i + 2 < n) ? py[i + 2] : py[i + 1];

                D2D1_BEZIER_SEGMENT seg;
                seg.point1 = pt2f(p1x + (p2x - p0x) / 6.0,
                                  clamp_y(p1y + (p2y - p0y) / 6.0, min_y, max_y));
                seg.point2 = pt2f(p2x - (p3x - p1x) / 6.0,
                                  clamp_y(p2y - (p3y - p1y) / 6.0, min_y, max_y));
                seg.point3 = pt2f(p2x, p2y);
                fsink->AddBezier(&seg);
            }
            fsink->AddLine(pt2f(px[n - 1], y + h));
            fsink->AddLine(pt2f(px[0], y + h));
            fsink->EndFigure(D2D1_FIGURE_END_CLOSED);
            fsink->Close();
            fsink->Release();
        }
    }

    ID2D1RoundedRectangleGeometry *clip_geom = NULL;
    ID2D1Layer *layer = NULL;
    bool clipped = false;
    if (SUCCEEDED(r->d2d_factory->CreateRoundedRectangleGeometry(rrect(x, y, w, h, 5.0), &clip_geom)) &&
        SUCCEEDED(rt->CreateLayer(NULL, &layer))) {
        D2D1_LAYER_PARAMETERS lp;
        lp.contentBounds = rectf(x, y, w, h);
        lp.geometricMask = clip_geom;
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.maskTransform = D2D1::Matrix3x2F::Identity();
        lp.opacity = 1.0f;
        lp.opacityBrush = NULL;
        lp.layerOptions = D2D1_LAYER_OPTIONS_NONE;
        rt->PushLayer(&lp, layer);
        clipped = true;
    }

    if (fill_geom && fill_alpha > 0.0) {
        D2D1_GRADIENT_STOP stops[2];
        stops[0].position = 0.0f;
        stops[0].color = make_color(stroke_color.r, stroke_color.g, stroke_color.b, fill_alpha);
        stops[1].position = 1.0f;
        stops[1].color = make_color(stroke_color.r, stroke_color.g, stroke_color.b, 0.01);

        ID2D1GradientStopCollection *gsc = NULL;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                                     D2D1_EXTEND_MODE_CLAMP, &gsc))) {
            D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lgp;
            lgp.startPoint = pt2f(x, y);
            lgp.endPoint = pt2f(x, y + h);
            ID2D1LinearGradientBrush *lgb = NULL;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(&lgp, NULL, gsc, &lgb))) {
                rt->FillGeometry(fill_geom, lgb, NULL);
                lgb->Release();
            }
            gsc->Release();
        }
    }

    if (stroke_geom) {
        brush->SetColor(to_d2d_color(stroke_color, 0.95));
        rt->DrawGeometry(stroke_geom, brush, 1.75f, r->round_stroke);
    }

    if (draw_dot) {
        double ex = px[n - 1];
        double ey = py[n - 1];
        D2D1_ELLIPSE outer_e = { pt2f(ex, ey), 4.2f, 4.2f };
        D2D1_ELLIPSE inner_e = { pt2f(ex, ey), 2.1f, 2.1f };
        brush->SetColor(to_d2d_color(stroke_color, 0.28));
        rt->FillEllipse(&outer_e, brush);
        brush->SetColor(to_d2d_color(stroke_color, 1.0));
        rt->FillEllipse(&inner_e, brush);
    }

    if (clipped) {
        rt->PopLayer();
    }
    safe_release(&layer);
    safe_release(&clip_geom);
    safe_release(&fill_geom);
    safe_release(&stroke_geom);
    brush->Release();
}

static void draw_scale_pill(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                            double x, double y, const char *text,
                            const SmonTheme *t) {
    if (!text || !*text) return;

    wchar_t wtext[64];
    int wlen = utf8_to_wide(text, wtext, 64);
    if (wlen <= 1) return;
    wlen -= 1;

    IDWriteTextFormat *fmt = NULL;
    if (FAILED(r->dwrite_factory->CreateTextFormat(
            L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            (FLOAT)(6.5 * (96.0 / 72.0)), L"tr-TR", &fmt))) {
        return;
    }

    IDWriteTextLayout *layout = NULL;
    if (SUCCEEDED(r->dwrite_factory->CreateTextLayout(wtext, (UINT32)wlen, fmt,
                                                      256.0f, 32.0f, &layout))) {
        DWRITE_TEXT_METRICS tm;
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            double pw = (double)tm.widthIncludingTrailingWhitespace;
            double ph = (double)tm.height;

            ID2D1SolidColorBrush *brush = NULL;
            if (SUCCEEDED(rt->CreateSolidColorBrush(
                    make_color(t->card_bg.r, t->card_bg.g, t->card_bg.b, 0.72), &brush))) {
                D2D1_ROUNDED_RECT pill = rrect(x, y, pw + 8.0, ph + 1.0, 3.0);
                rt->FillRoundedRectangle(&pill, brush);

                brush->SetColor(to_d2d_color(t->text_muted, 0.95));
                rt->DrawTextLayout(pt2f(x + 4.0, y), layout, brush, D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
                brush->Release();
            }
        }
        layout->Release();
    }
    fmt->Release();
}

static void draw_progress_bar(ID2D1RenderTarget *rt,
                              double x, double y, double w, double h,
                              double frac, SmonRGBA color, const SmonTheme *t) {
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;

    double rad = h * 0.5;
    ID2D1SolidColorBrush *brush = NULL;
    if (FAILED(rt->CreateSolidColorBrush(to_d2d_color(t->track_bg, 1.0), &brush))) return;

    D2D1_ROUNDED_RECT track = rrect(x, y, w, h, rad);
    rt->FillRoundedRectangle(&track, brush);
    brush->Release();

    double fill_w = w * frac;
    if (fill_w > 1.5) {
        if (fill_w < h) fill_w = h;
        D2D1_ROUNDED_RECT fill_rr = rrect(x, y, fill_w, h, rad);

        D2D1_GRADIENT_STOP stops[2];
        stops[0].position = 0.0f;
        stops[0].color = make_color(color.r, color.g, color.b, 0.78);
        stops[1].position = 1.0f;
        stops[1].color = make_color(color.r, color.g, color.b, 1.0);

        ID2D1GradientStopCollection *gsc = NULL;
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                                     D2D1_EXTEND_MODE_CLAMP, &gsc))) {
            D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lgp;
            lgp.startPoint = pt2f(x, y);
            lgp.endPoint = pt2f(x + fill_w, y);
            ID2D1LinearGradientBrush *lgb = NULL;
            if (SUCCEEDED(rt->CreateLinearGradientBrush(&lgp, NULL, gsc, &lgb))) {
                rt->FillRoundedRectangle(&fill_rr, lgb);
                lgb->Release();
            }
            gsc->Release();
        }
    }
}

static void draw_single_arc(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                            ID2D1SolidColorBrush *brush,
                            double cx, double cy, double radius, double thickness,
                            double start_deg, double sweep_deg, SmonRGBA color) {
    if (sweep_deg <= 0.5) return;
    double a0 = start_deg * (M_PI / 180.0);
    double a1 = (start_deg + sweep_deg) * (M_PI / 180.0);

    D2D1_POINT_2F p0 = pt2f(cx + radius * cos(a0), cy + radius * sin(a0));
    D2D1_POINT_2F p1 = pt2f(cx + radius * cos(a1), cy + radius * sin(a1));

    ID2D1PathGeometry *geom = NULL;
    if (FAILED(r->d2d_factory->CreatePathGeometry(&geom))) return;

    ID2D1GeometrySink *sink = NULL;
    if (SUCCEEDED(geom->Open(&sink))) {
        sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
        D2D1_ARC_SEGMENT arc;
        arc.point = p1;
        arc.size.width = (FLOAT)radius;
        arc.size.height = (FLOAT)radius;
        arc.rotationAngle = 0.0f;
        arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
        arc.arcSize = (sweep_deg > 180.0) ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL;
        sink->AddArc(&arc);
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        sink->Release();

        brush->SetColor(to_d2d_color(color, 1.0));
        rt->DrawGeometry(geom, brush, (FLOAT)thickness, r->round_stroke);
    }
    geom->Release();
}

static void draw_arc_gauge(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                           double cx, double cy, double radius,
                           double thickness, double used_frac, double cache_frac,
                           SmonRGBA used_color, SmonRGBA cache_color,
                           const SmonTheme *t, const char *center_text) {
    if (used_frac < 0.0) used_frac = 0.0;
    if (used_frac > 1.0) used_frac = 1.0;
    if (cache_frac < 0.0) cache_frac = 0.0;
    if (used_frac + cache_frac > 1.0) cache_frac = 1.0 - used_frac;

    const double start_deg = 135.0;
    const double sweep_deg = 270.0;

    ID2D1SolidColorBrush *brush = NULL;
    if (SUCCEEDED(rt->CreateSolidColorBrush(make_color(0, 0, 0, 1), &brush))) {
        /* Track */
        draw_single_arc(r, rt, brush, cx, cy, radius, thickness,
                        start_deg, sweep_deg, t->track_bg);

        /* Cached arc stacked immediately after used arc */
        if (cache_frac > 0.01) {
            draw_single_arc(r, rt, brush, cx, cy, radius, thickness,
                            start_deg + sweep_deg * used_frac,
                            sweep_deg * cache_frac, cache_color);
        }

        /* Used arc */
        if (used_frac > 0.005) {
            draw_single_arc(r, rt, brush, cx, cy, radius, thickness,
                            start_deg, sweep_deg * used_frac, used_color);
        }

        brush->Release();
    }

    draw_dwrite_text(r, rt, cx, cy - 8.5, 0.0, center_text, "Sans Bold 10",
                     t->text_primary, ALIGN_CENTER);
}

/* Main widget layout renderer mirroring src/render.c */

static void render_widget_d2d(SmonWinRenderer *r, ID2D1RenderTarget *rt,
                              int width, int height,
                              const SmonMetrics *m, const SmonConfig *cfg,
                              const SmonTheme *theme) {
    (void)height;
    const double card_x = OUTER_PAD;
    const double card_w = (double)width - OUTER_PAD * 2.0;
    const double inner_w = card_w - CARD_PAD_X * 2.0;
    double cur_y = OUTER_PAD;

    ID2D1SolidColorBrush *brush = NULL;
    if (FAILED(rt->CreateSolidColorBrush(make_color(0, 0, 0, 1), &brush))) return;

    /* 1. Compact Header Strip */
    {
        D2D1_ROUNDED_RECT hdr_rr = rrect(card_x, cur_y, card_w, HEADER_H, 8.0);
        brush->SetColor(make_color(theme->card_bg.r, theme->card_bg.g, theme->card_bg.b,
                                   cfg->opacity * 0.72));
        rt->FillRoundedRectangle(&hdr_rr, brush);

        brush->SetColor(to_d2d_color(theme->card_border, 0.85));
        rt->DrawRoundedRectangle(&hdr_rr, brush, 1.0f, NULL);

        /* Live pulse indicator dot */
        D2D1_ELLIPSE glow_dot = { pt2f(card_x + 12.0, cur_y + HEADER_H * 0.5), 4.5f, 4.5f };
        D2D1_ELLIPSE core_dot = { pt2f(card_x + 12.0, cur_y + HEADER_H * 0.5), 2.3f, 2.3f };
        brush->SetColor(to_d2d_color(theme->net_down_color, 0.25));
        rt->FillEllipse(&glow_dot, brush);
        brush->SetColor(to_d2d_color(theme->net_down_color, 1.0));
        rt->FillEllipse(&core_dot, brush);

        draw_dwrite_text(r, rt, card_x + 21.0, cur_y + 4.0, 0.0, "sMon",
                         "Sans Bold 8.5", theme->text_primary, ALIGN_LEFT);

        char up_buf[32];
        format_uptime(m->uptime_sec, up_buf, sizeof(up_buf));
        char meta_buf[128];
        snprintf(meta_buf, sizeof(meta_buf), "%s · %s", m->hostname, up_buf);

        char flags[32] = "";
        if (cfg->locked) strcat(flags, " [L]");
        if (cfg->always_on_top) strcat(flags, " [T]");
        if (cfg->click_through) strcat(flags, " [P]");
        if (flags[0] != '\0') {
            strncat(meta_buf, flags, sizeof(meta_buf) - strlen(meta_buf) - 1);
        }

        draw_dwrite_text(r, rt, card_x + 60.0, cur_y + 4.5, card_w - 70.0, meta_buf,
                         "Sans 8", theme->text_muted, ALIGN_RIGHT);

        cur_y += HEADER_H;
    }

    /* 2. CPU Card */
    if (cfg->show_cpu) {
        cur_y += CARD_GAP;
        double ch = calc_cpu_card_h(m);
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "CPU", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        char sub[64] = "";
        if (m->cpu_freq_ghz > 0.0 && m->cpu_temp_c > 0.0) {
            snprintf(sub, sizeof(sub), "%.2f GHz · %.0f°C", m->cpu_freq_ghz, m->cpu_temp_c);
        } else if (m->cpu_freq_ghz > 0.0) {
            snprintf(sub, sizeof(sub), "%.2f GHz", m->cpu_freq_ghz);
        } else if (m->cpu_temp_c > 0.0) {
            snprintf(sub, sizeof(sub), "%.0f°C", m->cpu_temp_c);
        }
        if (sub[0]) {
            draw_dwrite_text(r, rt, ix + 34.0, iy + 0.5, inner_w - 92.0, sub,
                             "Sans 8", theme->text_muted, ALIGN_LEFT);
        }

        char pct_str[24];
        snprintf(pct_str, sizeof(pct_str), "%.1f%%", m->cpu_total_pct);
        SmonRGBA cpu_col = threshold_color(m->cpu_total_pct, theme->cpu_color, theme, 70.0, 90.0);
        draw_dwrite_text(r, rt, ix + inner_w, iy - 1.5, 0.0, pct_str,
                         "Sans Bold 11", cpu_col, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        draw_sparkline(r, rt, ix, plot_y, inner_w, 44.0, &m->cpu_hist, 100.0,
                       cpu_col, 0.30, true, true, theme);

        /* Per-core mini equalizer grid */
        if (m->num_cores > 0) {
            int cols = (m->num_cores <= 8) ? m->num_cores : 8;
            int rows = calc_cpu_rows(m->num_cores);
            double gap = 4.0;
            double cell_w = (inner_w - gap * (double)(cols - 1)) / (double)cols;
            double grid_y = plot_y + 44.0 + 6.0;

            for (int c = 0; c < m->num_cores; c++) {
                int row = c / cols;
                int col = c % cols;
                if (row >= rows) break;

                double cx = ix + (double)col * (cell_w + gap);
                double cy = grid_y + (double)row * 21.0;

                char clab[16];
                snprintf(clab, sizeof(clab), "C%d", c);
                draw_dwrite_text(r, rt, cx, cy, cell_w, clab, "Sans 7",
                                 theme->text_muted, ALIGN_CENTER);

                double cpct = m->cpu_core_pct[c];
                SmonRGBA ccol = threshold_color(cpct, theme->cpu_color, theme, 75.0, 92.0);
                draw_progress_bar(rt, cx, cy + 11.0, cell_w, 5.0, cpct / 100.0, ccol, theme);
            }
        }

        cur_y += ch;
    }

    /* 2b. GPU Card */
    if (cfg->show_gpu) {
        cur_y += CARD_GAP;
        double ch = calc_gpu_card_h(m);
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "GPU", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        if (!m->gpu_available) {
            draw_dwrite_text(r, rt, ix + inner_w, iy, 0.0, "N/A",
                             "Sans 8", theme->text_muted, ALIGN_RIGHT);
        } else {
            char short_name[96];
            format_gpu_short_name(m->gpu_name, short_name, sizeof(short_name));
            draw_dwrite_text(r, rt, ix + 34.0, iy + 0.5, inner_w - 88.0, short_name,
                             "Sans 7.5", theme->text_muted, ALIGN_LEFT);

            char util_str[24];
            double util_val = m->gpu_util_pct >= 0.0 ? m->gpu_util_pct : 0.0;
            if (m->gpu_util_pct >= 0.0) {
                snprintf(util_str, sizeof(util_str), "%.0f%%", m->gpu_util_pct);
            } else {
                snprintf(util_str, sizeof(util_str), "--");
            }
            SmonRGBA gpu_col = threshold_color(util_val, theme->gpu_color, theme, 75.0, 90.0);
            draw_dwrite_text(r, rt, ix + inner_w, iy - 1.5, 0.0, util_str,
                             "Sans Bold 11", gpu_col, ALIGN_RIGHT);

            double plot_y = iy + 20.0;
            draw_sparkline(r, rt, ix, plot_y, inner_w, 40.0, &m->gpu_hist, 100.0,
                           gpu_col, 0.28, true, true, theme);

            double row_y = plot_y + 45.0;
            if (m->gpu_vram_total_bytes > 0) {
                draw_dwrite_text(r, rt, ix, row_y + 1.0, 0.0, "VRAM",
                                 "Sans Bold 7.5", theme->text_secondary, ALIGN_LEFT);

                double bar_x = ix + 38.0;
                double bar_w = inner_w - 38.0 - 94.0;
                if (bar_w < 36.0) bar_w = 36.0;
                SmonRGBA vram_col = threshold_color(m->gpu_vram_pct, theme->gpu_vram_color,
                                                    theme, 80.0, 92.0);
                draw_progress_bar(rt, bar_x, row_y + 5.5, bar_w, 5.5,
                                  m->gpu_vram_pct / 100.0, vram_col, theme);

                double v_used_gb = (double)m->gpu_vram_used_bytes / (1024.0 * 1024.0 * 1024.0);
                double v_tot_gb = (double)m->gpu_vram_total_bytes / (1024.0 * 1024.0 * 1024.0);
                char vram_txt[48];
                snprintf(vram_txt, sizeof(vram_txt), "%.1f/%.1fG %.0f%%",
                         v_used_gb, v_tot_gb, m->gpu_vram_pct);
                draw_dwrite_text(r, rt, ix + inner_w, row_y + 1.0, 0.0, vram_txt,
                                 "Sans 7.5", theme->text_muted, ALIGN_RIGHT);
                row_y += 20.0;
            }

            if (gpu_has_bottom_stats(m)) {
                char left_stats[96] = "";
                size_t pos = 0;
                if (m->gpu_temp_c > 0.0) {
                    pos += (size_t)snprintf(left_stats + pos, sizeof(left_stats) - pos,
                                            "%.0f°C", m->gpu_temp_c);
                }
                if (m->gpu_clock_mhz > 0 && pos + 8 < sizeof(left_stats)) {
                    pos += (size_t)snprintf(left_stats + pos, sizeof(left_stats) - pos,
                                            "%s%d MHz", pos > 0 ? " · " : "", m->gpu_clock_mhz);
                }
                if (m->gpu_power_w > 0.0 && pos + 8 < sizeof(left_stats)) {
                    snprintf(left_stats + pos, sizeof(left_stats) - pos,
                             "%s%.0fW", pos > 0 ? " · " : "", m->gpu_power_w);
                }
                if (left_stats[0] != '\0') {
                    double max_left = (m->gpu_fan_pct >= 0) ? (inner_w - 64.0) : inner_w;
                    draw_dwrite_text(r, rt, ix, row_y + 1.0, max_left, left_stats,
                                     "Sans 7.5", theme->text_secondary, ALIGN_LEFT);
                }
                if (m->gpu_fan_pct >= 0) {
                    char fan_txt[24];
                    snprintf(fan_txt, sizeof(fan_txt), "Fan %d%%", m->gpu_fan_pct);
                    draw_dwrite_text(r, rt, ix + inner_w, row_y + 1.0, 0.0, fan_txt,
                                     "Sans 7.5", theme->text_muted, ALIGN_RIGHT);
                }
            }
        }

        cur_y += ch;
    }

    /* 3. Memory Card */
    if (cfg->show_mem) {
        cur_y += CARD_GAP;
        double ch = calc_mem_card_h();
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "MEMORY", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        double used_gib = (double)m->mem_used_kb / (1024.0 * 1024.0);
        double total_gib = (double)m->mem_total_kb / (1024.0 * 1024.0);
        char mem_top[48];
        snprintf(mem_top, sizeof(mem_top), "%.1f / %.1f GiB", used_gib, total_gib);
        draw_dwrite_text(r, rt, ix + inner_w, iy, 0.0, mem_top,
                         "Sans Bold 9", theme->text_primary, ALIGN_RIGHT);

        double body_y = iy + 20.0;
        double gauge_r = 23.0;
        double gauge_cx = ix + 27.0;
        double gauge_cy = body_y + 29.0;

        char pct_buf[16];
        snprintf(pct_buf, sizeof(pct_buf), "%.0f%%", m->mem_pct);
        double used_f = (m->mem_total_kb > 0)
                            ? ((double)m->mem_used_kb / (double)m->mem_total_kb)
                            : 0.0;
        double cache_f = (m->mem_total_kb > 0)
                             ? ((double)m->mem_cached_kb / (double)m->mem_total_kb)
                             : 0.0;
        SmonRGBA mem_col = threshold_color(m->mem_pct, theme->mem_color, theme, 75.0, 90.0);

        draw_arc_gauge(r, rt, gauge_cx, gauge_cy, gauge_r, 5.5, used_f, cache_f,
                       mem_col, theme->mem_cache_color, theme, pct_buf);

        double spark_x = ix + 64.0;
        double spark_w = inner_w - 64.0;
        draw_sparkline(r, rt, spark_x, body_y + 2.0, spark_w, 38.0, &m->mem_hist, 100.0,
                       mem_col, 0.28, true, true, theme);

        double cache_gib = (double)m->mem_cached_kb / (1024.0 * 1024.0);
        double avail_gib = (double)m->mem_avail_kb / (1024.0 * 1024.0);
        char mem_sub[64];
        snprintf(mem_sub, sizeof(mem_sub), "Cached %.1fG · Avail %.1fG", cache_gib, avail_gib);
        draw_dwrite_text(r, rt, spark_x, body_y + 43.0, spark_w, mem_sub,
                         "Sans 7.5", theme->text_muted, ALIGN_RIGHT);

        cur_y += ch;
    }

    /* 4. Swap Card */
    if (cfg->show_swap) {
        cur_y += CARD_GAP;
        double ch = calc_swap_card_h();
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "SWAP", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        char swap_top[64];
        if (m->swap_total_kb == 0) {
            snprintf(swap_top, sizeof(swap_top), "Off");
        } else {
            double su = (double)m->swap_used_kb / (1024.0 * 1024.0);
            double st = (double)m->swap_total_kb / (1024.0 * 1024.0);
            snprintf(swap_top, sizeof(swap_top), "%.1f / %.1f GiB  %.0f%%", su, st, m->swap_pct);
        }
        SmonRGBA sw_col = threshold_color(m->swap_pct, theme->swap_color, theme, 60.0, 85.0);
        draw_dwrite_text(r, rt, ix + inner_w, iy, 0.0, swap_top,
                         "Sans Bold 8.5", theme->text_primary, ALIGN_RIGHT);

        draw_progress_bar(rt, ix, iy + 18.0, inner_w, 6.0, m->swap_pct / 100.0, sw_col, theme);
        draw_sparkline(r, rt, ix, iy + 28.0, inner_w, 20.0, &m->swap_hist, 100.0,
                       sw_col, 0.24, false, false, theme);

        cur_y += ch;
    }

    /* 5. Disk Card (Live I/O + Mount Usage) */
    if (cfg->show_disk) {
        cur_y += CARD_GAP;
        double ch = calc_disk_card_h(m, cfg);
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "DISK", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        char r_str[24], w_str[24], r_lbl[32], w_lbl[32];
        format_bytes_rate(m->disk_read_bps, r_str, sizeof(r_str));
        format_bytes_rate(m->disk_write_bps, w_str, sizeof(w_str));
        snprintf(r_lbl, sizeof(r_lbl), "R %s", r_str);
        snprintf(w_lbl, sizeof(w_lbl), "W %s", w_str);

        draw_dwrite_text(r, rt, ix + inner_w, iy, 0.0, w_lbl,
                         "Sans Bold 8", theme->disk_write_color, ALIGN_RIGHT);
        draw_dwrite_text(r, rt, ix + inner_w - 84.0, iy, 0.0, r_lbl,
                         "Sans Bold 8", theme->disk_read_color, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        double d_max = ring_max(&m->disk_read_hist, 1024.0 * 1024.0);
        double w_max = ring_max(&m->disk_write_hist, 1024.0 * 1024.0);
        if (w_max > d_max) d_max = w_max;
        d_max *= 1.15;

        draw_sparkline(r, rt, ix, plot_y, inner_w, 40.0, &m->disk_read_hist, d_max,
                       theme->disk_read_color, 0.22, true, true, theme);
        draw_sparkline(r, rt, ix, plot_y, inner_w, 40.0, &m->disk_write_hist, d_max,
                       theme->disk_write_color, 0.16, false, true, theme);

        char scale_lbl[24];
        format_bytes_rate(d_max, scale_lbl, sizeof(scale_lbl));
        draw_scale_pill(r, rt, ix + 3.0, plot_y + 2.0, scale_lbl, theme);

        int mounts = m->mount_count;
        if (mounts > cfg->max_mounts) mounts = cfg->max_mounts;
        if (mounts > 0) {
            double div_y = plot_y + 45.0;
            brush->SetColor(to_d2d_color(theme->card_border, 0.9));
            rt->DrawLine(pt2f(ix, div_y), pt2f(ix + inner_w, div_y), brush, 1.0f, NULL);

            double my = div_y + 5.0;
            for (int i = 0; i < mounts; i++) {
                const SmonMount *mt = &m->mounts[i];
                draw_dwrite_text(r, rt, ix, my + 1.0, 62.0, mt->label,
                                 "Sans Bold 7.5", theme->text_secondary, ALIGN_LEFT);

                double bar_x = ix + 64.0;
                double bar_w = inner_w - 64.0 - 82.0;
                if (bar_w < 36.0) bar_w = 36.0;
                SmonRGBA mcol = threshold_color(mt->used_pct, theme->disk_read_color,
                                                theme, 80.0, 92.0);
                draw_progress_bar(rt, bar_x, my + 5.5, bar_w, 5.0,
                                  mt->used_pct / 100.0, mcol, theme);

                char m_txt[48];
                double used_gb = (double)mt->used_bytes / (1024.0 * 1024.0 * 1024.0);
                double total_gb = (double)mt->total_bytes / (1024.0 * 1024.0 * 1024.0);
                if (total_gb >= 1000.0) {
                    snprintf(m_txt, sizeof(m_txt), "%.1f/%.1fT %.0f%%",
                             used_gb / 1024.0, total_gb / 1024.0, mt->used_pct);
                } else {
                    snprintf(m_txt, sizeof(m_txt), "%.0f/%.0fG %.0f%%",
                             used_gb, total_gb, mt->used_pct);
                }
                draw_dwrite_text(r, rt, ix + inner_w, my + 1.0, 0.0, m_txt,
                                 "Sans 7.5", theme->text_muted, ALIGN_RIGHT);
                my += 18.0;
            }
        }

        cur_y += ch;
    }

    /* 6. Network Card */
    if (cfg->show_net) {
        cur_y += CARD_GAP;
        double ch = calc_net_card_h();
        draw_glass_card(r, rt, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_dwrite_text(r, rt, ix, iy, 0.0, "NET", "Sans Bold 8.5",
                         theme->text_secondary, ALIGN_LEFT);

        /* Interface badge */
        D2D1_ROUNDED_RECT badge = rrect(ix + 30.0, iy - 0.5, 62.0, 15.0, 4.0);
        brush->SetColor(to_d2d_color(theme->track_bg, 0.9));
        rt->FillRoundedRectangle(&badge, brush);
        draw_dwrite_text(r, rt, ix + 34.0, iy + 1.0, 54.0, m->net_iface,
                         "Sans 7.5", m->net_up ? theme->text_primary : theme->text_muted,
                         ALIGN_CENTER);

        char dn_str[24], up_str[24], dn_lbl[32], up_lbl[32];
        if (cfg->net_unit_bits) {
            format_bits_rate(m->net_down_bps, dn_str, sizeof(dn_str));
            format_bits_rate(m->net_up_bps, up_str, sizeof(up_str));
        } else {
            format_bytes_rate(m->net_down_bps, dn_str, sizeof(dn_str));
            format_bytes_rate(m->net_up_bps, up_str, sizeof(up_str));
        }
        snprintf(dn_lbl, sizeof(dn_lbl), "↓ %s", dn_str);
        snprintf(up_lbl, sizeof(up_lbl), "↑ %s", up_str);

        draw_dwrite_text(r, rt, ix + inner_w, iy, 0.0, up_lbl,
                         "Sans Bold 8", theme->net_up_color, ALIGN_RIGHT);
        draw_dwrite_text(r, rt, ix + inner_w - 84.0, iy, 0.0, dn_lbl,
                         "Sans Bold 8", theme->net_down_color, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        double n_max = ring_max(&m->net_down_hist, 64.0 * 1024.0);
        double u_max = ring_max(&m->net_up_hist, 64.0 * 1024.0);
        if (u_max > n_max) n_max = u_max;
        n_max *= 1.15;

        draw_sparkline(r, rt, ix, plot_y, inner_w, 40.0, &m->net_down_hist, n_max,
                       theme->net_down_color, 0.22, true, true, theme);
        draw_sparkline(r, rt, ix, plot_y, inner_w, 40.0, &m->net_up_hist, n_max,
                       theme->net_up_color, 0.16, false, true, theme);

        char scale_lbl[24];
        if (cfg->net_unit_bits) {
            format_bits_rate(n_max, scale_lbl, sizeof(scale_lbl));
        } else {
            format_bytes_rate(n_max, scale_lbl, sizeof(scale_lbl));
        }
        draw_scale_pill(r, rt, ix + 3.0, plot_y + 2.0, scale_lbl, theme);

        char srx[24], stx[24], sess_lbl[64];
        format_bytes_size((double)m->net_session_rx, srx, sizeof(srx));
        format_bytes_size((double)m->net_session_tx, stx, sizeof(stx));
        snprintf(sess_lbl, sizeof(sess_lbl), "↓ %s   ↑ %s", srx, stx);

        double bot_y = plot_y + 44.0;
        draw_dwrite_text(r, rt, ix, bot_y, 0.0, "Session", "Sans 7.5",
                         theme->text_muted, ALIGN_LEFT);
        draw_dwrite_text(r, rt, ix + inner_w, bot_y, 0.0, sess_lbl, "Sans 7.5",
                         theme->text_secondary, ALIGN_RIGHT);
    }

    brush->Release();
}

static ID2D1RenderTarget *create_wic_rt(SmonWinRenderer *r,
                                        int pixel_w, int pixel_h, float dpi_scale,
                                        IWICBitmap **out_bmp) {
    *out_bmp = NULL;
    if (FAILED(r->wic_factory->CreateBitmap((UINT)pixel_w, (UINT)pixel_h,
                                            GUID_WICPixelFormat32bppPBGRA,
                                            WICBitmapCacheOnLoad, out_bmp)) || !*out_bmp) {
        return NULL;
    }

    D2D1_RENDER_TARGET_PROPERTIES props;
    memset(&props, 0, sizeof(props));
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    props.dpiX = 96.0f * dpi_scale;
    props.dpiY = 96.0f * dpi_scale;
    props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    props.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

    ID2D1RenderTarget *rt = NULL;
    if (FAILED(r->d2d_factory->CreateWicBitmapRenderTarget(*out_bmp, &props, &rt))) {
        safe_release(out_bmp);
        return NULL;
    }

    rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    /* Grayscale text AA is required for crisp rendering on premultiplied alpha surfaces */
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    return rt;
}

/* Local copy of IID_IDWriteFactory to avoid missing symbol in older libuuid.a */
static const GUID SMON_IID_IDWriteFactory = {
    0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 }
};

extern "C" SmonWinRenderer *win_renderer_create(void) {
    SmonWinRenderer *r = (SmonWinRenderer *)calloc(1, sizeof(SmonWinRenderer));
    if (!r) return NULL;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                 IID_ID2D1Factory, (void **)&r->d2d_factory))) {
        win_renderer_destroy(r);
        return NULL;
    }

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   SMON_IID_IDWriteFactory, (IUnknown **)&r->dwrite_factory))) {
        win_renderer_destroy(r);
        return NULL;
    }

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, (void **)&r->wic_factory))) {
        win_renderer_destroy(r);
        return NULL;
    }

    if (SUCCEEDED(r->dwrite_factory->CreateTypography(&r->tnum_typography))) {
        DWRITE_FONT_FEATURE feat;
        feat.nameTag = DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES;
        feat.parameter = 1;
        r->tnum_typography->AddFontFeature(feat);
    }

    D2D1_STROKE_STYLE_PROPERTIES sp;
    memset(&sp, 0, sizeof(sp));
    sp.startCap = D2D1_CAP_STYLE_ROUND;
    sp.endCap = D2D1_CAP_STYLE_ROUND;
    sp.dashCap = D2D1_CAP_STYLE_ROUND;
    sp.lineJoin = D2D1_LINE_JOIN_ROUND;
    sp.miterLimit = 10.0f;
    sp.dashStyle = D2D1_DASH_STYLE_SOLID;
    sp.dashOffset = 0.0f;
    r->d2d_factory->CreateStrokeStyle(&sp, NULL, 0, &r->round_stroke);

    return r;
}

extern "C" void win_renderer_destroy(SmonWinRenderer *r) {
    if (!r) return;
    safe_release(&r->round_stroke);
    safe_release(&r->tnum_typography);
    safe_release(&r->wic_factory);
    safe_release(&r->dwrite_factory);
    safe_release(&r->d2d_factory);
    free(r);
}

extern "C" bool win_renderer_draw_to_dib(SmonWinRenderer *r,
                                         int width, int height, float dpi_scale,
                                         const SmonMetrics *m, const SmonConfig *cfg,
                                         const SmonTheme *theme,
                                         uint8_t *bgra_pixels, int stride) {
    if (!r || !bgra_pixels || width <= 0 || height <= 0 || dpi_scale <= 0.0f) return false;

    int pixel_w = (int)ceil((double)width * (double)dpi_scale);
    int pixel_h = (int)ceil((double)height * (double)dpi_scale);

    IWICBitmap *bmp = NULL;
    ID2D1RenderTarget *rt = create_wic_rt(r, pixel_w, pixel_h, dpi_scale, &bmp);
    if (!rt) return false;

    rt->BeginDraw();
    rt->Clear(make_color(0.0, 0.0, 0.0, 0.0));
    render_widget_d2d(r, rt, width, height, m, cfg, theme);
    HRESULT hr = rt->EndDraw();
    rt->Release();

    bool ok = false;
    if (SUCCEEDED(hr)) {
        WICRect rc = { 0, 0, pixel_w, pixel_h };
        ok = SUCCEEDED(bmp->CopyPixels(&rc, (UINT)stride, (UINT)(stride * pixel_h), bgra_pixels));
    }
    bmp->Release();
    return ok;
}

extern "C" bool win_renderer_save_preview_png(SmonWinRenderer *r,
                                              const SmonMetrics *m,
                                              const SmonConfig *cfg,
                                              const char *out_png_utf8) {
    if (!r || !m || !cfg || !out_png_utf8) return false;

    const int pad = 28;
    int widget_w = cfg->width;
    int widget_h = render_calc_height(m, cfg);
    int surf_w = widget_w + pad * 2;
    int surf_h = widget_h + pad * 2;

    IWICBitmap *bmp = NULL;
    ID2D1RenderTarget *rt = create_wic_rt(r, surf_w, surf_h, 1.0f, &bmp);
    if (!rt) return false;

    rt->BeginDraw();

    /* Subtle desktop wallpaper backdrop so glass translucency is visible */
    D2D1_GRADIENT_STOP bg_stops[3];
    bg_stops[0].position = 0.0f;
    bg_stops[1].position = 0.52f;
    bg_stops[2].position = 1.0f;
    if (cfg->theme_id == THEME_LIGHT) {
        bg_stops[0].color = make_color(0.72, 0.80, 0.90, 1.0);
        bg_stops[1].color = make_color(0.58, 0.70, 0.84, 1.0);
        bg_stops[2].color = make_color(0.65, 0.74, 0.85, 1.0);
    } else {
        bg_stops[0].color = make_color(0.05, 0.09, 0.16, 1.0);
        bg_stops[1].color = make_color(0.09, 0.14, 0.24, 1.0);
        bg_stops[2].color = make_color(0.04, 0.12, 0.18, 1.0);
    }

    ID2D1GradientStopCollection *gsc = NULL;
    if (SUCCEEDED(rt->CreateGradientStopCollection(bg_stops, 3, D2D1_GAMMA_2_2,
                                                 D2D1_EXTEND_MODE_CLAMP, &gsc))) {
        D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lgp;
        lgp.startPoint = pt2f(0.0, 0.0);
        lgp.endPoint = pt2f((double)surf_w, (double)surf_h);
        ID2D1LinearGradientBrush *lgb = NULL;
        if (SUCCEEDED(rt->CreateLinearGradientBrush(&lgp, NULL, gsc, &lgb))) {
            D2D1_RECT_F full = rectf(0.0, 0.0, (double)surf_w, (double)surf_h);
            rt->FillRectangle(&full, lgb);
            lgb->Release();
        }
        gsc->Release();
    }

    /* Accent ambient glow behind widget */
    D2D1_GRADIENT_STOP glow_stops[2];
    glow_stops[0].position = 0.0f;
    glow_stops[0].color = make_color(0.15, 0.45, 0.65, 0.30);
    glow_stops[1].position = 1.0f;
    glow_stops[1].color = make_color(0.0, 0.0, 0.0, 0.0);

    ID2D1GradientStopCollection *glow_gsc = NULL;
    if (SUCCEEDED(rt->CreateGradientStopCollection(glow_stops, 2, D2D1_GAMMA_2_2,
                                                 D2D1_EXTEND_MODE_CLAMP, &glow_gsc))) {
        D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES rgp;
        rgp.center = pt2f((double)surf_w * 0.7, (double)surf_h * 0.25);
        rgp.gradientOriginOffset = pt2f(0.0, 0.0);
        rgp.radiusX = (FLOAT)((double)surf_w * 0.85);
        rgp.radiusY = (FLOAT)((double)surf_w * 0.85);
        ID2D1RadialGradientBrush *rgb = NULL;
        if (SUCCEEDED(rt->CreateRadialGradientBrush(&rgp, NULL, glow_gsc, &rgb))) {
            D2D1_RECT_F full = rectf(0.0, 0.0, (double)surf_w, (double)surf_h);
            rt->FillRectangle(&full, rgb);
            rgb->Release();
        }
        glow_gsc->Release();
    }

    rt->SetTransform(D2D1::Matrix3x2F::Translation((FLOAT)pad, (FLOAT)pad));
    render_widget_d2d(r, rt, widget_w, widget_h, m, cfg, theme_get(cfg->theme_id));
    rt->SetTransform(D2D1::Matrix3x2F::Identity());

    HRESULT hr = rt->EndDraw();
    rt->Release();
    if (FAILED(hr)) {
        bmp->Release();
        return false;
    }

    wchar_t wpath[SMON_PATH_MAX];
    if (utf8_to_wide(out_png_utf8, wpath, SMON_PATH_MAX) <= 0) {
        bmp->Release();
        return false;
    }

    bool ok = false;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    if (SUCCEEDED(r->wic_factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(wpath, GENERIC_WRITE)) &&
        SUCCEEDED(r->wic_factory->CreateEncoder(GUID_ContainerFormatPng, NULL, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, NULL)) &&
        SUCCEEDED(frame->Initialize(NULL)) &&
        SUCCEEDED(frame->SetSize((UINT)surf_w, (UINT)surf_h))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WriteSource(bmp, NULL)) &&
            SUCCEEDED(frame->Commit()) &&
            SUCCEEDED(encoder->Commit())) {
            ok = true;
        }
    }

    safe_release(&frame);
    safe_release(&encoder);
    safe_release(&stream);
    bmp->Release();
    return ok;
}

extern "C" HICON win_renderer_create_tray_icon(SmonWinRenderer *r, int size) {
    if (!r || size <= 0) return NULL;
    const double s = (double)size / 32.0;

    IWICBitmap *bmp = NULL;
    ID2D1RenderTarget *rt = create_wic_rt(r, size, size, 1.0f, &bmp);
    if (!rt) return NULL;

    rt->BeginDraw();
    rt->Clear(make_color(0.0, 0.0, 0.0, 0.0));

    ID2D1SolidColorBrush *brush = NULL;
    if (SUCCEEDED(rt->CreateSolidColorBrush(make_color(0, 0, 0, 1), &brush))) {
        /* Rounded dark badge */
        D2D1_ROUNDED_RECT badge = rrect(2.0 * s, 2.0 * s, 28.0 * s, 28.0 * s, 7.0 * s);
        brush->SetColor(make_color(14.0 / 255.0, 18.0 / 255.0, 27.0 / 255.0, 0.96));
        rt->FillRoundedRectangle(&badge, brush);
        brush->SetColor(make_color(56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, 0.55));
        rt->DrawRoundedRectangle(&badge, brush, (FLOAT)(1.4 * s), NULL);

        /* Activity pulse waveform */
        ID2D1PathGeometry *geom = NULL;
        if (SUCCEEDED(r->d2d_factory->CreatePathGeometry(&geom))) {
            ID2D1GeometrySink *sink = NULL;
            if (SUCCEEDED(geom->Open(&sink))) {
                sink->BeginFigure(pt2f(6.0 * s, 17.5 * s), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLine(pt2f(10.5 * s, 17.5 * s));
                sink->AddLine(pt2f(13.5 * s, 9.5 * s));
                sink->AddLine(pt2f(17.5 * s, 22.5 * s));
                sink->AddLine(pt2f(21.0 * s, 13.5 * s));
                sink->AddLine(pt2f(26.0 * s, 17.5 * s));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                sink->Release();

                brush->SetColor(make_color(56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, 1.0));
                rt->DrawGeometry(geom, brush, (FLOAT)(2.2 * s), r->round_stroke);
            }
            geom->Release();
        }
        brush->Release();
    }

    HRESULT hr = rt->EndDraw();
    rt->Release();
    if (FAILED(hr)) {
        bmp->Release();
        return NULL;
    }

    /* Convert 32bpp PBGRA WIC bitmap to HICON via a 32-bit DIB section */
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size; /* top-down */
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void *bits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hbm_color = CreateDIBSection(hdc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, hdc);

    HICON hicon = NULL;
    if (hbm_color && bits) {
        WICRect rc = { 0, 0, size, size };
        UINT stride = (UINT)(size * 4);
        if (SUCCEEDED(bmp->CopyPixels(&rc, stride, stride * (UINT)size, (BYTE *)bits))) {
            HBITMAP hbm_mask = CreateBitmap(size, size, 1, 1, NULL);
            if (hbm_mask) {
                ICONINFO ii;
                memset(&ii, 0, sizeof(ii));
                ii.fIcon = TRUE;
                ii.hbmMask = hbm_mask;
                ii.hbmColor = hbm_color;
                hicon = CreateIconIndirect(&ii);
                DeleteObject(hbm_mask);
            }
        }
    }

    if (hbm_color) DeleteObject(hbm_color);
    bmp->Release();
    return hicon;
}
