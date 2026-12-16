#ifndef SMON_RENDER_H
#define SMON_RENDER_H

#include "config.h"
#include "metrics.h"
#include "theme.h"

#include <cairo.h>

int render_calc_height(const SmonMetrics *m, const SmonConfig *cfg);
void render_widget(cairo_t *cr, int width, int height,
                   const SmonMetrics *m, const SmonConfig *cfg,
                   const SmonTheme *theme);

void format_bytes_rate(double bps, char *out, unsigned long n);
void format_bits_rate(double bytes_per_sec, char *out, unsigned long n);
void format_bytes_size(double bytes, char *out, unsigned long n);

#endif
