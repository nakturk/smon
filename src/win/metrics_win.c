/*
 * Windows native system metrics backend for sMon.
 *
 * Collects live CPU, GPU, memory, pagefile/swap, disk I/O, volume usage,
 * and network metrics using pure Win32 / NT / PDH / DXGI / NVML APIs
 * without spawning any child processes.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <winsock2.h>
#include <windows.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <powrprof.h>
#include <winternl.h>
#include <dxgi1_4.h>

#include "../metrics.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Ring buffer helpers shared with renderers */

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

/* Windows internal structures and function typedefs */

/* Matches Win32 PROCESSOR_POWER_INFORMATION layout for CallNtPowerInformation */
typedef struct {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
} SmonProcessorPowerInfo;

typedef NTSTATUS (NTAPI *NtQuerySystemInformationFn)(
    SYSTEM_INFORMATION_CLASS SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength
);

/* NVML ABI-compatible structures and dynamic function pointers */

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

enum {
    WIN_GPU_UNCHECKED = 0,
    WIN_GPU_NONE = 1,
    WIN_GPU_NVML = 2,
    WIN_GPU_DXGI = 3
};

typedef struct {
    LARGE_INTEGER qpc_freq;
    LARGE_INTEGER prev_qpc;
    LARGE_INTEGER last_mount_qpc;
    bool mounts_valid;

    /* CPU tick baselines (index 0 = aggregate, 1..N = logical processors) */
    uint64_t prev_cpu_active[SMON_MAX_CORES + 1];
    uint64_t prev_cpu_total[SMON_MAX_CORES + 1];
    NtQuerySystemInformationFn fn_nt_query_sys_info;

    /* PDH query and counters (all added with English names) */
    PDH_HQUERY pdh_query;
    PDH_HCOUNTER cnt_disk_read;
    PDH_HCOUNTER cnt_disk_write;
    PDH_HCOUNTER cnt_cpu_perf;
    PDH_HCOUNTER cnt_thermal;
    PDH_HCOUNTER cnt_gpu_3d;
    bool pdh_primed;

    /* Network delta state */
    char prev_net_iface[64];
    uint64_t prev_net_rx;
    uint64_t prev_net_tx;
    uint64_t base_net_rx;
    uint64_t base_net_tx;
    bool prev_net_valid;

    /* GPU state */
    int gpu_backend;
    HMODULE nvml_lib;
    void *nvml_device;
    NvmlShutdownFn nvml_shutdown;
    NvmlDeviceGetUtilFn nvml_util;
    NvmlDeviceGetMemFn nvml_mem;
    NvmlDeviceGetTempFn nvml_temp;
    NvmlDeviceGetPowerFn nvml_power;
    NvmlDeviceGetClockFn nvml_clock;
    NvmlDeviceGetFanFn nvml_fan;

    IDXGIAdapter3 *dxgi_adapter;
    LUID dxgi_luid;
    wchar_t dxgi_luid_prefix[64];
} SmonWinMetricsCtx;

/* Convert UTF-16 wide string to UTF-8 safely */
static void wide_to_utf8(const wchar_t *src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src || !*src) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dst_cap, NULL, NULL);
    if (n <= 0) {
        dst[dst_cap - 1] = '\0';
    }
}

/* Load an optional function from an HMODULE with a fallback symbol name */
static FARPROC load_proc_fallback(HMODULE mod, const char *primary, const char *fallback) {
    FARPROC fn = GetProcAddress(mod, primary);
    if (!fn && fallback) {
        fn = GetProcAddress(mod, fallback);
    }
    return fn;
}

/* Initialize PDH query using English counter names so locale does not break queries */
static void init_pdh_counters(SmonWinMetricsCtx *ctx) {
    if (PdhOpenQueryW(NULL, 0, &ctx->pdh_query) != ERROR_SUCCESS) {
        ctx->pdh_query = NULL;
        return;
    }

    if (PdhAddEnglishCounterW(ctx->pdh_query,
                              L"\\PhysicalDisk(_Total)\\Disk Read Bytes/sec",
                              0, &ctx->cnt_disk_read) != ERROR_SUCCESS) {
        ctx->cnt_disk_read = NULL;
    }
    if (PdhAddEnglishCounterW(ctx->pdh_query,
                              L"\\PhysicalDisk(_Total)\\Disk Write Bytes/sec",
                              0, &ctx->cnt_disk_write) != ERROR_SUCCESS) {
        ctx->cnt_disk_write = NULL;
    }
    if (PdhAddEnglishCounterW(ctx->pdh_query,
                              L"\\Processor Information(_Total)\\% Processor Performance",
                              0, &ctx->cnt_cpu_perf) != ERROR_SUCCESS) {
        ctx->cnt_cpu_perf = NULL;
    }
    if (PdhAddEnglishCounterW(ctx->pdh_query,
                              L"\\Thermal Zone Information(*)\\Temperature",
                              0, &ctx->cnt_thermal) != ERROR_SUCCESS) {
        ctx->cnt_thermal = NULL;
    }

    /* Prime initial PDH sample (rate counters require two collections) */
    PdhCollectQueryData(ctx->pdh_query);
}

