#include "metrics.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

void ring_push(RingBuf *rb, double val) {
    rb->data[rb->head] = val;
    rb->head = (rb->head + 1) % SMON_HISTORY_LEN;
    if (rb->count < SMON_HISTORY_LEN) {
        rb->count++;
    }
}

double ring_get(const RingBuf *rb, int idx) {
    if (!rb || rb->count <= 0 || idx < 0 || idx >= rb->count) {
        return 0.0;
    }
    int start = (rb->head - rb->count + SMON_HISTORY_LEN) % SMON_HISTORY_LEN;
    int pos = (start + idx) % SMON_HISTORY_LEN;
    return rb->data[pos];
}

double ring_max(const RingBuf *rb, double min_floor) {
    double mx = min_floor;
    if (!rb) return mx;
    for (int i = 0; i < rb->count; i++) {
        double v = ring_get(rb, i);
        if (v > mx) mx = v;
    }
    return mx;
}

static int read_small_file(const char *path, char *buf, size_t buf_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t total = 0;
    while (total < (ssize_t)buf_len - 1) {
        ssize_t n = read(fd, buf + total, (size_t)buf_len - 1 - (size_t)total);
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    buf[total] = '\0';
    return (int)total;
}

static void trim_nl(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ')) {
        s[--n] = '\0';
    }
}

static void discover_hwmon_temp(SmonMetrics *m) {
    m->hwmon_checked = true;
    m->hwmon_temp_path[0] = '\0';

    static const char *const priority[] = {
        "k10temp", "zenpower", "coretemp", "cpu_thermal", "acpitz"
    };
    const int n_prio = (int)(sizeof(priority) / sizeof(priority[0]));
    int best_prio = n_prio + 1;

    DIR *dir = opendir("/sys/class/hwmon");
    if (!dir) return;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] == '.') continue;

        char name_path[512];
        char name_buf[64];
        snprintf(name_path, sizeof(name_path), "/sys/class/hwmon/%s/name", de->d_name);
        if (read_small_file(name_path, name_buf, sizeof(name_buf)) <= 0) continue;
        trim_nl(name_buf);

        int prio = -1;
        for (int i = 0; i < n_prio; i++) {
            if (strcmp(name_buf, priority[i]) == 0) {
                prio = i;
                break;
            }
        }
        if (prio < 0 || prio >= best_prio) continue;

        /* Prefer Tctl / Tdie / Package id 0 if labeled */
        char chosen_path[512] = {0};
        for (int idx = 1; idx <= 8; idx++) {
            char input_path[512];
            snprintf(input_path, sizeof(input_path), "/sys/class/hwmon/%s/temp%d_input",
                     de->d_name, idx);
            if (access(input_path, R_OK) != 0) continue;

            if (chosen_path[0] == '\0') {
                snprintf(chosen_path, sizeof(chosen_path), "%s", input_path);
            }

            char label_path[512];
            char label_buf[64];
            snprintf(label_path, sizeof(label_path), "/sys/class/hwmon/%s/temp%d_label",
                     de->d_name, idx);
            if (read_small_file(label_path, label_buf, sizeof(label_buf)) > 0) {
                trim_nl(label_buf);
                if (strcmp(label_buf, "Tctl") == 0 ||
                    strcmp(label_buf, "Tdie") == 0 ||
                    strncmp(label_buf, "Package", 7) == 0) {
                    snprintf(chosen_path, sizeof(chosen_path), "%s", input_path);
                    break;
                }
            }
        }

        if (chosen_path[0] != '\0') {
            best_prio = prio;
            snprintf(m->hwmon_temp_path, sizeof(m->hwmon_temp_path), "%s", chosen_path);
        }
    }
    closedir(dir);
}

static void update_uptime_and_host(SmonMetrics *m) {
    if (m->hostname[0] == '\0') {
        char hbuf[64];
        if (read_small_file("/proc/sys/kernel/hostname", hbuf, sizeof(hbuf)) > 0) {
            trim_nl(hbuf);
            snprintf(m->hostname, sizeof(m->hostname), "%s", hbuf);
        } else if (gethostname(hbuf, sizeof(hbuf)) == 0) {
            hbuf[sizeof(hbuf) - 1] = '\0';
            snprintf(m->hostname, sizeof(m->hostname), "%s", hbuf);
        } else {
            snprintf(m->hostname, sizeof(m->hostname), "linux");
        }
        char *dot = strchr(m->hostname, '.');
        if (dot) *dot = '\0';
    }

    char buf[128];
    if (read_small_file("/proc/uptime", buf, sizeof(buf)) > 0) {
        double up = 0.0;
        if (sscanf(buf, "%lf", &up) == 1) {
            m->uptime_sec = up;
        }
    }
}

