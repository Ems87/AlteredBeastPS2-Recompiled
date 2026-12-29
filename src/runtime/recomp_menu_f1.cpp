#include "recomp_menu_f1.h"

#include "config_manager.h"
#include "input_sdl2.h"
#include "mod_installer.h"
#include "perf_monitor.h"
#include "save_backup.h"

#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "raylib.h"
#include "imgui.h"
#include "rlImGui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

// Ganchos em tempo real expostos pelo ps2xRuntime
extern void ps2xRequestDisplayMode(int mode, int monitorIdx, int width, int height);
extern void ps2xSetVideoOptions(int aspectMode, float brightness, float gamma, bool vsync, int fpsLimit, bool hideBuiltinFps);
extern void ps2xSetGraphicsOptions(int internalScale, int filterMode, int anisoLevel, bool hdTextures);
extern void ps2xReloadHdTextures();
extern void ps2xSetHdCutscenes(bool enabled);
extern void ps2xSetPostBloom(bool enabled, float intensity);
extern void ps2xSetGameHudScale(float scale);
extern void ps2xSetAudioVolumes(float master, float music, float sfx, float voice);
extern void ps2xSetAudioMuted(bool muted);
extern void ps2xSetKeyboardIcons(int iconMode,
                                 const char *tri, const char *sq, const char *cir, const char *cross,
                                 const char *start, const char *sel, const char *l1, const char *r1, const char *r2);
extern void ps2xDevSetPaused(bool paused);

namespace ab_runtime {

namespace {

// ============================================================================
// Paleta de Cores — Tema Escuro Translúcido + Azul Elétrico (Zero Amarelo)
// ============================================================================
constexpr ImU32 kColWindowBg        = IM_COL32(14, 17, 22, 224);   // rgba(14, 17, 22, 0.88)
constexpr ImU32 kColHeaderBg        = IM_COL32(10, 12, 16, 240);   // rgba(10, 12, 16, 0.94)
constexpr ImU32 kColAccentBlue      = IM_COL32(46, 134, 222, 255); // #2E86DE
constexpr ImU32 kColAccentHover     = IM_COL32(84, 160, 255, 255); // #54A0FF
constexpr ImU32 kColFocusBorder     = IM_COL32(59, 130, 246, 255); // #3B82F6
constexpr ImU32 kColFocusFill       = IM_COL32(46, 134, 222, 42);  // rgba(46, 134, 222, 0.16)
constexpr ImU32 kColPillBg          = IM_COL32(18, 22, 30, 150);
constexpr ImU32 kColPillBorder      = IM_COL32(255, 255, 255, 31); // rgba(255, 255, 255, 0.12)
constexpr ImU32 kColTextPrimary     = IM_COL32(241, 245, 249, 255);// #F1F5F9
constexpr ImU32 kColTextSecondary   = IM_COL32(139, 148, 158, 255);// #8B949E
constexpr ImU32 kColDividerBlue     = IM_COL32(46, 134, 222, 95);  // rgba(46, 134, 222, 0.37)
constexpr ImU32 kColSliderFill      = IM_COL32(46, 134, 222, 68);

constexpr int kTabCount = 6; // VIDEO, AUDIO, INPUT, INTERFACE, CHEATS, TOOLS

bool g_imgui_ready = false;
bool g_menu_open = false;
bool g_prev_select_start = false;
bool g_prev_cancel = false;
bool g_prev_tab_prev = false;
bool g_prev_tab_next = false;
bool g_prev_left = false;
bool g_prev_right = false;
int g_active_tab = 0;

bool g_restart_required = false;
bool g_initial_hd_textures = false;
bool g_initial_hd_cutscenes = false;
bool g_imported_mc_needs_restart = false;

bool g_show_reset_confirm = false;
std::string g_status_banner;

// Descrição contextual exibida no painel direito
std::string g_desc_title;
std::string g_desc_body;

// Estado de remapeamento interativo
int g_capturing_action = -1;
bool g_capturing_is_pad = false;

// Feedback de backup / importação de saves
SaveBackupResult g_last_backup{};
bool g_has_backup_result = false;

// Cache leve de mods instalados em mods/replacements e mods/videos
bool g_hd_tex_installed = false;
bool g_hd_cut_installed = false;
bool g_user_disabled_hd_tex = false;
bool g_user_disabled_hd_cut = false;
double g_last_mod_scan_time = -10.0;

bool sync_installed_mods_auto(RecompConfig& cfg) {
    const bool prev_tex = g_hd_tex_installed;
    const bool prev_cut = g_hd_cut_installed;
    g_hd_tex_installed = is_mod_installed(ModKind::HdTextures);
    g_hd_cut_installed = is_mod_installed(ModKind::HdCutscenes);

    bool cfg_changed = false;

    // Se a pasta mods/replacements/ existe (ou foi adicionada manualmente), reconhece e ativa automaticamente
    if (g_hd_tex_installed) {
        if (!prev_tex) {
            g_user_disabled_hd_tex = false;
            ps2xReloadHdTextures();
        }
        if (!cfg.hd_textures && !g_user_disabled_hd_tex) {
            cfg.hd_textures = true;
            cfg_changed = true;
        }
    } else if (cfg.hd_textures) {
        cfg.hd_textures = false;
        g_user_disabled_hd_tex = false;
        cfg_changed = true;
    }

    // Se a pasta mods/videos/ existe (ou foi adicionada manualmente), reconhece e ativa automaticamente
    if (g_hd_cut_installed) {
        if (!prev_cut) {
            g_user_disabled_hd_cut = false;
        }
        if (!cfg.hd_cutscenes && !g_user_disabled_hd_cut) {
            cfg.hd_cutscenes = true;
            cfg_changed = true;
        }
    } else if (cfg.hd_cutscenes) {
        cfg.hd_cutscenes = false;
        g_user_disabled_hd_cut = false;
        cfg_changed = true;
    }

    if (cfg_changed) {
        apply_recomp_config_runtime();
        save_recomp_config(cfg);
    }
    return cfg_changed;
}

void refresh_installed_mods_cache() {
    sync_installed_mods_auto(get_active_config());
}

// Opções locais de UI
float g_ui_scale = 1.0f;
std::atomic<float> g_game_hud_scale_atomic{1.0f};
bool g_show_cpu_gpu = true;

struct CheatUiState {
    bool infinite_health = false;
    bool infinite_spirit = false;
    bool one_hit_kill = false;
    bool invincibility = false;
    bool all_beasts = false;
    bool max_beast_stats = false;
    int speed_mult_idx = 0; // 0=1.0x, 1=1.25x, 2=1.5x, 3=2.0x
};
CheatUiState g_cheats{};
std::mutex g_cheat_mutex;
CheatSnapshot g_cheat_snapshot{};

void publish_cheat_snapshot() {
    static constexpr float kSpeedVals[4] = {1.0f, 1.25f, 1.5f, 2.0f};
    std::lock_guard<std::mutex> lock(g_cheat_mutex);
    g_cheat_snapshot.infinite_health = g_cheats.infinite_health;
    g_cheat_snapshot.infinite_spirit = g_cheats.infinite_spirit;
    g_cheat_snapshot.one_hit_kill    = g_cheats.one_hit_kill;
    g_cheat_snapshot.invincibility   = g_cheats.invincibility;
    g_cheat_snapshot.all_beasts      = g_cheats.all_beasts;
    g_cheat_snapshot.max_beast_stats = g_cheats.max_beast_stats;
    g_cheat_snapshot.speed_multiplier = kSpeedVals[std::clamp(g_cheats.speed_mult_idx, 0, 3)];
}

// Rastreamento de estado aplicado de janela
DisplayMode g_applied_display_mode = DisplayMode::Windowed;
int g_applied_monitor = -1;
int g_applied_width = -1;
int g_applied_height = -1;

// Bordas de direção para controle/teclado em pílulas focadas
bool g_nav_left_edge = false;
bool g_nav_right_edge = false;

// ============================================================================
// Localização Completa (0 = Português, 1 = Inglês, 2 = Espanhol)
// Nota: textos em ASCII limpo para renderização perfeita na fonte padrão ImGui.
// ============================================================================
inline int cur_lang() {
    return std::clamp(get_active_config().menu_language, 0, 2);
}

inline const char* tr(const char* pt, const char* en, const char* es) {
    switch (cur_lang()) {
        case 1: return en;
        case 2: return es;
        default: return pt;
    }
}

const char* tab_name_tr(int idx) {
    switch (idx) {
        case 0: return tr("VIDEO", "VIDEO", "VIDEO");
        case 1: return tr("AUDIO", "AUDIO", "AUDIO");
        case 2: return tr("CONTROLES", "INPUT", "CONTROLES");
        case 3: return tr("INTERFACE", "INTERFACE", "INTERFAZ");
        case 4: return tr("CHEATS", "CHEATS", "TRUCOS");
        case 5: return tr("FERRAMENTAS", "TOOLS", "HERRAMIENTAS");
        default: return "";
    }
}

const char* remap_action_label_tr(RemapAction action) {
    switch (action) {
        case RemapAction::Attack:    return tr("ATAQUE (QUADRADO)", "ATTACK (SQUARE)", "ATAQUE (CUADRADO)");
        case RemapAction::Jump:      return tr("PULO / CONFIRMAR (X)", "JUMP / CONFIRM (X)", "SALTO / CONFIRMAR (X)");
        case RemapAction::Transform: return tr("TRANSFORMACAO (TRIANGULO)", "TRANSFORM (TRIANGLE)", "TRANSFORMACION (TRIANGULO)");
        case RemapAction::Guard:     return tr("DEFESA / VOLTAR (CIRCULO)", "GUARD / BACK (CIRCLE)", "DEFENSA / VOLVER (CIRCULO)");
        case RemapAction::SpecialL1: return tr("HABILIDADE L1", "SPECIAL L1", "HABILIDAD L1");
        case RemapAction::SpecialR1: return tr("HABILIDADE R1", "SPECIAL R1", "HABILIDAD R1");
        case RemapAction::L2:        return tr("GATILHO L2", "L2 TRIGGER", "GATILLO L2");
        case RemapAction::R2:        return tr("GATILHO R2", "R2 TRIGGER", "GATILLO R2");
        case RemapAction::Start:     return tr("START (PAUSA)", "START (PAUSE)", "START (PAUSA)");
        case RemapAction::Select:    return tr("SELECT (MAPA)", "SELECT (MAP)", "SELECT (MAPA)");
        default:                     return tr("ACAO", "ACTION", "ACCION");
    }
}

void reset_default_description() {
    g_desc_title = tr("MENU OPCOES RECOMP", "RECOMP OPTIONS MENU", "MENU DE OPCIONES RECOMP");
    g_desc_body  = tr("Selecione uma opcao na coluna esquerda para visualizar os detalhes.",
                      "Select an option on the left column to view its details.",
                      "Seleccione una opcion en la columna izquierda para ver los detalles.");
}

void update_restart_required_flag(const RecompConfig& cfg) {
    g_restart_required = (cfg.hd_textures != g_initial_hd_textures) ||
                         (cfg.hd_cutscenes != g_initial_hd_cutscenes) ||
                         g_imported_mc_needs_restart;
}

void apply_display_mode_and_monitor(const RecompConfig& cfg) {
    const bool mon_changed = (cfg.monitor_index != g_applied_monitor);
    const bool mode_changed = (cfg.display_mode != g_applied_display_mode);
    const bool size_changed = (cfg.width != g_applied_width || cfg.height != g_applied_height);

    if (mon_changed || mode_changed || size_changed) {
        ps2xRequestDisplayMode(static_cast<int>(cfg.display_mode), cfg.monitor_index, cfg.width, cfg.height);
        g_applied_monitor = cfg.monitor_index;
        g_applied_display_mode = cfg.display_mode;
        g_applied_width = cfg.width;
        g_applied_height = cfg.height;
    }
}

void set_menu_open(bool open) {
    if (g_menu_open == open) return;
    g_menu_open = open;
    set_game_input_blocked(open);
    ps2xSetAudioMuted(open);
    ps2xDevSetPaused(open);
    if (open) {
        refresh_installed_mods_cache();
        reset_default_description();
    } else {
        g_capturing_action = -1;
        g_show_reset_confirm = false;
    }
}

void feed_gamepad_to_imgui(const MenuPadNav& nav) {
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;

    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, nav.dpad_up);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, nav.dpad_down);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, nav.dpad_left);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, nav.dpad_right);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, nav.confirm);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, nav.cancel);
    io.AddKeyEvent(ImGuiKey_GamepadL1, nav.tab_prev);
    io.AddKeyEvent(ImGuiKey_GamepadR1, nav.tab_next);

    constexpr float kNavDz = 0.25f;
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft,  nav.ls_x < -kNavDz, std::max(0.0f, -nav.ls_x));
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, nav.ls_x >  kNavDz, std::max(0.0f,  nav.ls_x));
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp,    nav.ls_y < -kNavDz, std::max(0.0f, -nav.ls_y));
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown,  nav.ls_y >  kNavDz, std::max(0.0f,  nav.ls_y));
}

