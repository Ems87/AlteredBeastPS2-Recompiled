#include "launcher_ui.h"
#include "aot_installer.h"
#include "iso_extractor.h"
#include "config_manager.h"
#include "mod_installer.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shobjidl.h>
#endif

namespace ab_launcher {

namespace {

namespace fs = std::filesystem;

// Paleta fiel às imagens de referência (001.jpg - 005.jpg)
constexpr ImU32 kColModalBg      = IM_COL32(18, 20, 19, 246);
constexpr ImU32 kColModalBorder  = IM_COL32(62, 66, 63, 220);
constexpr ImU32 kColHairline     = IM_COL32(95, 100, 96, 120);
constexpr ImU32 kColAccent       = IM_COL32(158, 68, 84, 255);   // #9E4454 (crimson refinado das refs)
constexpr ImU32 kColAccentHover  = IM_COL32(178, 82, 99, 255);
constexpr ImU32 kColCtrlBg       = IM_COL32(25, 28, 27, 240);
constexpr ImU32 kColCtrlHover    = IM_COL32(36, 40, 38, 255);
constexpr ImU32 kColCtrlBorder   = IM_COL32(68, 72, 69, 220);
constexpr ImU32 kColTextMain     = IM_COL32(228, 226, 220, 255);
constexpr ImU32 kColTextMuted    = IM_COL32(150, 152, 146, 255);
constexpr ImU32 kColTextDim      = IM_COL32(110, 113, 108, 220);
constexpr ImU32 kColError        = IM_COL32(226, 98, 104, 255);
constexpr ImU32 kColOk           = IM_COL32(126, 198, 142, 255);

enum class ModalKind {
    None = 0,
    Options,
    Controls
};

ab_runtime::RecompConfig g_cfg{};
fs::path g_config_path;
fs::path g_selected_iso;
bool g_iso_valid = false;
std::string g_iso_status = "Your disc as an .iso file: the European (SLES-53024) release.";
bool g_iso_status_is_error = false;
bool g_installed = false;
bool g_hd_tex_installed = false;
bool g_hd_vid_installed = false;
ModalKind g_modal = ModalKind::None;
int g_opt_tab = 0; // 0=DISPLAY, 1=QUALITY, 2=IMAGE, 3=GAME
std::string g_launch_error;

void refresh_launcher_mods_state() {
    g_hd_tex_installed = ab_runtime::is_mod_installed(ab_runtime::ModKind::HdTextures);
    g_hd_vid_installed = ab_runtime::is_mod_installed(ab_runtime::ModKind::HdCutscenes);
    if (!g_hd_tex_installed && g_cfg.hd_textures) g_cfg.hd_textures = false;
    if (!g_hd_vid_installed && g_cfg.hd_cutscenes) g_cfg.hd_cutscenes = false;
}

void save_cfg() {
    ab_runtime::set_active_config(g_cfg);
    ab_runtime::save_recomp_config(g_cfg, g_config_path.string());
}

#if defined(_WIN32)
bool browse_iso_file(fs::path& out_path) {
    const HRESULT hr_init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(hr_init);

    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                  IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
    bool picked = false;
    if (SUCCEEDED(hr) && dialog) {
        COMDLG_FILTERSPEC filters[] = {
            { L"PS2 Disc Image (*.iso)", L"*.iso" },
            { L"All Files (*.*)", L"*.*" }
        };
        dialog->SetFileTypes(2, filters);
        dialog->SetTitle(L"Select Altered Beast (Europe / SLES-53024) ISO");

        if (SUCCEEDED(dialog->Show(nullptr))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item) {
                PWSTR path_w = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path_w)) && path_w) {
                    out_path = fs::path(path_w);
                    picked = true;
                    CoTaskMemFree(path_w);
                }
                item->Release();
            }
        }
        dialog->Release();
    }
    if (need_uninit) CoUninitialize();
    return picked;
}
#else
bool browse_iso_file(fs::path&) { return false; }
#endif

// Texto com espaçamento entre letras (estilo "NATIVE PC PORT", "OPTIONS", "PLAY" das refs)
void draw_tracked_text(ImDrawList* dl, ImFont* font, float font_size, ImVec2 pos, ImU32 col, const char* text, float tracking) {
    float x = pos.x;
    for (const char* p = text; *p; ++p) {
        char buf[2] = { *p, '\0' };
        dl->AddText(font, font_size, ImVec2(x, pos.y), col, buf);
        const ImVec2 sz = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, buf);
        x += sz.x + tracking;
    }
}

float calc_tracked_width(ImFont* font, float font_size, const char* text, float tracking) {
    float w = 0.0f;
    for (const char* p = text; *p; ++p) {
        char buf[2] = { *p, '\0' };
        w += font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, buf).x;
        if (p[1] != '\0') w += tracking;
    }
    return w;
}

// Botão de texto simples com tracking (OPTIONS / CONTROLS)
bool tracked_text_button(const char* id, ImFont* font, float font_size, const char* label, float tracking, ImVec2 pos, bool active = false) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = calc_tracked_width(font, font_size, label, tracking);
    const float h = font_size + 10.0f;
    ImGui::SetCursorScreenPos(ImVec2(pos.x - 6.0f, pos.y - 5.0f));
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w + 12.0f, h));
    const bool hov = ImGui::IsItemHovered();
    const ImU32 col = (active || hov) ? kColTextMain : kColTextMuted;
    draw_tracked_text(dl, font, font_size, pos, col, label, tracking);
    return clicked;
}

