#include "window.h"
#include "render.h"
#include "theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

static void update_timer_state(SmonApp *app);

static void get_primary_workarea(GdkWindow *gdk_win, GdkRectangle *rect) {
    GdkDisplay *disp = gdk_display_get_default();
    GdkMonitor *mon = NULL;
    if (gdk_win) {
        mon = gdk_display_get_monitor_at_window(disp, gdk_win);
    }
    if (!mon) {
        mon = gdk_display_get_primary_monitor(disp);
    }
    if (!mon) {
        mon = gdk_display_get_monitor(disp, 0);
    }
    if (mon) {
        gdk_monitor_get_workarea(mon, rect);
    } else {
        rect->x = 0;
        rect->y = 0;
        rect->width = 1920;
        rect->height = 1080;
    }
}

static void apply_window_layering(SmonApp *app) {
    GtkWindow *win = GTK_WINDOW(app->window);
    if (app->cfg.always_on_top) {
        gtk_window_set_keep_below(win, FALSE);
        gtk_window_set_keep_above(win, TRUE);
    } else {
        gtk_window_set_keep_above(win, FALSE);
        gtk_window_set_keep_below(win, TRUE);
    }
    gtk_window_stick(win);
}

static void apply_click_through(SmonApp *app) {
    if (!gtk_widget_get_realized(app->window)) return;
    if (app->cfg.click_through) {
        cairo_region_t *empty = cairo_region_create();
        gtk_widget_input_shape_combine_region(app->window, empty);
        cairo_region_destroy(empty);
    } else {
        gtk_widget_input_shape_combine_region(app->window, NULL);
    }
}

static void apply_window_position(SmonApp *app) {
    GdkRectangle area;
    get_primary_workarea(gtk_widget_get_window(app->window), &area);

    int x = app->cfg.pos_x;
    int y = app->cfg.pos_y;
    if (x < 0 || y < 0) {
        x = area.x + area.width - app->cur_width - 20;
        y = area.y + 20;
        app->cfg.pos_x = x;
        app->cfg.pos_y = y;
    } else {
        int max_x = area.x + area.width - 40;
        int max_y = area.y + area.height - 40;
        if (x < area.x - app->cur_width + 40) x = area.x;
        if (y < area.y) y = area.y;
        if (x > max_x) x = max_x;
        if (y > max_y) y = max_y;
    }

    gtk_window_move(GTK_WINDOW(app->window), x, y);
}

static void sync_window_size(SmonApp *app) {
    int target_w = app->cfg.width;
    int target_h = render_calc_height(&app->metrics, &app->cfg);
    if (target_w != app->cur_width || target_h != app->cur_height) {
        app->cur_width = target_w;
        app->cur_height = target_h;
        gtk_widget_set_size_request(app->drawing_area, target_w, target_h);
        gtk_window_resize(GTK_WINDOW(app->window), target_w, target_h);
    }
}

static gboolean on_tick(gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (!app->visible) {
        app->timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, app->cfg.show_gpu);
    sync_window_size(app);
    gtk_widget_queue_draw(app->drawing_area);
    return G_SOURCE_CONTINUE;
}

static void update_timer_state(SmonApp *app) {
    if (app->timer_id != 0) {
        g_source_remove(app->timer_id);
        app->timer_id = 0;
    }
    if (app->visible) {
        app->timer_id = g_timeout_add((guint)app->cfg.refresh_ms, on_tick, app);
    }
}

static void set_widget_visible(SmonApp *app, bool show) {
    if (app->visible == show) return;
    app->visible = show;
    if (show) {
        metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, app->cfg.show_gpu);
        sync_window_size(app);
        gtk_widget_show_all(app->window);
        apply_window_layering(app);
        apply_click_through(app);
        apply_window_position(app);
        gtk_widget_queue_draw(app->drawing_area);
    } else {
        gtk_widget_hide(app->window);
    }
    update_timer_state(app);
}

static void save_current_config(const SmonApp *app) {
    config_save(&app->cfg, app->config_path_override);
}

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
    {CARD_CPU, "CPU"},
    {CARD_GPU, "GPU"},
    {CARD_MEM, "Bellek (Memory)"},
    {CARD_SWAP, "Takas (Swap)"},
    {CARD_DISK, "Disk"},
    {CARD_NET, "Ağ (Network)"},
};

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

