#include "perf_monitor.h"

#include <algorithm>
#include <chrono>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

namespace ab_runtime {

namespace {

PerfStats g_stats{};
bool g_initialized = false;
auto g_last_sample = std::chrono::steady_clock::now();
uint64_t g_last_vsync_tick = 0;

#if defined(_WIN32)
ULONGLONG g_prev_sys_idle = 0;
ULONGLONG g_prev_sys_kernel = 0;
ULONGLONG g_prev_sys_user = 0;
ULONGLONG g_prev_proc_kernel = 0;
ULONGLONG g_prev_proc_user = 0;
DWORD g_num_processors = 1;

PDH_HQUERY g_gpu_query = nullptr;
PDH_HCOUNTER g_gpu_counter = nullptr;
bool g_gpu_ready = false;

ULONGLONG filetime_to_u64(const FILETIME& ft) {
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return ui.QuadPart;
}

void sample_cpu_windows() {
    FILETIME sys_idle{}, sys_kernel{}, sys_user{};
    FILETIME proc_create{}, proc_exit{}, proc_kernel{}, proc_user{};
    if (!GetSystemTimes(&sys_idle, &sys_kernel, &sys_user) ||
        !GetProcessTimes(GetCurrentProcess(), &proc_create, &proc_exit, &proc_kernel, &proc_user)) {
        return;
    }

    const ULONGLONG sk = filetime_to_u64(sys_kernel);
    const ULONGLONG su = filetime_to_u64(sys_user);
    const ULONGLONG pk = filetime_to_u64(proc_kernel);
    const ULONGLONG pu = filetime_to_u64(proc_user);

    const ULONGLONG sys_total = (sk - g_prev_sys_kernel) + (su - g_prev_sys_user);
    const ULONGLONG proc_total = (pk - g_prev_proc_kernel) + (pu - g_prev_proc_user);

    g_prev_sys_idle = filetime_to_u64(sys_idle);
    g_prev_sys_kernel = sk;
    g_prev_sys_user = su;
    g_prev_proc_kernel = pk;
    g_prev_proc_user = pu;

    if (sys_total > 0) {
        const double pct = (100.0 * static_cast<double>(proc_total)) / static_cast<double>(sys_total);
        g_stats.cpu_percent = std::clamp(pct, 0.0, 100.0);
    }
}

void sample_gpu_windows() {
    if (!g_gpu_ready || !g_gpu_query || !g_gpu_counter) {
        g_stats.gpu_percent = -1.0;
        return;
    }
    if (PdhCollectQueryData(g_gpu_query) != ERROR_SUCCESS) {
        return;
    }
    DWORD buf_size = 0;
    DWORD item_count = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayA(g_gpu_counter, PDH_FMT_DOUBLE, &buf_size, &item_count, nullptr);
    if (st != PDH_MORE_DATA || buf_size == 0) {
        return;
    }
    std::vector<uint8_t> buf(buf_size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_A*>(buf.data());
    if (PdhGetFormattedCounterArrayA(g_gpu_counter, PDH_FMT_DOUBLE, &buf_size, &item_count, items) == ERROR_SUCCESS) {
        double sum_3d = 0.0;
        for (DWORD i = 0; i < item_count; ++i) {
            if (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].FmtValue.doubleValue > 0.0) {
                sum_3d += items[i].FmtValue.doubleValue;
            }
        }
        g_stats.gpu_percent = std::clamp(sum_3d, 0.0, 100.0);
    }
}
#endif

} // namespace

void init_perf_monitor() {
    if (g_initialized) return;
    g_initialized = true;
    g_last_sample = std::chrono::steady_clock::now();
    g_last_vsync_tick = 0;
    g_stats = {};

#if defined(_WIN32)
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    g_num_processors = std::max<DWORD>(1, si.dwNumberOfProcessors);

    FILETIME idle{}, sk{}, su{}, pc{}, pe{}, pk{}, pu{};
    if (GetSystemTimes(&idle, &sk, &su)) {
        g_prev_sys_idle = filetime_to_u64(idle);
        g_prev_sys_kernel = filetime_to_u64(sk);
        g_prev_sys_user = filetime_to_u64(su);
    }
    if (GetProcessTimes(GetCurrentProcess(), &pc, &pe, &pk, &pu)) {
        g_prev_proc_kernel = filetime_to_u64(pk);
        g_prev_proc_user = filetime_to_u64(pu);
    }

    if (PdhOpenQueryA(nullptr, 0, &g_gpu_query) == ERROR_SUCCESS) {
        if (PdhAddEnglishCounterA(g_gpu_query, "\\GPU Engine(*engtype_3D)\\Utilization Percentage", 0, &g_gpu_counter) == ERROR_SUCCESS) {
            PdhCollectQueryData(g_gpu_query);
            g_gpu_ready = true;
        } else {
            PdhCloseQuery(g_gpu_query);
            g_gpu_query = nullptr;
            g_gpu_counter = nullptr;
        }
    }
#endif
}

void shutdown_perf_monitor() {
    if (!g_initialized) return;
    g_initialized = false;
#if defined(_WIN32)
    if (g_gpu_query) {
        PdhCloseQuery(g_gpu_query);
        g_gpu_query = nullptr;
        g_gpu_counter = nullptr;
    }
    g_gpu_ready = false;
#endif
}

void update_perf_monitor(uint64_t vsync_tick) {
    if (!g_initialized) init_perf_monitor();

    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - g_last_sample).count();
    if (elapsed < 0.5) return;

    if (vsync_tick >= g_last_vsync_tick) {
        g_stats.fps = static_cast<double>(vsync_tick - g_last_vsync_tick) / elapsed;
    }
    g_last_vsync_tick = vsync_tick;
    g_last_sample = now;

#if defined(_WIN32)
    sample_cpu_windows();
    sample_gpu_windows();
#endif
}

PerfStats get_perf_stats() {
    return g_stats;
}

} // namespace ab_runtime
