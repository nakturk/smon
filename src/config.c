#include "config.h"
#include "platform.h"
#include "theme.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Clamp integer value to [lo, hi] */
static int clamp_int(int val, int lo, int hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

/* Clamp floating-point value to [lo, hi] */
static double clamp_double(double val, double lo, double hi) {
    if (val < lo) return lo;
    if (val > hi) return hi;
    return val;
}

/* Trim leading and trailing whitespace in place */
static char *trim_whitespace(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

#ifdef _WIN32

/* Registry subkey and value name for Windows user-level autostart */
#define SMON_WIN_RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define SMON_WIN_RUN_VAL L"sMon"

/* Convert UTF-8 string to UTF-16 wide buffer */
static bool utf8_to_wide(const char *src, wchar_t *dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, (int)dst_cap);
    if (n <= 0) {
        /* Fallback to active ANSI codepage if input is not valid UTF-8 */
        n = MultiByteToWideChar(CP_ACP, 0, src, -1, dst, (int)dst_cap);
    }
    return n > 0;
}

/* Convert UTF-16 wide string to UTF-8 buffer */
static bool wide_to_utf8(const wchar_t *src, char *dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dst_cap, NULL, NULL);
    return n > 0;
}

/* Create directories recursively on Windows, handling both '/' and '\\' */
static bool mkdir_p_win(const char *path) {
    char tmp[SMON_PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return false;
    memcpy(tmp, path, len + 1);

    /* Strip trailing directory separators except drive root (e.g. "C:\") */
    while (len > 1 && (tmp[len - 1] == '\\' || tmp[len - 1] == '/')) {
        if (len == 3 && tmp[1] == ':') break;
        tmp[--len] = '\0';
    }

    size_t start = 0;
    if (len >= 2 && tmp[1] == ':') {
        start = (len >= 3 && (tmp[2] == '\\' || tmp[2] == '/')) ? 3 : 2;
    } else if (len >= 2 && (tmp[0] == '\\' || tmp[0] == '/') &&
               (tmp[1] == '\\' || tmp[1] == '/')) {
        start = 2;
    }

    for (size_t i = start; i < len; i++) {
        if (tmp[i] == '\\' || tmp[i] == '/') {
            char saved = tmp[i];
            tmp[i] = '\0';
            wchar_t wdir[SMON_PATH_MAX];
            if (utf8_to_wide(tmp, wdir, SMON_PATH_MAX)) {
                if (!CreateDirectoryW(wdir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
                    return false;
                }
            }
            tmp[i] = saved;
        }
    }

    wchar_t wfinal[SMON_PATH_MAX];
    if (!utf8_to_wide(tmp, wfinal, SMON_PATH_MAX)) return false;
    if (!CreateDirectoryW(wfinal, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

/* Open a UTF-8 file path using _wfopen on Windows */
static FILE *open_file_utf8(const char *path, const wchar_t *mode) {
    wchar_t wpath[SMON_PATH_MAX];
    if (!utf8_to_wide(path, wpath, SMON_PATH_MAX)) return NULL;
    return _wfopen(wpath, mode);
}

/* Resolve %APPDATA%\sMon\config.ini (fallback %USERPROFILE%\.config\smon\config.ini) */
bool config_get_default_path(char *buf, unsigned long buf_len) {
    wchar_t wenv[SMON_PATH_MAX];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", wenv, SMON_PATH_MAX);
    if (n > 0 && n < SMON_PATH_MAX) {
        char appdata[SMON_PATH_MAX];
        if (wide_to_utf8(wenv, appdata, sizeof(appdata))) {
            int written = snprintf(buf, buf_len, "%s\\sMon\\config.ini", appdata);
            return written > 0 && (unsigned long)written < buf_len;
        }
    }

    n = GetEnvironmentVariableW(L"USERPROFILE", wenv, SMON_PATH_MAX);
    if (n > 0 && n < SMON_PATH_MAX) {
        char home[SMON_PATH_MAX];
        if (wide_to_utf8(wenv, home, sizeof(home))) {
            int written = snprintf(buf, buf_len, "%s\\.config\\smon\\config.ini", home);
            return written > 0 && (unsigned long)written < buf_len;
        }
    }
    return false;
}

#else

/* Create directories recursively on POSIX */
static bool mkdir_p(const char *path, mode_t mode) {
    char tmp[SMON_PATH_MAX];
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

/* Resolve XDG config root ($XDG_CONFIG_HOME or $HOME/.config) */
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
    char cfg_root[SMON_PATH_MAX];
    if (!get_xdg_config_dir(cfg_root, sizeof(cfg_root))) return false;
    int n = snprintf(buf, buf_len, "%s/smon/config.ini", cfg_root);
    return n > 0 && (unsigned long)n < buf_len;
}

#endif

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
    cfg->net_unit_bits = false;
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
    return smon_strcasecmp(val, "true") == 0 ||
           smon_strcasecmp(val, "1") == 0 ||
           smon_strcasecmp(val, "yes") == 0 ||
           smon_strcasecmp(val, "on") == 0;
}

bool config_load(SmonConfig *cfg, const char *override_path) {
    config_init_defaults(cfg);

    char path[SMON_PATH_MAX];
    if (override_path && *override_path) {
        snprintf(path, sizeof(path), "%s", override_path);
    } else if (!config_get_default_path(path, sizeof(path))) {
        return false;
    }

#ifdef _WIN32
    FILE *fp = open_file_utf8(path, L"r");
#else
    FILE *fp = fopen(path, "r");
#endif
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
        } else if (strcmp(key, "net_unit") == 0) {
            /* Accept bits/bit/bps for bits-per-second mode; anything else defaults to bytes/s */
            cfg->net_unit_bits = (smon_strcasecmp(val, "bits") == 0 ||
                                  smon_strcasecmp(val, "bit") == 0 ||
                                  smon_strcasecmp(val, "bps") == 0);
        } else if (strcmp(key, "max_mounts") == 0) {
            cfg->max_mounts = atoi(val);
        }
    }
    fclose(fp);

    config_clamp(cfg);
    return true;
}

bool config_save(const SmonConfig *cfg, const char *override_path) {
    char path[SMON_PATH_MAX];
    if (override_path && *override_path) {
        snprintf(path, sizeof(path), "%s", override_path);
    } else if (!config_get_default_path(path, sizeof(path))) {
        return false;
    }

    char dir[SMON_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
#ifdef _WIN32
    char *slash_f = strrchr(dir, '/');
    char *slash_b = strrchr(dir, '\\');
    char *slash = (slash_b > slash_f) ? slash_b : slash_f;
    if (slash && slash != dir) {
        if (!(slash == dir + 2 && dir[1] == ':')) {
            *slash = '\0';
            if (!mkdir_p_win(dir)) return false;
        }
    }
#else
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (!mkdir_p(dir, 0755)) return false;
    }
#endif

    char tmp_path[SMON_PATH_MAX];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_path)) return false;

#ifdef _WIN32
    FILE *fp = open_file_utf8(tmp_path, L"w");
#else
    FILE *fp = fopen(tmp_path, "w");
#endif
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
            "net_unit = %s\n"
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
            cfg->net_unit_bits ? "bits" : "bytes",
            cfg->max_mounts);

