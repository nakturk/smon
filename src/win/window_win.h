#ifndef SMON_WINDOW_WIN_H
#define SMON_WINDOW_WIN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>

#include "../config.h"
#include "../metrics.h"
#include "render_win.h"

/* Main Windows application state for the desktop widget, tray icon, and settings dialog */
typedef struct {
    HINSTANCE hinstance;
    HWND hwnd;
    HWND settings_hwnd;
    HFONT ui_font;
    HFONT ui_font_bold;

    SmonWinRenderer *renderer;
    SmonConfig cfg;
    SmonMetrics metrics;
    const char *config_path_override;

    int cur_width;
    int cur_height;
    float dpi_scale;
    bool visible;

    /* Back-buffer 32bpp top-down DIB for UpdateLayeredWindow */
    HDC mem_dc;
    HBITMAP dib_bmp;
    HBITMAP old_bmp;
    void *dib_bits;
    int dib_w;
    int dib_h;

    /* Dragging state in physical screen pixels */
    bool dragging;
    POINT drag_start_cursor;
    POINT drag_start_win;

    /* Tray icon state */
    HICON tray_icon;
    bool tray_added;
    UINT msg_taskbar_created;

    /* Settings dialog guard and live labels */
    bool updating_settings;
    HWND lbl_opacity_val;
} SmonWinApp;

bool smon_win_app_init(SmonWinApp *app,
                       HINSTANCE hinstance,
                       const SmonConfig *initial_cfg,
                       const char *config_override);
void smon_win_app_shutdown(SmonWinApp *app);

#endif