static void update_uptime_and_host(SmonMetrics *m) {
    if (m->hostname[0] == '\0') {
        DWORD sz = (DWORD)sizeof(m->hostname);
        if (!GetComputerNameExA(ComputerNameDnsHostname, m->hostname, &sz) ||
            m->hostname[0] == '\0') {
            DWORD csz = (DWORD)sizeof(m->hostname);
            if (!GetComputerNameA(m->hostname, &csz) || m->hostname[0] == '\0') {
                snprintf(m->hostname, sizeof(m->hostname), "windows");
            }
        }
        char *dot = strchr(m->hostname, '.');
        if (dot) *dot = '\0';
    }

    m->uptime_sec = (double)GetTickCount64() / 1000.0;
}

static void update_cpu(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    int n_cpus = (int)si.dwNumberOfProcessors;
    if (n_cpus < 1) n_cpus = 1;
    if (n_cpus > SMON_MAX_CORES) n_cpus = SMON_MAX_CORES;
    m->num_cores = n_cpus;

    if (ctx->fn_nt_query_sys_info) {
        SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION perf[SMON_MAX_CORES];
        ULONG ret_len = 0;
        ULONG buf_sz = (ULONG)(sizeof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION) * (size_t)n_cpus);
        NTSTATUS st = ctx->fn_nt_query_sys_info(SystemProcessorPerformanceInformation,
                                                 perf, buf_sz, &ret_len);
        if (st >= 0 && ret_len >= sizeof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION)) {
            int got = (int)(ret_len / sizeof(SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION));
            if (got > n_cpus) got = n_cpus;
            m->num_cores = got;

            uint64_t agg_active = 0;
            uint64_t agg_total = 0;

            for (int i = 0; i < got; i++) {
                /* On Windows, KernelTime already includes IdleTime */
                uint64_t idle = (uint64_t)perf[i].IdleTime.QuadPart;
                uint64_t kernel = (uint64_t)perf[i].KernelTime.QuadPart;
                uint64_t user = (uint64_t)perf[i].UserTime.QuadPart;
                uint64_t total = kernel + user;
                uint64_t active = (total >= idle) ? (total - idle) : 0;

                agg_active += active;
                agg_total += total;

                int slot = i + 1;
                if (m->initialized) {
                    uint64_t dt = (total >= ctx->prev_cpu_total[slot])
                                      ? (total - ctx->prev_cpu_total[slot])
                                      : 0;
                    uint64_t da = (active >= ctx->prev_cpu_active[slot])
                                      ? (active - ctx->prev_cpu_active[slot])
                                      : 0;
                    double pct = (dt > 0) ? (100.0 * (double)da / (double)dt) : 0.0;
                    if (pct < 0.0) pct = 0.0;
                    if (pct > 100.0) pct = 100.0;
                    m->cpu_core_pct[i] = pct;
                }
                ctx->prev_cpu_active[slot] = active;
                ctx->prev_cpu_total[slot] = total;
            }

            if (m->initialized) {
                uint64_t dt = (agg_total >= ctx->prev_cpu_total[0])
                                  ? (agg_total - ctx->prev_cpu_total[0])
                                  : 0;
                uint64_t da = (agg_active >= ctx->prev_cpu_active[0])
                                  ? (agg_active - ctx->prev_cpu_active[0])
                                  : 0;
                double pct = (dt > 0) ? (100.0 * (double)da / (double)dt) : 0.0;
                if (pct < 0.0) pct = 0.0;
                if (pct > 100.0) pct = 100.0;
                m->cpu_total_pct = pct;
                ring_push(&m->cpu_hist, m->cpu_total_pct);
            }
            ctx->prev_cpu_active[0] = agg_active;
            ctx->prev_cpu_total[0] = agg_total;
        }
    }

    /* CPU Frequency: combine CallNtPowerInformation MaxMhz with PDH % Processor Performance */
    m->cpu_freq_ghz = -1.0;
    SmonProcessorPowerInfo ppi[SMON_MAX_CORES];
    memset(ppi, 0, sizeof(ppi));
    ULONG ppi_sz = (ULONG)(sizeof(SmonProcessorPowerInfo) * (size_t)m->num_cores);
    if (CallNtPowerInformation(ProcessorInformation, NULL, 0, ppi, ppi_sz) == 0) {
        double sum_cur = 0.0, sum_max = 0.0;
        int cnt = 0;
        for (int i = 0; i < m->num_cores; i++) {
            if (ppi[i].MaxMhz > 0) {
                sum_max += (double)ppi[i].MaxMhz;
                sum_cur += (double)(ppi[i].CurrentMhz > 0 ? ppi[i].CurrentMhz : ppi[i].MaxMhz);
                cnt++;
            }
        }
        if (cnt > 0) {
            double avg_max = sum_max / (double)cnt;
            double avg_cur = sum_cur / (double)cnt;
            double perf_pct = -1.0;
            if (ctx->pdh_primed && ctx->cnt_cpu_perf) {
                PDH_FMT_COUNTERVALUE val;
                if (PdhGetFormattedCounterValue(ctx->cnt_cpu_perf, PDH_FMT_DOUBLE,
                                                NULL, &val) == ERROR_SUCCESS &&
                    val.CStatus == ERROR_SUCCESS && val.doubleValue > 0.0) {
                    perf_pct = val.doubleValue;
                }
            }
            if (perf_pct > 0.0) {
                m->cpu_freq_ghz = (avg_max * (perf_pct / 100.0)) / 1000.0;
            } else {
                m->cpu_freq_ghz = avg_cur / 1000.0;
            }
        }
    }

    /* CPU Temperature via ACPI Thermal Zone PDH counter (values are reported in Kelvin) */
    m->cpu_temp_c = -1.0;
    if (ctx->pdh_primed && ctx->cnt_thermal) {
        DWORD buf_sz = 0;
        DWORD item_cnt = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(ctx->cnt_thermal, PDH_FMT_DOUBLE,
                                                     &buf_sz, &item_cnt, NULL);
        if (st == (PDH_STATUS)PDH_MORE_DATA && buf_sz > 0) {
            PDH_FMT_COUNTERVALUE_ITEM_W *items =
                (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(buf_sz);
            if (items) {
                if (PdhGetFormattedCounterArrayW(ctx->cnt_thermal, PDH_FMT_DOUBLE,
                                                 &buf_sz, &item_cnt, items) == ERROR_SUCCESS) {
                    double best_c = -1.0;
                    for (DWORD i = 0; i < item_cnt; i++) {
                        if (items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
                        double k = items[i].FmtValue.doubleValue;
                        /* Valid ACPI thermal zone temperatures in Kelvin (~15C..122C) */
                        if (k > 288.0 && k < 395.0) {
                            double c = k - 273.15;
                            if (c > best_c) best_c = c;
                        }
                    }
                    if (best_c > 0.0) {
                        m->cpu_temp_c = best_c;
                    }
                }
                free(items);
            }
        }
    }
}

/* Try initializing NVIDIA NVML from System32 or NVSMI */
static bool try_init_nvml_win(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    HMODULE lib = LoadLibraryW(L"nvml.dll");
    if (!lib) {
        lib = LoadLibraryW(L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll");
    }
    if (!lib) return false;

    NvmlInitFn fn_init = (NvmlInitFn)(void *)load_proc_fallback(lib, "nvmlInit_v2", "nvmlInit");
    NvmlShutdownFn fn_shutdown = (NvmlShutdownFn)(void *)GetProcAddress(lib, "nvmlShutdown");
    NvmlDeviceGetCountFn fn_count =
        (NvmlDeviceGetCountFn)(void *)load_proc_fallback(lib, "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount");
    NvmlDeviceGetHandleFn fn_handle =
        (NvmlDeviceGetHandleFn)(void *)load_proc_fallback(lib, "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex");

    if (!fn_init || !fn_shutdown || !fn_count || !fn_handle) {
        FreeLibrary(lib);
        return false;
    }

    if (fn_init() != 0) {
        FreeLibrary(lib);
        return false;
    }

    unsigned int count = 0;
    void *dev = NULL;
    if (fn_count(&count) != 0 || count == 0 || fn_handle(0, &dev) != 0 || !dev) {
        fn_shutdown();
        FreeLibrary(lib);
        return false;
    }

    ctx->nvml_lib = lib;
    ctx->nvml_device = dev;
    ctx->nvml_shutdown = fn_shutdown;
    ctx->nvml_util = (NvmlDeviceGetUtilFn)(void *)GetProcAddress(lib, "nvmlDeviceGetUtilizationRates");
    ctx->nvml_mem = (NvmlDeviceGetMemFn)(void *)GetProcAddress(lib, "nvmlDeviceGetMemoryInfo");
    ctx->nvml_temp = (NvmlDeviceGetTempFn)(void *)GetProcAddress(lib, "nvmlDeviceGetTemperature");
    ctx->nvml_power = (NvmlDeviceGetPowerFn)(void *)GetProcAddress(lib, "nvmlDeviceGetPowerUsage");
    ctx->nvml_clock = (NvmlDeviceGetClockFn)(void *)GetProcAddress(lib, "nvmlDeviceGetClockInfo");
    ctx->nvml_fan = (NvmlDeviceGetFanFn)(void *)GetProcAddress(lib, "nvmlDeviceGetFanSpeed");

    snprintf(m->gpu_name, sizeof(m->gpu_name), "NVIDIA GPU");
    NvmlDeviceGetNameFn fn_name = (NvmlDeviceGetNameFn)(void *)GetProcAddress(lib, "nvmlDeviceGetName");
    if (fn_name) {
        char nbuf[96] = {0};
        if (fn_name(dev, nbuf, sizeof(nbuf)) == 0 && nbuf[0] != '\0') {
            snprintf(m->gpu_name, sizeof(m->gpu_name), "%s", nbuf);
        }
    }

    ctx->gpu_backend = WIN_GPU_NVML;
    m->gpu_available = true;
    return true;
}

/* Local copy of IID_IDXGIAdapter3 so linking does not depend on newer libuuid.a exports */
static const GUID SMON_IID_IDXGIAdapter3 = {
    0x645967a4, 0x1392, 0x4310, { 0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd }
};

/* Fallback GPU discovery using DXGI 1.4 + PDH 3D GPU Engine counter */
static bool try_init_dxgi_win(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    IDXGIFactory1 *factory = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)) || !factory) {
        return false;
    }

    IDXGIAdapter1 *best_adapter = NULL;
    DXGI_ADAPTER_DESC1 best_desc;
    memset(&best_desc, 0, sizeof(best_desc));
    SIZE_T best_vram = 0;

    for (UINT idx = 0;; idx++) {
        IDXGIAdapter1 *adapter = NULL;
        if (IDXGIFactory1_EnumAdapters1(factory, idx, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (!adapter) continue;

        DXGI_ADAPTER_DESC1 desc;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) {
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                if (!best_adapter || desc.DedicatedVideoMemory > best_vram) {
                    if (best_adapter) IDXGIAdapter1_Release(best_adapter);
                    best_adapter = adapter;
                    best_desc = desc;
                    best_vram = desc.DedicatedVideoMemory;
                    adapter = NULL;
                }
            }
        }
        if (adapter) IDXGIAdapter1_Release(adapter);
    }

    IDXGIFactory1_Release(factory);
    if (!best_adapter) return false;

    IDXGIAdapter3 *adapter3 = NULL;
    HRESULT hr = IDXGIAdapter1_QueryInterface(best_adapter, &SMON_IID_IDXGIAdapter3, (void **)&adapter3);
    IDXGIAdapter1_Release(best_adapter);
    if (FAILED(hr) || !adapter3) {
        return false;
    }

    ctx->dxgi_adapter = adapter3;
    ctx->dxgi_luid = best_desc.AdapterLuid;
    swprintf(ctx->dxgi_luid_prefix, 64, L"luid_0x%08lX_0x%08lX_",
             (unsigned long)best_desc.AdapterLuid.HighPart,
             (unsigned long)best_desc.AdapterLuid.LowPart);

    wide_to_utf8(best_desc.Description, m->gpu_name, sizeof(m->gpu_name));
    if (m->gpu_name[0] == '\0') {
        snprintf(m->gpu_name, sizeof(m->gpu_name), "GPU");
    }

    if (ctx->pdh_query && !ctx->cnt_gpu_3d) {
        if (PdhAddEnglishCounterW(ctx->pdh_query,
                                  L"\\GPU Engine(*engtype_3D)\\Utilization Percentage",
                                  0, &ctx->cnt_gpu_3d) != ERROR_SUCCESS) {
            ctx->cnt_gpu_3d = NULL;
        } else {
            PdhCollectQueryData(ctx->pdh_query);
        }
    }

    ctx->gpu_backend = WIN_GPU_DXGI;
    m->gpu_available = true;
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