void apply_blue_recomp_style() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 0.0f;
    st.FrameRounding = 7.0f;
    st.PopupRounding = 8.0f;
    st.ScrollbarRounding = 6.0f;
    st.ScrollbarSize = 8.0f;
    st.WindowBorderSize = 1.5f;
    st.FrameBorderSize = 1.0f;
    st.WindowPadding = ImVec2(0.0f, 0.0f);
    st.ItemSpacing = ImVec2(8.0f, 7.0f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.945f, 0.961f, 0.976f, 1.00f); // #F1F5F9
    c[ImGuiCol_TextDisabled]         = ImVec4(0.545f, 0.580f, 0.620f, 1.00f); // #8B949E
    c[ImGuiCol_WindowBg]             = ImVec4(0.055f, 0.067f, 0.086f, 0.88f); // rgba(14,17,22,0.88)
    c[ImGuiCol_ChildBg]              = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.055f, 0.071f, 0.098f, 0.97f);
    c[ImGuiCol_Border]               = ImVec4(0.180f, 0.525f, 0.871f, 0.58f); // Azul #2E86DE
    c[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.082f, 0.102f, 0.137f, 0.72f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.180f, 0.525f, 0.871f, 0.22f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.180f, 0.525f, 0.871f, 0.34f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.039f, 0.047f, 0.063f, 0.94f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.039f, 0.047f, 0.063f, 0.94f);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0.04f, 0.05f, 0.07f, 0.40f);
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.545f, 0.580f, 0.620f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.329f, 0.627f, 1.000f, 0.80f); // #54A0FF
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.180f, 0.525f, 0.871f, 1.00f); // #2E86DE
    c[ImGuiCol_CheckMark]            = ImVec4(0.329f, 0.627f, 1.000f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.180f, 0.525f, 0.871f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.329f, 0.627f, 1.000f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.180f, 0.525f, 0.871f, 0.28f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.329f, 0.627f, 1.000f, 0.45f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.180f, 0.525f, 0.871f, 0.65f);
    c[ImGuiCol_Separator]            = ImVec4(0.180f, 0.525f, 0.871f, 0.35f);
    c[ImGuiCol_NavHighlight]         = ImVec4(0.231f, 0.510f, 0.965f, 0.0f);  // Borda customizada na pílula
}

void draw_perf_overlay(const RecompConfig& cfg) {
    if (!cfg.show_perf_overlay) return;
    const PerfStats st = get_perf_stats();
    char line1[64], line2[64];
    std::snprintf(line1, sizeof(line1), "FPS: %.1f", st.fps);
    if (st.gpu_percent >= 0.0) {
        std::snprintf(line2, sizeof(line2), "CPU: %.0f%%  GPU: %.0f%%", st.cpu_percent, st.gpu_percent);
    } else {
        std::snprintf(line2, sizeof(line2), "CPU: %.0f%%  GPU: N/A", st.cpu_percent);
    }
    const int sw = GetScreenWidth();
    const int boxW = g_show_cpu_gpu ? 196 : 112;
    const int boxH = g_show_cpu_gpu ? 48 : 30;
    const int x = sw - boxW - 12;
    const int y = 12;
    DrawRectangle(x, y, boxW, boxH, Color{14, 17, 22, 200});
    DrawRectangleLines(x, y, boxW, boxH, Color{46, 134, 222, 220});
    const Color fpsCol = (st.fps >= 45.0) ? Color{84, 196, 255, 255}
                       : (st.fps >= 25.0 ? Color{140, 185, 235, 255} : Color{255, 110, 110, 255});
    DrawText(line1, x + 10, y + 6, 18, fpsCol);
    if (g_show_cpu_gpu) {
        DrawText(line2, x + 10, y + 27, 14, Color{220, 232, 245, 255});
    }
}

// ============================================================================
// Componentes Customizados em Pílula (Tema Azul Elétrico)
// ============================================================================
void section_header(const char* title) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColTextSecondary));
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
}

void set_description(const char* title, const char* desc) {
    g_desc_title = title ? title : "";
    g_desc_body = desc ? desc : "";
}

bool pill_action(const char* id, const char* label, const char* desc) {
    const float h = 38.0f * g_ui_scale;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    const bool active = hovered || focused;
    if (active) set_description(label, desc);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pMax(pos.x + w, pos.y + h);
    dl->AddRectFilled(pos, pMax, active ? kColFocusFill : kColPillBg, 7.0f);
    dl->AddRect(pos, pMax, active ? kColFocusBorder : kColPillBorder, 7.0f, 0, active ? 1.8f : 1.0f);

    const ImVec2 ts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(pos.x + (w - ts.x) * 0.5f, pos.y + (h - ts.y) * 0.5f),
                kColTextPrimary, label);
    return clicked;
}

bool pill_toggle(const char* id, const char* label, bool& value, const char* desc) {
    const float h = 38.0f * g_ui_scale;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    bool triggered = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    const bool active = hovered || focused;
    if (active) {
        set_description(label, desc);
        if (focused && (g_nav_left_edge || g_nav_right_edge)) {
            triggered = true;
        }
    }
    if (triggered) {
        value = !value;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pMax(pos.x + w, pos.y + h);
    dl->AddRectFilled(pos, pMax, active ? kColFocusFill : kColPillBg, 7.0f);
    dl->AddRect(pos, pMax, active ? kColFocusBorder : kColPillBorder, 7.0f, 0, active ? 1.8f : 1.0f);

    const float padX = 14.0f;
    const ImVec2 ls = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(pos.x + padX, pos.y + (h - ls.y) * 0.5f), kColTextPrimary, label);

    const char* valStr = value ? tr("Ligado", "On", "Activado") : tr("Desligado", "Off", "Desactivado");
    const ImVec2 vs = ImGui::CalcTextSize(valStr);
    const ImU32 valCol = value ? kColAccentHover : kColTextSecondary;
    dl->AddText(ImVec2(pMax.x - padX - vs.x, pos.y + (h - vs.y) * 0.5f), valCol, valStr);

    if (value) {
        dl->AddCircleFilled(ImVec2(pMax.x - padX - vs.x - 10.0f, pos.y + h * 0.5f), 3.0f, kColAccentBlue);
    }
    return triggered;
}