static void apply_card_visibility_change(SmonApp *app, bool enabled_gpu) {
    if (enabled_gpu && !app->metrics.gpu_available) {
        metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, true);
    }
    sync_window_size(app);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

/* Menu callbacks */
static void on_menu_toggle_visible(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    SmonApp *app = (SmonApp *)user_data;
    set_widget_visible(app, !app->visible);
}

static void on_menu_toggle_top(GtkCheckMenuItem *item, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    app->cfg.always_on_top = gtk_check_menu_item_get_active(item);
    apply_window_layering(app);
    if (app->cfg.always_on_top && app->visible) {
        gtk_window_present(GTK_WINDOW(app->window));
    }
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_menu_toggle_lock(GtkCheckMenuItem *item, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    app->cfg.locked = gtk_check_menu_item_get_active(item);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_menu_toggle_click_through(GtkCheckMenuItem *item, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    app->cfg.click_through = gtk_check_menu_item_get_active(item);
    apply_click_through(app);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_menu_select_theme(GtkCheckMenuItem *item, gpointer user_data) {
    if (!gtk_check_menu_item_get_active(item)) return;
    SmonApp *app = (SmonApp *)user_data;
    int tid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "theme_id"));
    if (tid >= 0 && tid < THEME_COUNT) {
        app->cfg.theme_id = tid;
        gtk_widget_queue_draw(app->drawing_area);
        save_current_config(app);
    }
}

static void on_menu_select_opacity(GtkCheckMenuItem *item, gpointer user_data) {
    if (!gtk_check_menu_item_get_active(item)) return;
    SmonApp *app = (SmonApp *)user_data;
    int pct = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "opacity_pct"));
    if (pct >= 25 && pct <= 100) {
        app->cfg.opacity = (double)pct / 100.0;
        gtk_widget_queue_draw(app->drawing_area);
        save_current_config(app);
    }
}

static void on_menu_select_refresh(GtkCheckMenuItem *item, gpointer user_data) {
    if (!gtk_check_menu_item_get_active(item)) return;
    SmonApp *app = (SmonApp *)user_data;
    int ms = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "refresh_ms"));
    if (ms >= 250 && ms <= 10000) {
        app->cfg.refresh_ms = ms;
        update_timer_state(app);
        save_current_config(app);
    }
}

/* Toggle network speed display unit between Bytes/s and Bits/s from context menu */
static void on_menu_select_net_unit(GtkCheckMenuItem *item, gpointer user_data) {
    if (!gtk_check_menu_item_get_active(item)) return;
    SmonApp *app = (SmonApp *)user_data;
    bool use_bits = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "net_unit_bits")) != 0;
    app->cfg.net_unit_bits = use_bits;
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_menu_toggle_autostart(GtkCheckMenuItem *item, gpointer user_data) {
    (void)user_data;
    bool enable = gtk_check_menu_item_get_active(item);
    config_autostart_set(enable);
}

static void on_menu_reset_pos(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    SmonApp *app = (SmonApp *)user_data;
    app->cfg.pos_x = -1;
    app->cfg.pos_y = -1;
    apply_window_position(app);
    save_current_config(app);
}

static void on_menu_toggle_card(GtkCheckMenuItem *item, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    int cid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "card_id"));
    bool *flag = get_card_flag(&app->cfg, cid);
    if (!flag) return;
    bool active = gtk_check_menu_item_get_active(item);
    *flag = active;
    apply_card_visibility_change(app, cid == CARD_GPU && active);
}

static void on_settings_card_toggled(GtkToggleButton *btn, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    int cid = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "card_id"));
    bool *flag = get_card_flag(&app->cfg, cid);
    if (!flag) return;
    bool active = gtk_toggle_button_get_active(btn);
    *flag = active;
    apply_card_visibility_change(app, cid == CARD_GPU && active);
}

static void on_settings_theme_changed(GtkComboBox *combo, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    int tid = gtk_combo_box_get_active(combo);
    if (tid >= 0 && tid < THEME_COUNT) {
        app->cfg.theme_id = tid;
        gtk_widget_queue_draw(app->drawing_area);
        save_current_config(app);
    }
}

static void on_settings_opacity_changed(GtkRange *range, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    int pct = (int)lround(gtk_range_get_value(range));
    if (pct >= 50 && pct <= 100) {
        app->cfg.opacity = (double)pct / 100.0;
        gtk_widget_queue_draw(app->drawing_area);
        save_current_config(app);
    }
}