static void update_cpu(SmonMetrics *m) {
    char buf[32768];
    int len = read_small_file("/proc/stat", buf, sizeof(buf));
    if (len <= 0) return;

    int max_core_seen = -1;
    char *saveptr = NULL;
    for (char *line = strtok_r(buf, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {
        if (strncmp(line, "cpu", 3) != 0) {
            if (strncmp(line, "intr", 4) == 0) break;
            continue;
        }

        int slot = -1;
        if (line[3] == ' ') {
            slot = 0; /* aggregate */
        } else if (isdigit((unsigned char)line[3])) {
            int core_idx = atoi(line + 3);
            if (core_idx >= 0 && core_idx < SMON_MAX_CORES) {
                slot = core_idx + 1;
                if (core_idx > max_core_seen) max_core_seen = core_idx;
            }
        }
        if (slot < 0) continue;

        char *p = line;
        while (*p && !isspace((unsigned char)*p)) p++;

        uint64_t vals[10] = {0};
        int count = 0;
        while (*p && count < 10) {
            while (*p && isspace((unsigned char)*p)) p++;
            if (!isdigit((unsigned char)*p)) break;
            vals[count++] = strtoull(p, &p, 10);
        }
        if (count < 4) continue;

        uint64_t idle = vals[3] + (count > 4 ? vals[4] : 0);
        uint64_t total = 0;
        for (int i = 0; i < count; i++) total += vals[i];
        uint64_t active = (total >= idle) ? (total - idle) : 0;

        if (m->initialized) {
            uint64_t d_total = (total >= m->prev_cpu_total[slot])
                                   ? (total - m->prev_cpu_total[slot])
                                   : 0;
            uint64_t d_active = (active >= m->prev_cpu_active[slot])
                                    ? (active - m->prev_cpu_active[slot])
                                    : 0;
            double pct = 0.0;
            if (d_total > 0) {
                pct = 100.0 * (double)d_active / (double)d_total;
                if (pct < 0.0) pct = 0.0;
                if (pct > 100.0) pct = 100.0;
            }
            if (slot == 0) {
                m->cpu_total_pct = pct;
            } else {
                m->cpu_core_pct[slot - 1] = pct;
            }
        }
        m->prev_cpu_active[slot] = active;
        m->prev_cpu_total[slot] = total;
    }

    if (max_core_seen >= 0) {
        m->num_cores = max_core_seen + 1;
    }
    if (m->initialized) {
        ring_push(&m->cpu_hist, m->cpu_total_pct);
    }

    /* Temperature */
    if (!m->hwmon_checked) {
        discover_hwmon_temp(m);
    }
    m->cpu_temp_c = -1.0;
    if (m->hwmon_temp_path[0] != '\0') {
        char tbuf[64];
        if (read_small_file(m->hwmon_temp_path, tbuf, sizeof(tbuf)) > 0) {
            long millideg = strtol(tbuf, NULL, 10);
            if (millideg > 0 && millideg < 150000) {
                m->cpu_temp_c = (double)millideg / 1000.0;
            }
        }
    }

    /* Frequency */
    double freq_sum_khz = 0.0;
    int freq_cnt = 0;
    int check_cores = m->num_cores > 0 ? m->num_cores : 1;
    if (check_cores > SMON_MAX_CORES) check_cores = SMON_MAX_CORES;
    for (int i = 0; i < check_cores; i++) {
        char fpath[128];
        char fbuf[32];
        snprintf(fpath, sizeof(fpath),
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i);
        if (read_small_file(fpath, fbuf, sizeof(fbuf)) > 0) {
            double khz = strtod(fbuf, NULL);
            if (khz > 0.0) {
                freq_sum_khz += khz;
                freq_cnt++;
            }
        }
    }
    if (freq_cnt > 0) {
        m->cpu_freq_ghz = (freq_sum_khz / (double)freq_cnt) / 1000000.0;
    } else {
        m->cpu_freq_ghz = -1.0;
        char cbuf[16384];
        if (read_small_file("/proc/cpuinfo", cbuf, sizeof(cbuf)) > 0) {
            double mhz_sum = 0.0;
            int mhz_cnt = 0;
            char *sp = NULL;
            for (char *ln = strtok_r(cbuf, "\n", &sp);
                 ln != NULL;
                 ln = strtok_r(NULL, "\n", &sp)) {
                if (strncmp(ln, "cpu MHz", 7) == 0) {
                    char *colon = strchr(ln, ':');
                    if (colon) {
                        double mhz = strtod(colon + 1, NULL);
                        if (mhz > 0.0) {
                            mhz_sum += mhz;
                            mhz_cnt++;
                        }
                    }
                }
            }
            if (mhz_cnt > 0) {
                m->cpu_freq_ghz = (mhz_sum / (double)mhz_cnt) / 1000.0;
            }
        }
    }
}

static void update_memory(SmonMetrics *m) {
    char buf[8192];
    if (read_small_file("/proc/meminfo", buf, sizeof(buf)) <= 0) return;

    uint64_t mem_total = 0, mem_free = 0, mem_avail = 0;
    uint64_t buffers = 0, cached = 0, sreclaimable = 0;
    uint64_t swap_total = 0, swap_free = 0;
    bool has_avail = false;

    char *saveptr = NULL;
    for (char *line = strtok_r(buf, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {
        char key[64];
        uint64_t val = 0;
        if (sscanf(line, "%63[^:]: %llu", key, (unsigned long long *)&val) == 2) {
            if (strcmp(key, "MemTotal") == 0) mem_total = val;
            else if (strcmp(key, "MemFree") == 0) mem_free = val;
            else if (strcmp(key, "MemAvailable") == 0) { mem_avail = val; has_avail = true; }
            else if (strcmp(key, "Buffers") == 0) buffers = val;
            else if (strcmp(key, "Cached") == 0) cached = val;
            else if (strcmp(key, "SReclaimable") == 0) sreclaimable = val;
            else if (strcmp(key, "SwapTotal") == 0) swap_total = val;
            else if (strcmp(key, "SwapFree") == 0) swap_free = val;
        }
    }

    if (!has_avail) {
        mem_avail = mem_free + buffers + cached + sreclaimable;
        if (mem_avail > mem_total) mem_avail = mem_total;
    }

    m->mem_total_kb = mem_total;
    m->mem_avail_kb = mem_avail;
    m->mem_used_kb = (mem_total >= mem_avail) ? (mem_total - mem_avail) : 0;
    m->mem_cached_kb = buffers + cached + sreclaimable;
    if (m->mem_cached_kb > mem_avail) {
        m->mem_cached_kb = mem_avail;
    }
    m->mem_pct = (mem_total > 0) ? (100.0 * (double)m->mem_used_kb / (double)mem_total) : 0.0;

    m->swap_total_kb = swap_total;
    m->swap_used_kb = (swap_total >= swap_free) ? (swap_total - swap_free) : 0;
    m->swap_pct = (swap_total > 0) ? (100.0 * (double)m->swap_used_kb / (double)swap_total) : 0.0;

    if (m->initialized) {
        ring_push(&m->mem_hist, m->mem_pct);
        ring_push(&m->swap_hist, m->swap_pct);
    }
}

static bool is_whole_disk_device(const char *name) {
    if (!name || !*name) return false;

    /* Skip virtual / optical / mapper devices */
    if (strncmp(name, "loop", 4) == 0 ||
        strncmp(name, "ram", 3) == 0 ||
        strncmp(name, "dm-", 3) == 0 ||
        strncmp(name, "zram", 4) == 0 ||
        strncmp(name, "sr", 2) == 0 ||
        strncmp(name, "md", 2) == 0) {
        return false;
    }

    /* sd[a-z]+, vd[a-z]+, hd[a-z]+, xvd[a-z]+ (no trailing digit) */
    const char *p = NULL;
    if (strncmp(name, "sd", 2) == 0 || strncmp(name, "vd", 2) == 0 ||
        strncmp(name, "hd", 2) == 0) {
        p = name + 2;
    } else if (strncmp(name, "xvd", 3) == 0) {
        p = name + 3;
    }
    if (p) {
        if (*p == '\0') return false;
        while (*p) {
            if (!islower((unsigned char)*p)) return false;
            p++;
        }
        return true;
    }

    /* nvme<num>n<num> without p<part> */
    if (strncmp(name, "nvme", 4) == 0) {
        const char *q = name + 4;
        if (!isdigit((unsigned char)*q)) return false;
        while (isdigit((unsigned char)*q)) q++;
        if (*q != 'n') return false;
        q++;
        if (!isdigit((unsigned char)*q)) return false;
        while (isdigit((unsigned char)*q)) q++;
        return *q == '\0';
    }

    /* mmcblk<num> without p<part> */
    if (strncmp(name, "mmcblk", 6) == 0) {
        const char *q = name + 6;
        if (!isdigit((unsigned char)*q)) return false;
        while (isdigit((unsigned char)*q)) q++;
        return *q == '\0';
    }

    return false;
}

static void update_disk_io(SmonMetrics *m, double dt_sec) {
    char buf[32768];
    if (read_small_file("/proc/diskstats", buf, sizeof(buf)) <= 0) return;

    uint64_t total_read_sec = 0;
    uint64_t total_write_sec = 0;

    char *saveptr = NULL;
    for (char *line = strtok_r(buf, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {
        unsigned int major = 0, minor = 0;
        char dev[64];
        uint64_t r_ios = 0, r_merges = 0, r_sec = 0, r_ticks = 0;
        uint64_t w_ios = 0, w_merges = 0, w_sec = 0;

        int n = sscanf(line,
                       " %u %u %63s %llu %llu %llu %llu %llu %llu %llu",
                       &major, &minor, dev,
                       (unsigned long long *)&r_ios,
                       (unsigned long long *)&r_merges,
                       (unsigned long long *)&r_sec,
                       (unsigned long long *)&r_ticks,
                       (unsigned long long *)&w_ios,
                       (unsigned long long *)&w_merges,
                       (unsigned long long *)&w_sec);
        if (n >= 10 && is_whole_disk_device(dev)) {
            total_read_sec += r_sec;
            total_write_sec += w_sec;
        }
    }

    if (m->prev_disk_valid && dt_sec > 0.001) {
        uint64_t d_r = (total_read_sec >= m->prev_disk_read_sectors)
                           ? (total_read_sec - m->prev_disk_read_sectors)
                           : 0;
        uint64_t d_w = (total_write_sec >= m->prev_disk_write_sectors)
                           ? (total_write_sec - m->prev_disk_write_sectors)
                           : 0;
        m->disk_read_bps = ((double)d_r * 512.0) / dt_sec;
        m->disk_write_bps = ((double)d_w * 512.0) / dt_sec;
        ring_push(&m->disk_read_hist, m->disk_read_bps);
        ring_push(&m->disk_write_hist, m->disk_write_bps);
    }

    m->prev_disk_read_sectors = total_read_sec;
    m->prev_disk_write_sectors = total_write_sec;
    m->prev_disk_valid = true;
}

static bool is_real_fs(const char *fstype) {
    static const char *const valid_fs[] = {
        "ext2", "ext3", "ext4", "btrfs", "xfs", "zfs",
        "ntfs", "ntfs3", "fuseblk", "vfat", "exfat", "f2fs", "jfs", "reiserfs"
    };
    for (size_t i = 0; i < sizeof(valid_fs) / sizeof(valid_fs[0]); i++) {
        if (strcmp(fstype, valid_fs[i]) == 0) return true;
    }
    return false;
}

static bool is_excluded_mount(const char *dir) {
    static const char *const prefixes[] = {
        "/snap", "/boot/efi", "/run", "/sys", "/proc", "/dev",
        "/var/lib/docker", "/var/lib/flatpak"
    };
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t plen = strlen(prefixes[i]);
        if (strncmp(dir, prefixes[i], plen) == 0 &&
            (dir[plen] == '\0' || dir[plen] == '/')) {
            return true;
        }
    }
    return false;
}

static int cmp_mounts(const void *a, const void *b) {
    const SmonMount *ma = (const SmonMount *)a;
    const SmonMount *mb = (const SmonMount *)b;
    if (strcmp(ma->mount_point, "/") == 0) return -1;
    if (strcmp(mb->mount_point, "/") == 0) return 1;
    if (strcmp(ma->mount_point, "/home") == 0) return -1;
    if (strcmp(mb->mount_point, "/home") == 0) return 1;
    return strcmp(ma->mount_point, mb->mount_point);
}

static void format_mount_label(const char *mp, char *out, size_t n) {
    if (strcmp(mp, "/") == 0) {
        snprintf(out, n, "/");
        return;
    }
    const char *base = strrchr(mp, '/');
    if (base && *(base + 1) != '\0') {
        if (strlen(mp) <= 12) {
            snprintf(out, n, "%s", mp);
        } else {
            snprintf(out, n, "%s", base + 1);
        }
    } else {
        snprintf(out, n, "%s", mp);
    }
}

static void update_mounts(SmonMetrics *m, const struct timespec *now, int max_mounts) {
    if (m->mounts_valid) {
        double elapsed = (double)(now->tv_sec - m->last_mount_ts.tv_sec) +
                         (double)(now->tv_nsec - m->last_mount_ts.tv_nsec) / 1e9;
        if (elapsed < 10.0) return;
    }

    FILE *fp = setmntent("/proc/mounts", "r");
    if (!fp) return;

    typedef struct {
        dev_t dev;
        SmonMount mnt;
    } CandMount;

    CandMount cands[32];
    int cand_count = 0;

    struct mntent *ent;
    while ((ent = getmntent(fp)) != NULL) {
        if (!is_real_fs(ent->mnt_type)) continue;
        if (is_excluded_mount(ent->mnt_dir)) continue;

        struct stat st;
        if (stat(ent->mnt_dir, &st) != 0) continue;

        struct statvfs vfs;
        if (statvfs(ent->mnt_dir, &vfs) != 0 || vfs.f_blocks == 0) continue;

        uint64_t total = (uint64_t)vfs.f_blocks * (uint64_t)vfs.f_frsize;
        uint64_t free_all = (uint64_t)vfs.f_bfree * (uint64_t)vfs.f_frsize;
        uint64_t avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
        uint64_t used = (total >= free_all) ? (total - free_all) : 0;
        uint64_t non_root_total = used + avail;
        double pct = (non_root_total > 0)
                         ? (100.0 * (double)used / (double)non_root_total)
                         : 0.0;
        if (pct > 100.0) pct = 100.0;

        /* Deduplicate by st_dev, preferring "/" or shortest path */
        int dup_idx = -1;
        for (int i = 0; i < cand_count; i++) {
            if (cands[i].dev == st.st_dev) {
                dup_idx = i;
                break;
            }
        }
        if (dup_idx >= 0) {
            bool prefer_new = (strcmp(ent->mnt_dir, "/") == 0) ||
                              (strcmp(cands[dup_idx].mnt.mount_point, "/") != 0 &&
                               strlen(ent->mnt_dir) < strlen(cands[dup_idx].mnt.mount_point));
            if (prefer_new) {
                snprintf(cands[dup_idx].mnt.mount_point,
                         sizeof(cands[dup_idx].mnt.mount_point), "%s", ent->mnt_dir);
                format_mount_label(ent->mnt_dir, cands[dup_idx].mnt.label,
                                   sizeof(cands[dup_idx].mnt.label));
                cands[dup_idx].mnt.total_bytes = total;
                cands[dup_idx].mnt.used_bytes = used;
                cands[dup_idx].mnt.used_pct = pct;
            }
            continue;
        }

        if (cand_count >= 32) continue;
        cands[cand_count].dev = st.st_dev;
        snprintf(cands[cand_count].mnt.mount_point,
                 sizeof(cands[cand_count].mnt.mount_point), "%s", ent->mnt_dir);
        format_mount_label(ent->mnt_dir, cands[cand_count].mnt.label,
                           sizeof(cands[cand_count].mnt.label));
        cands[cand_count].mnt.total_bytes = total;
        cands[cand_count].mnt.used_bytes = used;
        cands[cand_count].mnt.used_pct = pct;
        cand_count++;
    }
    endmntent(fp);

    SmonMount sorted[32];
    for (int i = 0; i < cand_count; i++) sorted[i] = cands[i].mnt;
    if (cand_count > 1) {
        qsort(sorted, (size_t)cand_count, sizeof(SmonMount), cmp_mounts);
    }

    int limit = max_mounts;
    if (limit < 1) limit = 1;
    if (limit > SMON_MAX_MOUNTS) limit = SMON_MAX_MOUNTS;
    m->mount_count = (cand_count < limit) ? cand_count : limit;
    for (int i = 0; i < m->mount_count; i++) {
        m->mounts[i] = sorted[i];
    }

    m->last_mount_ts = *now;
    m->mounts_valid = true;
}

static bool is_virtual_net_iface(const char *name) {
    return strcmp(name, "lo") == 0 ||
           strncmp(name, "virbr", 5) == 0 ||
           strncmp(name, "docker", 6) == 0 ||
           strncmp(name, "br-", 3) == 0 ||
           strncmp(name, "veth", 4) == 0 ||
           strncmp(name, "tun", 3) == 0 ||
           strncmp(name, "tap", 3) == 0 ||
           strncmp(name, "wg", 2) == 0;
}

static bool is_iface_oper_up(const char *name) {
    char path[128];
    char buf[32];
    snprintf(path, sizeof(path), "/sys/class/net/%s/operstate", name);
    if (read_small_file(path, buf, sizeof(buf)) > 0) {
        trim_nl(buf);
        if (strcmp(buf, "up") == 0) return true;
    }
    snprintf(path, sizeof(path), "/sys/class/net/%s/carrier", name);
    if (read_small_file(path, buf, sizeof(buf)) > 0) {
        trim_nl(buf);
        if (strcmp(buf, "1") == 0) return true;
    }
    return false;
}

static void update_network(SmonMetrics *m, const char *preferred_iface, double dt_sec) {
    char buf[16384];
    if (read_small_file("/proc/net/dev", buf, sizeof(buf)) <= 0) return;

    bool auto_mode = (!preferred_iface || !*preferred_iface ||
                      strcmp(preferred_iface, "auto") == 0);

    char best_iface[64] = {0};
    uint64_t best_rx = 0, best_tx = 0;
    bool best_is_up = false;
    uint64_t best_score = 0;

    char *saveptr = NULL;
    for (char *line = strtok_r(buf, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;

        *colon = '\0';
        char *iface = line;
        while (*iface && isspace((unsigned char)*iface)) iface++;
        trim_nl(iface);

        uint64_t rx_bytes = 0, rx_pkts = 0, rx_err = 0, rx_drop = 0;
        uint64_t rx_fifo = 0, rx_frame = 0, rx_comp = 0, rx_multi = 0;
        uint64_t tx_bytes = 0;
        int n = sscanf(colon + 1,
                       " %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                       (unsigned long long *)&rx_bytes,
                       (unsigned long long *)&rx_pkts,
                       (unsigned long long *)&rx_err,
                       (unsigned long long *)&rx_drop,
                       (unsigned long long *)&rx_fifo,
                       (unsigned long long *)&rx_frame,
                       (unsigned long long *)&rx_comp,
                       (unsigned long long *)&rx_multi,
                       (unsigned long long *)&tx_bytes);
        if (n < 9) continue;

        if (!auto_mode) {
            if (strcmp(iface, preferred_iface) == 0) {
                snprintf(best_iface, sizeof(best_iface), "%s", iface);
                best_rx = rx_bytes;
                best_tx = tx_bytes;
                best_is_up = is_iface_oper_up(iface);
                break;
            }
            continue;
        }

        if (is_virtual_net_iface(iface)) continue;

        bool up = is_iface_oper_up(iface);
        uint64_t score = rx_bytes + tx_bytes;

        bool better = false;
        if (best_iface[0] == '\0') {
            better = true;
        } else if (up && !best_is_up) {
            better = true;
        } else if (up == best_is_up) {
            if (strcmp(iface, m->prev_net_iface) == 0 && score > 0) {
                /* Sticky preference for already-selected active interface unless idle vs busy */
                if (best_score == 0 || score >= best_score) better = true;
            } else if (score > best_score && strcmp(best_iface, m->prev_net_iface) != 0) {
                better = true;
            } else if (best_score == 0 && score > 0) {
                better = true;
            }
        }

        if (better) {
            snprintf(best_iface, sizeof(best_iface), "%s", iface);
            best_rx = rx_bytes;
            best_tx = tx_bytes;
            best_is_up = up;
            best_score = score;
        }
    }

    if (best_iface[0] == '\0') {
        snprintf(m->net_iface, sizeof(m->net_iface), "%s",
                 auto_mode ? "none" : preferred_iface);
        m->net_up = false;
        m->net_down_bps = 0.0;
        m->net_up_bps = 0.0;
        return;
    }

    snprintf(m->net_iface, sizeof(m->net_iface), "%s", best_iface);
    m->net_up = best_is_up;

    if (m->prev_net_valid && strcmp(m->prev_net_iface, best_iface) == 0 && dt_sec > 0.001) {
        uint64_t d_rx = (best_rx >= m->prev_net_rx) ? (best_rx - m->prev_net_rx) : 0;
        uint64_t d_tx = (best_tx >= m->prev_net_tx) ? (best_tx - m->prev_net_tx) : 0;
        m->net_down_bps = (double)d_rx / dt_sec;
        m->net_up_bps = (double)d_tx / dt_sec;
        m->net_session_rx = (best_rx >= m->base_net_rx) ? (best_rx - m->base_net_rx) : 0;
        m->net_session_tx = (best_tx >= m->base_net_tx) ? (best_tx - m->base_net_tx) : 0;

        ring_push(&m->net_down_hist, m->net_down_bps);
        ring_push(&m->net_up_hist, m->net_up_bps);
    } else {
        snprintf(m->prev_net_iface, sizeof(m->prev_net_iface), "%s", best_iface);
        m->base_net_rx = best_rx;
        m->base_net_tx = best_tx;
        m->net_session_rx = 0;
        m->net_session_tx = 0;
        m->net_down_bps = 0.0;
        m->net_up_bps = 0.0;
        m->net_down_hist.count = 0;
        m->net_down_hist.head = 0;
        m->net_up_hist.count = 0;
        m->net_up_hist.head = 0;
        m->prev_net_valid = true;
    }

    m->prev_net_rx = best_rx;
    m->prev_net_tx = best_tx;
}

enum {
    GPU_BACKEND_UNCHECKED = 0,
    GPU_BACKEND_NONE = 1,
    GPU_BACKEND_NVML = 2,
    GPU_BACKEND_AMD_SYSFS = 3,
    GPU_BACKEND_INTEL_SYSFS = 4
};

typedef struct {
    unsigned int gpu;
    unsigned int memory;
} NvmlUtilization;

typedef struct {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
} NvmlMemory;

typedef int (*NvmlInitFn)(void);
typedef int (*NvmlShutdownFn)(void);
typedef int (*NvmlDeviceGetCountFn)(unsigned int *count);
typedef int (*NvmlDeviceGetHandleFn)(unsigned int index, void **device);
typedef int (*NvmlDeviceGetNameFn)(void *device, char *name, unsigned int length);
typedef int (*NvmlDeviceGetUtilFn)(void *device, NvmlUtilization *util);
typedef int (*NvmlDeviceGetMemFn)(void *device, NvmlMemory *mem);
typedef int (*NvmlDeviceGetTempFn)(void *device, unsigned int sensor_type, unsigned int *temp);
typedef int (*NvmlDeviceGetPowerFn)(void *device, unsigned int *power_mw);
typedef int (*NvmlDeviceGetClockFn)(void *device, unsigned int clock_type, unsigned int *clock_mhz);
typedef int (*NvmlDeviceGetFanFn)(void *device, unsigned int *speed);

static void *load_sym(void *lib, const char *name, const char *fallback) {
    void *sym = dlsym(lib, name);
    if (!sym && fallback) {
        sym = dlsym(lib, fallback);
    }
    return sym;
}

static bool is_drm_card_name(const char *name) {
    if (strncmp(name, "card", 4) != 0) return false;
    const char *p = name + 4;
    if (!isdigit((unsigned char)*p)) return false;
    while (*p) {
        if (!isdigit((unsigned char)*p)) return false;
        p++;
    }
    return true;
}

static void find_gpu_hwmon_dir(const char *dev_dir, char *out, size_t out_len) {
    out[0] = '\0';
    char hwmon_root[256];
    int rn = snprintf(hwmon_root, sizeof(hwmon_root), "%.192s/hwmon", dev_dir);
    if (rn <= 0 || (size_t)rn >= sizeof(hwmon_root)) return;
    DIR *d = opendir(hwmon_root);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "hwmon", 5) == 0 &&
            isdigit((unsigned char)de->d_name[5]) &&
            strlen(de->d_name) < 32) {
            snprintf(out, out_len, "%s/%.32s", hwmon_root, de->d_name);
            break;
        }
    }
    closedir(d);
}

static bool try_init_nvml(SmonMetrics *m) {
    void *lib = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
    if (!lib) {
        lib = dlopen("libnvidia-ml.so", RTLD_LAZY);
    }
    if (!lib) return false;

    void *p_init = load_sym(lib, "nvmlInit_v2", "nvmlInit");
    void *p_shutdown = load_sym(lib, "nvmlShutdown", NULL);
    void *p_count = load_sym(lib, "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount");
    void *p_handle = load_sym(lib, "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex");
    void *p_name = load_sym(lib, "nvmlDeviceGetName", NULL);

    if (!p_init || !p_shutdown || !p_count || !p_handle) {
        dlclose(lib);
        return false;
    }

    NvmlInitFn fn_init;
    NvmlShutdownFn fn_shutdown;
    NvmlDeviceGetCountFn fn_count;
    NvmlDeviceGetHandleFn fn_handle;
    memcpy(&fn_init, &p_init, sizeof(fn_init));
    memcpy(&fn_shutdown, &p_shutdown, sizeof(fn_shutdown));
    memcpy(&fn_count, &p_count, sizeof(fn_count));
    memcpy(&fn_handle, &p_handle, sizeof(fn_handle));

    if (fn_init() != 0) {
        dlclose(lib);
        return false;
    }

    unsigned int count = 0;
    void *dev = NULL;
    if (fn_count(&count) != 0 || count == 0 || fn_handle(0, &dev) != 0 || !dev) {
        fn_shutdown();
        dlclose(lib);
        return false;
    }

    m->nvml_lib = lib;
    m->nvml_device = dev;
    m->nvml_fn_shutdown = p_shutdown;
    m->nvml_fn_util = load_sym(lib, "nvmlDeviceGetUtilizationRates", NULL);
    m->nvml_fn_mem = load_sym(lib, "nvmlDeviceGetMemoryInfo", NULL);
    m->nvml_fn_temp = load_sym(lib, "nvmlDeviceGetTemperature", NULL);
    m->nvml_fn_power = load_sym(lib, "nvmlDeviceGetPowerUsage", NULL);
    m->nvml_fn_clock = load_sym(lib, "nvmlDeviceGetClockInfo", NULL);
    m->nvml_fn_fan = load_sym(lib, "nvmlDeviceGetFanSpeed", NULL);

    snprintf(m->gpu_name, sizeof(m->gpu_name), "NVIDIA GPU");
    if (p_name) {
        NvmlDeviceGetNameFn fn_name;
        memcpy(&fn_name, &p_name, sizeof(fn_name));
        char nbuf[96] = {0};
        if (fn_name(dev, nbuf, sizeof(nbuf)) == 0 && nbuf[0] != '\0') {
            snprintf(m->gpu_name, sizeof(m->gpu_name), "%s", nbuf);
        }
    }

    m->gpu_backend = GPU_BACKEND_NVML;
    m->gpu_available = true;
    return true;
}

static bool try_init_drm_sysfs(SmonMetrics *m) {
    DIR *dir = opendir("/sys/class/drm");
    if (!dir) return false;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (!is_drm_card_name(de->d_name) || strlen(de->d_name) >= 32) continue;

        char dev_dir[128];
        snprintf(dev_dir, sizeof(dev_dir), "/sys/class/drm/%.32s/device", de->d_name);

        char amd_busy[256];
        snprintf(amd_busy, sizeof(amd_busy), "%s/gpu_busy_percent", dev_dir);
        if (access(amd_busy, R_OK) == 0) {
            snprintf(m->gpu_sysfs_dir, sizeof(m->gpu_sysfs_dir), "%s", dev_dir);
            find_gpu_hwmon_dir(dev_dir, m->gpu_hwmon_dir, sizeof(m->gpu_hwmon_dir));

            char prod_path[256];
            char prod_buf[96];
            snprintf(prod_path, sizeof(prod_path), "%s/product_name", dev_dir);
            if (read_small_file(prod_path, prod_buf, sizeof(prod_buf)) > 0) {
                trim_nl(prod_buf);
                snprintf(m->gpu_name, sizeof(m->gpu_name), "%s", prod_buf);
            } else {
                snprintf(m->gpu_name, sizeof(m->gpu_name), "AMD GPU");
            }
            m->gpu_backend = GPU_BACKEND_AMD_SYSFS;
            m->gpu_available = true;
            closedir(dir);
            return true;
        }

        char intel_freq[600];
        snprintf(intel_freq, sizeof(intel_freq), "/sys/class/drm/%.32s/gt_act_freq_mhz", de->d_name);
        if (access(intel_freq, R_OK) == 0) {
            snprintf(m->gpu_sysfs_dir, sizeof(m->gpu_sysfs_dir), "/sys/class/drm/%.32s", de->d_name);
            find_gpu_hwmon_dir(dev_dir, m->gpu_hwmon_dir, sizeof(m->gpu_hwmon_dir));
            snprintf(m->gpu_name, sizeof(m->gpu_name), "Intel GPU");
            m->gpu_backend = GPU_BACKEND_INTEL_SYSFS;
            m->gpu_available = true;
            closedir(dir);
            return true;
        }
    }

    closedir(dir);
    return false;
}

static void discover_gpu_backend(SmonMetrics *m) {
    if (try_init_nvml(m)) return;
    if (try_init_drm_sysfs(m)) return;
    m->gpu_backend = GPU_BACKEND_NONE;
    m->gpu_available = false;
}

static bool read_uint64_file(const char *path, uint64_t *out) {
    char buf[64];
    if (read_small_file(path, buf, sizeof(buf)) <= 0) return false;
    trim_nl(buf);
    if (!isdigit((unsigned char)buf[0])) return false;
    *out = strtoull(buf, NULL, 10);
    return true;
}

static void reset_gpu_tick_values(SmonMetrics *m) {
    m->gpu_util_pct = -1.0;
    m->gpu_vram_used_bytes = 0;
    m->gpu_vram_total_bytes = 0;
    m->gpu_vram_pct = 0.0;
    m->gpu_temp_c = -1.0;
    m->gpu_power_w = -1.0;
    m->gpu_clock_mhz = -1;
    m->gpu_fan_pct = -1;
}

static void update_gpu_nvml(SmonMetrics *m) {
    if (m->nvml_fn_util) {
        NvmlDeviceGetUtilFn fn;
        memcpy(&fn, &m->nvml_fn_util, sizeof(fn));
        NvmlUtilization util = {0, 0};
        if (fn(m->nvml_device, &util) == 0) {
            double pct = (double)util.gpu;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            m->gpu_util_pct = pct;
        }
    }

    if (m->nvml_fn_mem) {
        NvmlDeviceGetMemFn fn;
        memcpy(&fn, &m->nvml_fn_mem, sizeof(fn));
        NvmlMemory mem = {0, 0, 0};
        if (fn(m->nvml_device, &mem) == 0 && mem.total > 0) {
            m->gpu_vram_used_bytes = (uint64_t)mem.used;
            m->gpu_vram_total_bytes = (uint64_t)mem.total;
            m->gpu_vram_pct = 100.0 * (double)mem.used / (double)mem.total;
            if (m->gpu_vram_pct > 100.0) m->gpu_vram_pct = 100.0;
        }
    }

    if (m->nvml_fn_temp) {
        NvmlDeviceGetTempFn fn;
        memcpy(&fn, &m->nvml_fn_temp, sizeof(fn));
        unsigned int temp = 0;
        if (fn(m->nvml_device, 0, &temp) == 0 && temp < 200) {
            m->gpu_temp_c = (double)temp;
        }
    }

    if (m->nvml_fn_power) {
        NvmlDeviceGetPowerFn fn;
        memcpy(&fn, &m->nvml_fn_power, sizeof(fn));
        unsigned int mw = 0;
        if (fn(m->nvml_device, &mw) == 0) {
            m->gpu_power_w = (double)mw / 1000.0;
        }
    }

    if (m->nvml_fn_clock) {
        NvmlDeviceGetClockFn fn;
        memcpy(&fn, &m->nvml_fn_clock, sizeof(fn));
        unsigned int mhz = 0;
        if (fn(m->nvml_device, 0, &mhz) == 0) {
            m->gpu_clock_mhz = (int)mhz;
        }
    }

    if (m->nvml_fn_fan) {
        NvmlDeviceGetFanFn fn;
        memcpy(&fn, &m->nvml_fn_fan, sizeof(fn));
        unsigned int fan = 0;
        if (fn(m->nvml_device, &fan) == 0 && fan <= 100) {
            m->gpu_fan_pct = (int)fan;
        }
    }
}

static void update_gpu_amd_sysfs(SmonMetrics *m) {
    char path[600];
    uint64_t val = 0;

    snprintf(path, sizeof(path), "%s/gpu_busy_percent", m->gpu_sysfs_dir);
    if (read_uint64_file(path, &val)) {
        double pct = (double)val;
        if (pct > 100.0) pct = 100.0;
        m->gpu_util_pct = pct;
    }

    uint64_t v_used = 0, v_total = 0;
    snprintf(path, sizeof(path), "%s/mem_info_vram_used", m->gpu_sysfs_dir);
    bool has_used = read_uint64_file(path, &v_used);
    snprintf(path, sizeof(path), "%s/mem_info_vram_total", m->gpu_sysfs_dir);
    bool has_total = read_uint64_file(path, &v_total);
    if (has_used && has_total && v_total > 0) {
        m->gpu_vram_used_bytes = v_used;
        m->gpu_vram_total_bytes = v_total;
        m->gpu_vram_pct = 100.0 * (double)v_used / (double)v_total;
        if (m->gpu_vram_pct > 100.0) m->gpu_vram_pct = 100.0;
    }

    /* Active clock from pp_dpm_sclk line ending with '*' */
    snprintf(path, sizeof(path), "%s/pp_dpm_sclk", m->gpu_sysfs_dir);
    char sclk_buf[1024];
    if (read_small_file(path, sclk_buf, sizeof(sclk_buf)) > 0) {
        char *sp = NULL;
        for (char *ln = strtok_r(sclk_buf, "\n", &sp);
             ln != NULL;
             ln = strtok_r(NULL, "\n", &sp)) {
            if (strchr(ln, '*') != NULL) {
                char *colon = strchr(ln, ':');
                if (colon) {
                    int mhz = atoi(colon + 1);
                    if (mhz > 0) m->gpu_clock_mhz = mhz;
                }
                break;
            }
        }
    }

    if (m->gpu_hwmon_dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/temp1_input", m->gpu_hwmon_dir);
        if (read_uint64_file(path, &val) && val > 0 && val < 150000) {
            m->gpu_temp_c = (double)val / 1000.0;
        }

        snprintf(path, sizeof(path), "%s/power1_average", m->gpu_hwmon_dir);
        if (read_uint64_file(path, &val)) {
            m->gpu_power_w = (double)val / 1e6;
        } else {
            snprintf(path, sizeof(path), "%s/power1_input", m->gpu_hwmon_dir);
            if (read_uint64_file(path, &val)) {
                m->gpu_power_w = (double)val / 1e6;
            }
        }

        uint64_t pwm = 0, pwm_max = 255;
        snprintf(path, sizeof(path), "%s/pwm1", m->gpu_hwmon_dir);
        if (read_uint64_file(path, &pwm)) {
            snprintf(path, sizeof(path), "%s/pwm1_max", m->gpu_hwmon_dir);
            if (!read_uint64_file(path, &pwm_max) || pwm_max == 0) {
                pwm_max = 255;
            }
            int pct = (int)((pwm * 100ULL) / pwm_max);
            if (pct > 100) pct = 100;
            m->gpu_fan_pct = pct;
        }
    }
}

static void update_gpu_intel_sysfs(SmonMetrics *m) {
    char path[600];
    uint64_t val = 0;

    snprintf(path, sizeof(path), "%s/gt_act_freq_mhz", m->gpu_sysfs_dir);
    if (read_uint64_file(path, &val)) {
        m->gpu_clock_mhz = (int)val;
    }

    if (m->gpu_hwmon_dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/temp1_input", m->gpu_hwmon_dir);
        if (read_uint64_file(path, &val) && val > 0 && val < 150000) {
            m->gpu_temp_c = (double)val / 1000.0;
        }
    }
}

static void update_gpu(SmonMetrics *m) {
    if (m->gpu_backend == GPU_BACKEND_UNCHECKED) {
        discover_gpu_backend(m);
    }

    reset_gpu_tick_values(m);

    if (m->gpu_backend == GPU_BACKEND_NVML) {
        update_gpu_nvml(m);
    } else if (m->gpu_backend == GPU_BACKEND_AMD_SYSFS) {
        update_gpu_amd_sysfs(m);
    } else if (m->gpu_backend == GPU_BACKEND_INTEL_SYSFS) {
        update_gpu_intel_sysfs(m);
    } else {
        return;
    }

    if (m->initialized && m->gpu_util_pct >= 0.0) {
        ring_push(&m->gpu_hist, m->gpu_util_pct);
    }
}

void metrics_init(SmonMetrics *m) {
    memset(m, 0, sizeof(*m));
    m->cpu_temp_c = -1.0;
    m->cpu_freq_ghz = -1.0;
    m->gpu_util_pct = -1.0;
    m->gpu_temp_c = -1.0;
    m->gpu_power_w = -1.0;
    m->gpu_clock_mhz = -1;
    m->gpu_fan_pct = -1;
    snprintf(m->net_iface, sizeof(m->net_iface), "auto");
    clock_gettime(CLOCK_MONOTONIC, &m->prev_ts);
    metrics_update(m, "auto", SMON_MAX_MOUNTS, false);
}

void metrics_update(SmonMetrics *m, const char *preferred_iface, int max_mounts, bool poll_gpu) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double dt_sec = (double)(now.tv_sec - m->prev_ts.tv_sec) +
                    (double)(now.tv_nsec - m->prev_ts.tv_nsec) / 1e9;
    if (dt_sec < 0.0) dt_sec = 0.0;

    update_uptime_and_host(m);
    update_cpu(m);
    if (poll_gpu) {
        update_gpu(m);
    }
    update_memory(m);
    update_disk_io(m, dt_sec);
    update_mounts(m, &now, max_mounts);
    update_network(m, preferred_iface, dt_sec);

    m->prev_ts = now;
    m->initialized = true;
}

void metrics_cleanup(SmonMetrics *m) {
    if (!m) return;
    if (m->nvml_lib) {
        if (m->nvml_fn_shutdown) {
            NvmlShutdownFn fn_shutdown;
            memcpy(&fn_shutdown, &m->nvml_fn_shutdown, sizeof(fn_shutdown));
            fn_shutdown();
        }
        dlclose(m->nvml_lib);
    }
    m->nvml_lib = NULL;
    m->nvml_device = NULL;
    m->nvml_fn_shutdown = NULL;
    m->nvml_fn_util = NULL;
    m->nvml_fn_mem = NULL;
    m->nvml_fn_temp = NULL;
    m->nvml_fn_power = NULL;
    m->nvml_fn_clock = NULL;
    m->nvml_fn_fan = NULL;
    m->gpu_backend = GPU_BACKEND_UNCHECKED;
}

void metrics_seed_demo_history(SmonMetrics *m) {
    m->cpu_hist.head = 0;
    m->cpu_hist.count = 0;
    m->gpu_hist.head = 0;
    m->gpu_hist.count = 0;
    m->mem_hist.head = 0;
    m->mem_hist.count = 0;
    m->swap_hist.head = 0;
    m->swap_hist.count = 0;
    m->disk_read_hist.head = 0;
    m->disk_read_hist.count = 0;
    m->disk_write_hist.head = 0;
    m->disk_write_hist.count = 0;
    m->net_down_hist.head = 0;
    m->net_down_hist.count = 0;
    m->net_up_hist.head = 0;
    m->net_up_hist.count = 0;

    double base_cpu = m->cpu_total_pct > 4.0 ? m->cpu_total_pct : 18.0;
    double base_gpu = m->gpu_util_pct > 4.0 ? m->gpu_util_pct : 36.0;
    double base_mem = m->mem_pct > 5.0 ? m->mem_pct : 42.0;
    double base_swap = m->swap_pct;
    double base_dr = m->disk_read_bps > 200000.0 ? m->disk_read_bps : 4.2 * 1024.0 * 1024.0;
    double base_dw = m->disk_write_bps > 100000.0 ? m->disk_write_bps : 1.6 * 1024.0 * 1024.0;
    double base_nd = m->net_down_bps > 50000.0 ? m->net_down_bps : 640.0 * 1024.0;
    double base_nu = m->net_up_bps > 20000.0 ? m->net_up_bps : 180.0 * 1024.0;

    for (int i = 0; i < SMON_HISTORY_LEN; i++) {
        double t = (double)i / 6.0;
        double c = base_cpu + 14.0 * sin(t * 0.9) + 7.5 * cos(t * 2.1);
        if (c < 2.0) c = 2.0;
        if (c > 96.0) c = 96.0;
        ring_push(&m->cpu_hist, c);

        if (m->gpu_available && m->gpu_util_pct >= 0.0) {
            double g = base_gpu + 16.0 * sin(t * 0.8 + 0.5) + 8.0 * cos(t * 1.7);
            if (g < 1.0) g = 1.0;
            if (g > 98.0) g = 98.0;
            ring_push(&m->gpu_hist, g);
        }

        double mem = base_mem + 2.4 * sin(t * 0.35) + 0.8 * cos(t * 1.1);
        if (mem < 1.0) mem = 1.0;
        if (mem > 98.0) mem = 98.0;
        ring_push(&m->mem_hist, mem);

        double swp = base_swap + (base_swap > 0.5 ? 0.6 * sin(t * 0.3) : 0.0);
        if (swp < 0.0) swp = 0.0;
        ring_push(&m->swap_hist, swp);

        double dr = base_dr * (0.45 + 0.55 * fabs(sin(t * 0.75 + 0.4)));
        double dw = base_dw * (0.35 + 0.65 * fabs(cos(t * 0.60)));
        ring_push(&m->disk_read_hist, dr);
        ring_push(&m->disk_write_hist, dw);

        double nd = base_nd * (0.40 + 0.60 * fabs(sin(t * 0.85 + 1.1)));
        double nu = base_nu * (0.30 + 0.70 * fabs(cos(t * 0.95 + 0.3)));
        ring_push(&m->net_down_hist, nd);
        ring_push(&m->net_up_hist, nu);
    }

    if (m->disk_read_bps < 1024.0) m->disk_read_bps = base_dr * 0.72;
    if (m->disk_write_bps < 1024.0) m->disk_write_bps = base_dw * 0.64;
    if (m->net_down_bps < 1024.0) m->net_down_bps = base_nd * 0.80;
    if (m->net_up_bps < 1024.0) m->net_up_bps = base_nu * 0.55;
    if (m->net_session_rx == 0) m->net_session_rx = 428ULL * 1024ULL * 1024ULL;
    if (m->net_session_tx == 0) m->net_session_tx = 94ULL * 1024ULL * 1024ULL;
}