int pill_cycle(const char* id, const char* label, const std::string& valText, bool modifiedDot, const char* desc) {
    const float h = 38.0f * g_ui_scale;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool lclick = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    const bool rclick = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    const bool active = hovered || focused;
    if (active) set_description(label, desc);

    int delta = 0;
    if (lclick || (focused && g_nav_right_edge)) delta = +1;
    else if (rclick || (focused && g_nav_left_edge)) delta = -1;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pMax(pos.x + w, pos.y + h);
    dl->AddRectFilled(pos, pMax, active ? kColFocusFill : kColPillBg, 7.0f);
    dl->AddRect(pos, pMax, active ? kColFocusBorder : kColPillBorder, 7.0f, 0, active ? 1.8f : 1.0f);

    const float padX = 14.0f;
    const ImVec2 ls = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(pos.x + padX, pos.y + (h - ls.y) * 0.5f), kColTextPrimary, label);

    const ImVec2 vs = ImGui::CalcTextSize(valText.c_str());
    dl->AddText(ImVec2(pMax.x - padX - vs.x, pos.y + (h - vs.y) * 0.5f),
                active ? kColAccentHover : kColTextPrimary, valText.c_str());

    if (modifiedDot) {
        dl->AddCircleFilled(ImVec2(pMax.x - padX - vs.x - 10.0f, pos.y + h * 0.5f), 3.0f, kColAccentBlue);
    }
    return delta;
}

bool pill_slider(const char* id, const char* label, float& value, float vmin, float vmax, float step,
                 const char* fmt, const char* desc) {
    const float h = 38.0f * g_ui_scale;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    (void)ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    const bool held = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool active = hovered || focused || held;
    if (active) set_description(label, desc);

    bool changed = false;
    if (held) {
        const float mx = ImGui::GetIO().MousePos.x;
        const float t = std::clamp((mx - pos.x) / std::max(1.0f, w), 0.0f, 1.0f);
        const float nv = vmin + t * (vmax - vmin);
        if (std::abs(nv - value) > 1e-4f) {
            value = nv;
            changed = true;
        }
    } else if (focused) {
        if (g_nav_left_edge) { value = std::clamp(value - step, vmin, vmax); changed = true; }
        if (g_nav_right_edge) { value = std::clamp(value + step, vmin, vmax); changed = true; }
    }

    const float frac = std::clamp((value - vmin) / std::max(1e-5f, vmax - vmin), 0.0f, 1.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pMax(pos.x + w, pos.y + h);
    dl->AddRectFilled(pos, pMax, active ? kColFocusFill : kColPillBg, 7.0f);
    if (frac > 0.002f) {
        dl->AddRectFilled(ImVec2(pos.x + 1.0f, pos.y + 1.0f),
                          ImVec2(pos.x + 1.0f + (w - 2.0f) * frac, pMax.y - 1.0f),
                          kColSliderFill, 6.0f);
    }
    dl->AddRect(pos, pMax, active ? kColFocusBorder : kColPillBorder, 7.0f, 0, active ? 1.8f : 1.0f);

    const float padX = 14.0f;
    const ImVec2 ls = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(pos.x + padX, pos.y + (h - ls.y) * 0.5f), kColTextPrimary, label);

    char vbuf[64];
    std::snprintf(vbuf, sizeof(vbuf), fmt, value);
    const ImVec2 vs = ImGui::CalcTextSize(vbuf);
    dl->AddText(ImVec2(pMax.x - padX - vs.x, pos.y + (h - vs.y) * 0.5f),
                active ? kColAccentHover : kColTextPrimary, vbuf);
    return changed;
}

// ============================================================================
// Conteúdo das 6 Abas (VIDEO, INPUT, AUDIO, CHEATS, INTERFACE, TOOLS)
// ============================================================================
void draw_tab_video(RecompConfig& cfg, bool& changed) {
    section_header(tr("TELA", "DISPLAY", "PANTALLA"));

    if (pill_action("##toggle_fs",
                    tr("Alternar Tela Cheia", "Toggle Fullscreen", "Alternar Pantalla Completa"),
                    tr("Alterna imediatamente entre o modo Janela e Tela cheia no monitor selecionado.",
                       "Immediately switches between Windowed and Fullscreen mode on the selected monitor.",
                       "Alterna inmediatamente entre el modo Ventana y Pantalla completa en el monitor seleccionado."))) {
        cfg.display_mode = (cfg.display_mode == DisplayMode::Fullscreen) ? DisplayMode::Windowed : DisplayMode::Fullscreen;
        changed = true;
    }

    if (pill_action("##restore_win",
                    tr("Restaurar Tamanho Padrao", "Restore Default Window Size", "Restaurar Tamano Predeterminado"),
                    tr("Restaura a janela para o tamanho padrao recomendado (1920x1080) e centraliza no monitor.",
                       "Restores the window to the recommended default size (1920x1080) and centers it on the monitor.",
                       "Restaura la ventana al tamano predeterminado recomendado (1920x1080) y la centra en el monitor."))) {
        cfg.display_mode = DisplayMode::Windowed;
        cfg.width = 1920;
        cfg.height = 1080;
        changed = true;
    }

    {
        const char* modes[3] = {
            tr("Janela", "Window", "Ventana"),
            tr("Tela Cheia", "Fullscreen", "Pantalla Completa"),
            tr("Sem Bordas", "Borderless", "Sin Bordes")
        };
        int idx = static_cast<int>(cfg.display_mode);
        if (int d = pill_cycle("##disp_mode",
                               tr("MODO DE EXIBICAO", "DISPLAY MODE", "MODO DE PANTALLA"),
                               modes[idx], idx != 0,
                               tr("Seleciona o modo de exibicao: Janela, Tela cheia ou Sem bordas.",
                                  "Selects the display mode: Window, Fullscreen, or Borderless.",
                                  "Selecciona el modo de pantalla: Ventana, Pantalla completa o Sin bordes."))) {
            cfg.display_mode = static_cast<DisplayMode>((idx + d + 3) % 3);
            changed = true;
        }
    }

    {
        struct ResPreset { const char* label; int w; int h; };
        static constexpr ResPreset kRes[] = {
            {"1280x720",  1280,  720},
            {"1600x900",  1600,  900},
            {"1920x1080", 1920, 1080},
            {"2560x1440", 2560, 1440},
            {"2560x1600", 2560, 1600},
            {"3840x2160", 3840, 2160},
        };
        int ridx = 2;
        for (int i = 0; i < 6; ++i) {
            if (cfg.width == kRes[i].w && cfg.height == kRes[i].h) { ridx = i; break; }
        }
        if (int d = pill_cycle("##screen_res",
                               tr("RESOLUCAO DA TELA", "SCREEN RESOLUTION", "RESOLUCION DE PANTALLA"),
                               kRes[ridx].label, ridx != 2,
                               tr("Define a resolucao da janela do jogo (1280x720 ate 3840x2160). Aplicado imediatamente em modo Janela.",
                                  "Sets the game window resolution (1280x720 up to 3840x2160). Applied immediately in Windowed mode.",
                                  "Define la resolucion de la ventana del juego (1280x720 hasta 3840x2160). Se aplica de inmediato en modo Ventana."))) {
            ridx = (ridx + d + 6) % 6;
            cfg.width = kRes[ridx].w;
            cfg.height = kRes[ridx].h;
            changed = true;
        }
    }

    {
        const int mon_count = std::max(1, GetMonitorCount());
        cfg.monitor_index = std::clamp(cfg.monitor_index, 0, mon_count - 1);
        const std::string monTxt = "Monitor " + std::to_string(cfg.monitor_index + 1) +
                                   " (" + std::to_string(GetMonitorWidth(cfg.monitor_index)) + "x" +
                                   std::to_string(GetMonitorHeight(cfg.monitor_index)) + ")";
        if (int d = pill_cycle("##monitor",
                               tr("MONITOR", "MONITOR", "MONITOR"),
                               monTxt, cfg.monitor_index != 0,
                               tr("Escolhe em qual monitor conectado a janela ou tela cheia sera aberta.",
                                  "Chooses which connected monitor displays the game window or fullscreen output.",
                                  "Elige en que monitor conectado se abrira la ventana o pantalla completa."))) {
            cfg.monitor_index = (cfg.monitor_index + d + mon_count) % mon_count;
            changed = true;
        }
    }

    if (pill_toggle("##vsync",
                    tr("ATIVAR VSYNC", "ENABLE VSYNC", "ACTIVAR VSYNC"),
                    cfg.vsync,
                    tr("Sincroniza os quadros com a taxa de atualizacao do monitor para eliminar screen tearing.",
                       "Synchronizes frame presentation with your monitor refresh rate to eliminate screen tearing.",
                       "Sincroniza los fotogramas con la frecuencia del monitor para eliminar el desgarro de pantalla."))) {
        changed = true;
    }

    {
        bool lock43 = (cfg.aspect_ratio == AspectRatioMode::Ratio4_3);
        if (pill_toggle("##lock43",
                        tr("TRAVAR PROPORCAO 4:3", "LOCK 4:3 ASPECT RATIO", "BLOQUEAR PROPORCION 4:3"),
                        lock43,
                        tr("Mantem a proporcao original 4:3 do PlayStation 2 sem esticar a imagem. Desative para 16:9 Widescreen.",
                           "Keeps the original PlayStation 2 4:3 aspect ratio without stretching. Disable for 16:9 Widescreen.",
                           "Mantiene la proporcion original 4:3 de PlayStation 2 sin estirar la imagen. Desactivelo para 16:9."))) {
            cfg.aspect_ratio = lock43 ? AspectRatioMode::Ratio4_3 : AspectRatioMode::Ratio16_9;
            changed = true;
        }
    }

    if (pill_toggle("##show_fps",
                    tr("MOSTRAR CONTADOR DE FPS", "SHOW FPS COUNTER", "MOSTRAR CONTADOR DE FPS"),
                    cfg.show_perf_overlay,
                    tr("Exibe o contador compacto de FPS (e uso de CPU/GPU) no canto superior direito da tela.",
                       "Displays the compact FPS (and CPU/GPU usage) counter in the top-right corner of the screen.",
                       "Muestra el contador compacto de FPS (y uso de CPU/GPU) en la esquina superior derecha."))) {
        changed = true;
    }

    {
        static constexpr float kScales[] = {0.85f, 1.0f, 1.15f, 1.25f};
        static constexpr const char* kScaleLabels[] = {"85%", "100%", "115%", "125%"};
        int sidx = 1;
        for (int i = 0; i < 4; ++i) {
            if (std::abs(g_ui_scale - kScales[i]) < 0.05f) { sidx = i; break; }
        }
        if (int d = pill_cycle("##ui_scale",
                               tr("ESCALA DA INTERFACE", "UI SCALE", "ESCALA DE INTERFAZ"),
                               kScaleLabels[sidx], sidx != 1,
                               tr("Ajusta a escala visual dos elementos do Menu Opcoes Recomp (85% a 125%).",
                                  "Adjusts the visual scale of the Recomp Options Menu elements (85% to 125%).",
                                  "Ajusta la escala visual de los elementos del Menu de Opciones Recomp (85% a 125%)."))) {
            sidx = (sidx + d + 4) % 4;
            g_ui_scale = kScales[sidx];
        }
    }

    section_header(tr("RESOLUCAO", "RESOLUTION", "RESOLUCION"));

    {
        const char* kIntLabels[4] = {
            tr("Nativa (PS2)", "Native (PS2)", "Nativa (PS2)"),
            "2x (1280x896)",
            "3x (1920x1344)",
            "4x (2560x1792)"
        };
        int sidx = std::clamp(cfg.internal_scale - 1, 0, 3);
        if (int d = pill_cycle("##int_res",
                               tr("RESOLUCAO INTERNA", "INTERNAL RESOLUTION", "RESOLUCION INTERNA"),
                               kIntLabels[sidx], sidx != 0,
                               tr("Multiplica a resolucao interna de renderizacao 3D na GPU D3D11 em tempo real (1x ate 4x).",
                                  "Multiplies internal 3D rendering resolution on the D3D11 GPU in real time (1x to 4x).",
                                  "Multiplica la resolucion interna de renderizado 3D en la GPU D3D11 en tiempo real (1x a 4x)."))) {
            sidx = (sidx + d + 4) % 4;
            cfg.internal_scale = sidx + 1;
            changed = true;
        }
    }

    {
        const char* fLabels[2] = {
            tr("Nearest (Nitido)", "Nearest", "Nearest (Nitido)"),
            tr("Bilinear (Suave)", "Bilinear", "Bilinear (Suave)")
        };
        int fidx = static_cast<int>(cfg.texture_filter);
        if (int d = pill_cycle("##tex_filter",
                               tr("FILTRAGEM DE TEXTURAS", "TEXTURE FILTERING", "FILTRADO DE TEXTURAS"),
                               fLabels[fidx], fidx != 1,
                               tr("Alterna entre filtragem de texturas Nearest (pixelada) e Bilinear (suave) em tempo real.",
                                  "Switches between Nearest (sharp/pixelated) and Bilinear (smooth) texture filtering in real time.",
                                  "Alterna entre filtrado de texturas Nearest (pixelado) y Bilinear (suave) en tiempo real."))) {
            cfg.texture_filter = static_cast<TextureFilterMode>((fidx + d + 2) % 2);
            changed = true;
        }
    }

    {
        static constexpr int kAnisoVals[] = {1, 2, 4, 8, 16};
        const char* kAnisoLabels[5] = {
            tr("Desligado", "Off", "Desactivado"),
            "2x", "4x", "8x", "16x"
        };
        int aidx = 2;
        for (int i = 0; i < 5; ++i) {
            if (cfg.anisotropic_level == kAnisoVals[i]) { aidx = i; break; }
        }
        if (int d = pill_cycle("##aniso",
                               tr("FILTRAGEM ANISOTROPICA", "ANISOTROPIC FILTERING", "FILTRADO ANISOTROPICO"),
                               kAnisoLabels[aidx], aidx != 0,
                               tr("Melhora a nitidez de chao, paredes e superficies inclinadas usando amostragem anisotropica.",
                                  "Improves sharpness of floors, walls, and oblique surfaces using anisotropic shader sampling.",
                                  "Mejora la nitidez de suelos, paredes y superficies inclinadas mediante muestreo anisotropico."))) {
            aidx = (aidx + d + 5) % 5;
            cfg.anisotropic_level = kAnisoVals[aidx];
            changed = true;
        }
    }

    section_header(tr("POS-PROCESSAMENTO", "POST-PROCESSING", "POSPROCESADO"));

    if (pill_slider("##bright",
                    tr("BRILHO", "BRIGHTNESS", "BRILLO"),
                    cfg.brightness, 0.50f, 1.50f, 0.05f, "%.2f",
                    tr("Ajusta o brilho global da imagem em tempo real via shader de pos-processamento.",
                       "Adjusts overall image brightness in real time via the post-processing shader.",
                       "Ajusta el brillo global de la imagen en tiempo real mediante el shader de posprocesado."))) {
        changed = true;
    }

    if (pill_slider("##gamma",
                    tr("GAMA", "GAMMA", "GAMMA"),
                    cfg.gamma, 0.50f, 2.00f, 0.05f, "%.2f",
                    tr("Ajusta a curva de gama final da apresentacao em tempo real.",
                       "Adjusts the final presentation gamma curve in real time.",
                       "Ajusta la curva de gamma final de la imagen en tiempo real."))) {
        changed = true;
    }

    {
        float bloomPct = cfg.bloom_enabled ? (cfg.bloom_intensity * 100.0f) : 0.0f;
        if (pill_slider("##bloom_pct",
                        tr("BLOOM", "BLOOM", "BLOOM"),
                        bloomPct, 0.0f, 100.0f, 5.0f, "%.0f%%",
                        tr("Adiciona brilho suave nas luzes e energias do jogo (0%% = Desligado, ate 100%%).",
                           "Adds a soft glow to bright lights and game energy effects (0%% = Off, up to 100%%).",
                           "Agrega un brillo suave a las luces y energias del juego (0%% = Desactivado, hasta 100%%)."))) {
            cfg.bloom_intensity = std::clamp(bloomPct / 100.0f, 0.0f, 1.0f);
            cfg.bloom_enabled = (cfg.bloom_intensity > 0.005f);
            changed = true;
        }
    }
}