// Toggle switch arredondado igual às referências (002.jpg, 003.jpg, 005.jpg)
bool toggle_switch(const char* id, bool& val, ImVec2 pos) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    constexpr float w = 44.0f;
    constexpr float h = 24.0f;
    ImGui::SetCursorScreenPos(pos);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (clicked) val = !val;
    const bool hov = ImGui::IsItemHovered();
    const ImU32 trackCol = val ? (hov ? kColAccentHover : kColAccent) : (hov ? kColCtrlHover : kColCtrlBg);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), trackCol, h * 0.5f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), val ? kColAccentHover : kColCtrlBorder, h * 0.5f, 0, 1.0f);
    const float knobX = val ? (pos.x + w - h * 0.5f) : (pos.x + h * 0.5f);
    dl->AddCircleFilled(ImVec2(knobX, pos.y + h * 0.5f), 8.0f, val ? IM_COL32(242, 240, 236, 255) : IM_COL32(145, 148, 142, 255), 24);
    return clicked;
}

// Grupo segmentado (Window | Borderless | Fullscreen, 4:3 | 16:9, etc.)
bool segmented_control(const char* id_prefix, const char* const* labels, int count, int& selected, ImVec2 pos, float total_w, float h = 34.0f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float seg_w = total_w / static_cast<float>(count);
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        const ImVec2 p0(pos.x + i * seg_w, pos.y);
        const ImVec2 p1(p0.x + seg_w, pos.y + h);
        ImGui::SetCursorScreenPos(p0);
        const std::string bid = std::string(id_prefix) + "_" + std::to_string(i);
        if (ImGui::InvisibleButton(bid.c_str(), ImVec2(seg_w, h))) {
            if (selected != i) {
                selected = i;
                changed = true;
            }
        }
        const bool is_sel = (selected == i);
        const bool hov = ImGui::IsItemHovered();
        const ImU32 bg = is_sel ? (hov ? kColAccentHover : kColAccent) : (hov ? kColCtrlHover : kColCtrlBg);
        dl->AddRectFilled(p0, p1, bg, 0.0f);
        dl->AddRect(p0, p1, is_sel ? kColAccentHover : kColCtrlBorder, 0.0f, 0, 1.0f);
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        dl->AddText(ImVec2(p0.x + (seg_w - ts.x) * 0.5f, p0.y + (h - ts.y) * 0.5f),
                    is_sel ? IM_COL32(246, 244, 240, 255) : kColTextMain, labels[i]);
    }
    return changed;
}

// Slider fino com bolinha branca (002.jpg, 004.jpg, 005.jpg)
bool thin_slider(const char* id, float& val, float min_v, float max_v, float step, const char* fmt, ImVec2 pos, float track_w, float val_col_x) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    constexpr float hit_h = 26.0f;
    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y - hit_h * 0.5f));
    ImGui::InvisibleButton(id, ImVec2(track_w, hit_h));
    bool changed = false;
    if (ImGui::IsItemActive()) {
        const float mx = ImGui::GetIO().MousePos.x;
        float t = std::clamp((mx - pos.x) / track_w, 0.0f, 1.0f);
        float nv = min_v + t * (max_v - min_v);
        if (step > 0.0f) nv = std::round(nv / step) * step;
        nv = std::clamp(nv, min_v, max_v);
        if (std::abs(nv - val) > 1e-4f) {
            val = nv;
            changed = true;
        }
    }
    const float t = std::clamp((val - min_v) / (max_v - min_v), 0.0f, 1.0f);
    const float fill_x = pos.x + t * track_w;
    dl->AddLine(ImVec2(pos.x, pos.y), ImVec2(pos.x + track_w, pos.y), IM_COL32(62, 66, 63, 220), 2.0f);
    dl->AddLine(ImVec2(pos.x, pos.y), ImVec2(fill_x, pos.y), kColAccent, 2.5f);
    dl->AddCircleFilled(ImVec2(fill_x, pos.y), 6.5f, IM_COL32(242, 240, 236, 255), 24);

    char vbuf[32];
    std::snprintf(vbuf, sizeof(vbuf), fmt, val);
    const ImVec2 vs = ImGui::CalcTextSize(vbuf);
    dl->AddText(ImVec2(val_col_x - vs.x, pos.y - vs.y * 0.5f), kColTextMuted, vbuf);
    return changed;
}

// Botão estilo dropdown (002.jpg, 003.jpg)
bool dropdown_button(const char* id, const char* current_label, ImVec2 pos, float w, float h = 34.0f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(pos);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), hov ? kColCtrlHover : kColCtrlBg, 0.0f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), kColCtrlBorder, 0.0f, 0, 1.0f);
    const ImVec2 ts = ImGui::CalcTextSize(current_label);
    dl->AddText(ImVec2(pos.x + 14.0f, pos.y + (h - ts.y) * 0.5f), kColTextMain, current_label);
    // Chevron para baixo
    const float cx = pos.x + w - 18.0f;
    const float cy = pos.y + h * 0.5f - 2.0f;
    dl->AddLine(ImVec2(cx - 4.5f, cy), ImVec2(cx, cy + 4.5f), kColTextMuted, 1.3f);
    dl->AddLine(ImVec2(cx, cy + 4.5f), ImVec2(cx + 4.5f, cy), kColTextMuted, 1.3f);
    return clicked;
}

