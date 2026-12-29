#include "config_manager.h"

#include <SDL.h>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>

// Raylib keycode constants (evita depender de raylib.h aqui caso compilado sem runtime)
namespace {
constexpr int kRlKeyZ = 90;
constexpr int kRlKeyX = 88;
constexpr int kRlKeyV = 86;
constexpr int kRlKeyC = 67;
constexpr int kRlKeyQ = 81;
constexpr int kRlKeyE = 69;
constexpr int kRlKey1 = 49;
constexpr int kRlKey3 = 51;
constexpr int kRlKeyEnter = 257;
constexpr int kRlKeyTab = 258;
constexpr int kPadTriggerL2 = -2;
constexpr int kPadTriggerR2 = -3;

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parse_bool(const std::string& v, bool fb) {
    const std::string s = to_lower(trim(v));
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fb;
}

int parse_int(const std::string& v, int fb) {
    try {
        size_t idx = 0;
        const std::string t = trim(v);
        int r = std::stoi(t, &idx);
        if (idx == t.size()) return r;
    } catch (...) {}
    return fb;
}

float parse_float(const std::string& v, float fb) {
    try {
        size_t idx = 0;
        const std::string t = trim(v);
        float r = std::stof(t, &idx);
        if (idx == t.size()) return r;
    } catch (...) {}
    return fb;
}

ab_runtime::RecompConfig g_active_config = ab_runtime::make_default_config();

void sanitize_recomp_config(ab_runtime::RecompConfig& c) {
    c.width = std::clamp(c.width, 320, 7680);
    c.height = std::clamp(c.height, 240, 4320);
    if (static_cast<int>(c.display_mode) < 0 || static_cast<int>(c.display_mode) > 2)
        c.display_mode = ab_runtime::DisplayMode::Windowed;
    c.monitor_index = std::max(0, c.monitor_index);
    c.brightness = std::clamp(c.brightness, 0.5f, 1.5f);
    c.gamma = std::clamp(c.gamma, 0.5f, 2.0f);
    if (c.target_region_hz != 50 && c.target_region_hz != 60) c.target_region_hz = 50;
    c.internal_scale = std::clamp(c.internal_scale, 1, 4);
    if (c.anisotropic_level != 1 && c.anisotropic_level != 2 && c.anisotropic_level != 4 &&
        c.anisotropic_level != 8 && c.anisotropic_level != 16)
        c.anisotropic_level = 4;
    if (c.fps_limit != 30 && c.fps_limit != 60) c.fps_limit = 60;
    c.deadzone = std::clamp(c.deadzone, 0.0f, 0.40f);
    c.camera_sensitivity = std::clamp(c.camera_sensitivity, 0.25f, 3.0f);
    c.master_volume = std::clamp(c.master_volume, 0.0f, 1.0f);
    c.music_volume = std::clamp(c.music_volume, 0.0f, 1.0f);
    c.sfx_volume = std::clamp(c.sfx_volume, 0.0f, 1.0f);
    c.voice_volume = std::clamp(c.voice_volume, 0.0f, 1.0f);
    c.menu_language = std::clamp(c.menu_language, 0, 2);
    if (c.backup_folder.empty()) c.backup_folder = "backups";
}

} // namespace

