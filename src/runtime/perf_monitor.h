#pragma once

#include <cstdint>

namespace ab_runtime {

struct PerfStats {
    double fps = 0.0;
    double cpu_percent = 0.0;
    double gpu_percent = -1.0; // -1.0 quando indisponível no driver/SO
};

/// Inicializa contadores de CPU/GPU (Win32/PDH).
void init_perf_monitor();

/// Libera recursos do monitor de desempenho.
void shutdown_perf_monitor();

/// Atualiza métricas (deve ser chamado a cada frame com o vsyncTick atual do jogo).
void update_perf_monitor(uint64_t vsync_tick);

/// Retorna o snapshot mais recente de FPS, CPU% e GPU%.
PerfStats get_perf_stats();

} // namespace ab_runtime
