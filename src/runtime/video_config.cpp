#include "video_config.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace ab_runtime {

namespace {

std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool parse_bool(const std::string& value, bool fallback) {
    const std::string v = to_lower(trim(value));
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        return false;
    }
    return fallback;
}

int parse_int(const std::string& value, int fallback) {
    try {
        size_t idx = 0;
        const std::string t = trim(value);
        int parsed = std::stoi(t, &idx);
        if (idx == t.size()) {
            return parsed;
        }
    } catch (...) {
    }
    return fallback;
}

void sanitize_config(VideoConfig& cfg) {
    if (cfg.width < 320 || cfg.width > 7680) {
        cfg.width = 1920;
    }
    if (cfg.height < 240 || cfg.height > 4320) {
        cfg.height = 1080;
    }
    // Altered Beast (Europe) suporta temporização PAL (50Hz) ou modo 60Hz
    if (cfg.target_region_hz != 50 && cfg.target_region_hz != 60) {
        std::cerr << "[VIDEO] Valor inválido para target_region_hz ("
                  << cfg.target_region_hz << "). Usando 50Hz (PAL padrão).\n";
        cfg.target_region_hz = 50;
    }
}

} // namespace

bool save_video_config(const VideoConfig& config, const std::string& ini_path) {
    std::ofstream out(ini_path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        std::cerr << "[VIDEO] Não foi possível gravar o arquivo de configuração: "
                  << ini_path << "\n";
        return false;
    }

    out << "# Configuração de Vídeo - Altered Beast (Europe) [PS2 / SLES_530.24]\n"
        << "# Gerado automaticamente pelo runtime nativo de PC.\n\n"
        << "[Video]\n"
        << "# Resolução de saída em pixels\n"
        << "width=" << config.width << "\n"
        << "height=" << config.height << "\n\n"
        << "# Habilita proporção 16:9 widescreen (false = 4:3 clássico)\n"
        << "widescreen=" << (config.widescreen ? "true" : "false") << "\n\n"
        << "# Inicia em tela cheia (false = modo janela)\n"
        << "fullscreen=" << (config.fullscreen ? "true" : "false") << "\n\n"
        << "# Temporização de região: 50 para PAL padrão ou 60 para modo 60Hz\n"
        << "target_region_hz=" << config.target_region_hz << "\n";

    return out.good();
}

VideoConfig load_video_config(const std::string& ini_path) {
    VideoConfig cfg{};

    std::error_code ec;
    if (!std::filesystem::exists(ini_path, ec)) {
        std::cout << "[VIDEO] Arquivo '" << ini_path
                  << "' não encontrado. Gerando configuração padrão (PAL 50Hz, 1920x1080)...\n";
        save_video_config(cfg, ini_path);
        return cfg;
    }

    std::ifstream in(ini_path);
    if (!in.is_open()) {
        std::cerr << "[VIDEO] Falha ao abrir '" << ini_path
                  << "'. Utilizando valores padrão em memória.\n";
        return cfg;
    }

    std::string line;
    while (std::getline(in, line)) {
        // Ignora comentários inline com '#' ou ';'
        const size_t comment_pos = line.find_first_of("#;");
        if (comment_pos != std::string::npos) {
            line.erase(comment_pos);
        }

        line = trim(line);
        if (line.empty() || (line.front() == '[' && line.back() == ']')) {
            continue;
        }

        const size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) {
            continue;
        }

        const std::string key = to_lower(trim(line.substr(0, eq_pos)));
        const std::string val = trim(line.substr(eq_pos + 1));

        if (key == "width") {
            cfg.width = parse_int(val, cfg.width);
        } else if (key == "height") {
            cfg.height = parse_int(val, cfg.height);
        } else if (key == "widescreen") {
            cfg.widescreen = parse_bool(val, cfg.widescreen);
        } else if (key == "fullscreen") {
            cfg.fullscreen = parse_bool(val, cfg.fullscreen);
        } else if (key == "target_region_hz") {
            cfg.target_region_hz = parse_int(val, cfg.target_region_hz);
        }
    }

    sanitize_config(cfg);
    return cfg;
}

double get_target_frame_time_ms(const VideoConfig& config) {
    const int hz = (config.target_region_hz == 60) ? 60 : 50;
    return 1000.0 / static_cast<double>(hz);
}

float get_target_aspect_ratio(const VideoConfig& config) {
    return config.widescreen ? (16.0f / 9.0f) : (4.0f / 3.0f);
}

} // namespace ab_runtime
