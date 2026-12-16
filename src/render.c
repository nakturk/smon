#include "render.h"

#include <math.h>
#include <pango/pangocairo.h>
#include <stdio.h>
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

void format_bytes_rate(double bps, char *out, unsigned long n) {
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
void format_bits_rate(double bytes_per_sec, char *out, unsigned long n) {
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

void format_bytes_size(double bytes, char *out, unsigned long n) {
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

static void set_rgba(cairo_t *cr, SmonRGBA c, double alpha_scale) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a * alpha_scale);
}

static SmonRGBA threshold_color(double pct, SmonRGBA normal, const SmonTheme *t,
                                double warn_at, double crit_at) {
    if (pct >= crit_at) return t->crit_color;
    if (pct >= warn_at) return t->warn_color;
    return normal;
}

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    if (r < 0.0) r = 0.0;

    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2.0, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3.0 * M_PI / 2.0);
    cairo_close_path(cr);
}

static void draw_glass_card(cairo_t *cr, double x, double y, double w, double h,
                            double r, const SmonTheme *t, double opacity) {
    /* Soft outer shadow */
    for (int i = 2; i >= 1; i--) {
        double spread = (double)i * 1.4;
        draw_rounded_rect(cr, x - spread * 0.3, y + (double)i * 1.1,
                          w + spread * 0.6, h + spread * 0.5, r + spread * 0.5);
        set_rgba(cr, t->shadow_color, opacity * (i == 2 ? 0.25 : 0.45));
        cairo_fill(cr);
    }

    /* Translucent card fill */
    draw_rounded_rect(cr, x, y, w, h, r);
    cairo_set_source_rgba(cr, t->card_bg.r, t->card_bg.g, t->card_bg.b, opacity);
    cairo_fill_preserve(cr);

    /* Subtle top-down glass sheen */
    cairo_pattern_t *sheen = cairo_pattern_create_linear(x, y, x, y + h * 0.45);
    cairo_pattern_add_color_stop_rgba(sheen, 0.0, t->card_highlight.r, t->card_highlight.g,
                                      t->card_highlight.b, t->card_highlight.a * 0.7);
    cairo_pattern_add_color_stop_rgba(sheen, 1.0, t->card_highlight.r, t->card_highlight.g,
                                      t->card_highlight.b, 0.0);
    cairo_set_source(cr, sheen);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(sheen);

    /* Crisp 1px border */
    set_rgba(cr, t->card_border, 1.0);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Delicate top inner highlight */
    cairo_save(cr);
    draw_rounded_rect(cr, x + 1.0, y + 1.0, w - 2.0, h - 2.0, r - 1.0);
    cairo_clip(cr);
    cairo_move_to(cr, x + r * 0.6, y + 1.0);
    cairo_line_to(cr, x + w - r * 0.6, y + 1.0);
    set_rgba(cr, t->card_highlight, 1.0);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void draw_pango_text(cairo_t *cr, double x, double y, double max_w,
                            const char *text, const char *font_str,
                            SmonRGBA color, TextAlign align) {
    if (!text || !*text) return;

    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string(font_str);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text, -1);

    PangoAttrList *attrs = pango_attr_list_new();
    PangoAttribute *tnum = pango_attr_font_features_new("tnum=1");
    pango_attr_list_insert(attrs, tnum);
    pango_layout_set_attributes(layout, attrs);
    pango_attr_list_unref(attrs);

    if (max_w > 0.0) {
        pango_layout_set_width(layout, (int)(max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }

    if (align == ALIGN_RIGHT) {
        pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
    } else if (align == ALIGN_CENTER) {
        pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    } else {
        pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    }

    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);

    double draw_x = x;
    if (max_w <= 0.0) {
        if (align == ALIGN_RIGHT) draw_x = x - (double)pw;
        else if (align == ALIGN_CENTER) draw_x = x - (double)pw * 0.5;
    }

    cairo_save(cr);
    set_rgba(cr, color, 1.0);
    cairo_move_to(cr, draw_x, y);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);

    pango_font_description_free(desc);
    g_object_unref(layout);
}