static const int g_refresh_ms_vals[4] = {500, 1000, 2000, 5000};
static const char *const g_refresh_lbls[4] = {"0.5 sn", "1 sn", "2 sn", "5 sn"};
static const char *const g_net_unit_lbls[2] = {"Byte/sn (B/s)", "Bit/sn (bps)"};

static void on_settings_refresh_changed(GtkComboBox *combo, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    int idx = gtk_combo_box_get_active(combo);
    if (idx >= 0 && idx < 4) {
        app->cfg.refresh_ms = g_refresh_ms_vals[idx];
        update_timer_state(app);
        save_current_config(app);
    }
}

/* Update network speed unit from the Settings dialog combo box */
static void on_settings_net_unit_changed(GtkComboBox *combo, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    int idx = gtk_combo_box_get_active(combo);
    if (idx >= 0 && idx < 2) {
        app->cfg.net_unit_bits = (idx == 1);
        gtk_widget_queue_draw(app->drawing_area);
        save_current_config(app);
    }
}

static void on_settings_width_changed(GtkSpinButton *spin, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    app->cfg.width = gtk_spin_button_get_value_as_int(spin);
    config_clamp(&app->cfg);
    sync_window_size(app);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_settings_top_toggled(GtkToggleButton *btn, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    app->cfg.always_on_top = gtk_toggle_button_get_active(btn);
    apply_window_layering(app);
    if (app->cfg.always_on_top && app->visible) {
        gtk_window_present(GTK_WINDOW(app->window));
    }
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_settings_lock_toggled(GtkToggleButton *btn, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    app->cfg.locked = gtk_toggle_button_get_active(btn);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_settings_ct_toggled(GtkToggleButton *btn, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    app->cfg.click_through = gtk_toggle_button_get_active(btn);
    apply_click_through(app);
    gtk_widget_queue_draw(app->drawing_area);
    save_current_config(app);
}

static void on_settings_autostart_toggled(GtkToggleButton *btn, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    if (app->updating_settings) return;
    config_autostart_set(gtk_toggle_button_get_active(btn));
}

static void on_settings_dialog_response(GtkDialog *dlg, gint resp, gpointer user_data) {
    (void)resp;
    (void)user_data;
    gtk_widget_destroy(GTK_WIDGET(dlg));
}

static void on_settings_dialog_destroy(GtkWidget *dlg, gpointer user_data) {
    (void)dlg;
    SmonApp *app = (SmonApp *)user_data;
    app->settings_dialog = NULL;
}

static void open_settings_dialog(SmonApp *app) {
    if (app->settings_dialog) {
        gtk_window_present(GTK_WINDOW(app->settings_dialog));
        return;
    }

    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        "sMon Ayarları", NULL, 0, "Kapat", GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_resizable(GTK_WINDOW(dlg), FALSE);
    gtk_window_set_position(GTK_WINDOW(dlg), GTK_WIN_POS_CENTER);
    gtk_container_set_border_width(GTK_CONTAINER(dlg), 8);
    app->settings_dialog = dlg;

    g_signal_connect(dlg, "response", G_CALLBACK(on_settings_dialog_response), app);
    g_signal_connect(dlg, "destroy", G_CALLBACK(on_settings_dialog_destroy), app);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 8);
    gtk_box_pack_start(GTK_BOX(content), vbox, TRUE, TRUE, 0);

    app->updating_settings = true;

    /* Section 1: Görünür Kartlar */
    GtkWidget *lbl_cards = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(lbl_cards), "<b>Görünür Kartlar</b>");
    gtk_widget_set_halign(lbl_cards, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(vbox), lbl_cards, FALSE, FALSE, 0);

    GtkWidget *cards_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(cards_grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(cards_grid), 18);
    gtk_box_pack_start(GTK_BOX(vbox), cards_grid, FALSE, FALSE, 0);

    for (int i = 0; i < CARD_COUNT; i++) {
        GtkWidget *cb = gtk_check_button_new_with_label(g_card_defs[i].label);
        bool *flag = get_card_flag(&app->cfg, g_card_defs[i].id);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), flag ? *flag : TRUE);
        g_object_set_data(G_OBJECT(cb), "card_id", GINT_TO_POINTER(g_card_defs[i].id));
        g_signal_connect(cb, "toggled", G_CALLBACK(on_settings_card_toggled), app);
        gtk_grid_attach(GTK_GRID(cards_grid), cb, i % 2, i / 2, 1, 1);
    }

    gtk_box_pack_start(GTK_BOX(vbox), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),
                       FALSE, FALSE, 2);

    /* Section 2: Görünüm ve Davranış */
    GtkWidget *lbl_gen = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(lbl_gen), "<b>Görünüm ve Davranış</b>");
    gtk_widget_set_halign(lbl_gen, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(vbox), lbl_gen, FALSE, FALSE, 0);

    GtkWidget *gen_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(gen_grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(gen_grid), 12);
    gtk_box_pack_start(GTK_BOX(vbox), gen_grid, FALSE, FALSE, 0);

    /* Tema */
    GtkWidget *l_theme = gtk_label_new("Tema:");
    gtk_widget_set_halign(l_theme, GTK_ALIGN_START);
    GtkWidget *c_theme = gtk_combo_box_text_new();
    for (int i = 0; i < THEME_COUNT; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c_theme), theme_get(i)->name);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(c_theme), app->cfg.theme_id);
    g_signal_connect(c_theme, "changed", G_CALLBACK(on_settings_theme_changed), app);
    gtk_grid_attach(GTK_GRID(gen_grid), l_theme, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(gen_grid), c_theme, 1, 0, 1, 1);

    /* Opaklık */
    GtkWidget *l_op = gtk_label_new("Opaklık (%):");
    gtk_widget_set_halign(l_op, GTK_ALIGN_START);
    GtkWidget *s_op = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 50.0, 100.0, 5.0);
    gtk_scale_set_digits(GTK_SCALE(s_op), 0);
    gtk_widget_set_hexpand(s_op, TRUE);
    gtk_range_set_value(GTK_RANGE(s_op), lround(app->cfg.opacity * 100.0));
    g_signal_connect(s_op, "value-changed", G_CALLBACK(on_settings_opacity_changed), app);
    gtk_grid_attach(GTK_GRID(gen_grid), l_op, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(gen_grid), s_op, 1, 1, 1, 1);

    /* Yenileme Hızı */
    GtkWidget *l_rf = gtk_label_new("Yenileme Hızı:");
    gtk_widget_set_halign(l_rf, GTK_ALIGN_START);
    GtkWidget *c_rf = gtk_combo_box_text_new();
    int best_rf = 1;
    int best_diff = 999999;
    for (int i = 0; i < 4; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c_rf), g_refresh_lbls[i]);
        int d = abs(app->cfg.refresh_ms - g_refresh_ms_vals[i]);
        if (d < best_diff) { best_diff = d; best_rf = i; }
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(c_rf), best_rf);
    g_signal_connect(c_rf, "changed", G_CALLBACK(on_settings_refresh_changed), app);
    gtk_grid_attach(GTK_GRID(gen_grid), l_rf, 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(gen_grid), c_rf, 1, 2, 1, 1);

    /* Genişlik */
    GtkWidget *l_w = gtk_label_new("Genişlik (px):");
    gtk_widget_set_halign(l_w, GTK_ALIGN_START);
    GtkWidget *sp_w = gtk_spin_button_new_with_range(260.0, 480.0, 4.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(sp_w), (double)app->cfg.width);
    g_signal_connect(sp_w, "value-changed", G_CALLBACK(on_settings_width_changed), app);
    gtk_grid_attach(GTK_GRID(gen_grid), l_w, 0, 3, 1, 1);
    gtk_grid_attach(GTK_GRID(gen_grid), sp_w, 1, 3, 1, 1);

    /* Ağ Birimi (Byte/sn vs Bit/sn) */
    GtkWidget *l_nu = gtk_label_new("Ağ Birimi:");
    gtk_widget_set_halign(l_nu, GTK_ALIGN_START);
    GtkWidget *c_nu = gtk_combo_box_text_new();
    for (int i = 0; i < 2; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c_nu), g_net_unit_lbls[i]);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(c_nu), app->cfg.net_unit_bits ? 1 : 0);
    g_signal_connect(c_nu, "changed", G_CALLBACK(on_settings_net_unit_changed), app);
    gtk_grid_attach(GTK_GRID(gen_grid), l_nu, 0, 4, 1, 1);
    gtk_grid_attach(GTK_GRID(gen_grid), c_nu, 1, 4, 1, 1);

    /* Behavior checkboxes */
    GtkWidget *cb_top = gtk_check_button_new_with_label("Her Zaman Üstte");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb_top), app->cfg.always_on_top);
    g_signal_connect(cb_top, "toggled", G_CALLBACK(on_settings_top_toggled), app);
    gtk_box_pack_start(GTK_BOX(vbox), cb_top, FALSE, FALSE, 0);

    GtkWidget *cb_lock = gtk_check_button_new_with_label("Pozisyonu Kilitle");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb_lock), app->cfg.locked);
    g_signal_connect(cb_lock, "toggled", G_CALLBACK(on_settings_lock_toggled), app);
    gtk_box_pack_start(GTK_BOX(vbox), cb_lock, FALSE, FALSE, 0);

    GtkWidget *cb_ct = gtk_check_button_new_with_label("Tıklama Geçirgen (Click-Through)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb_ct), app->cfg.click_through);
    g_signal_connect(cb_ct, "toggled", G_CALLBACK(on_settings_ct_toggled), app);
    gtk_box_pack_start(GTK_BOX(vbox), cb_ct, FALSE, FALSE, 0);

    GtkWidget *cb_auto = gtk_check_button_new_with_label("Başlangıçta Çalıştır");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb_auto), config_autostart_is_enabled());
    g_signal_connect(cb_auto, "toggled", G_CALLBACK(on_settings_autostart_toggled), app);
    gtk_box_pack_start(GTK_BOX(vbox), cb_auto, FALSE, FALSE, 0);

    app->updating_settings = false;
    gtk_widget_show_all(dlg);
}

