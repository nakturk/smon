#include "config.h"
#include "theme.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int clamp_int(int val, int lo, int hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static double clamp_double(double val, double lo, double hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

static char *trim_whitespace(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

static bool mkdir_p(const char *path, mode_t mode) {
    char tmp[PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return false;
    memcpy(tmp, path, len + 1);
    if (tmp[len - 1] == '/') tmp[len - 1] = '\0';

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return false;
    return true;
}

static bool get_xdg_config_dir(char *buf, size_t buf_len) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        int n = snprintf(buf, buf_len, "%s", xdg);
        return n > 0 && (size_t)n < buf_len;
    }
    const char *home = getenv("HOME");
    if (!home || !*home) return false;
    int n = snprintf(buf, buf_len, "%s/.config", home);
    return n > 0 && (size_t)n < buf_len;
}

bool config_get_default_path(char *buf, unsigned long buf_len) {
    char cfg_root[PATH_MAX];
    if (!get_xdg_config_dir(cfg_root, sizeof(cfg_root))) return false;
    int n = snprintf(buf, buf_len, "%s/smon/config.ini", cfg_root);
    return n > 0 && (unsigned long)n < buf_len;
}

void config_init_defaults(SmonConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->pos_x = -1;
    cfg->pos_y = -1;
    cfg->width = 308;
    cfg->theme_id = THEME_OBSIDIAN;
    cfg->opacity = 0.84;
    cfg->refresh_ms = 1000;
    cfg->locked = false;
    cfg->click_through = false;
    cfg->always_on_top = false;
    cfg->show_cpu = true;
    cfg->show_gpu = true;
    cfg->show_mem = true;
    cfg->show_swap = true;
    cfg->show_disk = true;
    cfg->show_net = true;
    snprintf(cfg->net_iface, sizeof(cfg->net_iface), "auto");
    cfg->max_mounts = 4;
}

void config_clamp(SmonConfig *cfg) {
    cfg->width = clamp_int(cfg->width, 260, 480);
    if (cfg->theme_id < 0 || cfg->theme_id >= THEME_COUNT) {
        cfg->theme_id = THEME_OBSIDIAN;
    }
    cfg->opacity = clamp_double(cfg->opacity, 0.25, 1.00);
    cfg->refresh_ms = clamp_int(cfg->refresh_ms, 250, 10000);
    cfg->max_mounts = clamp_int(cfg->max_mounts, 1, 8);
    if (cfg->net_iface[0] == '\0') {
        snprintf(cfg->net_iface, sizeof(cfg->net_iface), "auto");
    }
}

static bool parse_bool(const char *val) {
    if (!val) return false;
    return strcasecmp(val, "true") == 0 ||
           strcasecmp(val, "1") == 0 ||
           strcasecmp(val, "yes") == 0 ||
           strcasecmp(val, "on") == 0;
}

bool config_load(SmonConfig *cfg, const char *override_path) {
    config_init_defaults(cfg);

    char path[PATH_MAX];
    if (override_path && *override_path) {
        snprintf(path, sizeof(path), "%s", override_path);
    } else if (!config_get_default_path(path, sizeof(path))) {
        return false;
    }

    FILE *fp = fopen(path, "r");
    if (!fp) {
        return false;
    }

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *s = trim_whitespace(line);
        if (*s == '\0' || *s == '#' || *s == ';' || *s == '[') {
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_whitespace(s);
        char *val = trim_whitespace(eq + 1);

        if (strcmp(key, "pos_x") == 0) {
            cfg->pos_x = atoi(val);
        } else if (strcmp(key, "pos_y") == 0) {
            cfg->pos_y = atoi(val);
        } else if (strcmp(key, "width") == 0) {
            cfg->width = atoi(val);
        } else if (strcmp(key, "theme") == 0) {
            cfg->theme_id = theme_from_name(val);
        } else if (strcmp(key, "opacity") == 0) {
            cfg->opacity = strtod(val, NULL);
        } else if (strcmp(key, "refresh_ms") == 0) {
            cfg->refresh_ms = atoi(val);
        } else if (strcmp(key, "locked") == 0) {
            cfg->locked = parse_bool(val);
        } else if (strcmp(key, "click_through") == 0) {
            cfg->click_through = parse_bool(val);
        } else if (strcmp(key, "always_on_top") == 0) {
            cfg->always_on_top = parse_bool(val);
        } else if (strcmp(key, "show_cpu") == 0) {
            cfg->show_cpu = parse_bool(val);
        } else if (strcmp(key, "show_gpu") == 0) {
            cfg->show_gpu = parse_bool(val);
        } else if (strcmp(key, "show_mem") == 0) {
            cfg->show_mem = parse_bool(val);
        } else if (strcmp(key, "show_swap") == 0) {
            cfg->show_swap = parse_bool(val);
        } else if (strcmp(key, "show_disk") == 0) {
            cfg->show_disk = parse_bool(val);
        } else if (strcmp(key, "show_net") == 0) {
            cfg->show_net = parse_bool(val);
        } else if (strcmp(key, "net_iface") == 0) {
            snprintf(cfg->net_iface, sizeof(cfg->net_iface), "%s", val);
        } else if (strcmp(key, "max_mounts") == 0) {
            cfg->max_mounts = atoi(val);
        }
    }
    fclose(fp);

    config_clamp(cfg);
    return true;
}