void draw_tab_input(RecompConfig& cfg, bool& changed) {
    section_header(tr("CONTROLE", "CONTROLLER", "MANDO"));

    {
        const char* iconLabels[3] = {
            "PlayStation",
            "Xbox",
            tr("Teclado", "Keyboard", "Teclado")
        };
        int idx = static_cast<int>(cfg.icon_set);
        if (int d = pill_cycle("##btn_icons",
                               tr("ICONES DOS BOTOES", "BUTTON ICONS", "ICONOS DE BOTONES"),
                               iconLabels[idx], idx != 0,
                               tr("Altera os icones exibidos nos prompts do jogo entre PlayStation, Xbox e Teclado (dinamico).",
                                  "Changes the button icons shown in game prompts between PlayStation, Xbox, and Keyboard (dynamic).",
                                  "Cambia los iconos mostrados en el juego entre PlayStation, Xbox y Teclado (dinamico)."))) {
            cfg.icon_set = static_cast<ButtonIconSet>((idx + d + 3) % 3);
            changed = true;
        }
    }

    {
        float dzPct = cfg.deadzone * 100.0f;
        if (pill_slider("##deadzone",
                        tr("ZONA MORTA (DEADZONE)", "DEADZONE", "ZONA MUERTA (DEADZONE)"),
                        dzPct, 0.0f, 40.0f, 2.0f, "%.0f%%",
                        tr("Zona morta radial aplicada aos analogicos esquerdo e direito para evitar drift.",
                           "Radial deadzone applied to both analog sticks to prevent stick drift.",
                           "Zona muerta radial aplicada a los sticks analogicos para evitar drift."))) {
            cfg.deadzone = dzPct / 100.0f;
            changed = true;
        }
    }

    if (pill_slider("##cam_sens",
                    tr("SENSIBILIDADE DA CAMERA", "CAMERA SENSITIVITY", "SENSIBILIDAD DE CAMARA"),
                    cfg.camera_sensitivity, 0.25f, 3.00f, 0.10f, "%.2fx",
                    tr("Multiplicador de velocidade aplicado ao analogico direito de controle da camera.",
                       "Speed multiplier applied to the right analog stick for camera movement.",
                       "Multiplicador de velocidad aplicado al stick derecho para mover la camara."))) {
        changed = true;
    }

    if (pill_toggle("##inv_x",
                    tr("INVERTER CAMERA X", "INVERT CAMERA X", "INVERTIR CAMARA X"),
                    cfg.invert_camera_x,
                    tr("Inverte o movimento horizontal (esquerda/direita) da camera.",
                       "Inverts horizontal (left/right) camera movement.",
                       "Invierte el movimiento horizontal (izquierda/derecha) de la camara."))) {
        changed = true;
    }

    if (pill_toggle("##inv_y",
                    tr("INVERTER CAMERA Y", "INVERT CAMERA Y", "INVERTIR CAMARA Y"),
                    cfg.invert_camera_y,
                    tr("Inverte o movimento vertical (cima/baixo) da camera.",
                       "Inverts vertical (up/down) camera movement.",
                       "Invierte el movimiento vertical (arriba/abajo) de la camara."))) {
        changed = true;
    }

    section_header(tr("TECLAS E BOTOES", "KEY & GAMEPAD BINDINGS", "TECLAS Y BOTONES"));

    if (g_capturing_action >= 0) {
        if (IsKeyPressed(KEY_ESCAPE)) {
            g_capturing_action = -1;
        } else if (g_capturing_is_pad) {
            const int b = poll_any_pressed_pad_button();
            if (b != -1) {
                cfg.pad_bindings[static_cast<size_t>(g_capturing_action)] = b;
                g_capturing_action = -1;
                changed = true;
            }
        } else {
            const int k = GetKeyPressed();
            if (k != 0 && k != KEY_F1 && k != KEY_F2 && k != KEY_ESCAPE) {
                cfg.key_bindings[static_cast<size_t>(g_capturing_action)] = k;
                g_capturing_action = -1;
                changed = true;
            }
        }
    }

    for (int i = 0; i < static_cast<int>(RemapAction::Count); ++i) {
        const auto act = static_cast<RemapAction>(i);
        const bool cap_key = (g_capturing_action == i && !g_capturing_is_pad);
        const bool cap_pad = (g_capturing_action == i && g_capturing_is_pad);

        const std::string kName = cap_key ? tr("[TECLA...]", "[KEY...]", "[TECLA...]")
                                          : key_binding_name(cfg.key_bindings[static_cast<size_t>(i)]);
        const std::string pName = cap_pad ? tr("[BOTAO...]", "[BUTTON...]", "[BOTON...]")
                                          : pad_binding_name(cfg.pad_bindings[static_cast<size_t>(i)], static_cast<int>(cfg.icon_set));
        const std::string valSummary = kName + "  /  " + pName;

        std::string uid = "##remap_" + std::to_string(i);
        const int d = pill_cycle(uid.c_str(), remap_action_label_tr(act), valSummary, false,
                                 tr("Clique esquerdo para remapear a TECLA do teclado. Clique direito para remapear o BOTAO do controle (ESC cancela).",
                                    "Left-click to rebind the keyboard KEY. Right-click to rebind the controller BUTTON (ESC cancels).",
                                    "Clic izquierdo para reasignar la TECLA. Clic derecho para reasignar el BOTON del mando (ESC cancela)."));
        if (d > 0) {
            g_capturing_action = i;
            g_capturing_is_pad = false;
        } else if (d < 0) {
            g_capturing_action = i;
            g_capturing_is_pad = true;
        }
    }
}