static void update_gpu_nvml_win(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    if (ctx->nvml_util) {
        NvmlUtilization util = {0, 0};
        if (ctx->nvml_util(ctx->nvml_device, &util) == 0) {
            double pct = (double)util.gpu;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            m->gpu_util_pct = pct;
        }
    }

    if (ctx->nvml_mem) {
        NvmlMemory mem = {0, 0, 0};
        if (ctx->nvml_mem(ctx->nvml_device, &mem) == 0 && mem.total > 0) {
            m->gpu_vram_used_bytes = (uint64_t)mem.used;
            m->gpu_vram_total_bytes = (uint64_t)mem.total;
            m->gpu_vram_pct = 100.0 * (double)mem.used / (double)mem.total;
            if (m->gpu_vram_pct > 100.0) m->gpu_vram_pct = 100.0;
        }
    }

    if (ctx->nvml_temp) {
        unsigned int temp = 0;
        if (ctx->nvml_temp(ctx->nvml_device, 0, &temp) == 0 && temp < 200) {
            m->gpu_temp_c = (double)temp;
        }
    }

    if (ctx->nvml_power) {
        unsigned int mw = 0;
        if (ctx->nvml_power(ctx->nvml_device, &mw) == 0) {
            m->gpu_power_w = (double)mw / 1000.0;
        }
    }

    if (ctx->nvml_clock) {
        unsigned int mhz = 0;
        if (ctx->nvml_clock(ctx->nvml_device, 0, &mhz) == 0) {
            m->gpu_clock_mhz = (int)mhz;
        }
    }

    if (ctx->nvml_fan) {
        unsigned int fan = 0;
        if (ctx->nvml_fan(ctx->nvml_device, &fan) == 0 && fan <= 100) {
            m->gpu_fan_pct = (int)fan;
        }
    }
}

