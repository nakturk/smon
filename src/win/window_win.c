/*
 * Native Win32 desktop widget window, system tray icon, context menu,
 * and modeless settings dialog for sMon on Windows.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "window_win.h"
#include "../theme.h"

#include <commctrl.h>
#include <math.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SMON_WND_CLASS L"sMonDesktopWidgetClass"
#define SMON_SETTINGS_CLASS L"sMonSettingsWindowClass"
#define SMON_APP_ICON_ID 101

#define TIMER_ID_TICK 1
#define WM_APP_TRAYICON (WM_APP + 1)

/* Context menu command IDs */
enum {
    IDM_TOGGLE_VISIBLE = 1001,
    IDM_TOGGLE_TOP,
    IDM_TOGGLE_LOCK,
    IDM_TOGGLE_CLICK_THROUGH,
    IDM_CARD_BASE = 1100, /* 1100..1105 */
    IDM_OPEN_SETTINGS = 1200,
    IDM_THEME_BASE = 1300,   /* 1300..1304 */
    IDM_OPACITY_BASE = 1400, /* 1400..1405 */
    IDM_REFRESH_BASE = 1500, /* 1500..1503 */
    IDM_NET_UNIT_BASE = 1550, /* 1550..1551 */
    IDM_TOGGLE_AUTOSTART = 1600,
    IDM_RESET_POS,
    IDM_RELOAD_CFG,
    IDM_QUIT
};

/* Settings dialog control IDs */
enum {
    IDC_SET_CARD_BASE = 2000, /* 2000..2005 */
    IDC_SET_THEME = 2100,
    IDC_SET_OPACITY,
    IDC_SET_OPACITY_VAL,
    IDC_SET_REFRESH,
    IDC_SET_WIDTH_EDIT,
    IDC_SET_WIDTH_SPIN,
    IDC_SET_NET_UNIT,
    IDC_SET_TOP,
    IDC_SET_LOCK,
    IDC_SET_CT,
    IDC_SET_AUTOSTART,
    IDC_SET_CLOSE
};

typedef enum {
    CARD_CPU = 0,
    CARD_GPU,
    CARD_MEM,
    CARD_SWAP,
    CARD_DISK,
    CARD_NET,
    CARD_COUNT
} SmonCardId;

static const struct {
    SmonCardId id;
    const char *label;
} g_card_defs[CARD_COUNT] = {
    { CARD_CPU,  "CPU" },
    { CARD_GPU,  "GPU" },
    { CARD_MEM,  "Bellek (Memory)" },
    { CARD_SWAP, "Takas (Swap)" },
    { CARD_DISK, "Disk" },
    { CARD_NET,  "Ağ (Network)" }
};

static const int g_opacity_vals[6] = { 50, 65, 75, 85, 95, 100 };
static const int g_refresh_ms_vals[4] = { 500, 1000, 2000, 5000 };
static const char *const g_refresh_lbls[4] = { "0.5 sn", "1 sn", "2 sn", "5 sn" };
static const char *const g_net_unit_lbls[2] = { "Byte/sn (B/s)", "Bit/sn (bps)" };

typedef UINT (WINAPI *GetDpiForWindowFn)(HWND hwnd);

static void utf8_to_wide(const char *src, wchar_t *dst, int dst_cap) {
    if (!dst || dst_cap <= 0) return;
    dst[0] = L'\0';
    if (!src || !*src) return;
    if (MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, dst_cap) <= 0) {
        MultiByteToWideChar(CP_ACP, 0, src, -1, dst, dst_cap);
    }
}

static bool *get_card_flag(SmonConfig *cfg, int card_id) {
    switch (card_id) {
    case CARD_CPU:  return &cfg->show_cpu;
    case CARD_GPU:  return &cfg->show_gpu;
    case CARD_MEM:  return &cfg->show_mem;
    case CARD_SWAP: return &cfg->show_swap;
    case CARD_DISK: return &cfg->show_disk;
    case CARD_NET:  return &cfg->show_net;
    default:        return NULL;
    }
}

static float query_window_dpi_scale(HWND hwnd) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32 && hwnd) {
        GetDpiForWindowFn fn = (GetDpiForWindowFn)(void *)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT dpi = fn(hwnd);
            if (dpi >= 96) {
                return (float)dpi / 96.0f;
            }
        }
    }
    HDC hdc = GetDC(hwnd);
    int log_x = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    if (log_x < 96) log_x = 96;
    return (float)log_x / 96.0f;
}

static void get_monitor_workarea(HWND hwnd, RECT *out_rc) {
    HMONITOR mon = NULL;
    if (hwnd) {
        mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    } else {
        POINT pt = { 0, 0 };
        mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) {
        *out_rc = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, out_rc, 0);
    }
}

static void save_current_config(const SmonWinApp *app) {
    config_save(&app->cfg, app->config_path_override);
}

static void release_dib_buffer(SmonWinApp *app) {
    if (app->mem_dc) {
        if (app->old_bmp) {
            SelectObject(app->mem_dc, app->old_bmp);
            app->old_bmp = NULL;
        }
        DeleteDC(app->mem_dc);
        app->mem_dc = NULL;
    }
    if (app->dib_bmp) {
        DeleteObject(app->dib_bmp);
        app->dib_bmp = NULL;
    }
    app->dib_bits = NULL;
    app->dib_w = 0;
    app->dib_h = 0;
}