static double clamp_y(double val, double min_y, double max_y) {
    if (val < min_y) return min_y;
    if (val > max_y) return max_y;
    return val;
}

static void draw_sparkline(cairo_t *cr, double x, double y, double w, double h,
                           const RingBuf *buf, double max_val,
                           SmonRGBA stroke_color, double fill_alpha,
                           bool draw_grid, bool draw_dot, const SmonTheme *t) {
    /* Optional subtle plot backdrop + horizontal grid lines */
    if (draw_grid) {
        draw_rounded_rect(cr, x, y, w, h, 5.0);
        set_rgba(cr, t->track_bg, 0.35);
        cairo_fill(cr);

        cairo_save(cr);
        cairo_set_line_width(cr, 0.75);
        set_rgba(cr, t->grid_line, 1.0);
        for (int g = 1; g <= 3; g++) {
            double gy = y + h * ((double)g / 4.0);
            cairo_move_to(cr, x + 2.0, gy);
            cairo_line_to(cr, x + w - 2.0, gy);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    if (!buf || buf->count < 2 || max_val <= 0.0) {
        /* Flat baseline when waiting for second sample */
        cairo_save(cr);
        cairo_move_to(cr, x + 2.0, y + h - 2.0);
        cairo_line_to(cr, x + w - 2.0, y + h - 2.0);
        set_rgba(cr, stroke_color, 0.35);
        cairo_set_line_width(cr, 1.25);
        cairo_stroke(cr);
        cairo_restore(cr);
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

    cairo_save(cr);
    draw_rounded_rect(cr, x, y, w, h, 5.0);
    cairo_clip(cr);

    /* Build smooth Catmull-Rom -> cubic Bezier path with clamped Y */
    cairo_new_path(cr);
    cairo_move_to(cr, px[0], py[0]);
    for (int i = 0; i < n - 1; i++) {
        double p0x = (i > 0) ? px[i - 1] : px[i];
        double p0y = (i > 0) ? py[i - 1] : py[i];
        double p1x = px[i];
        double p1y = py[i];
        double p2x = px[i + 1];
        double p2y = py[i + 1];
        double p3x = (i + 2 < n) ? px[i + 2] : px[i + 1];
        double p3y = (i + 2 < n) ? py[i + 2] : py[i + 1];

        double c1x = p1x + (p2x - p0x) / 6.0;
        double c1y = clamp_y(p1y + (p2y - p0y) / 6.0, min_y, max_y);
        double c2x = p2x - (p3x - p1x) / 6.0;
        double c2y = clamp_y(p2y - (p3y - p1y) / 6.0, min_y, max_y);

        cairo_curve_to(cr, c1x, c1y, c2x, c2y, p2x, p2y);
    }

    /* Stroke path copy, then close for gradient fill */
    cairo_path_t *curve_path = cairo_copy_path(cr);

    if (fill_alpha > 0.0) {
        cairo_line_to(cr, px[n - 1], y + h);
        cairo_line_to(cr, px[0], y + h);
        cairo_close_path(cr);

        cairo_pattern_t *grad = cairo_pattern_create_linear(x, y, x, y + h);
        cairo_pattern_add_color_stop_rgba(grad, 0.0, stroke_color.r, stroke_color.g,
                                          stroke_color.b, fill_alpha);
        cairo_pattern_add_color_stop_rgba(grad, 1.0, stroke_color.r, stroke_color.g,
                                          stroke_color.b, 0.01);
        cairo_set_source(cr, grad);
        cairo_fill(cr);
        cairo_pattern_destroy(grad);
    }

    cairo_new_path(cr);
    cairo_append_path(cr, curve_path);
    cairo_path_destroy(curve_path);

    set_rgba(cr, stroke_color, 0.95);
    cairo_set_line_width(cr, 1.75);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    if (draw_dot) {
        double ex = px[n - 1];
        double ey = py[n - 1];
        cairo_new_path(cr);
        cairo_arc(cr, ex, ey, 4.2, 0.0, 2.0 * M_PI);
        set_rgba(cr, stroke_color, 0.28);
        cairo_fill(cr);

        cairo_new_path(cr);
        cairo_arc(cr, ex, ey, 2.1, 0.0, 2.0 * M_PI);
        set_rgba(cr, stroke_color, 1.0);
        cairo_fill(cr);
    }

    cairo_restore(cr);
}

static void draw_scale_pill(cairo_t *cr, double x, double y, const char *text,
                            const SmonTheme *t) {
    if (!text || !*text) return;

    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_from_string("Sans 6.5");
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text, -1);

    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);

    draw_rounded_rect(cr, x, y, (double)pw + 8.0, (double)ph + 2.0, 3.0);
    cairo_set_source_rgba(cr, t->card_bg.r, t->card_bg.g, t->card_bg.b, 0.72);
    cairo_fill(cr);

    cairo_save(cr);
    set_rgba(cr, t->text_muted, 0.95);
    cairo_move_to(cr, x + 4.0, y + 1.0);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);

    pango_font_description_free(desc);
    g_object_unref(layout);
}