static void update_gpu_dxgi_win(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    if (ctx->dxgi_adapter) {
        DXGI_QUERY_VIDEO_MEMORY_INFO vmem;
        memset(&vmem, 0, sizeof(vmem));
        if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(
                ctx->dxgi_adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmem)) &&
            vmem.Budget > 0) {
            m->gpu_vram_used_bytes = (uint64_t)vmem.CurrentUsage;
            m->gpu_vram_total_bytes = (uint64_t)vmem.Budget;
            m->gpu_vram_pct = 100.0 * (double)vmem.CurrentUsage / (double)vmem.Budget;
            if (m->gpu_vram_pct > 100.0) m->gpu_vram_pct = 100.0;
        }
    }

    if (ctx->pdh_primed && ctx->cnt_gpu_3d) {
        DWORD buf_sz = 0;
        DWORD item_cnt = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(ctx->cnt_gpu_3d, PDH_FMT_DOUBLE,
                                                     &buf_sz, &item_cnt, NULL);
        if (st == (PDH_STATUS)PDH_MORE_DATA && buf_sz > 0) {
            PDH_FMT_COUNTERVALUE_ITEM_W *items =
                (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(buf_sz);
            if (items) {
                if (PdhGetFormattedCounterArrayW(ctx->cnt_gpu_3d, PDH_FMT_DOUBLE,
                                                 &buf_sz, &item_cnt, items) == ERROR_SUCCESS) {
                    double luid_sum = 0.0;
                    double total_sum = 0.0;
                    bool luid_matched = false;
                    for (DWORD i = 0; i < item_cnt; i++) {
                        if (items[i].FmtValue.CStatus != ERROR_SUCCESS) continue;
                        double v = items[i].FmtValue.doubleValue;
                        if (v < 0.0) continue;
                        total_sum += v;
                        if (items[i].szName &&
                            _wcsnicmp(items[i].szName, L"pid_", 4) == 0 &&
                            wcsstr(items[i].szName, ctx->dxgi_luid_prefix) != NULL) {
                            luid_sum += v;
                            luid_matched = true;
                        }
                    }
                    double util = luid_matched ? luid_sum : total_sum;
                    if (util > 100.0) util = 100.0;
                    m->gpu_util_pct = util;
                }
                free(items);
            }
        }
    }
}