static void on_menu_open_settings(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    SmonApp *app = (SmonApp *)user_data;
    open_settings_dialog(app);
}

static void on_menu_reload_cfg(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    SmonApp *app = (SmonApp *)user_data;
    if (app->settings_dialog) {
        gtk_widget_destroy(app->settings_dialog);
    }
    config_load(&app->cfg, app->config_path_override);
    if (app->cfg.show_gpu && !app->metrics.gpu_available) {
        metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, true);
    }
    sync_window_size(app);
    apply_window_layering(app);
    apply_click_through(app);
    apply_window_position(app);
    update_timer_state(app);
    gtk_widget_queue_draw(app->drawing_area);
}

static void on_menu_quit(GtkMenuItem *item, gpointer user_data) {
    (void)item;
    (void)user_data;
    gtk_main_quit();
}

static GtkWidget *build_context_menu(SmonApp *app) {
    GtkWidget *menu = gtk_menu_new();

    GtkWidget *mi_vis = gtk_menu_item_new_with_label(app->visible ? "Gizle" : "Göster");
    g_signal_connect(mi_vis, "activate", G_CALLBACK(on_menu_toggle_visible), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_vis);

    GtkWidget *mi_top = gtk_check_menu_item_new_with_label("Her Zaman Üstte");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi_top), app->cfg.always_on_top);
    g_signal_connect(mi_top, "toggled", G_CALLBACK(on_menu_toggle_top), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_top);

    GtkWidget *mi_lock = gtk_check_menu_item_new_with_label("Pozisyonu Kilitle");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi_lock), app->cfg.locked);
    g_signal_connect(mi_lock, "toggled", G_CALLBACK(on_menu_toggle_lock), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_lock);

    GtkWidget *mi_ct = gtk_check_menu_item_new_with_label("Tıklama Geçirgen (Click-Through)");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi_ct), app->cfg.click_through);
    g_signal_connect(mi_ct, "toggled", G_CALLBACK(on_menu_toggle_click_through), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_ct);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    /* Cards visibility submenu */
    {
        GtkWidget *mi_cards = gtk_menu_item_new_with_label("Kartlar");
        GtkWidget *sub = gtk_menu_new();
        for (int i = 0; i < CARD_COUNT; i++) {
            GtkWidget *cb = gtk_check_menu_item_new_with_label(g_card_defs[i].label);
            bool *flag = get_card_flag(&app->cfg, g_card_defs[i].id);
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(cb), flag ? *flag : TRUE);
            g_object_set_data(G_OBJECT(cb), "card_id", GINT_TO_POINTER(g_card_defs[i].id));
            g_signal_connect(cb, "toggled", G_CALLBACK(on_menu_toggle_card), app);
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), cb);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_cards), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_cards);
    }

    GtkWidget *mi_settings = gtk_menu_item_new_with_label("Ayarlar...");
    g_signal_connect(mi_settings, "activate", G_CALLBACK(on_menu_open_settings), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_settings);

    /* Theme submenu */
    {
        GtkWidget *mi_theme = gtk_menu_item_new_with_label("Tema");
        GtkWidget *sub = gtk_menu_new();
        GSList *grp = NULL;
        for (int i = 0; i < THEME_COUNT; i++) {
            const SmonTheme *t = theme_get(i);
            GtkWidget *r = gtk_radio_menu_item_new_with_label(grp, t->name);
            grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
            g_object_set_data(G_OBJECT(r), "theme_id", GINT_TO_POINTER(i));
            if (app->cfg.theme_id == i) {
                gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), TRUE);
            }
            g_signal_connect(r, "toggled", G_CALLBACK(on_menu_select_theme), app);
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_theme), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_theme);
    }

    /* Opacity submenu */
    {
        static const int op_vals[] = {50, 65, 75, 85, 95, 100};
        GtkWidget *mi_op = gtk_menu_item_new_with_label("Opaklık");
        GtkWidget *sub = gtk_menu_new();
        GSList *grp = NULL;
        int cur_pct = (int)lround(app->cfg.opacity * 100.0);
        int best_idx = 3;
        int best_diff = 999;
        for (int i = 0; i < 6; i++) {
            int d = abs(cur_pct - op_vals[i]);
            if (d < best_diff) { best_diff = d; best_idx = i; }
        }
        for (int i = 0; i < 6; i++) {
            char lbl[16];
            snprintf(lbl, sizeof(lbl), "%%%d", op_vals[i]);
            GtkWidget *r = gtk_radio_menu_item_new_with_label(grp, lbl);
            grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
            g_object_set_data(G_OBJECT(r), "opacity_pct", GINT_TO_POINTER(op_vals[i]));
            if (i == best_idx) {
                gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), TRUE);
            }
            g_signal_connect(r, "toggled", G_CALLBACK(on_menu_select_opacity), app);
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_op), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_op);
    }

    /* Refresh rate submenu */
    {
        static const int ms_vals[] = {500, 1000, 2000, 5000};
        static const char *const ms_lbls[] = {"0.5 sn", "1 sn", "2 sn", "5 sn"};
        GtkWidget *mi_rf = gtk_menu_item_new_with_label("Yenileme Hızı");
        GtkWidget *sub = gtk_menu_new();
        GSList *grp = NULL;
        int best_idx = 1;
        int best_diff = 999999;
        for (int i = 0; i < 4; i++) {
            int d = abs(app->cfg.refresh_ms - ms_vals[i]);
            if (d < best_diff) { best_diff = d; best_idx = i; }
        }
        for (int i = 0; i < 4; i++) {
            GtkWidget *r = gtk_radio_menu_item_new_with_label(grp, ms_lbls[i]);
            grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
            g_object_set_data(G_OBJECT(r), "refresh_ms", GINT_TO_POINTER(ms_vals[i]));
            if (i == best_idx) {
                gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), TRUE);
            }
            g_signal_connect(r, "toggled", G_CALLBACK(on_menu_select_refresh), app);
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_rf), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_rf);
    }

    /* Network unit submenu */
    {
        GtkWidget *mi_nu = gtk_menu_item_new_with_label("Ağ Birimi");
        GtkWidget *sub = gtk_menu_new();
        GSList *grp = NULL;
        int cur_idx = app->cfg.net_unit_bits ? 1 : 0;
        for (int i = 0; i < 2; i++) {
            GtkWidget *r = gtk_radio_menu_item_new_with_label(grp, g_net_unit_lbls[i]);
            grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
            g_object_set_data(G_OBJECT(r), "net_unit_bits", GINT_TO_POINTER(i));
            if (i == cur_idx) {
                gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), TRUE);
            }
            g_signal_connect(r, "toggled", G_CALLBACK(on_menu_select_net_unit), app);
            gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
        }
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi_nu), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_nu);
    }

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    GtkWidget *mi_auto = gtk_check_menu_item_new_with_label("Başlangıçta Çalıştır");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi_auto), config_autostart_is_enabled());
    g_signal_connect(mi_auto, "toggled", G_CALLBACK(on_menu_toggle_autostart), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_auto);

    GtkWidget *mi_reset = gtk_menu_item_new_with_label("Konumu Sıfırla");
    g_signal_connect(mi_reset, "activate", G_CALLBACK(on_menu_reset_pos), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_reset);

    GtkWidget *mi_reload = gtk_menu_item_new_with_label("Yapılandırmayı Yeniden Yükle");
    g_signal_connect(mi_reload, "activate", G_CALLBACK(on_menu_reload_cfg), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_reload);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    GtkWidget *mi_quit = gtk_menu_item_new_with_label("Çıkış");
    g_signal_connect(mi_quit, "activate", G_CALLBACK(on_menu_quit), app);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi_quit);

    gtk_widget_show_all(menu);
    return menu;
}

static gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    cairo_paint(cr);
    cairo_restore(cr);

    const SmonTheme *theme = theme_get(app->cfg.theme_id);
    render_widget(cr, w, h, &app->metrics, &app->cfg, theme);
    return FALSE;
}

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *ev, gpointer user_data) {
    (void)widget;
    SmonApp *app = (SmonApp *)user_data;

    if (ev->button == 3) {
        GtkWidget *menu = build_context_menu(app);
        g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)ev);
        return TRUE;
    }

    if (ev->button == 1 && !app->cfg.locked && !app->cfg.click_through) {
        int wx = 0, wy = 0;
        gtk_window_get_position(GTK_WINDOW(app->window), &wx, &wy);
        app->dragging = true;
        app->drag_start_root_x = (int)ev->x_root;
        app->drag_start_root_y = (int)ev->y_root;
        app->drag_win_x = wx;
        app->drag_win_y = wy;
        return TRUE;
    }

    return FALSE;
}

static gboolean on_motion_notify(GtkWidget *widget, GdkEventMotion *ev, gpointer user_data) {
    (void)widget;
    SmonApp *app = (SmonApp *)user_data;
    if (!app->dragging) return FALSE;

    int dx = (int)ev->x_root - app->drag_start_root_x;
    int dy = (int)ev->y_root - app->drag_start_root_y;
    gtk_window_move(GTK_WINDOW(app->window), app->drag_win_x + dx, app->drag_win_y + dy);
    return TRUE;
}