void draw_tab_audio(RecompConfig& cfg, bool& changed) {
    section_header(tr("VOLUME", "VOLUME", "VOLUMEN"));

    float master = cfg.master_volume * 100.0f;
    if (pill_slider("##vol_master",
                    tr("VOLUME GERAL", "MASTER VOLUME", "VOLUMEN GENERAL"),
                    master, 0.0f, 100.0f, 5.0f, "%.0f%%",
                    tr("Volume geral do jogo. Multiplica todos os canais de audio em tempo real.",
                       "Master game volume. Scales all audio channels in real time.",
                       "Volumen general del juego. Escala todos los canales de audio en tiempo real."))) {
        cfg.master_volume = master / 100.0f;
        changed = true;
    }

    float music = cfg.music_volume * 100.0f;
    if (pill_slider("##vol_music",
                    tr("VOLUME DA MUSICA", "MUSIC VOLUME", "VOLUMEN DE MUSICA"),
                    music, 0.0f, 100.0f, 5.0f, "%.0f%%",
                    tr("Volume das trilhas sonoras e musica ambiente (streams CRIWARE ADX).",
                       "Volume for soundtracks and ambient music (CRIWARE ADX streams).",
                       "Volumen de las bandas sonoras y musica ambiental (streams CRIWARE ADX)."))) {
        cfg.music_volume = music / 100.0f;
        changed = true;
    }

    float sfx = cfg.sfx_volume * 100.0f;
    if (pill_slider("##vol_sfx",
                    tr("VOLUME DE EFEITOS (SFX)", "SFX VOLUME", "VOLUMEN DE EFECTOS (SFX)"),
                    sfx, 0.0f, 100.0f, 5.0f, "%.0f%%",
                    tr("Volume dos efeitos sonoros (golpes, passos, transformacoes e ambiente).",
                       "Volume for sound effects (hits, footsteps, transformations, and ambience).",
                       "Volumen de los efectos de sonido (golpes, pasos, transformaciones y ambiente)."))) {
        cfg.sfx_volume = sfx / 100.0f;
        cfg.voice_volume = cfg.sfx_volume;
        changed = true;
    }
}

void draw_tab_cheats() {
    bool cheat_changed = false;

    section_header(tr("RECURSOS", "RESOURCES", "RECURSOS"));
    cheat_changed |= pill_toggle("##ch_hp",
                                 tr("VIDA INFINITA", "INFINITE HEALTH", "VIDA INFINITA"),
                                 g_cheats.infinite_health,
                                 tr("Mantem a barra de vida do personagem sempre cheia durante o combate.",
                                    "Keeps your character's health bar completely full during combat.",
                                    "Mantiene la barra de salud del personaje siempre llena durante el combate."));
    cheat_changed |= pill_toggle("##ch_sp",
                                 tr("ESPIRITO / BARRA DE BESTA INFINITA", "INFINITE SPIRIT / BEAST GAUGE", "ESPIRITU / BARRA DE BESTIA INFINITA"),
                                 g_cheats.infinite_spirit,
                                 tr("Mantem a barra de espirito e o medidor especial sempre no maximo para permanecer transformado.",
                                    "Keeps your spirit gauge and special meter maxed out so you can stay transformed.",
                                    "Mantiene la barra de espiritu y el medidor especial al maximo para permanecer transformado."));
    cheat_changed |= pill_toggle("##ch_ohk",
                                 tr("MORTE EM UM GOLPE", "ONE-HIT KILL", "MUERTE DE UN GOLPE"),
                                 g_cheats.one_hit_kill,
                                 tr("Derrota inimigos com um unico golpe.",
                                    "Defeats enemies with a single hit.",
                                    "Derrota a los enemigos con un solo golpe."));
    cheat_changed |= pill_toggle("##ch_inv",
                                 tr("INVENCIBILIDADE", "INVINCIBILITY", "INVENCIBILIDAD"),
                                 g_cheats.invincibility,
                                 tr("Impede que o jogador perca vida ao receber ataques inimigos.",
                                    "Prevents the player from taking health damage from enemy attacks.",
                                    "Impide que el jugador pierda vida al recibir ataques enemigos."));

    section_header(tr("HABILIDADES", "ABILITIES", "HABILIDADES"));
    cheat_changed |= pill_toggle("##ch_beasts",
                                 tr("TODAS AS BESTAS DESBLOQUEADAS", "ALL BEASTS UNLOCKED", "TODAS LAS BESTIAS DESBLOQUEADAS"),
                                 g_cheats.all_beasts,
                                 tr("Desbloqueia todas as formas de besta disponiveis para transformacao e concede pontos de espirito.",
                                    "Unlocks all available beast forms for transformation and grants spirit points.",
                                    "Desbloquea todas las formas de bestia disponibles y otorga puntos de espiritu."));
    cheat_changed |= pill_toggle("##ch_stats",
                                 tr("ATRIBUTOS MAXIMOS DAS BESTAS", "MAX BEAST STATS", "ESTADISTICAS MAXIMAS DE BESTIAS"),
                                 g_cheats.max_beast_stats,
                                 tr("Eleva vida maxima, espirito maximo e medidor especial ao limite maximo.",
                                    "Boosts maximum health, maximum spirit, and special meter to their maximum values.",
                                    "Aumenta la vida maxima, el espiritu maximo y el medidor especial al maximo."));
    {
        const char* kSpd[4] = {
            tr("1.0x (Normal)", "1.0x (Normal)", "1.0x (Normal)"),
            "1.25x", "1.5x", "2.0x"
        };
        if (int d = pill_cycle("##ch_spd",
                               tr("MULTIPLICADOR DE VELOCIDADE", "SPEED MULTIPLIER", "MULTIPLICADOR DE VELOCIDAD"),
                               kSpd[g_cheats.speed_mult_idx], g_cheats.speed_mult_idx != 0,
                               tr("Multiplica a velocidade de movimentacao do personagem em tempo real.",
                                  "Multiplies character movement speed in real time.",
                                  "Multiplica la velocidad de movimiento del personaje en tiempo real."))) {
            g_cheats.speed_mult_idx = (g_cheats.speed_mult_idx + d + 4) % 4;
            cheat_changed = true;
        }
    }

    if (cheat_changed) {
        publish_cheat_snapshot();
    }
}

