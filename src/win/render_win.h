#ifndef SMON_RENDER_WIN_H
#define SMON_RENDER_WIN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "../config.h"
#include "../metrics.h"
#include "../theme.h"

/* Opaque Direct2D + DirectWrite + WIC renderer handle */
typedef struct SmonWinRenderer SmonWinRenderer;

SmonWinRenderer *win_renderer_create(void);
void win_renderer_destroy(SmonWinRenderer *r);

/* Layout calculation and formatting utilities matching Linux render.c */
int render_calc_height(const SmonMetrics *m, const SmonConfig *cfg);
void format_bytes_rate(double bps, char *out, unsigned long n);
void format_bits_rate(double bytes_per_sec, char *out, unsigned long n);
void format_bytes_size(double bytes, char *out, unsigned long n);

/* Render widget into caller-owned top-down 32bpp PBGRA DIB pixel buffer */
bool win_renderer_draw_to_dib(SmonWinRenderer *r,
                              int width,
                              int height,
                              float dpi_scale,
                              const SmonMetrics *m,
                              const SmonConfig *cfg,
                              const SmonTheme *theme,
                              uint8_t *bgra_pixels,
                              int stride);

/* Render desktop preview PNG with backdrop and ambient glow */
bool win_renderer_save_preview_png(SmonWinRenderer *r,
                                   const SmonMetrics *m,
                                   const SmonConfig *cfg,
                                   const char *out_png_utf8);

/* Create 32-bit RGBA HICON for the Windows notification area */
HICON win_renderer_create_tray_icon(SmonWinRenderer *r, int size);

#ifdef __cplusplus
}
#endif

#endif