static void update_gpu(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    if (ctx->gpu_backend == WIN_GPU_UNCHECKED) {
        if (!try_init_nvml_win(m, ctx) && !try_init_dxgi_win(m, ctx)) {
            ctx->gpu_backend = WIN_GPU_NONE;
            m->gpu_available = false;
        }
    }

    reset_gpu_tick_values(m);

    if (ctx->gpu_backend == WIN_GPU_NVML) {
        update_gpu_nvml_win(m, ctx);
    } else if (ctx->gpu_backend == WIN_GPU_DXGI) {
        update_gpu_dxgi_win(m, ctx);
    } else {
        return;
    }

    if (m->initialized && m->gpu_util_pct >= 0.0) {
        ring_push(&m->gpu_hist, m->gpu_util_pct);
    }
}

/* Accumulator for EnumPageFilesW */
typedef struct {
    uint64_t total_pages;
    uint64_t in_use_pages;
} PageFileAccum;

static BOOL CALLBACK enum_pagefiles_cb(LPVOID context,
                                       PENUM_PAGE_FILE_INFORMATION pinfo,
                                       LPCWSTR filename) {
    (void)filename;
    PageFileAccum *acc = (PageFileAccum *)context;
    acc->total_pages += (uint64_t)pinfo->TotalSize;
    acc->in_use_pages += (uint64_t)pinfo->TotalInUse;
    return TRUE;
}