void draw_options_modal(LauncherContext& ctx, float win_w, float win_h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Dim backdrop
    dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(win_w, win_h), IM_COL32(6, 7, 7, 175));

    const float mw = 640.0f;
    const float mh = 510.0f;
    const float mx = std::floor((win_w - mw) * 0.5f);
    const float my = std::floor((win_h - mh) * 0.5f);

    dl->AddRectFilled(ImVec2(mx, my), ImVec2(mx + mw, my + mh), kColModalBg, 0.0f);
    dl->AddRect(ImVec2(mx, my), ImVec2(mx + mw, my + mh), kColModalBorder, 0.0f, 0, 1.0f);

    // Cabeçalho OPTIONS + botão X
    const float padX = 36.0f;
    ImFont* fSmall = ctx.font_small ? ctx.font_small : ImGui::GetFont();
    draw_tracked_text(dl, fSmall, 14.0f, ImVec2(mx + padX, my + 28.0f), kColTextMain, "OPTIONS", 3.5f);

    // Botão fechar X
    {
        const ImVec2 xp(mx + mw - 38.0f, my + 18.0f);
        ImGui::SetCursorScreenPos(xp);
        if (ImGui::InvisibleButton("##opt_close", ImVec2(24.0f, 24.0f))) {
            g_modal = ModalKind::None;
        }
        const ImU32 xc = ImGui::IsItemHovered() ? kColTextMain : kColTextMuted;
        dl->AddLine(ImVec2(xp.x + 6.0f, xp.y + 6.0f), ImVec2(xp.x + 18.0f, xp.y + 18.0f), xc, 1.3f);
        dl->AddLine(ImVec2(xp.x + 18.0f, xp.y + 6.0f), ImVec2(xp.x + 6.0f, xp.y + 18.0f), xc, 1.3f);
    }

    // Linha horizontal sob OPTIONS
    dl->AddLine(ImVec2(mx + padX, my + 56.0f), ImVec2(mx + mw - padX, my + 56.0f), kColHairline, 1.0f);
    dl->AddLine(ImVec2(mx + padX, my + 56.0f), ImVec2(mx + padX + 34.0f, my + 56.0f), kColAccent, 1.5f);

    // 4 abas (DISPLAY | QUALITY | IMAGE | GAME) iguais a 002..005.jpg
    static constexpr const char* kTabs[4] = { "DISPLAY", "QUALITY", "IMAGE", "GAME" };
    float tx = mx + padX;
    const float ty = my + 74.0f;
    for (int i = 0; i < 4; ++i) {
        const float tw = calc_tracked_width(fSmall, 12.5f, kTabs[i], 2.8f);
        if (tracked_text_button(("##opt_tab_" + std::to_string(i)).c_str(), fSmall, 12.5f, kTabs[i], 2.8f, ImVec2(tx, ty), g_opt_tab == i)) {
            g_opt_tab = i;
        }
        if (g_opt_tab == i) {
            dl->AddLine(ImVec2(tx, ty + 20.0f), ImVec2(tx + tw, ty + 20.0f), kColAccent, 1.5f);
        }
        tx += tw + 34.0f;
    }

    bool changed = false;
    const float lx = mx + padX;
    const float rx = mx + mw - padX;
    const float ctrlW = 246.0f;
    const float ctrlX = rx - ctrlW;
    float y = my + 132.0f;
    const float rowStep = 50.0f;

    if (g_opt_tab == 0) {
        // === DISPLAY (003.jpg) ===
        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Mode");
        static constexpr const char* kModes[3] = { "Window", "Borderless", "Fullscreen" };
        int modeIdx = static_cast<int>(g_cfg.display_mode);
        if (segmented_control("##mode", kModes, 3, modeIdx, ImVec2(ctrlX, y), ctrlW)) {
            g_cfg.display_mode = static_cast<ab_runtime::DisplayMode>(modeIdx);
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Resolution");
        struct ResItem { int w, h; const char* label; };
        static constexpr ResItem kRes[] = {
            {1280, 720,  "1280 x 720"},
            {1920, 1080, "1920 x 1080"},
            {2560, 1440, "2560 x 1440"},
            {3840, 2160, "3840 x 2160"},
        };
        char curRes[32];
        std::snprintf(curRes, sizeof(curRes), "%d x %d", g_cfg.width, g_cfg.height);
        if (dropdown_button("##res_dd", curRes, ImVec2(ctrlX, y), ctrlW)) {
            ImGui::OpenPopup("##res_popup");
        }
        ImGui::SetNextWindowPos(ImVec2(ctrlX, y + 34.0f));
        ImGui::SetNextWindowSize(ImVec2(ctrlW, 0.0f));
        if (ImGui::BeginPopup("##res_popup")) {
            for (const auto& r : kRes) {
                if (ImGui::Selectable(r.label, g_cfg.width == r.w && g_cfg.height == r.h)) {
                    g_cfg.width = r.w;
                    g_cfg.height = r.h;
                    changed = true;
                }
            }
            ImGui::EndPopup();
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Frame rate");
        const char* curHz = (g_cfg.target_region_hz == 60) ? "60 Hz (NTSC/PAL60)" : "Original (50 Hz)";
        if (dropdown_button("##hz_dd", curHz, ImVec2(ctrlX, y), ctrlW)) {
            ImGui::OpenPopup("##hz_popup");
        }
        ImGui::SetNextWindowPos(ImVec2(ctrlX, y + 34.0f));
        ImGui::SetNextWindowSize(ImVec2(ctrlW, 0.0f));
        if (ImGui::BeginPopup("##hz_popup")) {
            if (ImGui::Selectable("Original (50 Hz)", g_cfg.target_region_hz == 50)) {
                g_cfg.target_region_hz = 50;
                changed = true;
            }
            if (ImGui::Selectable("60 Hz (NTSC/PAL60)", g_cfg.target_region_hz == 60)) {
                g_cfg.target_region_hz = 60;
                changed = true;
            }
            ImGui::EndPopup();
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y + 2.0f), kColTextMain, "V-Sync");
        if (toggle_switch("##vsync", g_cfg.vsync, ImVec2(rx - 44.0f, y))) {
            changed = true;
        }
        y += 46.0f;

        const std::string gpuNote = "Renderer: GPU (Direct3D 11) - " + ctx.gpu_name + ".";
        dl->AddText(fSmall, 13.5f, ImVec2(lx, y), kColTextMuted, gpuNote.c_str());
    } else if (g_opt_tab == 1) {
        // === QUALITY (002.jpg) + Instalador de Mods HD ===
        ab_runtime::ModInstallStatus finished_st{};
        if (ab_runtime::consume_mod_install_finished(finished_st)) {
            refresh_launcher_mods_state();
            if (finished_st.success) {
                if (finished_st.kind == ab_runtime::ModKind::HdTextures) g_cfg.hd_textures = true;
                else g_cfg.hd_cutscenes = true;
                changed = true;
            }
        }
        const ab_runtime::ModInstallStatus mod_st = ab_runtime::get_mod_install_status();

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Internal resolution");
        static constexpr const char* kScales[4] = {
            "1x  (640 x 448)",
            "2x  (1280 x 896)",
            "3x  (1920 x 1344)",
            "4x  (2560 x 1792)"
        };
        int sIdx = std::clamp(g_cfg.internal_scale, 1, 4) - 1;
        if (dropdown_button("##scale_dd", kScales[sIdx], ImVec2(ctrlX, y), ctrlW)) {
            ImGui::OpenPopup("##scale_popup");
        }
        ImGui::SetNextWindowPos(ImVec2(ctrlX, y + 34.0f));
        ImGui::SetNextWindowSize(ImVec2(ctrlW, 0.0f));
        if (ImGui::BeginPopup("##scale_popup")) {
            for (int i = 0; i < 4; ++i) {
                if (ImGui::Selectable(kScales[i], sIdx == i)) {
                    g_cfg.internal_scale = i + 1;
                    changed = true;
                }
            }
            ImGui::EndPopup();
        }
        y += 44.0f;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Texture filtering");
        static constexpr const char* kFilters[2] = { "Nearest", "Bilinear" };
        int fIdx = (g_cfg.texture_filter == ab_runtime::TextureFilterMode::Nearest) ? 0 : 1;
        if (segmented_control("##tfilt", kFilters, 2, fIdx, ImVec2(ctrlX, y), ctrlW)) {
            g_cfg.texture_filter = (fIdx == 0) ? ab_runtime::TextureFilterMode::Nearest : ab_runtime::TextureFilterMode::Bilinear;
            changed = true;
        }
        y += 44.0f;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Anisotropic filtering");
        static constexpr int kAnisoVals[5] = { 1, 2, 4, 8, 16 };
        static constexpr const char* kAnisoLabels[5] = { "Off", "2x", "4x", "8x", "16x" };
        int aIdx = 2;
        for (int i = 0; i < 5; ++i) if (g_cfg.anisotropic_level == kAnisoVals[i]) aIdx = i;
        if (dropdown_button("##aniso_dd", kAnisoLabels[aIdx], ImVec2(ctrlX, y), ctrlW)) {
            ImGui::OpenPopup("##aniso_popup");
        }
        ImGui::SetNextWindowPos(ImVec2(ctrlX, y + 34.0f));
        ImGui::SetNextWindowSize(ImVec2(ctrlW, 0.0f));
        if (ImGui::BeginPopup("##aniso_popup")) {
            for (int i = 0; i < 5; ++i) {
                if (ImGui::Selectable(kAnisoLabels[i], aIdx == i)) {
                    g_cfg.anisotropic_level = kAnisoVals[i];
                    changed = true;
                }
            }
            ImGui::EndPopup();
        }
        y += 48.0f;

        auto draw_mod_row = [&](const char* id, const char* label, ab_runtime::ModKind kind, bool installed, bool& enabled_flag) {
            dl->AddText(ImVec2(lx, y + 4.0f), kColTextMain, label);
            if (!installed) {
                const float bw = 132.0f;
                const float bh = 30.0f;
                const ImVec2 bp(rx - bw, y);
                ImGui::SetCursorScreenPos(bp);
                const bool clicked = ImGui::InvisibleButton(id, ImVec2(bw, bh));
                const bool hov = ImGui::IsItemHovered() && !mod_st.running;
                dl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bh), hov ? kColAccent : kColCtrlBg, 0.0f);
                dl->AddRect(bp, ImVec2(bp.x + bw, bp.y + bh), hov ? kColAccentHover : kColCtrlBorder, 0.0f, 0, 1.0f);
                const char* txt = "Install folder...";
                const ImVec2 ts = ImGui::CalcTextSize(txt);
                dl->AddText(ImVec2(bp.x + (bw - ts.x) * 0.5f, bp.y + (bh - ts.y) * 0.5f),
                            mod_st.running ? kColTextDim : kColTextMain, txt);
                if (clicked && !mod_st.running) {
                    std::string picked;
                    if (ab_runtime::browse_mod_source_folder(kind, g_cfg.menu_language, picked)) {
                        ab_runtime::start_mod_install_async(kind, picked, g_cfg.menu_language);
                    }
                }
            } else {
                // Botão sutil "Reinstall..." + Toggle On/Off
                const float rw = 96.0f;
                const float rh = 26.0f;
                const ImVec2 rp(rx - 44.0f - 12.0f - rw, y + 1.0f);
                ImGui::SetCursorScreenPos(rp);
                const std::string rid = std::string(id) + "_re";
                const bool rclick = ImGui::InvisibleButton(rid.c_str(), ImVec2(rw, rh));
                const bool rhov = ImGui::IsItemHovered() && !mod_st.running;
                dl->AddRectFilled(rp, ImVec2(rp.x + rw, rp.y + rh), rhov ? kColCtrlHover : kColCtrlBg, 0.0f);
                dl->AddRect(rp, ImVec2(rp.x + rw, rp.y + rh), kColCtrlBorder, 0.0f, 0, 1.0f);
                const char* rtxt = "Folder...";
                const ImVec2 rts = ImGui::CalcTextSize(rtxt);
                dl->AddText(ImVec2(rp.x + (rw - rts.x) * 0.5f, rp.y + (rh - rts.y) * 0.5f),
                            mod_st.running ? kColTextDim : kColTextMuted, rtxt);
                if (rclick && !mod_st.running) {
                    std::string picked;
                    if (ab_runtime::browse_mod_source_folder(kind, g_cfg.menu_language, picked)) {
                        ab_runtime::start_mod_install_async(kind, picked, g_cfg.menu_language);
                    }
                }

                const std::string tid = std::string(id) + "_tog";
                if (toggle_switch(tid.c_str(), enabled_flag, ImVec2(rx - 44.0f, y + 2.0f))) {
                    changed = true;
                }
            }
            y += 40.0f;
        };

        draw_mod_row("##mod_hd_tex", "HD Texture Packs", ab_runtime::ModKind::HdTextures, g_hd_tex_installed, g_cfg.hd_textures);
        draw_mod_row("##mod_hd_vid", "HD Cutscenes",     ab_runtime::ModKind::HdCutscenes, g_hd_vid_installed, g_cfg.hd_cutscenes);

        if (mod_st.running) {
            const float prog = (mod_st.files_total > 0)
                ? static_cast<float>(mod_st.files_copied) / static_cast<float>(mod_st.files_total)
                : 0.0f;
            dl->AddText(fSmall, 13.0f, ImVec2(lx, y + 2.0f), kColTextMain, mod_st.message.c_str());
            const ImVec2 p0(lx, y + 22.0f);
            const ImVec2 p1(rx, y + 28.0f);
            dl->AddRectFilled(p0, p1, IM_COL32(40, 44, 42, 220), 3.0f);
            dl->AddRectFilled(p0, ImVec2(p0.x + (p1.x - p0.x) * std::clamp(prog, 0.0f, 1.0f), p1.y), kColAccent, 3.0f);
        } else if (mod_st.has_result && !mod_st.message.empty()) {
            dl->AddText(fSmall, 13.0f, ImVec2(lx, y + 4.0f), mod_st.success ? kColOk : kColError, mod_st.message.c_str());
            const std::string gpuLine = "Graphics card: " + ctx.gpu_name;
            dl->AddText(fSmall, 13.0f, ImVec2(lx, y + 24.0f), kColTextMuted, gpuLine.c_str());
        } else {
            const std::string gpuLine = "Graphics card: " + ctx.gpu_name;
            dl->AddText(fSmall, 13.5f, ImVec2(lx, y + 6.0f), kColTextMuted, gpuLine.c_str());
            dl->AddText(fSmall, 13.0f, ImVec2(lx, y + 26.0f), kColTextMuted,
                        "Select the 'replacements' or 'videos' folder to install HD packs into mods/.");
        }
    } else if (g_opt_tab == 2) {
        // === IMAGE (004.jpg) ===
        const float slX = mx + 290.0f;
        const float slW = 210.0f;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Brightness");
        if (thin_slider("##img_bright", g_cfg.brightness, 0.50f, 1.50f, 0.05f, "%.2f", ImVec2(slX, y), slW, rx)) {
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Gamma");
        if (thin_slider("##img_gamma", g_cfg.gamma, 0.50f, 2.00f, 0.05f, "%.2f", ImVec2(slX, y), slW, rx)) {
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Bloom");
        float bloomPct = g_cfg.bloom_enabled ? (g_cfg.bloom_intensity * 100.0f) : 0.0f;
        if (thin_slider("##img_bloom", bloomPct, 0.0f, 100.0f, 5.0f, "%.0f%%", ImVec2(slX, y), slW, rx)) {
            g_cfg.bloom_intensity = std::clamp(bloomPct / 100.0f, 0.0f, 1.0f);
            g_cfg.bloom_enabled = (g_cfg.bloom_intensity > 0.005f);
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Game HUD Scale");
        float hudPct = g_cfg.game_hud_scale * 100.0f;
        if (thin_slider("##img_hud", hudPct, 50.0f, 125.0f, 5.0f, "%.0f%%", ImVec2(slX, y), slW, rx)) {
            g_cfg.game_hud_scale = std::clamp(hudPct / 100.0f, 0.50f, 1.25f);
            changed = true;
        }
        y += 56.0f;

        dl->AddText(fSmall, 13.5f, ImVec2(lx, y), kColTextMuted,
                    "Bloom adds a soft glow to highlights; 0% disables it.");

        // Link Reset sublinhado (igual a 004.jpg)
        const char* resetTxt = "Reset";
        const ImVec2 rs = ImGui::CalcTextSize(resetTxt);
        const ImVec2 rpos(rx - rs.x, y - 2.0f);
        ImGui::SetCursorScreenPos(ImVec2(rpos.x - 4.0f, rpos.y - 2.0f));
        if (ImGui::InvisibleButton("##img_reset", ImVec2(rs.x + 8.0f, rs.y + 6.0f))) {
            g_cfg.brightness = 1.0f;
            g_cfg.gamma = 1.0f;
            g_cfg.bloom_enabled = false;
            g_cfg.bloom_intensity = 0.0f;
            g_cfg.game_hud_scale = 1.0f;
            changed = true;
        }
        const ImU32 rc = ImGui::IsItemHovered() ? kColTextMain : kColTextMuted;
        dl->AddText(rpos, rc, resetTxt);
        dl->AddLine(ImVec2(rpos.x, rpos.y + rs.y + 1.0f), ImVec2(rpos.x + rs.x, rpos.y + rs.y + 1.0f), rc, 1.0f);
    } else {
        // === GAME (005.jpg) ===
        const float slX = mx + 290.0f;
        const float slW = 210.0f;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Master volume");
        float mvPct = g_cfg.master_volume * 100.0f;
        if (thin_slider("##gm_mvol", mvPct, 0.0f, 100.0f, 5.0f, "%.0f%%", ImVec2(slX, y), slW, rx)) {
            g_cfg.master_volume = std::clamp(mvPct / 100.0f, 0.0f, 1.0f);
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Gamepad icons");
        static constexpr const char* kPads[3] = { "PlayStation", "Xbox", "PC" };
        int pIdx = std::clamp(static_cast<int>(g_cfg.icon_set), 0, 2);
        if (segmented_control("##gm_pad", kPads, 3, pIdx, ImVec2(ctrlX, y), ctrlW)) {
            g_cfg.icon_set = static_cast<ab_runtime::ButtonIconSet>(pIdx);
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y - 9.0f), kColTextMain, "Stick dead zone");
        float dzPct = g_cfg.deadzone * 100.0f;
        if (thin_slider("##gm_dz", dzPct, 0.0f, 40.0f, 2.0f, "%.0f%%", ImVec2(slX, y), slW, rx)) {
            g_cfg.deadzone = std::clamp(dzPct / 100.0f, 0.0f, 0.40f);
            changed = true;
        }
        y += rowStep;

        dl->AddText(ImVec2(lx, y + 6.0f), kColTextMain, "Menu language");
        static constexpr const char* kLangs[3] = { "Portugues", "English", "Espanol" };
        int lIdx = std::clamp(g_cfg.menu_language, 0, 2);
        if (segmented_control("##gm_lang", kLangs, 3, lIdx, ImVec2(ctrlX, y), ctrlW)) {
            g_cfg.menu_language = lIdx;
            changed = true;
        }
        y += 56.0f;

        dl->AddText(fSmall, 13.5f, ImVec2(lx, y), kColTextMuted,
                    "All settings are shared with the in-game F1 overlay menu.");
        const std::string saveNote = "Saves are kept in " + (ctx.launcher_root / "saves").string();
        dl->AddText(fSmall, 13.5f, ImVec2(lx, y + 22.0f), kColTextMuted, saveNote.c_str());
    }

    if (changed) {
        save_cfg();
    }
}

void draw_controls_modal(LauncherContext& ctx, float win_w, float win_h) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(win_w, win_h), IM_COL32(6, 7, 7, 175));

    const float mw = 600.0f;
    const float mh = 470.0f;
    const float mx = std::floor((win_w - mw) * 0.5f);
    const float my = std::floor((win_h - mh) * 0.5f);

    dl->AddRectFilled(ImVec2(mx, my), ImVec2(mx + mw, my + mh), kColModalBg, 0.0f);
    dl->AddRect(ImVec2(mx, my), ImVec2(mx + mw, my + mh), kColModalBorder, 0.0f, 0, 1.0f);

    const float padX = 36.0f;
    ImFont* fSmall = ctx.font_small ? ctx.font_small : ImGui::GetFont();
    draw_tracked_text(dl, fSmall, 14.0f, ImVec2(mx + padX, my + 28.0f), kColTextMain, "CONTROLS", 3.5f);

    {
        const ImVec2 xp(mx + mw - 38.0f, my + 18.0f);
        ImGui::SetCursorScreenPos(xp);
        if (ImGui::InvisibleButton("##ctl_close", ImVec2(24.0f, 24.0f))) {
            g_modal = ModalKind::None;
        }
        const ImU32 xc = ImGui::IsItemHovered() ? kColTextMain : kColTextMuted;
        dl->AddLine(ImVec2(xp.x + 6.0f, xp.y + 6.0f), ImVec2(xp.x + 18.0f, xp.y + 18.0f), xc, 1.3f);
        dl->AddLine(ImVec2(xp.x + 18.0f, xp.y + 6.0f), ImVec2(xp.x + 6.0f, xp.y + 18.0f), xc, 1.3f);
    }

    dl->AddLine(ImVec2(mx + padX, my + 56.0f), ImVec2(mx + mw - padX, my + 56.0f), kColHairline, 1.0f);
    dl->AddLine(ImVec2(mx + padX, my + 56.0f), ImVec2(mx + padX + 40.0f, my + 56.0f), kColAccent, 1.5f);

    struct Row { const char* action; const char* kb; const char* pad; };
    static constexpr Row kRows[] = {
        { "Move",                 "W / A / S / D",   "Left Stick" },
        { "Camera",               "I / J / K / L",   "Right Stick" },
        { "Attack",               "Z / J",           "Square / X" },
        { "Jump",                 "Space",           "Cross / A" },
        { "Guard / Action",       "X / E",           "Circle / B" },
        { "Transform Menu",       "C",               "Triangle / Y" },
        { "Special Attacks",      "Q / E / Shift",   "L1 / R1 / R2" },
        { "Pause / Menu",         "Enter",           "Start / Options" },
        { "Recomp Overlay Menu",  "F1",              "Select + Start" },
    };

    float y = my + 82.0f;
    dl->AddText(fSmall, 12.5f, ImVec2(mx + padX, y), kColTextMuted, "ACTION");
    dl->AddText(fSmall, 12.5f, ImVec2(mx + 255.0f, y), kColTextMuted, "KEYBOARD");
    dl->AddText(fSmall, 12.5f, ImVec2(mx + 425.0f, y), kColTextMuted, "GAMEPAD");
    y += 28.0f;

    for (const auto& r : kRows) {
        dl->AddText(ImVec2(mx + padX, y), kColTextMain, r.action);
        dl->AddText(ImVec2(mx + 255.0f, y), kColTextMuted, r.kb);
        dl->AddText(ImVec2(mx + 425.0f, y), kColTextMuted, r.pad);
        dl->AddLine(ImVec2(mx + padX, y + 26.0f), ImVec2(mx + mw - padX, y + 26.0f), IM_COL32(45, 48, 46, 120), 1.0f);
        y += 34.0f;
    }

    dl->AddText(fSmall, 13.0f, ImVec2(mx + padX, my + mh - 42.0f), kColTextMuted,
                "Full key & button remapping is also available inside the in-game F1 menu.");
}

} // namespace