void draw_tab_interface(RecompConfig& cfg, bool& changed) {
    section_header(tr("SOBREPOSICAO", "OVERLAY", "SUPERPOSICION"));

    if (pill_toggle("##if_fps",
                    tr("MOSTRAR OVERLAY DE DESEMPENHO", "SHOW PERFORMANCE OVERLAY", "MOSTRAR SUPERPOSICION DE RENDIMIENTO"),
                    cfg.show_perf_overlay,
                    tr("Ativa ou desativa o contador de desempenho exibido no canto superior direito.",
                       "Enables or disables the performance counter shown in the top-right corner.",
                       "Activa o desactiva el contador de rendimiento mostrado en la esquina superior derecha."))) {
        changed = true;
    }

    pill_toggle("##if_cpugpu",
                tr("MOSTRAR USO DE CPU / GPU", "SHOW CPU / GPU USAGE", "MOSTRAR USO DE CPU / GPU"),
                g_show_cpu_gpu,
                tr("Exibe a porcentagem de uso de CPU e GPU junto ao contador de FPS na tela.",
                   "Displays CPU and GPU usage percentages alongside the on-screen FPS counter.",
                   "Muestra el porcentaje de uso de CPU y GPU junto al contador de FPS en pantalla."));

    {
        float hudPct = cfg.game_hud_scale * 100.0f;
        if (pill_slider("##if_hudscale",
                        tr("ESCALA DA HUD DO JOGO", "GAME HUD SCALE", "ESCALA DEL HUD DEL JUEGO"),
                        hudPct, 50.0f, 125.0f, 5.0f, "%.0f%%",
                        tr("Redimensiona a HUD do jogador (vida, spirit, icone da besta) e a tela de selecao de transformacao.",
                           "Scales the player HUD (health, spirit, beast icon) and the transformation selection wheel.",
                           "Escala el HUD del jugador (vida, spirit, icono de bestia) y la pantalla de seleccion de transformacion."))) {
            cfg.game_hud_scale = std::clamp(hudPct / 100.0f, 0.50f, 1.25f);
            changed = true;
        }
    }

    {
        static constexpr const char* kLangNames[3] = {"Portugues", "English", "Espanol"};
        const int langIdx = std::clamp(cfg.menu_language, 0, 2);
        if (int d = pill_cycle("##if_lang",
                               tr("IDIOMA DO MENU", "MENU LANGUAGE", "IDIOMA DEL MENU"),
                               kLangNames[langIdx], langIdx != 0,
                               tr("Seleciona o idioma de todos os textos do Menu Opcoes Recomp (Portugues, Ingles ou Espanhol).",
                                  "Selects the language for all Recomp Options Menu text (Portuguese, English, or Spanish).",
                                  "Selecciona el idioma de todos los textos del Menu de Opciones Recomp (Portugues, Ingles o Espanol)."))) {
            cfg.menu_language = (langIdx + d + 3) % 3;
            changed = true;
            reset_default_description();
        }
    }
}

void draw_tab_tools(RecompConfig& cfg, bool& changed) {
    // Primeiro item da aba Tools: MODS (HD Texture Packs + HD Cutscenes com instalador nativo)
    section_header(tr("MODS", "MODS", "MODS"));

    const ModInstallStatus mod_st = get_mod_install_status();

    {
        const bool is_on = cfg.hd_textures && g_hd_tex_installed;
        const std::string valStr = is_on ? tr("Ligado", "On", "Activado") : tr("Desligado", "Off", "Desactivado");
        const char* desc = g_hd_tex_installed
            ? tr("Pacote instalado em mods/replacements/. Clique esquerdo alterna Ligado/Desligado; clique direito reinstala de outra pasta.",
                 "Installed in mods/replacements/. Left-click toggles On/Off; right-click reinstalls from another folder.",
                 "Instalado en mods/replacements/. Clic izquierdo alterna Activado/Desactivado; clic derecho reinstala.")
            : tr("Clique para selecionar a pasta 'replacements' com texturas HD (.png/.dds). Os arquivos serao copiados para mods/replacements/.",
                 "Click to select the 'replacements' folder with HD textures (.png/.dds). Files will be copied to mods/replacements/.",
                 "Haga clic para seleccionar la carpeta 'replacements' con texturas HD (.png/.dds). Se copiaran a mods/replacements/.");
        const int d = pill_cycle("##mod_hd_tex",
                                 tr("PACOTES DE TEXTURAS HD", "HD TEXTURE PACKS", "PAQUETES DE TEXTURAS HD"),
                                 valStr, is_on, desc);
        if (!mod_st.running) {
            if ((!g_hd_tex_installed && d != 0) || (g_hd_tex_installed && d < 0)) {
                std::string picked;
                if (browse_mod_source_folder(ModKind::HdTextures, cur_lang(), picked) && !picked.empty()) {
                    start_mod_install_async(ModKind::HdTextures, picked, cur_lang());
                }
            } else if (g_hd_tex_installed && d > 0) {
                cfg.hd_textures = !cfg.hd_textures;
                g_user_disabled_hd_tex = !cfg.hd_textures;
                changed = true;
                update_restart_required_flag(cfg);
            }
        }
    }

    {
        const bool is_on = cfg.hd_cutscenes && g_hd_cut_installed;
        const std::string valStr = is_on ? tr("Ligado", "On", "Activado") : tr("Desligado", "Off", "Desactivado");
        const char* desc = g_hd_cut_installed
            ? tr("Cutscenes HD instaladas em mods/videos/. Clique esquerdo alterna Ligado/Desligado; clique direito reinstala de outra pasta.",
                 "Installed in mods/videos/. Left-click toggles On/Off; right-click reinstalls from another folder.",
                 "Instalado en mods/videos/. Clic izquierdo alterna Activado/Desactivado; clic derecho reinstala.")
            : tr("Clique para selecionar a pasta 'videos' com cutscenes HD (.mp4). Os arquivos serao copiados para mods/videos/.",
                 "Click to select the 'videos' folder with HD cutscenes (.mp4). Files will be copied to mods/videos/.",
                 "Haga clic para seleccionar la carpeta 'videos' con escenas HD (.mp4). Se copiaran a mods/videos/.");
        const int d = pill_cycle("##mod_hd_cut",
                                 tr("CUTSCENES EM HD", "HD CUTSCENES", "ESCENAS EN HD"),
                                 valStr, is_on, desc);
        if (!mod_st.running) {
            if ((!g_hd_cut_installed && d != 0) || (g_hd_cut_installed && d < 0)) {
                std::string picked;
                if (browse_mod_source_folder(ModKind::HdCutscenes, cur_lang(), picked) && !picked.empty()) {
                    start_mod_install_async(ModKind::HdCutscenes, picked, cur_lang());
                }
            } else if (g_hd_cut_installed && d > 0) {
                cfg.hd_cutscenes = !cfg.hd_cutscenes;
                g_user_disabled_hd_cut = !cfg.hd_cutscenes;
                changed = true;
                update_restart_required_flag(cfg);
            }
        }
    }

    section_header(tr("SAVES", "SAVES", "PARTIDAS"));

    if (pill_cycle("##bkp_folder",
                   tr("PASTA DE BACKUP DE SAVES", "BACKUP SAVE FOLDER", "CARPETA DE RESPALDO"),
                   cfg.backup_folder, false,
                   tr("Clique para abrir o seletor de pastas do Windows e escolher onde os backups de saves serao gravados.",
                      "Click to open the Windows folder picker and choose where save backups are stored.",
                      "Haga clic para abrir el selector de carpetas de Windows y elegir donde guardar los respaldos."))) {
        std::string picked;
        if (browse_backup_folder(picked) && !picked.empty()) {
            cfg.backup_folder = picked;
            changed = true;
            g_status_banner = tr("Pasta de backup atualizada.", "Backup folder updated.", "Carpeta de respaldo actualizada.");
        }
    }

    if (pill_action("##bkp_now",
                    tr("CRIAR BACKUP AGORA", "CREATE BACKUP NOW", "CREAR RESPALDO AHORA"),
                    tr("Copia os arquivos de Memory Card (data/mc0, .ps2) e Save States para uma subpasta com data e hora.",
                       "Copies Memory Card files (data/mc0, .ps2) and Save States into a timestamped subfolder.",
                       "Copia los archivos de Memory Card (data/mc0, .ps2) y Save States en una subcarpeta con fecha y hora."))) {
        g_last_backup = perform_save_backup(cfg.backup_folder);
        g_has_backup_result = true;
    }

    if (pill_action("##imp_mc",
                    tr("IMPORTAR SAVE / MEMORY CARD PCSX2", "IMPORT SAVE / PCSX2 MEMORY CARD", "IMPORTAR PARTIDA / MEMORY CARD PCSX2"),
                    tr("Importa Memory Cards do PCSX2 (.ps2, .mcd, .mcr) para data/mc0.ps2 ou Save States (.abstate).",
                       "Imports PCSX2 Memory Cards (.ps2, .mcd, .mcr) to data/mc0.ps2 or Save States (.abstate).",
                       "Importa Memory Cards de PCSX2 (.ps2, .mcd, .mcr) a data/mc0.ps2 o Save States (.abstate)."))) {
        std::string picked_file;
        if (browse_import_save_file(picked_file) && !picked_file.empty()) {
            g_last_backup = import_save_file(picked_file);
            g_has_backup_result = true;
            if (g_last_backup.success && g_last_backup.destination_path.find("mc0.ps2") != std::string::npos) {
                g_imported_mc_needs_restart = true;
                update_restart_required_flag(cfg);
            }
        }
    }

    if (pill_action("##imp_dir",
                    tr("IMPORTAR PASTA DE SAVE", "IMPORT SAVE FOLDER", "IMPORTAR CARPETA DE PARTIDA"),
                    tr("Importa uma pasta completa de save (ex.: BESLES-53024...) diretamente para data/mc0/.",
                       "Imports a complete save folder (e.g. BESLES-53024...) directly into data/mc0/.",
                       "Importa una carpeta completa de partida (ej. BESLES-53024...) directamente en data/mc0/."))) {
        std::string picked_dir;
        if (browse_backup_folder(picked_dir) && !picked_dir.empty()) {
            g_last_backup = import_save_folder(picked_dir);
            g_has_backup_result = true;
        }
    }

    section_header(tr("CONFIGURACAO", "CONFIG", "CONFIGURACION"));

    if (pill_action("##restore_def",
                    tr("RESTAURAR PADROES", "RESTORE DEFAULTS", "RESTAURAR VALORES PREDETERMINADOS"),
                    tr("Redefine todas as configuracoes em memoria e em config.ini para os valores originais recomendados.",
                       "Resets all settings in memory and config.ini back to the recommended defaults.",
                       "Restablece todas las configuraciones en memoria y config.ini a los valores recomendados."))) {
        g_show_reset_confirm = true;
        ImGui::OpenPopup("##ConfirmResetPopup");
    }
}

// ============================================================================
// Callbacks Principais do Menu ImGui
// ============================================================================
void recomp_menu_init_callback(PS2Runtime& /*runtime*/, void* /*userData*/) {
    if (!g_imgui_ready) {
        rlImGuiSetup(true);
        apply_blue_recomp_style();
        g_imgui_ready = true;
    }
}