static void update_memory(SmonMetrics *m) {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return;

    m->mem_total_kb = (uint64_t)(ms.ullTotalPhys / 1024ULL);
    m->mem_avail_kb = (uint64_t)(ms.ullAvailPhys / 1024ULL);
    m->mem_used_kb = (m->mem_total_kb >= m->mem_avail_kb)
                         ? (m->mem_total_kb - m->mem_avail_kb)
                         : 0;
    m->mem_pct = (m->mem_total_kb > 0)
                     ? (100.0 * (double)m->mem_used_kb / (double)m->mem_total_kb)
                     : 0.0;

    PERFORMANCE_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    pi.cb = sizeof(pi);
    uint64_t page_sz = 4096ULL;
    if (GetPerformanceInfo(&pi, sizeof(pi)) && pi.PageSize > 0) {
        page_sz = (uint64_t)pi.PageSize;
        m->mem_cached_kb = ((uint64_t)pi.SystemCache * page_sz) / 1024ULL;
        if (m->mem_cached_kb > m->mem_avail_kb) {
            m->mem_cached_kb = m->mem_avail_kb;
        }
    } else {
        m->mem_cached_kb = 0;
    }

    PageFileAccum pfa = {0, 0};
    if (EnumPageFilesW(enum_pagefiles_cb, &pfa) && pfa.total_pages > 0) {
        m->swap_total_kb = (pfa.total_pages * page_sz) / 1024ULL;
        m->swap_used_kb = (pfa.in_use_pages * page_sz) / 1024ULL;
        if (m->swap_used_kb > m->swap_total_kb) {
            m->swap_used_kb = m->swap_total_kb;
        }
    } else if (ms.ullTotalPageFile > ms.ullTotalPhys) {
        /* Fallback estimate using virtual commit headroom */
        m->swap_total_kb = (uint64_t)((ms.ullTotalPageFile - ms.ullTotalPhys) / 1024ULL);
        uint64_t commit_used = (uint64_t)((ms.ullTotalPageFile - ms.ullAvailPageFile) / 1024ULL);
        m->swap_used_kb = (commit_used > m->mem_used_kb) ? (commit_used - m->mem_used_kb) : 0;
        if (m->swap_used_kb > m->swap_total_kb) {
            m->swap_used_kb = m->swap_total_kb;
        }
    } else {
        m->swap_total_kb = 0;
        m->swap_used_kb = 0;
    }

    m->swap_pct = (m->swap_total_kb > 0)
                      ? (100.0 * (double)m->swap_used_kb / (double)m->swap_total_kb)
                      : 0.0;

    if (m->initialized) {
        ring_push(&m->mem_hist, m->mem_pct);
        ring_push(&m->swap_hist, m->swap_pct);
    }
}