static gboolean on_button_release(GtkWidget *widget, GdkEventButton *ev, gpointer user_data) {
    (void)widget;
    SmonApp *app = (SmonApp *)user_data;
    if (ev->button == 1 && app->dragging) {
        app->dragging = false;
        int wx = 0, wy = 0;
        gtk_window_get_position(GTK_WINDOW(app->window), &wx, &wy);
        app->cfg.pos_x = wx;
        app->cfg.pos_y = wy;
        save_current_config(app);
        return TRUE;
    }
    return FALSE;
}

static void on_realize(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    SmonApp *app = (SmonApp *)user_data;
    apply_click_through(app);
}

static void on_tray_activate(GtkStatusIcon *icon, gpointer user_data) {
    (void)icon;
    SmonApp *app = (SmonApp *)user_data;
    set_widget_visible(app, !app->visible);
}

static void on_tray_popup(GtkStatusIcon *icon, guint button, guint activate_time,
                          gpointer user_data) {
    SmonApp *app = (SmonApp *)user_data;
    GtkWidget *menu = build_context_menu(app);
    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_menu_popup(GTK_MENU(menu), NULL, NULL, gtk_status_icon_position_menu, icon,
                   button, activate_time);
}

static GdkPixbuf *create_tray_pixbuf(void) {
    const int sz = 32;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, sz, sz);
    cairo_t *cr = cairo_create(surf);

    /* Rounded dark badge */
    const double r = 7.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, sz - 2 - r, 2 + r, r, -M_PI / 2.0, 0.0);
    cairo_arc(cr, sz - 2 - r, sz - 2 - r, r, 0.0, M_PI / 2.0);
    cairo_arc(cr, 2 + r, sz - 2 - r, r, M_PI / 2.0, M_PI);
    cairo_arc(cr, 2 + r, 2 + r, r, M_PI, 3.0 * M_PI / 2.0);
    cairo_close_path(cr);

    cairo_set_source_rgba(cr, 14.0 / 255.0, 18.0 / 255.0, 27.0 / 255.0, 0.96);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, 0.55);
    cairo_set_line_width(cr, 1.4);
    cairo_stroke(cr);

    /* Activity pulse waveform */
    cairo_move_to(cr, 6.0, 17.5);
    cairo_line_to(cr, 10.5, 17.5);
    cairo_line_to(cr, 13.5, 9.5);
    cairo_line_to(cr, 17.5, 22.5);
    cairo_line_to(cr, 21.0, 13.5);
    cairo_line_to(cr, 26.0, 17.5);
    cairo_set_source_rgba(cr, 56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, 1.0);
    cairo_set_line_width(cr, 2.2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    cairo_destroy(cr);
    GdkPixbuf *pb = gdk_pixbuf_get_from_surface(surf, 0, 0, sz, sz);
    cairo_surface_destroy(surf);
    return pb;
}

