#ifndef SMON_METRICS_H
#define SMON_METRICS_H

#include <stdbool.h>
#include <stdint.h>
#ifndef _WIN32
#include <time.h>
#endif

#define SMON_HISTORY_LEN 60
#define SMON_MAX_CORES 128
#define SMON_MAX_MOUNTS 8

typedef struct {
    double data[SMON_HISTORY_LEN];
    int head;
    int count;
} RingBuf;

typedef struct {
    char mount_point[128];
    char label[32];
    uint64_t total_bytes;
    uint64_t used_bytes;
    double used_pct;
} SmonMount;

typedef struct {
    /* System */
    char hostname[64];
    double uptime_sec;

    /* CPU */
    int num_cores;
    double cpu_total_pct;
    double cpu_core_pct[SMON_MAX_CORES];
    RingBuf cpu_hist;
    double cpu_temp_c;   /* -1.0 if unavailable */
    double cpu_freq_ghz; /* -1.0 if unavailable */

    /* GPU */
    bool gpu_available;
    char gpu_name[96];
    double gpu_util_pct; /* -1.0 if unavailable */
    RingBuf gpu_hist;
    uint64_t gpu_vram_used_bytes;
    uint64_t gpu_vram_total_bytes;
    double gpu_vram_pct;
    double gpu_temp_c;   /* -1.0 if unavailable */
    double gpu_power_w;  /* -1.0 if unavailable */
    int gpu_clock_mhz;   /* -1 if unavailable */
    int gpu_fan_pct;     /* -1 if unavailable */

    /* Memory & Swap (KB) */
    uint64_t mem_total_kb;
    uint64_t mem_used_kb;
    uint64_t mem_cached_kb;
    uint64_t mem_avail_kb;
    double mem_pct;
    RingBuf mem_hist;

    uint64_t swap_total_kb;
    uint64_t swap_used_kb;
    double swap_pct;
    RingBuf swap_hist;

    /* Disk I/O */
    double disk_read_bps;
    double disk_write_bps;
    RingBuf disk_read_hist;
    RingBuf disk_write_hist;

    /* Disk Mounts */
    int mount_count;
    SmonMount mounts[SMON_MAX_MOUNTS];

    /* Network */
    char net_iface[64];
    bool net_up;
    double net_down_bps;
    double net_up_bps;
    uint64_t net_session_rx;
    uint64_t net_session_tx;
    RingBuf net_down_hist;
    RingBuf net_up_hist;

    /* Internal state for deltas (zero-alloc) */
    bool initialized;
#ifdef _WIN32
    /* Opaque Windows backend context allocated in metrics_init() */
    void *win_ctx;
#else
    struct timespec prev_ts;
    uint64_t prev_cpu_active[SMON_MAX_CORES + 1];
    uint64_t prev_cpu_total[SMON_MAX_CORES + 1];
    uint64_t prev_disk_read_sectors;
    uint64_t prev_disk_write_sectors;
    bool prev_disk_valid;

    char prev_net_iface[64];
    uint64_t prev_net_rx;
    uint64_t prev_net_tx;
    uint64_t base_net_rx;
    uint64_t base_net_tx;
    bool prev_net_valid;

    char hwmon_temp_path[512];
    bool hwmon_checked;
    struct timespec last_mount_ts;
    bool mounts_valid;

    /* GPU backend state */
    int gpu_backend; /* 0=unchecked, 1=none, 2=nvml, 3=amd_sysfs, 4=intel_sysfs */
    void *nvml_lib;
    void *nvml_device;
    void *nvml_fn_shutdown;
    void *nvml_fn_util;
    void *nvml_fn_mem;
    void *nvml_fn_temp;
    void *nvml_fn_power;
    void *nvml_fn_clock;
    void *nvml_fn_fan;
    char gpu_sysfs_dir[512];
    char gpu_hwmon_dir[512];
#endif
} SmonMetrics;

void ring_push(RingBuf *rb, double val);
double ring_get(const RingBuf *rb, int idx);
double ring_max(const RingBuf *rb, double min_floor);

void metrics_init(SmonMetrics *m);
void metrics_update(SmonMetrics *m, const char *preferred_iface, int max_mounts, bool poll_gpu);
void metrics_cleanup(SmonMetrics *m);
void metrics_seed_demo_history(SmonMetrics *m);

#endif