static void update_disk_io(SmonMetrics *m, SmonWinMetricsCtx *ctx) {
    if (!ctx->pdh_primed) return;

    double r_bps = 0.0;
    double w_bps = 0.0;
    PDH_FMT_COUNTERVALUE val;

    if (ctx->cnt_disk_read &&
        PdhGetFormattedCounterValue(ctx->cnt_disk_read, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS &&
        val.CStatus == ERROR_SUCCESS && val.doubleValue > 0.0) {
        r_bps = val.doubleValue;
    }
    if (ctx->cnt_disk_write &&
        PdhGetFormattedCounterValue(ctx->cnt_disk_write, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS &&
        val.CStatus == ERROR_SUCCESS && val.doubleValue > 0.0) {
        w_bps = val.doubleValue;
    }

    m->disk_read_bps = r_bps;
    m->disk_write_bps = w_bps;

    if (m->initialized) {
        ring_push(&m->disk_read_hist, r_bps);
        ring_push(&m->disk_write_hist, w_bps);
    }
}

static int cmp_mounts_win(const void *a, const void *b) {
    const SmonMount *ma = (const SmonMount *)a;
    const SmonMount *mb = (const SmonMount *)b;
    if (_stricmp(ma->mount_point, "C:\\") == 0) return -1;
    if (_stricmp(mb->mount_point, "C:\\") == 0) return 1;
    return _stricmp(ma->mount_point, mb->mount_point);
}

static void update_mounts(SmonMetrics *m, SmonWinMetricsCtx *ctx,
                          const LARGE_INTEGER *now, int max_mounts) {
    if (ctx->mounts_valid && ctx->qpc_freq.QuadPart > 0) {
        double elapsed = (double)(now->QuadPart - ctx->last_mount_qpc.QuadPart) /
                         (double)ctx->qpc_freq.QuadPart;
        if (elapsed < 10.0) return;
    }

    wchar_t drives[512];
    DWORD len = GetLogicalDriveStringsW((DWORD)(sizeof(drives) / sizeof(drives[0])) - 1, drives);
    if (len == 0 || len >= sizeof(drives) / sizeof(drives[0])) return;

    SmonMount cands[32];
    int cand_count = 0;

    for (const wchar_t *p = drives; *p && cand_count < 32; p += wcslen(p) + 1) {
        UINT dtype = GetDriveTypeW(p);
        if (dtype != DRIVE_FIXED && dtype != DRIVE_REMOVABLE) continue;

        ULARGE_INTEGER avail_bytes, total_bytes, free_bytes;
        if (!GetDiskFreeSpaceExW(p, &avail_bytes, &total_bytes, &free_bytes) ||
            total_bytes.QuadPart == 0) {
            continue;
        }

        uint64_t total = (uint64_t)total_bytes.QuadPart;
        uint64_t free_all = (uint64_t)free_bytes.QuadPart;
        uint64_t used = (total >= free_all) ? (total - free_all) : 0;
        double pct = 100.0 * (double)used / (double)total;
        if (pct > 100.0) pct = 100.0;

        char mp_utf8[128];
        wide_to_utf8(p, mp_utf8, sizeof(mp_utf8));

        wchar_t vol_name[64] = {0};
        GetVolumeInformationW(p, vol_name, (DWORD)(sizeof(vol_name) / sizeof(vol_name[0])),
                              NULL, NULL, NULL, NULL, 0);
        char vol_utf8[64] = {0};
        wide_to_utf8(vol_name, vol_utf8, sizeof(vol_utf8));

        SmonMount *dst = &cands[cand_count];
        snprintf(dst->mount_point, sizeof(dst->mount_point), "%s", mp_utf8);
        if (vol_utf8[0] != '\0') {
            snprintf(dst->label, sizeof(dst->label), "%c: %s",
                     (char)toupper((unsigned char)mp_utf8[0]), vol_utf8);
        } else {
            snprintf(dst->label, sizeof(dst->label), "%c:",
                     (char)toupper((unsigned char)mp_utf8[0]));
        }
        dst->total_bytes = total;
        dst->used_bytes = used;
        dst->used_pct = pct;
        cand_count++;
    }

    if (cand_count > 1) {
        qsort(cands, (size_t)cand_count, sizeof(SmonMount), cmp_mounts_win);
    }

    int limit = max_mounts;
    if (limit < 1) limit = 1;
    if (limit > SMON_MAX_MOUNTS) limit = SMON_MAX_MOUNTS;
    m->mount_count = (cand_count < limit) ? cand_count : limit;
    for (int i = 0; i < m->mount_count; i++) {
        m->mounts[i] = cands[i];
    }

    ctx->last_mount_qpc = *now;
    ctx->mounts_valid = true;
}

static bool is_virtual_win_iface(const MIB_IF_ROW2 *row, const char *alias) {
    if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK || row->Type == IF_TYPE_TUNNEL) {
        return true;
    }
    if (row->InterfaceAndOperStatusFlags.FilterInterface) {
        return true;
    }
    if (!row->InterfaceAndOperStatusFlags.HardwareInterface) {
        return true;
    }
    if (_strnicmp(alias, "Loopback", 8) == 0 ||
        _strnicmp(alias, "vEthernet", 9) == 0) {
        return true;
    }
    return false;
}

static void update_network(SmonMetrics *m, SmonWinMetricsCtx *ctx,
                           const char *preferred_iface, double dt_sec) {
    PMIB_IF_TABLE2 table = NULL;
    if (GetIfTable2(&table) != NO_ERROR || !table) return;

    bool auto_mode = (!preferred_iface || !*preferred_iface ||
                      strcmp(preferred_iface, "auto") == 0);

    char best_iface[64] = {0};
    uint64_t best_rx = 0, best_tx = 0;
    bool best_is_up = false;
    uint64_t best_score = 0;

    /* Two passes in auto mode: first prefer hardware NICs, fallback to any non-loopback */
    for (int pass = 0; pass < (auto_mode ? 2 : 1); pass++) {
        for (ULONG i = 0; i < table->NumEntries; i++) {
            const MIB_IF_ROW2 *row = &table->Table[i];
            if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            if (row->InterfaceAndOperStatusFlags.FilterInterface) continue;

            char alias[64];
            wide_to_utf8(row->Alias, alias, sizeof(alias));
            if (alias[0] == '\0') {
                wide_to_utf8(row->Description, alias, sizeof(alias));
            }
            if (alias[0] == '\0') continue;

            uint64_t rx_bytes = (uint64_t)row->InOctets;
            uint64_t tx_bytes = (uint64_t)row->OutOctets;
            bool up = (row->OperStatus == IfOperStatusUp);

            if (!auto_mode) {
                if (_stricmp(alias, preferred_iface) == 0) {
                    snprintf(best_iface, sizeof(best_iface), "%s", alias);
                    best_rx = rx_bytes;
                    best_tx = tx_bytes;
                    best_is_up = up;
                    break;
                }
                continue;
            }

            if (pass == 0 && is_virtual_win_iface(row, alias)) continue;

            uint64_t score = rx_bytes + tx_bytes;
            bool better = false;
            if (best_iface[0] == '\0') {
                better = true;
            } else if (up && !best_is_up) {
                better = true;
            } else if (up == best_is_up) {
                if (strcmp(alias, ctx->prev_net_iface) == 0 && score > 0) {
                    if (best_score == 0 || score >= best_score) better = true;
                } else if (score > best_score && strcmp(best_iface, ctx->prev_net_iface) != 0) {
                    better = true;
                } else if (best_score == 0 && score > 0) {
                    better = true;
                }
            }

            if (better) {
                snprintf(best_iface, sizeof(best_iface), "%s", alias);
                best_rx = rx_bytes;
                best_tx = tx_bytes;
                best_is_up = up;
                best_score = score;
            }
        }
        if (best_iface[0] != '\0') break;
    }

    FreeMibTable(table);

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

    if (ctx->prev_net_valid && strcmp(ctx->prev_net_iface, best_iface) == 0 && dt_sec > 0.001) {
        uint64_t d_rx = (best_rx >= ctx->prev_net_rx) ? (best_rx - ctx->prev_net_rx) : 0;
        uint64_t d_tx = (best_tx >= ctx->prev_net_tx) ? (best_tx - ctx->prev_net_tx) : 0;
        m->net_down_bps = (double)d_rx / dt_sec;
        m->net_up_bps = (double)d_tx / dt_sec;
        m->net_session_rx = (best_rx >= ctx->base_net_rx) ? (best_rx - ctx->base_net_rx) : 0;
        m->net_session_tx = (best_tx >= ctx->base_net_tx) ? (best_tx - ctx->base_net_tx) : 0;

        ring_push(&m->net_down_hist, m->net_down_bps);
        ring_push(&m->net_up_hist, m->net_up_bps);
    } else {
        snprintf(ctx->prev_net_iface, sizeof(ctx->prev_net_iface), "%s", best_iface);
        ctx->base_net_rx = best_rx;
        ctx->base_net_tx = best_tx;
        m->net_session_rx = 0;
        m->net_session_tx = 0;
        m->net_down_bps = 0.0;
        m->net_up_bps = 0.0;
        m->net_down_hist.count = 0;
        m->net_down_hist.head = 0;
        m->net_up_hist.count = 0;
        m->net_up_hist.head = 0;
        ctx->prev_net_valid = true;
    }

    ctx->prev_net_rx = best_rx;
    ctx->prev_net_tx = best_tx;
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

    /* Prevent system popups if a removable drive has no media */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    SmonWinMetricsCtx *ctx = (SmonWinMetricsCtx *)calloc(1, sizeof(SmonWinMetricsCtx));
    m->win_ctx = ctx;
    if (!ctx) return;

    QueryPerformanceFrequency(&ctx->qpc_freq);
    QueryPerformanceCounter(&ctx->prev_qpc);

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        ctx->fn_nt_query_sys_info =
            (NtQuerySystemInformationFn)(void *)GetProcAddress(ntdll, "NtQuerySystemInformation");
    }

    init_pdh_counters(ctx);
    metrics_update(m, "auto", SMON_MAX_MOUNTS, false);
}