static void draw_progress_bar(cairo_t *cr, double x, double y, double w, double h,
                              double frac, SmonRGBA color, const SmonTheme *t) {
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;

    double r = h * 0.5;
    draw_rounded_rect(cr, x, y, w, h, r);
    set_rgba(cr, t->track_bg, 1.0);
    cairo_fill(cr);

    double fill_w = w * frac;
    if (fill_w > 1.5) {
        if (fill_w < h) fill_w = h;
        draw_rounded_rect(cr, x, y, fill_w, h, r);
        cairo_pattern_t *grad = cairo_pattern_create_linear(x, y, x + fill_w, y);
        cairo_pattern_add_color_stop_rgba(grad, 0.0, color.r, color.g, color.b, 0.78);
        cairo_pattern_add_color_stop_rgba(grad, 1.0, color.r, color.g, color.b, 1.0);
        cairo_set_source(cr, grad);
        cairo_fill(cr);
        cairo_pattern_destroy(grad);
    }
}

static void draw_arc_gauge(cairo_t *cr, double cx, double cy, double radius,
                           double thickness, double used_frac, double cache_frac,
                           SmonRGBA used_color, SmonRGBA cache_color,
                           const SmonTheme *t, const char *center_text) {
    if (used_frac < 0.0) used_frac = 0.0;
    if (used_frac > 1.0) used_frac = 1.0;
    if (cache_frac < 0.0) cache_frac = 0.0;
    if (used_frac + cache_frac > 1.0) cache_frac = 1.0 - used_frac;

    const double start_ang = 135.0 * (M_PI / 180.0);
    const double sweep_ang = 270.0 * (M_PI / 180.0);
    const double end_ang = start_ang + sweep_ang;

    cairo_save(cr);
    cairo_set_line_width(cr, thickness);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

    /* Track */
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, radius, start_ang, end_ang);
    set_rgba(cr, t->track_bg, 1.0);
    cairo_stroke(cr);

    /* Cached arc (stacked right after used) */
    if (cache_frac > 0.01) {
        double c_start = start_ang + sweep_ang * used_frac;
        double c_end = c_start + sweep_ang * cache_frac;
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, radius, c_start, c_end);
        set_rgba(cr, cache_color, 1.0);
        cairo_stroke(cr);
    }

    /* Used arc */
    if (used_frac > 0.005) {
        double u_end = start_ang + sweep_ang * used_frac;
        cairo_new_path(cr);
        cairo_arc(cr, cx, cy, radius, start_ang, u_end);
        set_rgba(cr, used_color, 1.0);
        cairo_stroke(cr);
    }

    cairo_restore(cr);

    draw_pango_text(cr, cx, cy - 8.5, 0.0, center_text, "Sans Bold 10",
                    t->text_primary, ALIGN_CENTER);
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
        if (strncasecmp(s, prefixes[i], plen) == 0) {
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

int render_calc_height(const SmonMetrics *m, const SmonConfig *cfg) {
    double h = OUTER_PAD * 2.0 + HEADER_H;
    if (cfg->show_cpu) h += CARD_GAP + calc_cpu_card_h(m);
    if (cfg->show_gpu) h += CARD_GAP + calc_gpu_card_h(m);
    if (cfg->show_mem) h += CARD_GAP + calc_mem_card_h();
    if (cfg->show_swap) h += CARD_GAP + calc_swap_card_h();
    if (cfg->show_disk) h += CARD_GAP + calc_disk_card_h(m, cfg);
    if (cfg->show_net) h += CARD_GAP + calc_net_card_h();
    return (int)ceil(h);
}

void render_widget(cairo_t *cr, int width, int height,
                   const SmonMetrics *m, const SmonConfig *cfg,
                   const SmonTheme *theme) {
    (void)height;
    const double card_x = OUTER_PAD;
    const double card_w = (double)width - OUTER_PAD * 2.0;
    const double inner_w = card_w - CARD_PAD_X * 2.0;
    double cur_y = OUTER_PAD;

    /* 1. Compact Header Strip */
    {
        draw_rounded_rect(cr, card_x, cur_y, card_w, HEADER_H, 8.0);
        cairo_set_source_rgba(cr, theme->card_bg.r, theme->card_bg.g, theme->card_bg.b,
                              cfg->opacity * 0.72);
        cairo_fill_preserve(cr);
        set_rgba(cr, theme->card_border, 0.85);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        /* Live pulse indicator dot */
        cairo_arc(cr, card_x + 12.0, cur_y + HEADER_H * 0.5, 4.5, 0.0, 2.0 * M_PI);
        set_rgba(cr, theme->net_down_color, 0.25);
        cairo_fill(cr);
        cairo_arc(cr, card_x + 12.0, cur_y + HEADER_H * 0.5, 2.3, 0.0, 2.0 * M_PI);
        set_rgba(cr, theme->net_down_color, 1.0);
        cairo_fill(cr);

        draw_pango_text(cr, card_x + 21.0, cur_y + 4.0, 0.0, "sMon",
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

        draw_pango_text(cr, card_x + 60.0, cur_y + 4.5, card_w - 70.0, meta_buf,
                        "Sans 8", theme->text_muted, ALIGN_RIGHT);

        cur_y += HEADER_H;
    }

    /* 2. CPU Card */
    if (cfg->show_cpu) {
        cur_y += CARD_GAP;
        double ch = calc_cpu_card_h(m);
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "CPU", "Sans Bold 8.5",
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
            draw_pango_text(cr, ix + 34.0, iy + 0.5, inner_w - 92.0, sub,
                            "Sans 8", theme->text_muted, ALIGN_LEFT);
        }

        char pct_str[24];
        snprintf(pct_str, sizeof(pct_str), "%.1f%%", m->cpu_total_pct);
        SmonRGBA cpu_col = threshold_color(m->cpu_total_pct, theme->cpu_color, theme, 70.0, 90.0);
        draw_pango_text(cr, ix + inner_w, iy - 1.5, 0.0, pct_str,
                        "Sans Bold 11", cpu_col, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        draw_sparkline(cr, ix, plot_y, inner_w, 44.0, &m->cpu_hist, 100.0,
                       cpu_col, 0.30, true, true, theme);

        /* Per-core mini equalizer grid */
        if (m->num_cores > 0) {
            int cols = (m->num_cores <= 8) ? m->num_cores : 8;
            int rows = calc_cpu_rows(m->num_cores);
            double gap = 4.0;
            double cell_w = (inner_w - gap * (double)(cols - 1)) / (double)cols;
            double grid_y = plot_y + 44.0 + 6.0;

            for (int c = 0; c < m->num_cores; c++) {
                int r = c / cols;
                int col = c % cols;
                if (r >= rows) break;

                double cx = ix + (double)col * (cell_w + gap);
                double cy = grid_y + (double)r * 21.0;

                char clab[16];
                snprintf(clab, sizeof(clab), "C%d", c);
                draw_pango_text(cr, cx, cy, cell_w, clab, "Sans 7",
                                theme->text_muted, ALIGN_CENTER);

                double cpct = m->cpu_core_pct[c];
                SmonRGBA ccol = threshold_color(cpct, theme->cpu_color, theme, 75.0, 92.0);
                draw_progress_bar(cr, cx, cy + 11.0, cell_w, 5.0, cpct / 100.0, ccol, theme);
            }
        }

        cur_y += ch;
    }

    /* 2b. GPU Card */
    if (cfg->show_gpu) {
        cur_y += CARD_GAP;
        double ch = calc_gpu_card_h(m);
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "GPU", "Sans Bold 8.5",
                        theme->text_secondary, ALIGN_LEFT);

        if (!m->gpu_available) {
            draw_pango_text(cr, ix + inner_w, iy, 0.0, "N/A",
                            "Sans 8", theme->text_muted, ALIGN_RIGHT);
        } else {
            char short_name[96];
            format_gpu_short_name(m->gpu_name, short_name, sizeof(short_name));
            draw_pango_text(cr, ix + 34.0, iy + 0.5, inner_w - 88.0, short_name,
                            "Sans 7.5", theme->text_muted, ALIGN_LEFT);

            char util_str[24];
            double util_val = m->gpu_util_pct >= 0.0 ? m->gpu_util_pct : 0.0;
            if (m->gpu_util_pct >= 0.0) {
                snprintf(util_str, sizeof(util_str), "%.0f%%", m->gpu_util_pct);
            } else {
                snprintf(util_str, sizeof(util_str), "--");
            }
            SmonRGBA gpu_col = threshold_color(util_val, theme->gpu_color, theme, 75.0, 90.0);
            draw_pango_text(cr, ix + inner_w, iy - 1.5, 0.0, util_str,
                            "Sans Bold 11", gpu_col, ALIGN_RIGHT);

            double plot_y = iy + 20.0;
            draw_sparkline(cr, ix, plot_y, inner_w, 40.0, &m->gpu_hist, 100.0,
                           gpu_col, 0.28, true, true, theme);

            double row_y = plot_y + 45.0;
            if (m->gpu_vram_total_bytes > 0) {
                draw_pango_text(cr, ix, row_y + 1.0, 0.0, "VRAM",
                                "Sans Bold 7.5", theme->text_secondary, ALIGN_LEFT);

                double bar_x = ix + 38.0;
                double bar_w = inner_w - 38.0 - 94.0;
                if (bar_w < 36.0) bar_w = 36.0;
                SmonRGBA vram_col = threshold_color(m->gpu_vram_pct, theme->gpu_vram_color,
                                                    theme, 80.0, 92.0);
                draw_progress_bar(cr, bar_x, row_y + 5.5, bar_w, 5.5,
                                  m->gpu_vram_pct / 100.0, vram_col, theme);

                double v_used_gb = (double)m->gpu_vram_used_bytes / (1024.0 * 1024.0 * 1024.0);
                double v_tot_gb = (double)m->gpu_vram_total_bytes / (1024.0 * 1024.0 * 1024.0);
                char vram_txt[48];
                snprintf(vram_txt, sizeof(vram_txt), "%.1f/%.1fG %.0f%%",
                         v_used_gb, v_tot_gb, m->gpu_vram_pct);
                draw_pango_text(cr, ix + inner_w, row_y + 1.0, 0.0, vram_txt,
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
                    draw_pango_text(cr, ix, row_y + 1.0, max_left, left_stats,
                                    "Sans 7.5", theme->text_secondary, ALIGN_LEFT);
                }
                if (m->gpu_fan_pct >= 0) {
                    char fan_txt[24];
                    snprintf(fan_txt, sizeof(fan_txt), "Fan %d%%", m->gpu_fan_pct);
                    draw_pango_text(cr, ix + inner_w, row_y + 1.0, 0.0, fan_txt,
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
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "MEMORY", "Sans Bold 8.5",
                        theme->text_secondary, ALIGN_LEFT);

        double used_gib = (double)m->mem_used_kb / (1024.0 * 1024.0);
        double total_gib = (double)m->mem_total_kb / (1024.0 * 1024.0);
        char mem_top[48];
        snprintf(mem_top, sizeof(mem_top), "%.1f / %.1f GiB", used_gib, total_gib);
        draw_pango_text(cr, ix + inner_w, iy, 0.0, mem_top,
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

        draw_arc_gauge(cr, gauge_cx, gauge_cy, gauge_r, 5.5, used_f, cache_f,
                       mem_col, theme->mem_cache_color, theme, pct_buf);

        double spark_x = ix + 64.0;
        double spark_w = inner_w - 64.0;
        draw_sparkline(cr, spark_x, body_y + 2.0, spark_w, 38.0, &m->mem_hist, 100.0,
                       mem_col, 0.28, true, true, theme);

        double cache_gib = (double)m->mem_cached_kb / (1024.0 * 1024.0);
        double avail_gib = (double)m->mem_avail_kb / (1024.0 * 1024.0);
        char mem_sub[64];
        snprintf(mem_sub, sizeof(mem_sub), "Cached %.1fG · Avail %.1fG", cache_gib, avail_gib);
        draw_pango_text(cr, spark_x, body_y + 43.0, spark_w, mem_sub,
                        "Sans 7.5", theme->text_muted, ALIGN_RIGHT);

        cur_y += ch;
    }

    /* 4. Swap Card */
    if (cfg->show_swap) {
        cur_y += CARD_GAP;
        double ch = calc_swap_card_h();
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "SWAP", "Sans Bold 8.5",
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
        draw_pango_text(cr, ix + inner_w, iy, 0.0, swap_top,
                        "Sans Bold 8.5", theme->text_primary, ALIGN_RIGHT);

        draw_progress_bar(cr, ix, iy + 18.0, inner_w, 6.0, m->swap_pct / 100.0, sw_col, theme);
        draw_sparkline(cr, ix, iy + 28.0, inner_w, 20.0, &m->swap_hist, 100.0,
                       sw_col, 0.24, false, false, theme);

        cur_y += ch;
    }

    /* 5. Disk Card (Live I/O + Mount Usage) */
    if (cfg->show_disk) {
        cur_y += CARD_GAP;
        double ch = calc_disk_card_h(m, cfg);
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "DISK", "Sans Bold 8.5",
                        theme->text_secondary, ALIGN_LEFT);

        char r_str[24], w_str[24], r_lbl[32], w_lbl[32];
        format_bytes_rate(m->disk_read_bps, r_str, sizeof(r_str));
        format_bytes_rate(m->disk_write_bps, w_str, sizeof(w_str));
        snprintf(r_lbl, sizeof(r_lbl), "R %s", r_str);
        snprintf(w_lbl, sizeof(w_lbl), "W %s", w_str);

        draw_pango_text(cr, ix + inner_w, iy, 0.0, w_lbl,
                        "Sans Bold 8", theme->disk_write_color, ALIGN_RIGHT);
        draw_pango_text(cr, ix + inner_w - 84.0, iy, 0.0, r_lbl,
                        "Sans Bold 8", theme->disk_read_color, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        double d_max = ring_max(&m->disk_read_hist, 1024.0 * 1024.0);
        double w_max = ring_max(&m->disk_write_hist, 1024.0 * 1024.0);
        if (w_max > d_max) d_max = w_max;
        d_max *= 1.15;

        draw_sparkline(cr, ix, plot_y, inner_w, 40.0, &m->disk_read_hist, d_max,
                       theme->disk_read_color, 0.22, true, true, theme);
        draw_sparkline(cr, ix, plot_y, inner_w, 40.0, &m->disk_write_hist, d_max,
                       theme->disk_write_color, 0.16, false, true, theme);

        char scale_lbl[24];
        format_bytes_rate(d_max, scale_lbl, sizeof(scale_lbl));
        draw_scale_pill(cr, ix + 3.0, plot_y + 2.0, scale_lbl, theme);

        int mounts = m->mount_count;
        if (mounts > cfg->max_mounts) mounts = cfg->max_mounts;
        if (mounts > 0) {
            double div_y = plot_y + 45.0;
            cairo_move_to(cr, ix, div_y);
            cairo_line_to(cr, ix + inner_w, div_y);
            set_rgba(cr, theme->card_border, 0.9);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            double my = div_y + 5.0;
            for (int i = 0; i < mounts; i++) {
                const SmonMount *mt = &m->mounts[i];
                draw_pango_text(cr, ix, my + 1.0, 62.0, mt->label,
                                "Sans Bold 7.5", theme->text_secondary, ALIGN_LEFT);

                double bar_x = ix + 64.0;
                double bar_w = inner_w - 64.0 - 82.0;
                if (bar_w < 36.0) bar_w = 36.0;
                SmonRGBA mcol = threshold_color(mt->used_pct, theme->disk_read_color,
                                                theme, 80.0, 92.0);
                draw_progress_bar(cr, bar_x, my + 5.5, bar_w, 5.0,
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
                draw_pango_text(cr, ix + inner_w, my + 1.0, 0.0, m_txt,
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
        draw_glass_card(cr, card_x, cur_y, card_w, ch, CARD_RADIUS, theme, cfg->opacity);

        double ix = card_x + CARD_PAD_X;
        double iy = cur_y + CARD_PAD_Y;

        draw_pango_text(cr, ix, iy, 0.0, "NET", "Sans Bold 8.5",
                        theme->text_secondary, ALIGN_LEFT);

        /* Interface badge */
        draw_rounded_rect(cr, ix + 30.0, iy - 0.5, 62.0, 15.0, 4.0);
        set_rgba(cr, theme->track_bg, 0.9);
        cairo_fill(cr);
        draw_pango_text(cr, ix + 34.0, iy + 1.0, 54.0, m->net_iface,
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

        draw_pango_text(cr, ix + inner_w, iy, 0.0, up_lbl,
                        "Sans Bold 8", theme->net_up_color, ALIGN_RIGHT);
        draw_pango_text(cr, ix + inner_w - 84.0, iy, 0.0, dn_lbl,
                        "Sans Bold 8", theme->net_down_color, ALIGN_RIGHT);

        double plot_y = iy + 20.0;
        double n_max = ring_max(&m->net_down_hist, 64.0 * 1024.0);
        double u_max = ring_max(&m->net_up_hist, 64.0 * 1024.0);
        if (u_max > n_max) n_max = u_max;
        n_max *= 1.15;

        draw_sparkline(cr, ix, plot_y, inner_w, 40.0, &m->net_down_hist, n_max,
                       theme->net_down_color, 0.22, true, true, theme);
        draw_sparkline(cr, ix, plot_y, inner_w, 40.0, &m->net_up_hist, n_max,
                       theme->net_up_color, 0.16, false, true, theme);

        char scale_lbl[24];
        if (cfg->net_unit_bits) {
            format_bits_rate(n_max, scale_lbl, sizeof(scale_lbl));
        } else {
            format_bytes_rate(n_max, scale_lbl, sizeof(scale_lbl));
        }
        draw_scale_pill(cr, ix + 3.0, plot_y + 2.0, scale_lbl, theme);

        char srx[24], stx[24], sess_lbl[64];
        format_bytes_size((double)m->net_session_rx, srx, sizeof(srx));
        format_bytes_size((double)m->net_session_tx, stx, sizeof(stx));
        snprintf(sess_lbl, sizeof(sess_lbl), "↓ %s   ↑ %s", srx, stx);

        double bot_y = plot_y + 44.0;
        draw_pango_text(cr, ix, bot_y, 0.0, "Session", "Sans 7.5",
                        theme->text_muted, ALIGN_LEFT);
        draw_pango_text(cr, ix + inner_w, bot_y, 0.0, sess_lbl, "Sans 7.5",
                        theme->text_secondary, ALIGN_RIGHT);
    }
}
