#ifndef SMON_WINDOW_H
#define SMON_WINDOW_H

#include "config.h"
#include "metrics.h"

#include <gtk/gtk.h>

typedef struct {
    GtkWidget *window;
    GtkWidget *drawing_area;
    guint timer_id;

    SmonConfig cfg;
    SmonMetrics metrics;
    const char *config_path_override;

    int cur_width;
    int cur_height;
    bool visible;

    bool dragging;
    int drag_start_root_x;
    int drag_start_root_y;
    int drag_win_x;
    int drag_win_y;

    void *tray_icon; /* GtkStatusIcon* */
    GtkWidget *settings_dialog;
    bool updating_settings;
} SmonApp;

bool smon_app_init(SmonApp *app, const SmonConfig *initial_cfg, const char *config_override);
void smon_app_shutdown(SmonApp *app);

#endif