void metrics_update(SmonMetrics *m, const char *preferred_iface, int max_mounts, bool poll_gpu) {
    SmonWinMetricsCtx *ctx = (SmonWinMetricsCtx *)m->win_ctx;
    if (!ctx) return;

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double dt_sec = 0.0;
    if (ctx->qpc_freq.QuadPart > 0) {
        dt_sec = (double)(now.QuadPart - ctx->prev_qpc.QuadPart) /
                 (double)ctx->qpc_freq.QuadPart;
    }
    if (dt_sec < 0.0) dt_sec = 0.0;

    if (ctx->pdh_query) {
        if (PdhCollectQueryData(ctx->pdh_query) == ERROR_SUCCESS && m->initialized) {
            ctx->pdh_primed = true;
        }
    }

    update_uptime_and_host(m);
    update_cpu(m, ctx);
    if (poll_gpu) {
        update_gpu(m, ctx);
    }
    update_memory(m);
    update_disk_io(m, ctx);
    update_mounts(m, ctx, &now, max_mounts);
    update_network(m, ctx, preferred_iface, dt_sec);

    ctx->prev_qpc = now;
    m->initialized = true;
}

void metrics_cleanup(SmonMetrics *m) {
    if (!m) return;
    SmonWinMetricsCtx *ctx = (SmonWinMetricsCtx *)m->win_ctx;
    if (ctx) {
        if (ctx->nvml_lib) {
            if (ctx->nvml_shutdown) {
                ctx->nvml_shutdown();
            }
            FreeLibrary(ctx->nvml_lib);
        }
        if (ctx->dxgi_adapter) {
            IDXGIAdapter3_Release(ctx->dxgi_adapter);
        }
        if (ctx->pdh_query) {
            PdhCloseQuery(ctx->pdh_query);
        }
        free(ctx);
        m->win_ctx = NULL;
    }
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