bool smon_app_init(SmonApp *app, const SmonConfig *initial_cfg, const char *config_override) {
    memset(app, 0, sizeof(*app));
    app->cfg = *initial_cfg;
    app->config_path_override = config_override;
    app->visible = true;

    metrics_init(&app->metrics);
    app->cur_width = app->cfg.width;
    app->cur_height = render_calc_height(&app->metrics, &app->cfg);

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app->window), "sMon");
    gtk_window_set_decorated(GTK_WINDOW(app->window), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(app->window), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(app->window), TRUE);
    gtk_window_set_resizable(GTK_WINDOW(app->window), FALSE);
    gtk_widget_set_app_paintable(app->window, TRUE);

    GdkScreen *screen = gtk_widget_get_screen(app->window);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual && gdk_screen_is_composited(screen)) {
        gtk_widget_set_visual(app->window, visual);
    }

    app->drawing_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->drawing_area, app->cur_width, app->cur_height);
    gtk_widget_add_events(app->drawing_area,
                          GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                          GDK_POINTER_MOTION_MASK);
    gtk_container_add(GTK_CONTAINER(app->window), app->drawing_area);

    g_signal_connect(app->window, "realize", G_CALLBACK(on_realize), app);
    g_signal_connect(app->drawing_area, "draw", G_CALLBACK(on_draw), app);
    g_signal_connect(app->drawing_area, "button-press-event", G_CALLBACK(on_button_press), app);
    g_signal_connect(app->drawing_area, "motion-notify-event", G_CALLBACK(on_motion_notify), app);
    g_signal_connect(app->drawing_area, "button-release-event", G_CALLBACK(on_button_release), app);
    g_signal_connect(app->window, "delete-event", G_CALLBACK(gtk_main_quit), NULL);

    /* Tray icon */
    GdkPixbuf *pb = create_tray_pixbuf();
    GtkStatusIcon *tray = gtk_status_icon_new_from_pixbuf(pb);
    g_object_unref(pb);
    gtk_status_icon_set_tooltip_text(tray, "sMon — Sistem Kaynak Monitörü");
    gtk_status_icon_set_visible(tray, TRUE);
    g_signal_connect(tray, "activate", G_CALLBACK(on_tray_activate), app);
    g_signal_connect(tray, "popup-menu", G_CALLBACK(on_tray_popup), app);
    app->tray_icon = tray;

    apply_window_layering(app);
    gtk_window_set_default_size(GTK_WINDOW(app->window), app->cur_width, app->cur_height);
    gtk_widget_show_all(app->window);
    apply_window_position(app);
    apply_click_through(app);

    /* Quick second sample 150ms after startup so deltas populate promptly */
    g_usleep(150000);
    metrics_update(&app->metrics, app->cfg.net_iface, app->cfg.max_mounts, app->cfg.show_gpu);
    sync_window_size(app);
    update_timer_state(app);

    return true;
}

void smon_app_shutdown(SmonApp *app) {
    if (app->timer_id != 0) {
        g_source_remove(app->timer_id);
        app->timer_id = 0;
    }
    if (app->settings_dialog) {
        gtk_widget_destroy(app->settings_dialog);
        app->settings_dialog = NULL;
    }
    if (app->tray_icon) {
        g_object_unref(app->tray_icon);
        app->tray_icon = NULL;
    }
    if (app->window) {
        gtk_widget_destroy(app->window);
        app->window = NULL;
    }
    metrics_cleanup(&app->metrics);
}

#pragma GCC diagnostic pop
