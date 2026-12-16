/*
 * Windows application entry point for sMon.
 *
 * Handles Per-Monitor v2 DPI awareness, CLI flags (--version, --help,
 * --config, --theme, --check-metrics, --render-preview), single-instance
 * mutex enforcement, and the Win32 GUI message loop.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include "../config.h"
#include "../metrics.h"
#include "../platform.h"
#include "../theme.h"
#include "render_win.h"
#include "window_win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SMON_SINGLE_INSTANCE_MUTEX L"Local\\sMon_SingleInstance_Mutex"

typedef BOOL (WINAPI *SetProcessDpiAwarenessContextFn)(HANDLE value);

/* Enable Per-Monitor DPI Awareness v2 dynamically when available (Win10 1703+) */
static void enable_per_monitor_dpi(void) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) return;
    SetProcessDpiAwarenessContextFn fn =
        (SetProcessDpiAwarenessContextFn)(void *)GetProcAddress(
            u32, "SetProcessDpiAwarenessContext");
    if (fn) {
        /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4 */
        fn((HANDLE)(intptr_t)-4);
    }
}

/* Attach parent console only when stdout is not already redirected/piped */
static void attach_parent_console_if_needed(void) {
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ftype = (h_out && h_out != INVALID_HANDLE_VALUE) ? GetFileType(h_out) : FILE_TYPE_UNKNOWN;
    if (ftype == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE *fp = NULL;
            freopen_s(&fp, "CONOUT$", "w", stdout);
            freopen_s(&fp, "CONOUT$", "w", stderr);
        }
    }
    SetConsoleOutputCP(CP_UTF8);
}

static char *wide_to_utf8_alloc(const wchar_t *ws) {
    if (!ws) return NULL;
    int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
    if (len <= 0) return NULL;
    char *out = (char *)malloc((size_t)len);
    if (!out) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out, len, NULL, NULL);
    return out;
}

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

static int run_check_metrics(const SmonConfig *cfg) {
    SmonMetrics m;
    metrics_init(&m);
    Sleep(250);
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
    SmonWinRenderer *r = win_renderer_create();
    if (!r) {
        fprintf(stderr, "Failed to initialize Direct2D/WIC renderer.\n");
        return 1;
    }

    SmonMetrics m;
    metrics_init(&m);
    Sleep(200);
    metrics_update(&m, cfg->net_iface, cfg->max_mounts, cfg->show_gpu);
    metrics_seed_demo_history(&m);

    int widget_w = cfg->width;
    int widget_h = render_calc_height(&m, cfg);
    bool ok = win_renderer_save_preview_png(r, &m, cfg, out_png);

    metrics_cleanup(&m);
    win_renderer_destroy(r);

    if (!ok) {
        fprintf(stderr, "Failed to write preview PNG to %s\n", out_png);
        return 1;
    }
    printf("Rendered preview to %s (%dx%d)\n", out_png, widget_w + 56, widget_h + 56);
    return 0;
}

int WINAPI wWinMain(HINSTANCE hinstance, HINSTANCE hprev, PWSTR cmd_line, int show_cmd) {
    (void)hprev;
    (void)cmd_line;
    (void)show_cmd;

    enable_per_monitor_dpi();
    HRESULT com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    char **argv = NULL;
    if (wargv && wargc > 0) {
        argv = (char **)calloc((size_t)wargc, sizeof(char *));
        for (int i = 0; i < wargc; i++) {
            argv[i] = wide_to_utf8_alloc(wargv[i]);
        }
    }

    const char *config_override = NULL;
    const char *theme_override = NULL;
    const char *preview_png = NULL;
    bool check_metrics = false;
    bool show_version = false;
    bool show_help = false;
    bool bad_arg = false;
    const char *bad_opt = NULL;

    for (int i = 1; i < wargc && argv; i++) {
        const char *arg = argv[i] ? argv[i] : "";
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--version") == 0) {
            show_version = true;
            break;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            show_help = true;
            break;
        } else if (strcmp(arg, "--config") == 0 && i + 1 < wargc) {
            config_override = argv[++i];
        } else if (strcmp(arg, "--theme") == 0 && i + 1 < wargc) {
            theme_override = argv[++i];
        } else if (strcmp(arg, "--check-metrics") == 0) {
            check_metrics = true;
        } else if (strcmp(arg, "--render-preview") == 0 && i + 1 < wargc) {
            preview_png = argv[++i];
        } else {
            bad_arg = true;
            bad_opt = arg;
            break;
        }
    }

    int exit_code = 0;

    if (show_version || show_help || bad_arg || check_metrics || preview_png) {
        attach_parent_console_if_needed();
        const char *prog = (argv && wargc > 0 && argv[0]) ? argv[0] : "smon.exe";
        if (bad_arg) {
            fprintf(stderr, "Unknown or incomplete option: %s\n", bad_opt ? bad_opt : "");
            print_usage(prog);
            exit_code = 1;
        } else if (show_version) {
            printf("sMon %s\n", SMON_VERSION);
        } else if (show_help) {
            print_usage(prog);
        } else {
            SmonConfig cfg;
            config_load(&cfg, config_override);
            if (theme_override) {
                cfg.theme_id = theme_from_name(theme_override);
            }
            config_clamp(&cfg);

            if (check_metrics) {
                exit_code = run_check_metrics(&cfg);
            } else if (preview_png) {
                exit_code = run_render_preview(&cfg, preview_png);
            }
        }
        fflush(stdout);
        fflush(stderr);
    } else {
        /* Normal GUI mode: enforce single instance via named mutex */
        HANDLE mutex = CreateMutexW(NULL, TRUE, SMON_SINGLE_INSTANCE_MUTEX);
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mutex);
            goto cleanup;
        }

        SmonConfig cfg;
        bool loaded = config_load(&cfg, config_override);
        if (theme_override) {
            cfg.theme_id = theme_from_name(theme_override);
        }
        config_clamp(&cfg);

        if (!loaded && !config_override) {
            config_save(&cfg, NULL);
        }

        SmonWinApp app;
        if (!smon_win_app_init(&app, hinstance, &cfg, config_override)) {
            if (mutex) CloseHandle(mutex);
            exit_code = 1;
            goto cleanup;
        }

        MSG msg;
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            if (app.settings_hwnd && IsDialogMessageW(app.settings_hwnd, &msg)) {
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        config_save(&app.cfg, app.config_path_override);
        smon_win_app_shutdown(&app);

        if (mutex) {
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
    }

cleanup:
    if (argv) {
        for (int i = 0; i < wargc; i++) free(argv[i]);
        free(argv);
    }
    if (wargv) LocalFree(wargv);
    if (SUCCEEDED(com_hr)) CoUninitialize();
    return exit_code;
}