namespace ab_runtime {

RecompConfig make_default_config() {
    RecompConfig c{};
    c.key_bindings = {
        kRlKeyZ,      // Attack (Square)
        kRlKeyX,      // Jump (Cross)
        kRlKeyV,      // Transform (Triangle)
        kRlKeyC,      // Guard (Circle)
        kRlKeyQ,      // SpecialL1
        kRlKeyE,      // SpecialR1
        kRlKey1,      // L2
        kRlKey3,      // R2
        kRlKeyEnter,  // Start
        kRlKeyTab     // Select
    };
    c.pad_bindings = {
        SDL_CONTROLLER_BUTTON_X,             // Attack (Square)
        SDL_CONTROLLER_BUTTON_A,             // Jump (Cross)
        SDL_CONTROLLER_BUTTON_Y,             // Transform (Triangle)
        SDL_CONTROLLER_BUTTON_B,             // Guard (Circle)
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER,  // L1
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, // R1
        kPadTriggerL2,                       // L2
        kPadTriggerR2,                       // R2
        SDL_CONTROLLER_BUTTON_START,         // Start
        SDL_CONTROLLER_BUTTON_BACK           // Select
    };
    return c;
}

const char* remap_action_label(RemapAction action) {
    switch (action) {
        case RemapAction::Attack:    return "Ataque (Quadrado)";
        case RemapAction::Jump:      return "Pulo / Confirmar (X)";
        case RemapAction::Transform: return "Transformacao (Triangulo)";
        case RemapAction::Guard:     return "Defesa / Voltar (Circulo)";
        case RemapAction::SpecialL1: return "Habilidade L1";
        case RemapAction::SpecialR1: return "Habilidade R1";
        case RemapAction::L2:        return "Gatilho L2";
        case RemapAction::R2:        return "Gatilho R2";
        case RemapAction::Start:     return "Start (Pausa)";
        case RemapAction::Select:    return "Select (Mapa)";
        default:                     return "Acao";
    }
}

const char* remap_action_ini_key(RemapAction action) {
    switch (action) {
        case RemapAction::Attack:    return "attack";
        case RemapAction::Jump:      return "jump";
        case RemapAction::Transform: return "transform";
        case RemapAction::Guard:     return "guard";
        case RemapAction::SpecialL1: return "l1";
        case RemapAction::SpecialR1: return "r1";
        case RemapAction::L2:        return "l2";
        case RemapAction::R2:        return "r2";
        case RemapAction::Start:     return "start";
        case RemapAction::Select:    return "select";
        default:                     return "unknown";
    }
}

bool save_recomp_config(const RecompConfig& cfg, const std::string& ini_path) {
    std::ofstream out(ini_path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[CONFIG] Falha ao gravar " << ini_path << "\n";
        return false;
    }

    out << "# Configuracao - Altered Beast (Europe) [PS2 / SLES_530.24]\n"
        << "# Gerado pelo Menu de Opcoes Recomp (F1)\n\n"
        << "[Video]\n"
        << "width=" << cfg.width << "\n"
        << "height=" << cfg.height << "\n"
        << "display_mode=" << static_cast<int>(cfg.display_mode) << "\n"
        << "fullscreen=" << (cfg.display_mode == DisplayMode::Fullscreen ? "true" : "false") << "\n"
        << "monitor_index=" << cfg.monitor_index << "\n"
        << "aspect_ratio=" << static_cast<int>(cfg.aspect_ratio) << "\n"
        << "widescreen=" << (cfg.aspect_ratio == AspectRatioMode::Ratio16_9 ? "true" : "false") << "\n"
        << "brightness=" << cfg.brightness << "\n"
        << "gamma=" << cfg.gamma << "\n"
        << "target_region_hz=" << cfg.target_region_hz << "\n\n"

        << "[Graphics]\n"
        << "internal_scale=" << cfg.internal_scale << "\n"
        << "texture_filter=" << static_cast<int>(cfg.texture_filter) << "\n"
        << "anisotropic_level=" << cfg.anisotropic_level << "\n"
        << "bloom_enabled=" << (cfg.bloom_enabled ? "true" : "false") << "\n"
        << "bloom_intensity=" << cfg.bloom_intensity << "\n"
        << "hd_textures=" << (cfg.hd_textures ? "true" : "false") << "\n"
        << "hd_cutscenes=" << (cfg.hd_cutscenes ? "true" : "false") << "\n\n"

        << "[Performance]\n"
        << "mode_60fps=" << (cfg.mode_60fps ? "true" : "false") << "\n"
        << "vsync=" << (cfg.vsync ? "true" : "false") << "\n"
        << "fps_limit=" << cfg.fps_limit << "\n"
        << "show_perf_overlay=" << (cfg.show_perf_overlay ? "true" : "false") << "\n\n"

        << "[Controls]\n"
        << "icon_set=" << static_cast<int>(cfg.icon_set) << "\n"
        << "deadzone=" << cfg.deadzone << "\n"
        << "camera_sensitivity=" << cfg.camera_sensitivity << "\n"
        << "invert_camera_x=" << (cfg.invert_camera_x ? "true" : "false") << "\n"
        << "invert_camera_y=" << (cfg.invert_camera_y ? "true" : "false") << "\n";

    for (int i = 0; i < static_cast<int>(RemapAction::Count); ++i) {
        const auto act = static_cast<RemapAction>(i);
        out << "key_" << remap_action_ini_key(act) << "=" << cfg.key_bindings[static_cast<size_t>(i)] << "\n";
        out << "pad_" << remap_action_ini_key(act) << "=" << cfg.pad_bindings[static_cast<size_t>(i)] << "\n";
    }

    out << "\n[Audio]\n"
        << "master_volume=" << cfg.master_volume << "\n"
        << "music_volume=" << cfg.music_volume << "\n"
        << "sfx_volume=" << cfg.sfx_volume << "\n\n"

        << "[Interface]\n"
        << "menu_language=" << cfg.menu_language << "\n"
        << "game_hud_scale=" << cfg.game_hud_scale << "\n\n"

        << "[Saves]\n"
        << "backup_folder=" << cfg.backup_folder << "\n";

    return out.good();
}

RecompConfig load_recomp_config(const std::string& ini_path) {
    RecompConfig cfg = make_default_config();

    std::error_code ec;
    if (!std::filesystem::exists(ini_path, ec)) {
        save_recomp_config(cfg, ini_path);
        g_active_config = cfg;
        return cfg;
    }

    std::ifstream in(ini_path);
    if (!in.is_open()) {
        g_active_config = cfg;
        return cfg;
    }

    std::string line;
    bool saw_display_mode = false;
    while (std::getline(in, line)) {
        const size_t hash_pos = line.find('#');
        const size_t semi_pos = line.find(';');
        const size_t comment_pos = std::min(hash_pos, semi_pos);
        if (comment_pos != std::string::npos) line.erase(comment_pos);

        line = trim(line);
        if (line.empty() || (line.front() == '[' && line.back() == ']')) continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = to_lower(trim(line.substr(0, eq)));
        const std::string val = trim(line.substr(eq + 1));

        if (key == "width") cfg.width = parse_int(val, cfg.width);
        else if (key == "height") cfg.height = parse_int(val, cfg.height);
        else if (key == "display_mode") { cfg.display_mode = static_cast<DisplayMode>(parse_int(val, 0)); saw_display_mode = true; }
        else if (key == "fullscreen" && !saw_display_mode) cfg.display_mode = parse_bool(val, false) ? DisplayMode::Fullscreen : DisplayMode::Windowed;
        else if (key == "monitor_index") cfg.monitor_index = parse_int(val, cfg.monitor_index);
        else if (key == "aspect_ratio") cfg.aspect_ratio = (parse_int(val, 0) == 1) ? AspectRatioMode::Ratio16_9 : AspectRatioMode::Ratio4_3;
        else if (key == "brightness") cfg.brightness = parse_float(val, cfg.brightness);
        else if (key == "gamma") cfg.gamma = parse_float(val, cfg.gamma);
        else if (key == "target_region_hz") cfg.target_region_hz = parse_int(val, cfg.target_region_hz);
        else if (key == "internal_scale") cfg.internal_scale = parse_int(val, cfg.internal_scale);
        else if (key == "texture_filter") cfg.texture_filter = static_cast<TextureFilterMode>(parse_int(val, 1));
        else if (key == "anisotropic_level") cfg.anisotropic_level = parse_int(val, cfg.anisotropic_level);
        else if (key == "bloom_enabled") cfg.bloom_enabled = parse_bool(val, cfg.bloom_enabled);
        else if (key == "bloom_intensity") cfg.bloom_intensity = parse_float(val, cfg.bloom_intensity);
        else if (key == "hd_textures") cfg.hd_textures = parse_bool(val, cfg.hd_textures);
        else if (key == "hd_cutscenes") cfg.hd_cutscenes = parse_bool(val, cfg.hd_cutscenes);
        else if (key == "mode_60fps") cfg.mode_60fps = parse_bool(val, cfg.mode_60fps);
        else if (key == "vsync") cfg.vsync = parse_bool(val, cfg.vsync);
        else if (key == "fps_limit") cfg.fps_limit = parse_int(val, cfg.fps_limit);
        else if (key == "show_perf_overlay") cfg.show_perf_overlay = parse_bool(val, cfg.show_perf_overlay);
        else if (key == "icon_set") cfg.icon_set = static_cast<ButtonIconSet>(parse_int(val, 0));
        else if (key == "deadzone") cfg.deadzone = parse_float(val, cfg.deadzone);
        else if (key == "camera_sensitivity") cfg.camera_sensitivity = parse_float(val, cfg.camera_sensitivity);
        else if (key == "invert_camera_x") cfg.invert_camera_x = parse_bool(val, cfg.invert_camera_x);
        else if (key == "invert_camera_y") cfg.invert_camera_y = parse_bool(val, cfg.invert_camera_y);
        else if (key == "master_volume") cfg.master_volume = parse_float(val, cfg.master_volume);
        else if (key == "music_volume") cfg.music_volume = parse_float(val, cfg.music_volume);
        else if (key == "sfx_volume") cfg.sfx_volume = parse_float(val, cfg.sfx_volume);
        else if (key == "voice_volume") cfg.voice_volume = parse_float(val, cfg.voice_volume);
        else if (key == "menu_language") cfg.menu_language = parse_int(val, cfg.menu_language);
        else if (key == "game_hud_scale") cfg.game_hud_scale = std::clamp(parse_float(val, cfg.game_hud_scale), 0.50f, 1.25f);
        else if (key == "backup_folder") cfg.backup_folder = val;
        else {
            for (int i = 0; i < static_cast<int>(RemapAction::Count); ++i) {
                const auto act = static_cast<RemapAction>(i);
                const std::string k = remap_action_ini_key(act);
                if (key == ("key_" + k)) cfg.key_bindings[static_cast<size_t>(i)] = parse_int(val, cfg.key_bindings[static_cast<size_t>(i)]);
                else if (key == ("pad_" + k)) cfg.pad_bindings[static_cast<size_t>(i)] = parse_int(val, cfg.pad_bindings[static_cast<size_t>(i)]);
            }
        }
    }

    sanitize_recomp_config(cfg);
    g_active_config = cfg;
    return cfg;
}

RecompConfig& get_active_config() {
    return g_active_config;
}

void set_active_config(const RecompConfig& cfg) {
    g_active_config = cfg;
    sanitize_recomp_config(g_active_config);
}

} // namespace ab_runtime