void init_launcher_ui(LauncherContext& ctx) {
    g_config_path = ctx.launcher_root / "config.ini";
    g_cfg = ab_runtime::load_recomp_config(g_config_path.string());
    refresh_launcher_mods_state();
    g_installed = is_game_installed(ctx.launcher_root);
    if (g_installed) {
        g_iso_status = "Installed in " + (ctx.launcher_root / "game").string();
        g_iso_status_is_error = false;
    }
}

void draw_launcher_ui(LauncherContext& ctx, float win_w, float win_h) {
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##LauncherRoot", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground);

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // 1. Fundo em tela cheia: Background.jpg com aspecto preservado (cover) + vinheta escura nas bordas
    dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(win_w, win_h), IM_COL32(14, 17, 16, 255));
    if (ctx.bg_srv && ctx.bg_width > 0 && ctx.bg_height > 0) {
        const float imgAspect = static_cast<float>(ctx.bg_width) / static_cast<float>(ctx.bg_height);
        const float winAspect = win_w / std::max(win_h, 1.0f);
        ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
        if (winAspect > imgAspect) {
            const float vSpan = imgAspect / winAspect;
            uv0.y = (1.0f - vSpan) * 0.5f;
            uv1.y = 1.0f - uv0.y;
        } else {
            const float uSpan = winAspect / imgAspect;
            uv0.x = (1.0f - uSpan) * 0.5f;
            uv1.x = 1.0f - uv0.x;
        }
        dl->AddImage(reinterpret_cast<ImTextureID>(ctx.bg_srv), ImVec2(0.0f, 0.0f), ImVec2(win_w, win_h), uv0, uv1);
    }

    // Gradiente superior e inferior sutil para legibilidade perfeita do rodapé e topo
    dl->AddRectFilledMultiColor(ImVec2(0.0f, 0.0f), ImVec2(win_w, 90.0f),
                                IM_COL32(10, 12, 12, 195), IM_COL32(10, 12, 12, 195),
                                IM_COL32(10, 12, 12, 0),   IM_COL32(10, 12, 12, 0));
    dl->AddRectFilledMultiColor(ImVec2(0.0f, win_h - 190.0f), ImVec2(win_w, win_h),
                                IM_COL32(10, 12, 12, 0),   IM_COL32(10, 12, 12, 0),
                                IM_COL32(10, 12, 12, 240), IM_COL32(10, 12, 12, 240));

    // Borda fina externa da janela
    dl->AddRect(ImVec2(0.5f, 0.5f), ImVec2(win_w - 0.5f, win_h - 0.5f), IM_COL32(55, 60, 58, 160), 0.0f, 0, 1.0f);

    // 2. Barra superior minimalista ("NATIVE PC PORT" à esquerda, — e X à direita)
    ImFont* fSmall = ctx.font_small ? ctx.font_small : ImGui::GetFont();
    draw_tracked_text(dl, fSmall, 11.5f, ImVec2(24.0f, 18.0f), kColTextMuted, "NATIVE PC PORT", 3.2f);

    const float btnY = 10.0f;
    // Minimizar
    {
        const ImVec2 mp(win_w - 76.0f, btnY);
        ImGui::SetCursorScreenPos(mp);
        if (ImGui::InvisibleButton("##win_min", ImVec2(28.0f, 26.0f))) {
            ctx.request_minimize = true;
        }
        const ImU32 mc = ImGui::IsItemHovered() ? kColTextMain : kColTextMuted;
        dl->AddLine(ImVec2(mp.x + 8.0f, mp.y + 14.0f), ImVec2(mp.x + 20.0f, mp.y + 14.0f), mc, 1.3f);
    }
    // Fechar
    {
        const ImVec2 cp(win_w - 40.0f, btnY);
        ImGui::SetCursorScreenPos(cp);
        if (ImGui::InvisibleButton("##win_close", ImVec2(28.0f, 26.0f))) {
            ctx.request_close = true;
        }
        const ImU32 cc = ImGui::IsItemHovered() ? kColTextMain : kColTextMuted;
        dl->AddLine(ImVec2(cp.x + 8.0f, cp.y + 7.0f), ImVec2(cp.x + 20.0f, cp.y + 19.0f), cc, 1.3f);
        dl->AddLine(ImVec2(cp.x + 20.0f, cp.y + 7.0f), ImVec2(cp.x + 8.0f, cp.y + 19.0f), cc, 1.3f);
    }

    const ImVec2 mpos = ImGui::GetIO().MousePos;
    ctx.titlebar_hovered = (g_modal == ModalKind::None && mpos.y >= 0.0f && mpos.y <= 46.0f && mpos.x < win_w - 86.0f);

    // 3. Atualiza status da instalação em background
    const InstallProgress iprog = get_install_progress();
    if (iprog.finished && iprog.success) {
        g_installed = is_game_installed(ctx.launcher_root);
        if (g_installed) {
            g_iso_status = "Installed in " + (ctx.launcher_root / "game").string();
            g_iso_status_is_error = false;
        }
    } else if (iprog.finished && !iprog.success && !iprog.error_text.empty()) {
        g_iso_status = iprog.error_text;
        g_iso_status_is_error = true;
    }

    // 4. Rodapé (igual a 001.jpg)
    const float marginX = 52.0f;
    const float lineY = win_h - 116.0f;
    dl->AddLine(ImVec2(marginX, lineY), ImVec2(win_w - marginX, lineY), kColHairline, 1.0f);

    const float barY = lineY + 24.0f;

    // Lado esquerdo: "Select disc image..." ou Barra de Progresso durante INSTALL
    if (iprog.running) {
        const float pbW = 460.0f;
        const float pbH = 6.0f;
        dl->AddText(ImVec2(marginX, barY + 2.0f), kColTextMain, iprog.stage_text.c_str());
        const ImVec2 p0(marginX, barY + 34.0f);
        const ImVec2 p1(marginX + pbW, barY + 34.0f + pbH);
        dl->AddRectFilled(p0, p1, IM_COL32(40, 44, 42, 220), 3.0f);
        dl->AddRectFilled(p0, ImVec2(p0.x + pbW * std::clamp(iprog.progress, 0.0f, 1.0f), p1.y), kColAccent, 3.0f);
        char pct[16];
        std::snprintf(pct, sizeof(pct), "%.0f%%", iprog.progress * 100.0f);
        dl->AddText(fSmall, 13.0f, ImVec2(p1.x + 12.0f, barY + 29.0f), kColTextMuted, pct);
    } else {
        const std::string discLabel = g_selected_iso.empty()
            ? "Select disc image..."
            : g_selected_iso.filename().string();
        ImFont* fLarge = ctx.font_large ? ctx.font_large : ImGui::GetFont();
        const ImVec2 ls = fLarge->CalcTextSizeA(22.0f, FLT_MAX, 0.0f, discLabel.c_str());
        ImGui::SetCursorScreenPos(ImVec2(marginX, barY));
        if (ImGui::InvisibleButton("##select_iso", ImVec2(std::max(ls.x + 8.0f, 220.0f), ls.y + 6.0f)) && g_modal == ModalKind::None) {
            fs::path picked;
            if (browse_iso_file(picked)) {
                g_selected_iso = picked;
                const IsoValidationResult v = validate_altered_beast_iso(picked);
                g_iso_valid = v.valid;
                if (v.valid) {
                    g_iso_status = "Verified " + v.serial + " (" + std::to_string(v.file_count) + " files) — Ready to install.";
                    g_iso_status_is_error = false;
                } else {
                    g_iso_status = v.error;
                    g_iso_status_is_error = true;
                }
            }
        }
        const bool isoHov = ImGui::IsItemHovered() && g_modal == ModalKind::None;
        const ImU32 labelCol = isoHov ? IM_COL32(246, 244, 240, 255) : kColTextMain;
        dl->AddText(fLarge, 22.0f, ImVec2(marginX, barY), labelCol, discLabel.c_str());
        dl->AddLine(ImVec2(marginX, barY + ls.y + 2.0f), ImVec2(marginX + ls.x, barY + ls.y + 2.0f),
                    isoHov ? kColAccentHover : kColTextMuted, 1.0f);

        const std::string& subTxt = !g_launch_error.empty() ? g_launch_error : g_iso_status;
        const ImU32 subCol = (!g_launch_error.empty() || g_iso_status_is_error)
            ? kColError
            : (g_iso_valid || g_installed ? kColOk : kColTextMuted);
        dl->AddText(fSmall, 13.5f, ImVec2(marginX, barY + 34.0f), subCol, subTxt.c_str());
    }

    // Botão primário retangular à direita (INSTALL / PLAY)
    const float playW = 200.0f;
    const float playH = 54.0f;
    const ImVec2 playPos(win_w - marginX - playW, barY + 4.0f);
    const char* primaryLabel = iprog.running ? "INSTALLING" : (g_installed ? "PLAY" : "INSTALL");
    const bool primaryEnabled = !iprog.running && (g_installed || g_iso_valid) && (g_modal == ModalKind::None);

    ImGui::SetCursorScreenPos(playPos);
    const bool primaryClicked = ImGui::InvisibleButton("##primary_action", ImVec2(playW, playH));
    const bool primaryHov = ImGui::IsItemHovered() && primaryEnabled;

    const ImU32 btnBg = primaryEnabled
        ? (primaryHov ? kColAccent : IM_COL32(24, 27, 26, 200))
        : IM_COL32(18, 20, 19, 140);
    const ImU32 btnBorder = primaryEnabled
        ? (primaryHov ? kColAccentHover : kColTextMuted)
        : IM_COL32(62, 66, 63, 130);
    const ImU32 btnTxtCol = primaryEnabled ? kColTextMain : kColTextDim;

    dl->AddRectFilled(playPos, ImVec2(playPos.x + playW, playPos.y + playH), btnBg, 0.0f);
    dl->AddRect(playPos, ImVec2(playPos.x + playW, playPos.y + playH), btnBorder, 0.0f, 0, 1.0f);

    const float ptw = calc_tracked_width(fSmall, 15.0f, primaryLabel, 4.5f);
    draw_tracked_text(dl, fSmall, 15.0f,
                      ImVec2(playPos.x + (playW - ptw) * 0.5f, playPos.y + (playH - 15.0f) * 0.5f),
                      btnTxtCol, primaryLabel, 4.5f);

    if (primaryClicked && primaryEnabled) {
        g_launch_error.clear();
        if (g_installed) {
            save_cfg();
            std::string err;
            if (launch_installed_game(ctx.launcher_root, err)) {
                ctx.request_close = true;
            } else {
                g_launch_error = err;
            }
        } else if (g_iso_valid && !g_selected_iso.empty()) {
            start_installation_async(ctx.launcher_root, g_selected_iso);
        }
    }

    // Botões OPTIONS e CONTROLS à esquerda do botão PLAY/INSTALL (igual a 001.jpg)
    const float ctlW = calc_tracked_width(fSmall, 13.0f, "CONTROLS", 3.0f);
    const float optW = calc_tracked_width(fSmall, 13.0f, "OPTIONS", 3.0f);
    const float ctlX = playPos.x - 42.0f - ctlW;
    const float optX = ctlX - 38.0f - optW;
    const float linkY = barY + 24.0f;

    if (tracked_text_button("##btn_options", fSmall, 13.0f, "OPTIONS", 3.0f, ImVec2(optX, linkY), g_modal == ModalKind::Options)) {
        if (!iprog.running) {
            g_modal = (g_modal == ModalKind::Options) ? ModalKind::None : ModalKind::Options;
            if (g_modal == ModalKind::Options) refresh_launcher_mods_state();
        }
    }
    if (tracked_text_button("##btn_controls", fSmall, 13.0f, "CONTROLS", 3.0f, ImVec2(ctlX, linkY), g_modal == ModalKind::Controls)) {
        if (!iprog.running) g_modal = (g_modal == ModalKind::Controls) ? ModalKind::None : ModalKind::Controls;
    }

    // 5. Modais OPTIONS e CONTROLS
    if (g_modal == ModalKind::Options) {
        draw_options_modal(ctx, win_w, win_h);
    } else if (g_modal == ModalKind::Controls) {
        draw_controls_modal(ctx, win_w, win_h);
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && g_modal != ModalKind::None) {
        g_modal = ModalKind::None;
    }

    ImGui::End();
    ImGui::PopStyleVar(2);
}

void shutdown_launcher_ui() {
    ab_runtime::shutdown_mod_installer();
    shutdown_installer();
}

} // namespace ab_launcher