bool config_save(const SmonConfig *cfg, const char *override_path) {
    char path[PATH_MAX];
    if (override_path && *override_path) {
        snprintf(path, sizeof(path), "%s", override_path);
    } else if (!config_get_default_path(path, sizeof(path))) {
        return false;
    }

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (!mkdir_p(dir, 0755)) return false;
    }

    char tmp_path[PATH_MAX];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return false;

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) return false;

    const SmonTheme *theme = theme_get(cfg->theme_id);
    fprintf(fp,
            "# sMon configuration\n"
            "[widget]\n"
            "pos_x = %d\n"
            "pos_y = %d\n"
            "width = %d\n"
            "theme = %s\n"
            "opacity = %.2f\n"
            "refresh_ms = %d\n"
            "locked = %s\n"
            "click_through = %s\n"
            "always_on_top = %s\n"
            "show_cpu = %s\n"
            "show_gpu = %s\n"
            "show_mem = %s\n"
            "show_swap = %s\n"
            "show_disk = %s\n"
            "show_net = %s\n"
            "net_iface = %s\n"
            "max_mounts = %d\n",
            cfg->pos_x,
            cfg->pos_y,
            cfg->width,
            theme->id_str,
            cfg->opacity,
            cfg->refresh_ms,
            cfg->locked ? "true" : "false",
            cfg->click_through ? "true" : "false",
            cfg->always_on_top ? "true" : "false",
            cfg->show_cpu ? "true" : "false",
            cfg->show_gpu ? "true" : "false",
            cfg->show_mem ? "true" : "false",
            cfg->show_swap ? "true" : "false",
            cfg->show_disk ? "true" : "false",
            cfg->show_net ? "true" : "false",
            cfg->net_iface,
            cfg->max_mounts);

    if (fclose(fp) != 0) {
        unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return false;
    }
    return true;
}

static bool get_autostart_path(char *buf, size_t buf_len) {
    char cfg_root[PATH_MAX];
    if (!get_xdg_config_dir(cfg_root, sizeof(cfg_root))) return false;
    int n = snprintf(buf, buf_len, "%s/autostart/smon.desktop", cfg_root);
    return n > 0 && (size_t)n < buf_len;
}

bool config_autostart_is_enabled(void) {
    char path[PATH_MAX];
    if (!get_autostart_path(path, sizeof(path))) return false;
    return access(path, F_OK) == 0;
}

bool config_autostart_set(bool enable) {
    char path[PATH_MAX];
    if (!get_autostart_path(path, sizeof(path))) return false;

    if (!enable) {
        if (unlink(path) == 0 || errno == ENOENT) return true;
        return false;
    }

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (!mkdir_p(dir, 0755)) return false;
    }

    char exec_path[PATH_MAX];
    const char *home = getenv("HOME");
    bool have_exec = false;

    if (home && *home) {
        int n = snprintf(exec_path, sizeof(exec_path), "%s/.local/bin/smon", home);
        if (n > 0 && (size_t)n < sizeof(exec_path) && access(exec_path, X_OK) == 0) {
            have_exec = true;
        }
    }
    if (!have_exec) {
        ssize_t len = readlink("/proc/self/exe", exec_path, sizeof(exec_path) - 1);
        if (len > 0) {
            exec_path[len] = '\0';
            have_exec = true;
        }
    }
    if (!have_exec) {
        snprintf(exec_path, sizeof(exec_path), "smon");
    }

    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fprintf(fp,
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=sMon\n"
            "Comment=Lightweight Linux Desktop Resource Monitor\n"
            "Exec=%s\n"
            "Terminal=false\n"
            "Categories=System;Monitor;\n"
            "X-GNOME-Autostart-enabled=true\n"
            "StartupNotify=false\n",
            exec_path);
    return fclose(fp) == 0;
}
