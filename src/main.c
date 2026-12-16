#include "config.h"
#include "metrics.h"
#include "platform.h"
#include "render.h"
#include "theme.h"
#include "window.h"

#include <errno.h>
#include <glib-unix.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

static void print_usage(const char *prog) {
    printf("Usage: %s [OPTIONS]\n"
           "  -v, --version               Show version and exit\n"
           "  -h, --help                  Show this help and exit\n"
           "      --config <path>         Use custom config.ini path\n"
           "      --theme <name>          Override theme (obsidian, nord, gruvbox, dracula, light)\n"
           "      --check-metrics         Print one live metrics snapshot and exit\n"
           "      --render-preview <png>  Render widget preview onto PNG and exit\n",
           prog);
}

static int acquire_single_instance_lock(char *lock_path, size_t len) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && *runtime) {
        snprintf(lock_path, len, "%s/smon.lock", runtime);
    } else {
        snprintf(lock_path, len, "/tmp/smon-%lu.lock", (unsigned long)getuid());
    }

    int fd = open(lock_path, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return -1;

    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -2;
    }
    return fd;
}

static gboolean on_unix_signal(gpointer user_data) {
    (void)user_data;
    gtk_main_quit();
    return G_SOURCE_REMOVE;
}

static int run_check_metrics(const SmonConfig *cfg) {
    SmonMetrics m;
    metrics_init(&m);
    usleep(250000);
    metrics_update(&m, cfg->net_iface, cfg->max_mounts, true);

    printf("Host: %s | Uptime: %.0fs\n", m.hostname, m.uptime_sec);
    printf("CPU: %.1f%% (%d cores) | Freq: %.2f GHz | Temp: %.1f C\n",
           m.cpu_total_pct, m.num_cores, m.cpu_freq_ghz, m.cpu_temp_c);
    for (int i = 0; i < m.num_cores; i++) {
        printf("  Core %d: %.1f%%%s", i, m.cpu_core_pct[i],
               ((i + 1) % 4 == 0 || i + 1 == m.num_cores) ? "\n" : "  ");
    }

    if (m.gpu_available) {
        char v_used[24], v_tot[24];
        format_bytes_size((double)m.gpu_vram_used_bytes, v_used, sizeof(v_used));
        format_bytes_size((double)m.gpu_vram_total_bytes, v_tot, sizeof(v_tot));
        printf("GPU: %s | Util: %.0f%% | VRAM: %s / %s (%.1f%%) | Temp: %.0f C | Power: %.1f W | Clock: %d MHz | Fan: %d%%\n",
               m.gpu_name, m.gpu_util_pct, v_used, v_tot, m.gpu_vram_pct,
               m.gpu_temp_c, m.gpu_power_w, m.gpu_clock_mhz, m.gpu_fan_pct);
    } else {
        printf("GPU: Unavailable\n");
    }

    printf("Memory: %.1f%% (used %.2f GiB / total %.2f GiB, cached %.2f GiB, avail %.2f GiB)\n",
           m.mem_pct,
           (double)m.mem_used_kb / (1024.0 * 1024.0),
           (double)m.mem_total_kb / (1024.0 * 1024.0),
           (double)m.mem_cached_kb / (1024.0 * 1024.0),
           (double)m.mem_avail_kb / (1024.0 * 1024.0));
    printf("Swap: %.1f%% (used %.2f GiB / total %.2f GiB)\n",
           m.swap_pct,
           (double)m.swap_used_kb / (1024.0 * 1024.0),
           (double)m.swap_total_kb / (1024.0 * 1024.0));

    char rbuf[32], wbuf[32];
    format_bytes_rate(m.disk_read_bps, rbuf, sizeof(rbuf));
    format_bytes_rate(m.disk_write_bps, wbuf, sizeof(wbuf));
    printf("Disk I/O: Read %s | Write %s\n", rbuf, wbuf);
    for (int i = 0; i < m.mount_count; i++) {
        char ub[24], tb[24];
        format_bytes_size((double)m.mounts[i].used_bytes, ub, sizeof(ub));
        format_bytes_size((double)m.mounts[i].total_bytes, tb, sizeof(tb));
        printf("  Mount %-12s (%s): %s / %s (%.1f%%)\n",
               m.mounts[i].mount_point, m.mounts[i].label, ub, tb, m.mounts[i].used_pct);
    }

    char nd[32], nu[32], rx[32], tx[32];
    if (cfg->net_unit_bits) {
        format_bits_rate(m.net_down_bps, nd, sizeof(nd));
        format_bits_rate(m.net_up_bps, nu, sizeof(nu));
    } else {
        format_bytes_rate(m.net_down_bps, nd, sizeof(nd));
        format_bytes_rate(m.net_up_bps, nu, sizeof(nu));
    }
    format_bytes_size((double)m.net_session_rx, rx, sizeof(rx));
    format_bytes_size((double)m.net_session_tx, tx, sizeof(tx));
    printf("Network (%s, %s): Down %s | Up %s | Session Rx %s Tx %s\n",
           m.net_iface, m.net_up ? "up" : "down", nd, nu, rx, tx);

    metrics_cleanup(&m);
    return 0;
}