static bool ensure_dib_buffer(SmonWinApp *app, int pixel_w, int pixel_h) {
    if (pixel_w <= 0 || pixel_h <= 0) return false;
    if (app->mem_dc && app->dib_bmp && app->dib_w == pixel_w && app->dib_h == pixel_h) {
        return true;
    }

    release_dib_buffer(app);

    HDC screen_dc = GetDC(NULL);
    app->mem_dc = CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = pixel_w;
    bmi.bmiHeader.biHeight = -pixel_h; /* top-down DIB */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    app->dib_bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &app->dib_bits, NULL, 0);
    ReleaseDC(NULL, screen_dc);

    if (!app->mem_dc || !app->dib_bmp || !app->dib_bits) {
        release_dib_buffer(app);
        return false;
    }

    app->old_bmp = (HBITMAP)SelectObject(app->mem_dc, app->dib_bmp);
    app->dib_w = pixel_w;
    app->dib_h = pixel_h;
    return true;
}

static void apply_window_position(SmonWinApp *app) {
    if (!app->hwnd) return;
    RECT area;
    get_monitor_workarea(app->hwnd, &area);

    int phys_w = (int)ceil((double)app->cur_width * (double)app->dpi_scale);
    int phys_h = (int)ceil((double)app->cur_height * (double)app->dpi_scale);
    int pad_px = (int)lround(20.0 * (double)app->dpi_scale);

    int x = app->cfg.pos_x;
    int y = app->cfg.pos_y;
    if (x < 0 || y < 0) {
        x = area.right - phys_w - pad_px;
        y = area.top + pad_px;
        app->cfg.pos_x = x;
        app->cfg.pos_y = y;
    } else {
        int max_x = area.right - 40;
        int max_y = area.bottom - 40;
        if (x < area.left - phys_w + 40) x = area.left;
        if (y < area.top) y = area.top;
        if (x > max_x) x = max_x;
        if (y > max_y) y = max_y;
    }

    SetWindowPos(app->hwnd, NULL, x, y, phys_w, phys_h,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

static void apply_window_layering(SmonWinApp *app) {
    if (!app->hwnd) return;
    LONG_PTR ex = GetWindowLongPtrW(app->hwnd, GWL_EXSTYLE);
    if (app->cfg.always_on_top) {
        ex |= WS_EX_TOPMOST;
    } else {
        ex &= ~WS_EX_TOPMOST;
    }
    SetWindowLongPtrW(app->hwnd, GWL_EXSTYLE, ex);

    HWND insert_after = app->cfg.always_on_top ? HWND_TOPMOST : HWND_BOTTOM;
    SetWindowPos(app->hwnd, insert_after, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void apply_click_through(SmonWinApp *app) {
    if (!app->hwnd) return;
    LONG_PTR ex = GetWindowLongPtrW(app->hwnd, GWL_EXSTYLE);
    if (app->cfg.click_through) {
        ex |= WS_EX_TRANSPARENT;
    } else {
        ex &= ~WS_EX_TRANSPARENT;
    }
    SetWindowLongPtrW(app->hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(app->hwnd, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void redraw_widget(SmonWinApp *app) {
    if (!app->hwnd || !app->visible || !app->renderer) return;

    int target_w = app->cfg.width;
    int target_h = render_calc_height(&app->metrics, &app->cfg);
    app->cur_width = target_w;
    app->cur_height = target_h;

    int pixel_w = (int)ceil((double)target_w * (double)app->dpi_scale);
    int pixel_h = (int)ceil((double)target_h * (double)app->dpi_scale);
    if (!ensure_dib_buffer(app, pixel_w, pixel_h)) return;

    const SmonTheme *theme = theme_get(app->cfg.theme_id);
    if (!win_renderer_draw_to_dib(app->renderer, target_w, target_h, app->dpi_scale,
                                  &app->metrics, &app->cfg, theme,
                                  (uint8_t *)app->dib_bits, pixel_w * 4)) {
        return;
    }

    RECT wr;
    GetWindowRect(app->hwnd, &wr);
    POINT pt_dst = { wr.left, wr.top };
    SIZE sz_wnd = { pixel_w, pixel_h };
    POINT pt_src = { 0, 0 };

    BLENDFUNCTION blend;
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    UpdateLayeredWindow(app->hwnd, NULL, &pt_dst, &sz_wnd,
                        app->mem_dc, &pt_src, 0, &blend, ULW_ALPHA);
}

static void update_timer_state(SmonWinApp *app) {
    if (!app->hwnd) return;
    KillTimer(app->hwnd, TIMER_ID_TICK);
    if (app->visible) {
        SetTimer(app->hwnd, TIMER_ID_TICK, (UINT)app->cfg.refresh_ms, NULL);
    }
}

static void set_widget_visible(SmonWinApp *app, bool show) {
    if (app->visible == show) return;
    app->visible = show;
    if (show) {
        metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, app->cfg.show_gpu);
        ShowWindow(app->hwnd, SW_SHOWNOACTIVATE);
        apply_window_layering(app);
        apply_click_through(app);
        apply_window_position(app);
        redraw_widget(app);
    } else {
        ShowWindow(app->hwnd, SW_HIDE);
    }
    update_timer_state(app);
}

static void add_or_restore_tray_icon(SmonWinApp *app) {
    if (!app->hwnd || !app->tray_icon) return;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = app->hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAYICON;
    nid.hIcon = app->tray_icon;
    utf8_to_wide("sMon — Sistem Kaynak Monitörü", nid.szTip,
                 (int)(sizeof(nid.szTip) / sizeof(nid.szTip[0])));

    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        app->tray_added = true;
    }
}

static void remove_tray_icon(SmonWinApp *app) {
    if (!app->tray_added || !app->hwnd) return;
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = app->hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    app->tray_added = false;
}

/* Forward declaration */
static void open_settings_dialog(SmonWinApp *app);

static void sync_settings_controls_from_cfg(SmonWinApp *app) {
    if (!app->settings_hwnd) return;
    app->updating_settings = true;

    for (int i = 0; i < CARD_COUNT; i++) {
        bool *flag = get_card_flag(&app->cfg, g_card_defs[i].id);
        CheckDlgButton(app->settings_hwnd, IDC_SET_CARD_BASE + i,
                       (flag && *flag) ? BST_CHECKED : BST_UNCHECKED);
    }

    SendDlgItemMessageW(app->settings_hwnd, IDC_SET_THEME, CB_SETCURSEL,
                        (WPARAM)app->cfg.theme_id, 0);

    int op_pct = (int)lround(app->cfg.opacity * 100.0);
    if (op_pct < 50) op_pct = 50;
    if (op_pct > 100) op_pct = 100;
    SendDlgItemMessageW(app->settings_hwnd, IDC_SET_OPACITY, TBM_SETPOS, TRUE, (LPARAM)op_pct);
    if (app->lbl_opacity_val) {
        wchar_t buf[16];
        swprintf(buf, 16, L"%%%d", op_pct);
        SetWindowTextW(app->lbl_opacity_val, buf);
    }

    int best_rf = 1;
    int best_diff = 999999;
    for (int i = 0; i < 4; i++) {
        int d = abs(app->cfg.refresh_ms - g_refresh_ms_vals[i]);
        if (d < best_diff) { best_diff = d; best_rf = i; }
    }
    SendDlgItemMessageW(app->settings_hwnd, IDC_SET_REFRESH, CB_SETCURSEL, (WPARAM)best_rf, 0);

    SendDlgItemMessageW(app->settings_hwnd, IDC_SET_WIDTH_SPIN, UDM_SETPOS32, 0,
                        (LPARAM)app->cfg.width);

    SendDlgItemMessageW(app->settings_hwnd, IDC_SET_NET_UNIT, CB_SETCURSEL,
                        (WPARAM)(app->cfg.net_unit_bits ? 1 : 0), 0);

    CheckDlgButton(app->settings_hwnd, IDC_SET_TOP,
                   app->cfg.always_on_top ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(app->settings_hwnd, IDC_SET_LOCK,
                   app->cfg.locked ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(app->settings_hwnd, IDC_SET_CT,
                   app->cfg.click_through ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(app->settings_hwnd, IDC_SET_AUTOSTART,
                   config_autostart_is_enabled() ? BST_CHECKED : BST_UNCHECKED);

    app->updating_settings = false;
}

static void apply_card_visibility_change(SmonWinApp *app, bool enabled_gpu) {
    if (enabled_gpu && !app->metrics.gpu_available) {
        metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, true);
    }
    redraw_widget(app);
    save_current_config(app);
}

static void append_menu_utf8(HMENU menu, UINT flags, UINT_PTR id, const char *label) {
    wchar_t wlabel[128];
    utf8_to_wide(label, wlabel, 128);
    AppendMenuW(menu, flags, id, wlabel);
}

static void show_context_menu(SmonWinApp *app, int screen_x, int screen_y) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    append_menu_utf8(menu, MF_STRING, IDM_TOGGLE_VISIBLE,
                     app->visible ? "Gizle" : "Göster");
    append_menu_utf8(menu, MF_STRING | (app->cfg.always_on_top ? MF_CHECKED : 0),
                     IDM_TOGGLE_TOP, "Her Zaman Üstte");
    append_menu_utf8(menu, MF_STRING | (app->cfg.locked ? MF_CHECKED : 0),
                     IDM_TOGGLE_LOCK, "Pozisyonu Kilitle");
    append_menu_utf8(menu, MF_STRING | (app->cfg.click_through ? MF_CHECKED : 0),
                     IDM_TOGGLE_CLICK_THROUGH, "Tıklama Geçirgen (Click-Through)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);

    /* Cards submenu */
    HMENU sub_cards = CreatePopupMenu();
    for (int i = 0; i < CARD_COUNT; i++) {
        bool *flag = get_card_flag(&app->cfg, g_card_defs[i].id);
        UINT flags = MF_STRING | ((flag && *flag) ? MF_CHECKED : 0);
        append_menu_utf8(sub_cards, flags, (UINT_PTR)(IDM_CARD_BASE + i), g_card_defs[i].label);
    }
    wchar_t wsub[64];
    utf8_to_wide("Kartlar", wsub, 64);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub_cards, wsub);

    append_menu_utf8(menu, MF_STRING, IDM_OPEN_SETTINGS, "Ayarlar...");

    /* Theme submenu */
    HMENU sub_theme = CreatePopupMenu();
    for (int i = 0; i < THEME_COUNT; i++) {
        const SmonTheme *t = theme_get(i);
        UINT flags = MF_STRING | (app->cfg.theme_id == i ? (MF_CHECKED | MFT_RADIOCHECK) : 0);
        append_menu_utf8(sub_theme, flags, (UINT_PTR)(IDM_THEME_BASE + i), t->name);
    }
    utf8_to_wide("Tema", wsub, 64);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub_theme, wsub);

    /* Opacity submenu */
    HMENU sub_op = CreatePopupMenu();
    int cur_pct = (int)lround(app->cfg.opacity * 100.0);
    int best_op = 3;
    int best_op_diff = 999;
    for (int i = 0; i < 6; i++) {
        int d = abs(cur_pct - g_opacity_vals[i]);
        if (d < best_op_diff) { best_op_diff = d; best_op = i; }
    }
    for (int i = 0; i < 6; i++) {
        char lbl[16];
        snprintf(lbl, sizeof(lbl), "%%%d", g_opacity_vals[i]);
        UINT flags = MF_STRING | (i == best_op ? (MF_CHECKED | MFT_RADIOCHECK) : 0);
        append_menu_utf8(sub_op, flags, (UINT_PTR)(IDM_OPACITY_BASE + i), lbl);
    }
    utf8_to_wide("Opaklık", wsub, 64);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub_op, wsub);

    /* Refresh rate submenu */
    HMENU sub_rf = CreatePopupMenu();
    int best_rf = 1;
    int best_rf_diff = 999999;
    for (int i = 0; i < 4; i++) {
        int d = abs(app->cfg.refresh_ms - g_refresh_ms_vals[i]);
        if (d < best_rf_diff) { best_rf_diff = d; best_rf = i; }
    }
    for (int i = 0; i < 4; i++) {
        UINT flags = MF_STRING | (i == best_rf ? (MF_CHECKED | MFT_RADIOCHECK) : 0);
        append_menu_utf8(sub_rf, flags, (UINT_PTR)(IDM_REFRESH_BASE + i), g_refresh_lbls[i]);
    }
    utf8_to_wide("Yenileme Hızı", wsub, 64);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub_rf, wsub);

    /* Network unit submenu */
    HMENU sub_nu = CreatePopupMenu();
    int cur_nu = app->cfg.net_unit_bits ? 1 : 0;
    for (int i = 0; i < 2; i++) {
        UINT flags = MF_STRING | (i == cur_nu ? (MF_CHECKED | MFT_RADIOCHECK) : 0);
        append_menu_utf8(sub_nu, flags, (UINT_PTR)(IDM_NET_UNIT_BASE + i), g_net_unit_lbls[i]);
    }
    utf8_to_wide("Ağ Birimi", wsub, 64);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub_nu, wsub);

    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);

    append_menu_utf8(menu, MF_STRING | (config_autostart_is_enabled() ? MF_CHECKED : 0),
                     IDM_TOGGLE_AUTOSTART, "Başlangıçta Çalıştır");
    append_menu_utf8(menu, MF_STRING, IDM_RESET_POS, "Konumu Sıfırla");
    append_menu_utf8(menu, MF_STRING, IDM_RELOAD_CFG, "Yapılandırmayı Yeniden Yükle");

    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    append_menu_utf8(menu, MF_STRING, IDM_QUIT, "Çıkış");

    /* Required by Win32 so TrackPopupMenu dismisses properly when clicking outside */
    SetForegroundWindow(app->hwnd);
    UINT cmd = (UINT)TrackPopupMenu(menu,
                                    TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                    screen_x, screen_y, 0, app->hwnd, NULL);
    PostMessageW(app->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == 0) return;

    if (cmd == IDM_TOGGLE_VISIBLE) {
        set_widget_visible(app, !app->visible);
    } else if (cmd == IDM_TOGGLE_TOP) {
        app->cfg.always_on_top = !app->cfg.always_on_top;
        apply_window_layering(app);
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd == IDM_TOGGLE_LOCK) {
        app->cfg.locked = !app->cfg.locked;
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd == IDM_TOGGLE_CLICK_THROUGH) {
        app->cfg.click_through = !app->cfg.click_through;
        apply_click_through(app);
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd >= IDM_CARD_BASE && cmd < IDM_CARD_BASE + CARD_COUNT) {
        int idx = (int)(cmd - IDM_CARD_BASE);
        bool *flag = get_card_flag(&app->cfg, g_card_defs[idx].id);
        if (flag) {
            *flag = !(*flag);
            apply_card_visibility_change(app, g_card_defs[idx].id == CARD_GPU && *flag);
            sync_settings_controls_from_cfg(app);
        }
    } else if (cmd == IDM_OPEN_SETTINGS) {
        open_settings_dialog(app);
    } else if (cmd >= IDM_THEME_BASE && cmd < IDM_THEME_BASE + THEME_COUNT) {
        app->cfg.theme_id = (int)(cmd - IDM_THEME_BASE);
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd >= IDM_OPACITY_BASE && cmd < IDM_OPACITY_BASE + 6) {
        int idx = (int)(cmd - IDM_OPACITY_BASE);
        app->cfg.opacity = (double)g_opacity_vals[idx] / 100.0;
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd >= IDM_REFRESH_BASE && cmd < IDM_REFRESH_BASE + 4) {
        int idx = (int)(cmd - IDM_REFRESH_BASE);
        app->cfg.refresh_ms = g_refresh_ms_vals[idx];
        update_timer_state(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd >= IDM_NET_UNIT_BASE && cmd < IDM_NET_UNIT_BASE + 2) {
        int idx = (int)(cmd - IDM_NET_UNIT_BASE);
        app->cfg.net_unit_bits = (idx == 1);
        redraw_widget(app);
        save_current_config(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd == IDM_TOGGLE_AUTOSTART) {
        config_autostart_set(!config_autostart_is_enabled());
        sync_settings_controls_from_cfg(app);
    } else if (cmd == IDM_RESET_POS) {
        app->cfg.pos_x = -1;
        app->cfg.pos_y = -1;
        apply_window_position(app);
        save_current_config(app);
    } else if (cmd == IDM_RELOAD_CFG) {
        config_load(&app->cfg, app->config_path_override);
        if (app->cfg.show_gpu && !app->metrics.gpu_available) {
            metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, true);
        }
        apply_window_layering(app);
        apply_click_through(app);
        apply_window_position(app);
        update_timer_state(app);
        redraw_widget(app);
        sync_settings_controls_from_cfg(app);
    } else if (cmd == IDM_QUIT) {
        PostQuitMessage(0);
    }
}

/* Settings dialog window procedure */

static HWND create_child_utf8(HWND parent, const wchar_t *cls, const char *text_utf8,
                              DWORD style, DWORD ex_style,
                              int x, int y, int w, int h, int id, HFONT font) {
    wchar_t wtext[128];
    utf8_to_wide(text_utf8 ? text_utf8 : "", wtext, 128);
    HWND hw = CreateWindowExW(ex_style, cls, wtext, style, x, y, w, h,
                              parent, (HMENU)(intptr_t)id,
                              (HINSTANCE)GetWindowLongPtrW(parent, GWLP_HINSTANCE), NULL);
    if (hw && font) {
        SendMessageW(hw, WM_SETFONT, (WPARAM)font, TRUE);
    }
    return hw;
}

static LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    SmonWinApp *app = (SmonWinApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wparam;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_HSCROLL: {
        if (!app || app->updating_settings) break;
        HWND src = (HWND)lparam;
        if (src == GetDlgItem(hwnd, IDC_SET_OPACITY)) {
            int raw = (int)SendMessageW(src, TBM_GETPOS, 0, 0);
            int snapped = ((raw + 2) / 5) * 5;
            if (snapped < 50) snapped = 50;
            if (snapped > 100) snapped = 100;
            app->cfg.opacity = (double)snapped / 100.0;
            if (app->lbl_opacity_val) {
                wchar_t buf[16];
                swprintf(buf, 16, L"%%%d", snapped);
                SetWindowTextW(app->lbl_opacity_val, buf);
            }
            redraw_widget(app);
            save_current_config(app);
        }
        return 0;
    }
    case WM_NOTIFY: {
        if (!app || app->updating_settings) break;
        NMHDR *nm = (NMHDR *)lparam;
        if (nm->idFrom == IDC_SET_WIDTH_SPIN && nm->code == UDN_DELTAPOS) {
            NMUPDOWN *nud = (NMUPDOWN *)lparam;
            int next_w = app->cfg.width + (nud->iDelta * 4);
            app->cfg.width = next_w;
            config_clamp(&app->cfg);
            app->updating_settings = true;
            SendDlgItemMessageW(hwnd, IDC_SET_WIDTH_SPIN, UDM_SETPOS32, 0, (LPARAM)app->cfg.width);
            app->updating_settings = false;
            redraw_widget(app);
            save_current_config(app);
            return 1; /* Handled manual 4px step */
        }
        break;
    }
    case WM_COMMAND: {
        if (!app) break;
        int id = LOWORD(wparam);
        int code = HIWORD(wparam);

        if (id == IDCANCEL || id == IDC_SET_CLOSE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (app->updating_settings) break;

        if (id >= IDC_SET_CARD_BASE && id < IDC_SET_CARD_BASE + CARD_COUNT &&
            code == BN_CLICKED) {
            int cid = id - IDC_SET_CARD_BASE;
            bool *flag = get_card_flag(&app->cfg, g_card_defs[cid].id);
            if (flag) {
                *flag = (IsDlgButtonChecked(hwnd, id) == BST_CHECKED);
                apply_card_visibility_change(app, g_card_defs[cid].id == CARD_GPU && *flag);
            }
        } else if (id == IDC_SET_THEME && code == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(hwnd, IDC_SET_THEME, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < THEME_COUNT) {
                app->cfg.theme_id = sel;
                redraw_widget(app);
                save_current_config(app);
            }
        } else if (id == IDC_SET_REFRESH && code == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(hwnd, IDC_SET_REFRESH, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 4) {
                app->cfg.refresh_ms = g_refresh_ms_vals[sel];
                update_timer_state(app);
                save_current_config(app);
            }
        } else if (id == IDC_SET_NET_UNIT && code == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(hwnd, IDC_SET_NET_UNIT, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < 2) {
                app->cfg.net_unit_bits = (sel == 1);
                redraw_widget(app);
                save_current_config(app);
            }
        } else if (id == IDC_SET_WIDTH_EDIT && code == EN_KILLFOCUS) {
            BOOL ok = FALSE;
            int val = (int)GetDlgItemInt(hwnd, IDC_SET_WIDTH_EDIT, &ok, FALSE);
            if (ok) {
                app->cfg.width = val;
                config_clamp(&app->cfg);
                app->updating_settings = true;
                SendDlgItemMessageW(hwnd, IDC_SET_WIDTH_SPIN, UDM_SETPOS32, 0, (LPARAM)app->cfg.width);
                app->updating_settings = false;
                redraw_widget(app);
                save_current_config(app);
            }
        } else if (id == IDC_SET_TOP && code == BN_CLICKED) {
            app->cfg.always_on_top = (IsDlgButtonChecked(hwnd, IDC_SET_TOP) == BST_CHECKED);
            apply_window_layering(app);
            redraw_widget(app);
            save_current_config(app);
        } else if (id == IDC_SET_LOCK && code == BN_CLICKED) {
            app->cfg.locked = (IsDlgButtonChecked(hwnd, IDC_SET_LOCK) == BST_CHECKED);
            redraw_widget(app);
            save_current_config(app);
        } else if (id == IDC_SET_CT && code == BN_CLICKED) {
            app->cfg.click_through = (IsDlgButtonChecked(hwnd, IDC_SET_CT) == BST_CHECKED);
            apply_click_through(app);
            redraw_widget(app);
            save_current_config(app);
        } else if (id == IDC_SET_AUTOSTART && code == BN_CLICKED) {
            config_autostart_set(IsDlgButtonChecked(hwnd, IDC_SET_AUTOSTART) == BST_CHECKED);
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (app) {
            app->settings_hwnd = NULL;
            app->lbl_opacity_val = NULL;
        }
        return 0;
    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void open_settings_dialog(SmonWinApp *app) {
    if (app->settings_hwnd) {
        ShowWindow(app->settings_hwnd, SW_SHOWNORMAL);
        SetForegroundWindow(app->settings_hwnd);
        return;
    }

    float sc = app->dpi_scale;
    if (sc < 1.0f) sc = 1.0f;
    int sx = (int)lround(340.0f * sc);
    int sy = (int)lround(462.0f * sc);

    RECT adj = { 0, 0, sx, sy };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    DWORD ex_style = WS_EX_DLGMODALFRAME;
    AdjustWindowRectEx(&adj, style, FALSE, ex_style);

    int win_w = adj.right - adj.left;
    int win_h = adj.bottom - adj.top;

    RECT wa;
    get_monitor_workarea(app->hwnd, &wa);
    int pos_x = wa.left + ((wa.right - wa.left) - win_w) / 2;
    int pos_y = wa.top + ((wa.bottom - wa.top) - win_h) / 2;

    wchar_t title[64];
    utf8_to_wide("sMon Ayarları", title, 64);

    HWND dlg = CreateWindowExW(ex_style, SMON_SETTINGS_CLASS, title, style,
                               pos_x, pos_y, win_w, win_h,
                               NULL, NULL, app->hinstance, app);
    if (!dlg) return;

    app->settings_hwnd = dlg;
    HICON ico = LoadIconW(app->hinstance, MAKEINTRESOURCEW(SMON_APP_ICON_ID));
    if (ico) {
        SendMessageW(dlg, WM_SETICON, ICON_SMALL, (LPARAM)ico);
        SendMessageW(dlg, WM_SETICON, ICON_BIG, (LPARAM)ico);
    }

    /* Scaled UI helper macro */
    #define S(v) ((int)lround((double)(v) * (double)sc))

    if (!app->ui_font) {
        app->ui_font = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    if (!app->ui_font_bold) {
        app->ui_font_bold = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }

    int y = S(14);
    create_child_utf8(dlg, L"STATIC", "Görünür Kartlar",
                      WS_CHILD | WS_VISIBLE, 0, S(16), y, S(300), S(20), -1, app->ui_font_bold);
    y += S(24);

    for (int i = 0; i < CARD_COUNT; i++) {
        int col = i % 2;
        int row = i / 2;
        create_child_utf8(dlg, L"BUTTON", g_card_defs[i].label,
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                          0, S(18 + col * 155), y + row * S(24), S(145), S(20),
                          IDC_SET_CARD_BASE + i, app->ui_font);
    }
    y += S(3 * 24 + 6);

    create_child_utf8(dlg, L"STATIC", "", WS_CHILD | WS_VISIBLE | SS_ETCHEDHORZ,
                      0, S(16), y, S(308), S(2), -1, NULL);
    y += S(10);

    create_child_utf8(dlg, L"STATIC", "Görünüm ve Davranış",
                      WS_CHILD | WS_VISIBLE, 0, S(16), y, S(300), S(20), -1, app->ui_font_bold);
    y += S(26);

    /* Theme row */
    create_child_utf8(dlg, L"STATIC", "Tema:",
                      WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                      0, S(16), y, S(110), S(24), -1, app->ui_font);
    HWND c_theme = create_child_utf8(dlg, L"COMBOBOX", "",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                     0, S(132), y, S(192), S(160), IDC_SET_THEME, app->ui_font);
    for (int i = 0; i < THEME_COUNT; i++) {
        wchar_t tname[64];
        utf8_to_wide(theme_get(i)->name, tname, 64);
        SendMessageW(c_theme, CB_ADDSTRING, 0, (LPARAM)tname);
    }
    y += S(32);

    /* Opacity row */
    create_child_utf8(dlg, L"STATIC", "Opaklık (%):",
                      WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                      0, S(16), y, S(110), S(24), -1, app->ui_font);
    HWND tb_op = create_child_utf8(dlg, TRACKBAR_CLASSW, "",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_AUTOTICKS,
                                   0, S(128), y, S(150), S(28), IDC_SET_OPACITY, app->ui_font);
    SendMessageW(tb_op, TBM_SETRANGE, TRUE, MAKELPARAM(50, 100));
    SendMessageW(tb_op, TBM_SETTICFREQ, 5, 0);
    app->lbl_opacity_val = create_child_utf8(dlg, L"STATIC", "%84",
                                             WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_CENTERIMAGE,
                                             0, S(282), y, S(42), S(24), IDC_SET_OPACITY_VAL, app->ui_font);
    y += S(34);

    /* Refresh rate row */
    create_child_utf8(dlg, L"STATIC", "Yenileme Hızı:",
                      WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                      0, S(16), y, S(110), S(24), -1, app->ui_font);
    HWND c_rf = create_child_utf8(dlg, L"COMBOBOX", "",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                  0, S(132), y, S(192), S(140), IDC_SET_REFRESH, app->ui_font);
    for (int i = 0; i < 4; i++) {
        wchar_t rname[32];
        utf8_to_wide(g_refresh_lbls[i], rname, 32);
        SendMessageW(c_rf, CB_ADDSTRING, 0, (LPARAM)rname);
    }
    y += S(32);

    /* Width spin row */
    create_child_utf8(dlg, L"STATIC", "Genişlik (px):",
                      WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                      0, S(16), y, S(110), S(24), -1, app->ui_font);
    HWND ed_w = create_child_utf8(dlg, L"EDIT", "",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_RIGHT,
                                  WS_EX_CLIENTEDGE, S(132), y, S(86), S(24),
                                  IDC_SET_WIDTH_EDIT, app->ui_font);
    HWND sp_w = CreateWindowExW(0, UPDOWN_CLASSW, NULL,
                                WS_CHILD | WS_VISIBLE | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS,
                                0, 0, 0, 0, dlg, (HMENU)(intptr_t)IDC_SET_WIDTH_SPIN,
                                app->hinstance, NULL);
    SendMessageW(sp_w, UDM_SETBUDDY, (WPARAM)ed_w, 0);
    SendMessageW(sp_w, UDM_SETRANGE32, 260, 480);
    y += S(32);

    /* Network unit row */
    create_child_utf8(dlg, L"STATIC", "Ağ Birimi:",
                      WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE,
                      0, S(16), y, S(110), S(24), -1, app->ui_font);
    HWND c_nu = create_child_utf8(dlg, L"COMBOBOX", "",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
                                  0, S(132), y, S(192), S(120), IDC_SET_NET_UNIT, app->ui_font);
    for (int i = 0; i < 2; i++) {
        wchar_t nlbl[48];
        utf8_to_wide(g_net_unit_lbls[i], nlbl, 48);
        SendMessageW(c_nu, CB_ADDSTRING, 0, (LPARAM)nlbl);
    }
    y += S(34);

    /* Behavior checkboxes */
    create_child_utf8(dlg, L"BUTTON", "Her Zaman Üstte",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                      0, S(16), y, S(280), S(22), IDC_SET_TOP, app->ui_font);
    y += S(24);
    create_child_utf8(dlg, L"BUTTON", "Pozisyonu Kilitle",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                      0, S(16), y, S(280), S(22), IDC_SET_LOCK, app->ui_font);
    y += S(24);
    create_child_utf8(dlg, L"BUTTON", "Tıklama Geçirgen (Click-Through)",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                      0, S(16), y, S(280), S(22), IDC_SET_CT, app->ui_font);
    y += S(24);
    create_child_utf8(dlg, L"BUTTON", "Başlangıçta Çalıştır",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                      0, S(16), y, S(280), S(22), IDC_SET_AUTOSTART, app->ui_font);
    y += S(34);

    /* Close button */
    create_child_utf8(dlg, L"BUTTON", "Kapat",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                      0, S(236), y, S(88), S(28), IDC_SET_CLOSE, app->ui_font);

    #undef S

    sync_settings_controls_from_cfg(app);
    ShowWindow(dlg, SW_SHOWNORMAL);
    UpdateWindow(dlg);
}

/* Main layered widget window procedure */

static LRESULT CALLBACK widget_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    SmonWinApp *app = (SmonWinApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    if (app && app->msg_taskbar_created != 0 && msg == app->msg_taskbar_created) {
        add_or_restore_tray_icon(app);
        return 0;
    }

    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_WINDOWPOSCHANGING: {
        if (app && !app->cfg.always_on_top) {
            /* Keep widget pinned beneath normal windows on the desktop */
            WINDOWPOS *wp = (WINDOWPOS *)lparam;
            wp->hwndInsertAfter = HWND_BOTTOM;
        }
        return 0;
    }
    case WM_DPICHANGED: {
        if (app) {
            UINT new_dpi = HIWORD(wparam);
            if (new_dpi >= 96) {
                app->dpi_scale = (float)new_dpi / 96.0f;
            }
            RECT *suggested = (RECT *)lparam;
            app->cfg.pos_x = suggested->left;
            app->cfg.pos_y = suggested->top;
            redraw_widget(app);
        }
        return 0;
    }
    case WM_TIMER: {
        if (app && wparam == TIMER_ID_TICK) {
            if (!app->visible) {
                update_timer_state(app);
                return 0;
            }
            metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts,
                           app->cfg.show_gpu);
            redraw_widget(app);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (app && !app->cfg.locked && !app->cfg.click_through) {
            POINT pt;
            GetCursorPos(&pt);
            RECT wr;
            GetWindowRect(hwnd, &wr);
            app->dragging = true;
            app->drag_start_cursor = pt;
            app->drag_start_win.x = wr.left;
            app->drag_start_win.y = wr.top;
            SetCapture(hwnd);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (app && app->dragging) {
            POINT pt;
            GetCursorPos(&pt);
            int nx = app->drag_start_win.x + (pt.x - app->drag_start_cursor.x);
            int ny = app->drag_start_win.y + (pt.y - app->drag_start_cursor.y);
            SetWindowPos(hwnd, NULL, nx, ny, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (app && app->dragging) {
            app->dragging = false;
            ReleaseCapture();
            RECT wr;
            GetWindowRect(hwnd, &wr);
            app->cfg.pos_x = wr.left;
            app->cfg.pos_y = wr.top;
            save_current_config(app);
        }
        return 0;
    }
    case WM_CAPTURECHANGED: {
        if (app && app->dragging) {
            app->dragging = false;
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        if (app) {
            POINT pt;
            GetCursorPos(&pt);
            show_context_menu(app, pt.x, pt.y);
        }
        return 0;
    }
    case WM_APP_TRAYICON: {
        if (!app) break;
        UINT ev = LOWORD(lparam);
        if (ev == WM_LBUTTONUP) {
            set_widget_visible(app, !app->visible);
        } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            POINT pt;
            GetCursorPos(&pt);
            show_context_menu(app, pt.x, pt.y);
        }
        return 0;
    }
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool smon_win_app_init(SmonWinApp *app,
                       HINSTANCE hinstance,
                       const SmonConfig *initial_cfg,
                       const char *config_override) {
    memset(app, 0, sizeof(*app));
    app->hinstance = hinstance;
    app->cfg = *initial_cfg;
    app->config_path_override = config_override;
    app->visible = true;
    app->dpi_scale = 1.0f;

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS;
    InitCommonControlsEx(&icc);

    app->renderer = win_renderer_create();
    if (!app->renderer) return false;

    metrics_init(&app->metrics);
    app->cur_width = app->cfg.width;
    app->cur_height = render_calc_height(&app->metrics, &app->cfg);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = widget_wnd_proc;
    wc.hInstance = hinstance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SMON_WND_CLASS;
    RegisterClassExW(&wc);

    WNDCLASSEXW swc;
    memset(&swc, 0, sizeof(swc));
    swc.cbSize = sizeof(swc);
    swc.lpfnWndProc = settings_wnd_proc;
    swc.hInstance = hinstance;
    swc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    swc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    swc.lpszClassName = SMON_SETTINGS_CLASS;
    RegisterClassExW(&swc);

    app->msg_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    DWORD ex_style = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    if (app->cfg.always_on_top) ex_style |= WS_EX_TOPMOST;
    if (app->cfg.click_through) ex_style |= WS_EX_TRANSPARENT;

    app->hwnd = CreateWindowExW(ex_style, SMON_WND_CLASS, L"sMon",
                                WS_POPUP, 0, 0, app->cur_width, app->cur_height,
                                NULL, NULL, hinstance, app);
    if (!app->hwnd) {
        smon_win_app_shutdown(app);
        return false;
    }

    app->dpi_scale = query_window_dpi_scale(app->hwnd);

    /* Create and register notification area icon */
    int icon_sz = GetSystemMetrics(SM_CXICON);
    if (icon_sz < 32) icon_sz = 32;
    app->tray_icon = win_renderer_create_tray_icon(app->renderer, icon_sz);
    add_or_restore_tray_icon(app);

    apply_window_position(app);
    apply_window_layering(app);
    apply_click_through(app);
    ShowWindow(app->hwnd, SW_SHOWNOACTIVATE);
    redraw_widget(app);

    /* Quick second sample 150ms after startup so deltas populate promptly */
    Sleep(150);
    metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, app->cfg.show_gpu);
    redraw_widget(app);
    update_timer_state(app);

    return true;
}

void smon_win_app_shutdown(SmonWinApp *app) {
    if (!app) return;
    if (app->hwnd) {
        KillTimer(app->hwnd, TIMER_ID_TICK);
    }
    remove_tray_icon(app);
    if (app->tray_icon) {
        DestroyIcon(app->tray_icon);
        app->tray_icon = NULL;
    }
    if (app->settings_hwnd) {
        DestroyWindow(app->settings_hwnd);
        app->settings_hwnd = NULL;
    }
    if (app->hwnd) {
        DestroyWindow(app->hwnd);
        app->hwnd = NULL;
    }
    release_dib_buffer(app);
    if (app->ui_font) {
        DeleteObject(app->ui_font);
        app->ui_font = NULL;
    }
    if (app->ui_font_bold) {
        DeleteObject(app->ui_font_bold);
        app->ui_font_bold = NULL;
    }
    metrics_cleanup(&app->metrics);
    if (app->renderer) {
        win_renderer_destroy(app->renderer);
        app->renderer = NULL;
    }
}