#ifdef _WIN32
    wchar_t wtmp[SMON_PATH_MAX], wpath[SMON_PATH_MAX];
    if (fclose(fp) != 0 ||
        !utf8_to_wide(tmp_path, wtmp, SMON_PATH_MAX) ||
        !utf8_to_wide(path, wpath, SMON_PATH_MAX)) {
        if (utf8_to_wide(tmp_path, wtmp, SMON_PATH_MAX)) DeleteFileW(wtmp);
        return false;
    }
    /* MoveFileExW with MOVEFILE_REPLACE_EXISTING avoids rename() failure when target exists */
    if (!MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(wtmp);
        return false;
    }
#else
    if (fclose(fp) != 0) {
        unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return false;
    }
#endif
    return true;
}

#ifdef _WIN32

bool config_autostart_is_enabled(void) {
    HKEY hkey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, SMON_WIN_RUN_KEY, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LSTATUS st = RegQueryValueExW(hkey, SMON_WIN_RUN_VAL, NULL, &type, NULL, &size);
    RegCloseKey(hkey);
    return (st == ERROR_SUCCESS) && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t);
}

bool config_autostart_set(bool enable) {
    HKEY hkey = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, SMON_WIN_RUN_KEY, 0, NULL,
                          REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hkey, NULL) != ERROR_SUCCESS) {
        return false;
    }

    bool ok = false;
    if (!enable) {
        LSTATUS st = RegDeleteValueW(hkey, SMON_WIN_RUN_VAL);
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    } else {
        wchar_t exe_path[SMON_PATH_MAX];
        DWORD n = GetModuleFileNameW(NULL, exe_path, SMON_PATH_MAX);
        if (n > 0 && n < SMON_PATH_MAX) {
            wchar_t cmd[SMON_PATH_MAX + 4];
            int cn = swprintf(cmd, SMON_PATH_MAX + 4, L"\"%ls\"", exe_path);
            if (cn > 0) {
                DWORD bytes = (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t));
                ok = (RegSetValueExW(hkey, SMON_WIN_RUN_VAL, 0, REG_SZ,
                                     (const BYTE *)cmd, bytes) == ERROR_SUCCESS);
            }
        }
    }

    RegCloseKey(hkey);
    return ok;
}

#else

static bool get_autostart_path(char *buf, size_t buf_len) {
    char cfg_root[SMON_PATH_MAX];
    if (!get_xdg_config_dir(cfg_root, sizeof(cfg_root))) return false;
    int n = snprintf(buf, buf_len, "%s/autostart/smon.desktop", cfg_root);
    return n > 0 && (size_t)n < buf_len;
}

bool config_autostart_is_enabled(void) {
    char path[SMON_PATH_MAX];
    if (!get_autostart_path(path, sizeof(path))) return false;
    return access(path, F_OK) == 0;
}

bool config_autostart_set(bool enable) {
    char path[SMON_PATH_MAX];
    if (!get_autostart_path(path, sizeof(path))) return false;

    if (!enable) {
        if (unlink(path) == 0 || errno == ENOENT) return true;
        return false;
    }

    char dir[SMON_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        if (!mkdir_p(dir, 0755)) return false;
    }

    char exec_path[SMON_PATH_MAX];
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

#endif