void recomp_menu_draw_callback(PS2Runtime& runtime, void* /*userData*/) {
    if (!g_imgui_ready) {
        recomp_menu_init_callback(runtime, nullptr);
    }

    update_perf_monitor(runtime.eeScheduler().currentVSyncTick());

    // Só escaneia mods em disco enquanto o menu F1 está aberto (evita I/O de disco durante o gameplay)
    if (g_menu_open) {
        const double now_sec = GetTime();
        if (now_sec - g_last_mod_scan_time >= 2.5) {
            g_last_mod_scan_time = now_sec;
            sync_installed_mods_auto(get_active_config());
        }
    }

    const MenuPadNav nav = poll_menu_pad_nav();
    const bool select_start_edge = nav.select_and_start && !g_prev_select_start;
    g_prev_select_start = nav.select_and_start;

    if (IsKeyPressed(KEY_F1) || select_start_edge) {
        set_menu_open(!g_menu_open);
    }

    draw_perf_overlay(get_active_config());

    if (!g_menu_open) {
        g_prev_cancel = nav.cancel;
        g_prev_tab_prev = nav.tab_prev;
        g_prev_tab_next = nav.tab_next;
        g_prev_left = nav.dpad_left || (nav.ls_x < -0.5f);
        g_prev_right = nav.dpad_right || (nav.ls_x > 0.5f);
        return;
    }

    // Detecta bordas de entrada para navegação fina com controle/teclado
    const bool cur_left = nav.dpad_left || (nav.ls_x < -0.55f);
    const bool cur_right = nav.dpad_right || (nav.ls_x > 0.55f);
    g_nav_left_edge = (cur_left && !g_prev_left) || IsKeyPressed(KEY_LEFT);
    g_nav_right_edge = (cur_right && !g_prev_right) || IsKeyPressed(KEY_RIGHT);
    g_prev_left = cur_left;
    g_prev_right = cur_right;

    const bool cancel_edge = nav.cancel && !g_prev_cancel;
    g_prev_cancel = nav.cancel;
    if ((cancel_edge || IsKeyPressed(KEY_ESCAPE)) && g_capturing_action < 0 && !g_show_reset_confirm) {
        set_menu_open(false);
        return;
    }

    // Troca de aba com L1 / R1 no controle
    const bool prev_tab_edge = nav.tab_prev && !g_prev_tab_prev;
    const bool next_tab_edge = nav.tab_next && !g_prev_tab_next;
    g_prev_tab_prev = nav.tab_prev;
    g_prev_tab_next = nav.tab_next;
    if (prev_tab_edge) g_active_tab = (g_active_tab + kTabCount - 1) % kTabCount;
    if (next_tab_edge) g_active_tab = (g_active_tab + 1) % kTabCount;
    g_active_tab = std::clamp(g_active_tab, 0, kTabCount - 1);

    // Backdrop escurecido translúcido cobrindo o jogo
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{6, 10, 16, 150});

    feed_gamepad_to_imgui(nav);
    rlImGuiBegin();

    const float sw = static_cast<float>(GetScreenWidth());
    const float sh = static_cast<float>(GetScreenHeight());
    const float winW = std::clamp(sw * 0.82f, 720.0f, 1280.0f);
    const float winH = std::clamp(sh * 0.78f, 480.0f, 820.0f);

    ImGui::SetNextWindowPos(ImVec2(sw * 0.5f, sh * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Always);

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    bool changed = false;
    RecompConfig& cfg = get_active_config();

    // Verifica se alguma instalação de mod em background acabou de concluir
    {
        ModInstallStatus finished{};
        if (consume_mod_install_finished(finished)) {
            refresh_installed_mods_cache();
            if (finished.success) {
                if (finished.kind == ModKind::HdTextures) {
                    cfg.hd_textures = true;
                    g_user_disabled_hd_tex = false;
                    ps2xReloadHdTextures();
                } else {
                    cfg.hd_cutscenes = true;
                    g_user_disabled_hd_cut = false;
                }
                update_restart_required_flag(cfg);
                changed = true;
            }
        }
    }

    if (ImGui::Begin("##RecompMenuF1", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        const float headerH = 52.0f * g_ui_scale;

        // Fundo da barra superior (Header)
        dl->AddRectFilled(winPos, ImVec2(winPos.x + winSize.x, winPos.y + headerH), kColHeaderBg, 8.0f, ImDrawFlags_RoundCornersTop);
        // Linha divisória horizontal azul abaixo do header
        dl->AddLine(ImVec2(winPos.x, winPos.y + headerH),
                    ImVec2(winPos.x + winSize.x, winPos.y + headerH),
                    kColDividerBlue, 1.5f);

        // Barra de 6 abas alinhadas à esquerda em caixa alta + sublinhado azul 3px
        float tabX = winPos.x + 18.0f;
        for (int i = 0; i < kTabCount; ++i) {
            const char* tName = tab_name_tr(i);
            const ImVec2 ts = ImGui::CalcTextSize(tName);
            const float tabW = ts.x + 28.0f;
            ImGui::SetCursorScreenPos(ImVec2(tabX, winPos.y));
            const std::string tid = "##tab_" + std::to_string(i);
            if (ImGui::InvisibleButton(tid.c_str(), ImVec2(tabW, headerH))) {
                g_active_tab = i;
            }
            const bool isAct = (g_active_tab == i);
            const bool isHov = ImGui::IsItemHovered();
            const ImU32 txtCol = isAct ? kColTextPrimary : (isHov ? kColAccentHover : kColTextSecondary);
            dl->AddText(ImVec2(tabX + (tabW - ts.x) * 0.5f, winPos.y + (headerH - ts.y) * 0.5f),
                        txtCol, tName);
            if (isAct) {
                dl->AddRectFilled(ImVec2(tabX + 2.0f, winPos.y + headerH - 3.0f),
                                  ImVec2(tabX + tabW - 2.0f, winPos.y + headerH),
                                  kColAccentBlue);
            }
            tabX += tabW + 4.0f;
        }

        // Botão de fechar (×) no canto superior direito
        const float closeSize = 34.0f;
        const ImVec2 closePos(winPos.x + winSize.x - closeSize - 12.0f, winPos.y + (headerH - closeSize) * 0.5f);
        ImGui::SetCursorScreenPos(closePos);
        if (ImGui::InvisibleButton("##close_x", ImVec2(closeSize, closeSize))) {
            set_menu_open(false);
        }
        const bool closeHov = ImGui::IsItemHovered();
        const ImU32 xCol = closeHov ? kColAccentHover : kColTextSecondary;
        const float cx = closePos.x + closeSize * 0.5f;
        const float cy = closePos.y + closeSize * 0.5f;
        const float r = 6.5f;
        dl->AddLine(ImVec2(cx - r, cy - r), ImVec2(cx + r, cy + r), xCol, 1.8f);
        dl->AddLine(ImVec2(cx + r, cy - r), ImVec2(cx - r, cy + r), xCol, 1.8f);

        // Corpo em 2 colunas (Esquerda ~48% com scroll | Separador vertical | Direita ~52%)
        const float bodyY = winPos.y + headerH + 2.0f;
        const float bodyH = winSize.y - headerH - 4.0f;
        const float leftW = std::floor(winSize.x * 0.48f);
        const float rightX = winPos.x + leftW + 2.0f;
        const float rightW = winSize.x - leftW - 4.0f;

        // Linha divisória vertical central
        dl->AddLine(ImVec2(winPos.x + leftW, winPos.y + headerH),
                    ImVec2(winPos.x + leftW, winPos.y + winSize.y),
                    kColDividerBlue, 1.2f);

        // Painel Esquerdo (scroll vertical)
        ImGui::SetCursorScreenPos(ImVec2(winPos.x + 14.0f, bodyY + 6.0f));
        ImGui::BeginChild("##LeftPane", ImVec2(leftW - 22.0f, bodyH - 14.0f), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        switch (g_active_tab) {
            case 0: draw_tab_video(cfg, changed); break;
            case 1: draw_tab_audio(cfg, changed); break;
            case 2: draw_tab_input(cfg, changed); break;
            case 3: draw_tab_interface(cfg, changed); break;
            case 4: draw_tab_cheats(); break;
            case 5: draw_tab_tools(cfg, changed); break;
            default: break;
        }
        ImGui::Spacing();
        ImGui::EndChild();

        // Painel Direito (descrição contextual, status, aviso de reinicialização e dicas)
        ImGui::SetCursorScreenPos(ImVec2(rightX + 22.0f, bodyY + 18.0f));
        ImGui::BeginChild("##RightPane", ImVec2(rightW - 40.0f, bodyH - 28.0f), false);

        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColAccentHover));
        ImGui::TextWrapped("%s", g_desc_title.c_str());
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColTextPrimary));
        ImGui::TextWrapped("%s", g_desc_body.c_str());
        ImGui::PopStyleColor();

        if (g_active_tab == 1) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextDisabled("%s: %s",
                                tr("Controle ativo", "Active controller", "Mando activo"),
                                get_active_controller_name().c_str());
            if (g_capturing_action >= 0) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColAccentHover));
                ImGui::TextWrapped(g_capturing_is_pad
                    ? tr("Aguardando BOTAO do controle para '%s'... (pressione ESC para cancelar)",
                         "Waiting for controller BUTTON for '%s'... (press ESC to cancel)",
                         "Esperando BOTON del mando para '%s'... (pulsa ESC para cancelar)")
                    : tr("Aguardando TECLA do teclado para '%s'... (pressione ESC para cancelar)",
                         "Waiting for keyboard KEY for '%s'... (press ESC to cancel)",
                         "Esperando TECLA del teclado para '%s'... (pulsa ESC para cancelar)"),
                    remap_action_label_tr(static_cast<RemapAction>(g_capturing_action)));
                ImGui::PopStyleColor();
            }
        }

        if (g_active_tab == 5) {
            const ModInstallStatus mod_st = get_mod_install_status();
            if (mod_st.running) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColAccentHover));
                ImGui::TextWrapped("%s", mod_st.message.c_str());
                ImGui::PopStyleColor();
                ImGui::Spacing();
                const float frac = (mod_st.files_total > 0)
                    ? static_cast<float>(mod_st.files_copied) / static_cast<float>(mod_st.files_total)
                    : 0.0f;
                char pbuf[64];
                std::snprintf(pbuf, sizeof(pbuf), "%zu / %zu", mod_st.files_copied, mod_st.files_total);
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(kColAccentBlue));
                ImGui::ProgressBar(frac, ImVec2(-1.0f, 18.0f), pbuf);
                ImGui::PopStyleColor();
            } else if (mod_st.has_result && !mod_st.message.empty()) {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                const ImVec4 col = mod_st.success ? ImVec4(0.329f, 0.780f, 1.000f, 1.0f)
                                                  : ImVec4(0.950f, 0.360f, 0.400f, 1.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, col);
                ImGui::TextWrapped("%s", mod_st.message.c_str());
                ImGui::PopStyleColor();
            }
        }

        if (g_active_tab == 5 && g_has_backup_result) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            const ImVec4 col = g_last_backup.success ? ImVec4(0.329f, 0.780f, 1.000f, 1.0f)
                                                     : ImVec4(0.950f, 0.360f, 0.400f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextWrapped("%s", g_last_backup.message.c_str());
            ImGui::PopStyleColor();
        }

        if (g_restart_required) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColAccentHover));
            ImGui::TextWrapped("%s",
                               tr("[AVISO] Esta alteracao sera aplicada apos reiniciar o jogo.",
                                  "[NOTICE] This change will take effect after restarting the game.",
                                  "[AVISO] Este cambio se aplicara despues de reiniciar el juego."));
            ImGui::PopStyleColor();
        }

        if (!g_status_banner.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.76f, 1.0f, 1.0f));
            ImGui::TextWrapped("%s", g_status_banner.c_str());
            ImGui::PopStyleColor();
        }

        // Dicas de navegação no rodapé do painel direito
        const float footerY = std::max(ImGui::GetCursorPosY() + 16.0f, bodyH - 68.0f);
        ImGui::SetCursorPosY(footerY);
        ImGui::Separator();
        ImGui::Spacing();
        const char* nav_hint =
            (cfg.icon_set == ButtonIconSet::PlayStation)
                ? tr("L1/R1: Abas | D-Pad: Navegar | Esq/Dir: Ajustar | X: Confirmar | O: Fechar",
                     "L1/R1: Tabs | D-Pad: Navigate | Left/Right: Adjust | X: Confirm | O: Close",
                     "L1/R1: Pestanas | D-Pad: Navegar | Izq/Der: Ajustar | X: Confirmar | O: Cerrar")
            : (cfg.icon_set == ButtonIconSet::Xbox)
                ? tr("LB/RB: Abas | D-Pad: Navegar | Esq/Dir: Ajustar | A: Confirmar | B: Fechar",
                     "LB/RB: Tabs | D-Pad: Navigate | Left/Right: Adjust | A: Confirm | B: Close",
                     "LB/RB: Pestanas | D-Pad: Navegar | Izq/Der: Ajustar | A: Confirmar | B: Cerrar")
                : tr("Mouse/Setas: Navegar | Esq/Dir: Ajustar | Enter: Confirmar | F1/ESC: Fechar",
                     "Mouse/Arrows: Navigate | Left/Right: Adjust | Enter: Confirm | F1/ESC: Close",
                     "Raton/Flechas: Navegar | Izq/Der: Ajustar | Enter: Confirmar | F1/ESC: Cerrar");
        ImGui::TextDisabled("%s", nav_hint);

        ImGui::EndChild();

        // Modal de confirmação para Restaurar Padrão
        if (ImGui::BeginPopupModal("##ConfirmResetPopup", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kColAccentHover));
            ImGui::TextUnformatted(tr("Confirmar restauracao", "Confirm reset", "Confirmar restablecimiento"));
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::TextUnformatted(tr("Deseja restaurar todas as opcoes para os valores padrao recomendados?",
                                      "Do you want to reset all options to the recommended default values?",
                                      "Desea restablecer todas las opciones a los valores predeterminados recomendados?"));
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            if (ImGui::Button(tr("Sim, restaurar", "Yes, reset", "Si, restablecer"), ImVec2(155, 32))) {
                const int keep_lang = cfg.menu_language;
                cfg = make_default_config();
                cfg.menu_language = keep_lang;
                g_ui_scale = 1.0f;
                g_show_cpu_gpu = true;
                g_cheats = CheatUiState{};
                publish_cheat_snapshot();
                apply_recomp_config_runtime();
                save_recomp_config(cfg);
                update_restart_required_flag(cfg);
                g_status_banner = tr("Valores padrao restaurados e salvos em config.ini.",
                                     "Default settings restored and saved to config.ini.",
                                     "Valores predeterminados restaurados y guardados en config.ini.");
                g_show_reset_confirm = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button(tr("Cancelar", "Cancel", "Cancelar"), ImVec2(120, 32))) {
                g_show_reset_confirm = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (changed) {
            apply_recomp_config_runtime();
            save_recomp_config(cfg);
            g_status_banner = tr("Alteracoes salvas em config.ini.",
                                 "Changes saved to config.ini.",
                                 "Cambios guardados en config.ini.");
        }
    }
    ImGui::End();

    rlImGuiEnd();
}