static int run_render_preview(const SmonConfig *cfg, const char *out_png) {
    SmonMetrics m;
    metrics_init(&m);
    usleep(200000);
    metrics_update(&m, cfg->net_iface, cfg->max_mounts, cfg->show_gpu);
    metrics_seed_demo_history(&m);

    const int pad = 28;
    int widget_w = cfg->width;
    int widget_h = render_calc_height(&m, cfg);
    int surf_w = widget_w + pad * 2;
    int surf_h = widget_h + pad * 2;

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, surf_w, surf_h);
    cairo_t *cr = cairo_create(surf);

    /* Subtle desktop wallpaper backdrop so glass translucency is visible */
    cairo_pattern_t *bg = cairo_pattern_create_linear(0, 0, surf_w, surf_h);
    if (cfg->theme_id == THEME_LIGHT) {
        cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.72, 0.80, 0.90);
        cairo_pattern_add_color_stop_rgb(bg, 0.5, 0.58, 0.70, 0.84);
        cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.65, 0.74, 0.85);
    } else {
        cairo_pattern_add_color_stop_rgb(bg, 0.0, 0.05, 0.09, 0.16);
        cairo_pattern_add_color_stop_rgb(bg, 0.55, 0.09, 0.14, 0.24);
        cairo_pattern_add_color_stop_rgb(bg, 1.0, 0.04, 0.12, 0.18);
    }
    cairo_set_source(cr, bg);
    cairo_paint(cr);
    cairo_pattern_destroy(bg);

    /* Accent ambient glow behind widget */
    cairo_pattern_t *glow = cairo_pattern_create_radial(surf_w * 0.7, surf_h * 0.25, 10.0,
                                                        surf_w * 0.7, surf_h * 0.25, surf_w * 0.85);
    cairo_pattern_add_color_stop_rgba(glow, 0.0, 0.15, 0.45, 0.65, 0.30);
    cairo_pattern_add_color_stop_rgba(glow, 1.0, 0.0, 0.0, 0.0, 0.0);
    cairo_set_source(cr, glow);
    cairo_paint(cr);
    cairo_pattern_destroy(glow);

    cairo_save(cr);
    cairo_translate(cr, pad, pad);
    render_widget(cr, widget_w, widget_h, &m, cfg, theme_get(cfg->theme_id));
    cairo_restore(cr);

    cairo_status_t st = cairo_surface_write_to_png(surf, out_png);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    metrics_cleanup(&m);

    if (st != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "Failed to write preview PNG to %s: %s\n",
                out_png, cairo_status_to_string(st));
        return 1;
    }
    printf("Rendered preview to %s (%dx%d)\n", out_png, surf_w, surf_h);
    return 0;
}

int main(int argc, char **argv) {
    const char *config_override = NULL;
    const char *theme_override = NULL;
    const char *preview_png = NULL;
    bool check_metrics = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("sMon %s\n", SMON_VERSION);
            return 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_override = argv[++i];
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            theme_override = argv[++i];
        } else if (strcmp(argv[i], "--check-metrics") == 0) {
            check_metrics = true;
        } else if (strcmp(argv[i], "--render-preview") == 0 && i + 1 < argc) {
            preview_png = argv[++i];
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    SmonConfig cfg;
    bool loaded = config_load(&cfg, config_override);
    if (theme_override) {
        cfg.theme_id = theme_from_name(theme_override);
    }
    config_clamp(&cfg);

    if (check_metrics) {
        return run_check_metrics(&cfg);
    }
    if (preview_png) {
        return run_render_preview(&cfg, preview_png);
    }

    /* Normal GUI mode */
    char lock_path[PATH_MAX] = {0};
    int lock_fd = acquire_single_instance_lock(lock_path, sizeof(lock_path));
    if (lock_fd == -2) {
        fprintf(stderr, "sMon is already running.\n");
        return 0;
    }

    if (!loaded && !config_override) {
        config_save(&cfg, NULL);
    }

    gtk_init(&argc, &argv);

    SmonApp app;
    if (!smon_app_init(&app, &cfg, config_override)) {
        if (lock_fd >= 0) close(lock_fd);
        return 1;
    }

    g_unix_signal_add(SIGINT, on_unix_signal, &app);
    g_unix_signal_add(SIGTERM, on_unix_signal, &app);

    gtk_main();

    config_save(&app.cfg, app.config_path_override);
    smon_app_shutdown(&app);

    if (lock_fd >= 0) {
        close(lock_fd);
    }
    return 0;
}
