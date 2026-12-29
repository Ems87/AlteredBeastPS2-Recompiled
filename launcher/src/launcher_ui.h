#pragma once

#include <d3d11.h>
#include <filesystem>
#include <string>

struct ImFont;

namespace ab_launcher {

struct LauncherContext {
    std::filesystem::path launcher_root;
    std::string gpu_name;
    ID3D11ShaderResourceView* bg_srv = nullptr;
    int bg_width = 0;
    int bg_height = 0;
    ImFont* font_body = nullptr;
    ImFont* font_small = nullptr;
    ImFont* font_large = nullptr;
    bool request_minimize = false;
    bool request_close = false;
    bool titlebar_hovered = false;
};

void init_launcher_ui(LauncherContext& ctx);
void draw_launcher_ui(LauncherContext& ctx, float win_w, float win_h);
void shutdown_launcher_ui();

} // namespace ab_launcher