void recomp_menu_shutdown_callback(PS2Runtime& /*runtime*/, void* /*userData*/) {
    set_menu_open(false);
    shutdown_mod_installer();
    shutdown_perf_monitor();
    if (g_imgui_ready) {
        rlImGuiShutdown();
        g_imgui_ready = false;
    }
}

} // namespace

void apply_recomp_config_runtime() {
    const RecompConfig& cfg = get_active_config();
    apply_display_mode_and_monitor(cfg);
    ps2xSetVideoOptions(static_cast<int>(cfg.aspect_ratio),
                        cfg.brightness,
                        cfg.gamma,
                        cfg.vsync,
                        cfg.fps_limit,
                        true /* oculta contador antigo pois perf_monitor assume */);
    ps2xSetGraphicsOptions(cfg.internal_scale,
                           static_cast<int>(cfg.texture_filter),
                           cfg.anisotropic_level,
                           cfg.hd_textures);
    ps2xSetPostBloom(cfg.bloom_enabled, cfg.bloom_intensity);
    g_game_hud_scale_atomic.store(std::clamp(cfg.game_hud_scale, 0.50f, 1.25f), std::memory_order_release);
    ps2xSetHdCutscenes(cfg.hd_cutscenes);
    ps2xSetAudioVolumes(cfg.master_volume,
                        cfg.music_volume,
                        cfg.sfx_volume,
                        cfg.sfx_volume);

    auto short_key = [](int k) -> std::string {
        if (k >= 65 && k <= 90) return std::string(1, static_cast<char>(k));
        if (k >= 48 && k <= 57) return std::string(1, static_cast<char>(k));
        switch (k) {
            case 32:  return "SPC";
            case 257: return "ENT";
            case 258: return "TAB";
            case 259: return "BSP";
            case 262: return "RT";
            case 263: return "LT";
            case 264: return "DN";
            case 265: return "UP";
            case 340: case 344: return "SHF";
            case 341: case 345: return "CTL";
            case 342: case 346: return "ALT";
            default:  return "K";
        }
    };
    const int icon_mode = static_cast<int>(cfg.icon_set);
    const std::string s_tri   = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Transform)]);
    const std::string s_sq    = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Attack)]);
    const std::string s_cir   = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Guard)]);
    const std::string s_cross = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Jump)]);
    const std::string s_start = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Start)]);
    const std::string s_sel   = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::Select)]);
    const std::string s_l1    = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::SpecialL1)]);
    const std::string s_r1    = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::SpecialR1)]);
    const std::string s_r2    = short_key(cfg.key_bindings[static_cast<size_t>(RemapAction::R2)]);
    ps2xSetKeyboardIcons(icon_mode,
                         s_tri.c_str(), s_sq.c_str(), s_cir.c_str(), s_cross.c_str(),
                         s_start.c_str(), s_sel.c_str(), s_l1.c_str(), s_r1.c_str(), s_r2.c_str());
}

void install_recomp_menu_f1(PS2Runtime& runtime) {
    RecompConfig cfg = load_recomp_config("config.ini");
    set_active_config(cfg);
    g_initial_hd_textures = cfg.hd_textures;
    g_initial_hd_cutscenes = cfg.hd_cutscenes;
    g_imported_mc_needs_restart = false;
    g_restart_required = false;
    g_applied_monitor = -1;
    g_applied_width = -1;
    g_applied_height = -1;
    reset_default_description();
    refresh_installed_mods_cache();
    publish_cheat_snapshot();

    init_perf_monitor();
    apply_recomp_config_runtime();
    runtime.setDebugUiCallbacks(&recomp_menu_init_callback, &recomp_menu_draw_callback, &recomp_menu_shutdown_callback, nullptr);
}

bool is_recomp_menu_open() {
    return g_menu_open;
}

CheatSnapshot get_cheat_snapshot() {
    std::lock_guard<std::mutex> lock(g_cheat_mutex);
    return g_cheat_snapshot;
}

float get_game_hud_scale() {
    return g_game_hud_scale_atomic.load(std::memory_order_acquire);
}

} // namespace ab_runtime
