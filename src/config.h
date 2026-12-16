#ifndef SMON_CONFIG_H
#define SMON_CONFIG_H

#include <stdbool.h>

typedef struct {
    int pos_x;
    int pos_y;
    int width;
    int theme_id;
    double opacity;
    int refresh_ms;
    bool locked;
    bool click_through;
    bool always_on_top;
    bool show_cpu;
    bool show_gpu;
    bool show_mem;
    bool show_swap;
    bool show_disk;
    bool show_net;
    char net_iface[64];
    bool net_unit_bits; /* false = Bytes/s, true = Bits/s */
    int max_mounts;
} SmonConfig;

void config_init_defaults(SmonConfig *cfg);
void config_clamp(SmonConfig *cfg);
bool config_get_default_path(char *buf, unsigned long buf_len);
bool config_load(SmonConfig *cfg, const char *override_path);
bool config_save(const SmonConfig *cfg, const char *override_path);
bool config_autostart_is_enabled(void);
bool config_autostart_set(bool enable);

#endif
