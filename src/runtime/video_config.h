#pragma once

#include <string>

namespace ab_runtime {

/**
 * Configurações de vídeo e temporização de região (PAL 50Hz / 60Hz)
 * carregadas do arquivo config.ini para Altered Beast (Europe) [SLES_530.24].
 */
struct VideoConfig {
    int width = 1920;           ///< Largura da janela/tela (padrão: 1920)
    int height = 1080;          ///< Altura da janela/tela (padrão: 1080)
    bool widescreen = true;     ///< Proporção 16:9 widescreen (padrão: true)
    bool fullscreen = false;    ///< Modo tela cheia (padrão: false)
    int target_region_hz = 50;  ///< Taxa de atualização alvo: 50 (PAL padrão) ou 60 (modo 60Hz)
};

/**
 * Carrega VideoConfig de um arquivo INI.
 * Caso o arquivo não exista, gera automaticamente um config.ini padrão em disco.
 */
VideoConfig load_video_config(const std::string& ini_path = "config.ini");

/**
 * Salva a estrutura VideoConfig em um arquivo INI formatado e documentado.
 */
bool save_video_config(const VideoConfig& config, const std::string& ini_path = "config.ini");

/**
 * Retorna a duração alvo de cada quadro em milissegundos (20.0ms para 50Hz, 16.67ms para 60Hz).
 */
double get_target_frame_time_ms(const VideoConfig& config);

/**
 * Retorna a razão de aspecto (16/9 quando widescreen=true, 4/3 quando widescreen=false).
 */
float get_target_aspect_ratio(const VideoConfig& config);

} // namespace ab_runtime
