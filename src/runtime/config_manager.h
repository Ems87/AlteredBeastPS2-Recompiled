#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace ab_runtime {

enum class DisplayMode : int {
    Windowed = 0,
    Fullscreen = 1,
    Borderless = 2
};

enum class AspectRatioMode : int {
    Ratio4_3 = 0,
    Ratio16_9 = 1
};

enum class TextureFilterMode : int {
    Nearest = 0,
    Bilinear = 1
};

enum class ButtonIconSet : int {
    PlayStation = 0,
    Xbox = 1,
    Keyboard = 2
};

// Ações remapeáveis do Altered Beast (PS2)
enum class RemapAction : int {
    Attack = 0,       // Square
    Jump = 1,         // Cross
    Transform = 2,    // Triangle
    Guard = 3,        // Circle
    SpecialL1 = 4,    // L1
    SpecialR1 = 5,    // R1
    L2 = 6,           // L2
    R2 = 7,           // R2
    Start = 8,        // Start
    Select = 9,       // Select
    Count = 10
};

struct RecompConfig {
    // [Video]
    int width = 1920;
    int height = 1080;
    DisplayMode display_mode = DisplayMode::Windowed;
    int monitor_index = 0;
    AspectRatioMode aspect_ratio = AspectRatioMode::Ratio16_9;
    float brightness = 1.0f;     // 0.5 .. 1.5 (1.0 = neutro)
    float gamma = 1.0f;          // 0.5 .. 2.0 (1.0 = neutro)
    int target_region_hz = 50;   // 50 ou 60

    // [Graphics]
    int internal_scale = 1;      // 1 (Nativa PS2), 2, 3, 4
    TextureFilterMode texture_filter = TextureFilterMode::Bilinear;
    int anisotropic_level = 4;   // 1 (Off), 2, 4, 8, 16
    bool bloom_enabled = false;
    float bloom_intensity = 0.35f; // 0.00 .. 1.00
    bool hd_textures = false;    // textures/replacements/
    bool hd_cutscenes = false;   // mods/hd_cutscenes/ ou extracted_videos_mp4/

    // [Performance]
    bool mode_60fps = true;
    bool vsync = true;
    int fps_limit = 60;          // 30 ou 60
    bool show_perf_overlay = true;

    // [Controls]
    ButtonIconSet icon_set = ButtonIconSet::PlayStation;
    float deadzone = 0.12f;           // 0.00 .. 0.40
    float camera_sensitivity = 1.0f;  // 0.25 .. 3.00
    bool invert_camera_x = false;
    bool invert_camera_y = false;
    // Raylib keycodes por ação
    std::array<int, static_cast<size_t>(RemapAction::Count)> key_bindings{};
    // SDL_GameControllerButton por ação (-1 = eixo gatilho L2/R2 padrão)
    std::array<int, static_cast<size_t>(RemapAction::Count)> pad_bindings{};

    // [Audio]
    float master_volume = 1.0f;  // 0.0 .. 1.0
    float music_volume = 1.0f;   // 0.0 .. 1.0
    float sfx_volume = 1.0f;     // 0.0 .. 1.0
    float voice_volume = 1.0f;   // 0.0 .. 1.0 (legado, sincronizado com sfx_volume)

    // [Interface]
    int menu_language = 1;       // 0 = Portugues, 1 = Ingles (padrao), 2 = Espanhol
    float game_hud_scale = 1.0f; // 0.50 .. 1.25 (escala dedicada da HUD do jogo)

    // [Saves]
    std::string backup_folder = "backups";
};

/// Retorna uma configuração com todos os valores padrão recomendados.
RecompConfig make_default_config();

/// Carrega config.ini (compatível com as chaves antigas de VideoConfig).
RecompConfig load_recomp_config(const std::string& ini_path = "config.ini");

/// Grava todas as seções em config.ini.
bool save_recomp_config(const RecompConfig& cfg, const std::string& ini_path = "config.ini");

/// Acesso global à configuração ativa em memória.
RecompConfig& get_active_config();
void set_active_config(const RecompConfig& cfg);

/// Nome amigável da ação para UI e config.ini.
const char* remap_action_label(RemapAction action);
const char* remap_action_ini_key(RemapAction action);

} // namespace ab_runtime
