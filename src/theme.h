#ifndef SMON_THEME_H
#define SMON_THEME_H

typedef struct {
    double r;
    double g;
    double b;
    double a;
} SmonRGBA;

typedef enum {
    THEME_OBSIDIAN = 0,
    THEME_NORD,
    THEME_GRUVBOX,
    THEME_DRACULA,
    THEME_LIGHT,
    THEME_COUNT
} SmonThemeId;

typedef struct {
    const char *name;
    const char *id_str;

    SmonRGBA card_bg;
    SmonRGBA card_border;
    SmonRGBA card_highlight;
    SmonRGBA shadow_color;

    SmonRGBA text_primary;
    SmonRGBA text_secondary;
    SmonRGBA text_muted;

    SmonRGBA track_bg;
    SmonRGBA grid_line;

    SmonRGBA cpu_color;
    SmonRGBA gpu_color;
    SmonRGBA gpu_vram_color;
    SmonRGBA mem_color;
    SmonRGBA mem_cache_color;
    SmonRGBA swap_color;
    SmonRGBA disk_read_color;
    SmonRGBA disk_write_color;
    SmonRGBA net_down_color;
    SmonRGBA net_up_color;

    SmonRGBA warn_color;
    SmonRGBA crit_color;
} SmonTheme;

const SmonTheme *theme_get(int id);
int theme_from_name(const char *name);

#endif
