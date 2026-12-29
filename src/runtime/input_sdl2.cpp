#include "input_sdl2.h"
#include "config_manager.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <mutex>

namespace ab_runtime {

namespace {

SDL_GameController* g_controller = nullptr;
SDL_Haptic* g_haptic = nullptr;
SDL_JoystickID g_instance_id = -1;
PS2PadState g_pad_state{};
std::mutex g_pad_mutex;
bool g_initialized = false;
std::atomic<bool> g_game_input_blocked{false};

/**
 * Aplica zona morta radial a um par de eixos analógicos SDL (-32768..32767)
 * e converte para [0..255] com centro 128, aplicando opcionalmente sensibilidade e inversão.
 */
void sdl_stick_to_ps2(int16_t raw_x, int16_t raw_y,
                      float deadzone, float sensitivity,
                      bool invert_x, bool invert_y,
                      uint8_t& out_x, uint8_t& out_y) {
    float nx = static_cast<float>(raw_x) / 32767.0f;
    float ny = static_cast<float>(raw_y) / 32767.0f;
    const float mag = std::sqrt(nx * nx + ny * ny);
    const float dz = std::clamp(deadzone, 0.0f, 0.45f);
    if (mag <= dz || mag < 1e-5f) {
        out_x = 128;
        out_y = 128;
        return;
    }
    const float scaled_mag = std::min(1.0f, ((mag - dz) / (1.0f - dz)) * sensitivity);
    nx = (nx / mag) * scaled_mag;
    ny = (ny / mag) * scaled_mag;
    if (invert_x) nx = -nx;
    if (invert_y) ny = -ny;
    out_x = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + nx * 127.0f)), 0, 255));
    out_y = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(128.0f + ny * 127.0f)), 0, 255));
}

/**
 * Define (zera o bit) um botão pressionado na máscara invertida do DualShock 2.
 */
inline void press_button(uint16_t& buttons, PS2ButtonBit bit) {
    buttons &= static_cast<uint16_t>(~(1u << static_cast<uint8_t>(bit)));
}

void close_active_controller() {
    if (g_haptic != nullptr) {
        SDL_HapticClose(g_haptic);
        g_haptic = nullptr;
    }
    if (g_controller != nullptr) {
        SDL_GameControllerClose(g_controller);
        g_controller = nullptr;
    }
    g_instance_id = -1;
    {
        std::lock_guard<std::mutex> lk(g_pad_mutex);
        g_pad_state = PS2PadState{};
    }
}

bool open_controller_by_index(int device_index) {
    if (!SDL_IsGameController(device_index)) {
        return false;
    }

    SDL_GameController* ctrl = SDL_GameControllerOpen(device_index);
    if (ctrl == nullptr) {
        std::cerr << "[INPUT] Falha ao abrir controle #" << device_index
                  << ": " << SDL_GetError() << "\n";
        return false;
    }

    close_active_controller();
    g_controller = ctrl;

    SDL_Joystick* joy = SDL_GameControllerGetJoystick(g_controller);
    if (joy != nullptr) {
        g_instance_id = SDL_JoystickInstanceID(joy);
        if (SDL_JoystickIsHaptic(joy) == SDL_TRUE) {
            g_haptic = SDL_HapticOpenFromJoystick(joy);
            if (g_haptic != nullptr && SDL_HapticRumbleInit(g_haptic) != 0) {
                SDL_HapticClose(g_haptic);
                g_haptic = nullptr;
            }
        }
    }

    const char* name = SDL_GameControllerName(g_controller);
    std::cout << "[INPUT] Controle conectado: "
              << (name != nullptr ? name : "Desconhecido")
              << " (instance_id=" << g_instance_id << ")\n";
    return true;
}

void scan_first_available_controller() {
    const int num_joysticks = SDL_NumJoysticks();
    for (int i = 0; i < num_joysticks; ++i) {
        if (open_controller_by_index(i)) {
            return;
        }
    }
}

} // namespace

bool init_sdl2_input() {
    if (g_initialized) {
        return true;
    }

    // Habilita detecção aprimorada de controles Bluetooth/USB (DualSense, DS4, Xbox)
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC) != 0) {
        std::cerr << "[INPUT] Erro ao inicializar SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC: "
                  << SDL_GetError() << "\n";
        return false;
    }

    SDL_GameControllerEventState(SDL_ENABLE);
    g_pad_state = PS2PadState{};
    g_initialized = true;

    scan_first_available_controller();
    if (g_controller == nullptr) {
        std::cout << "[INPUT] Subsistema SDL2 pronto (aguardando conexão de controle DualSense/DS4/Xbox).\n";
    }
    return true;
}

void shutdown_sdl2_input() {
    if (!g_initialized) {
        return;
    }
    close_active_controller();
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC);
    g_initialized = false;
}

void handle_sdl2_input_event(const SDL_Event& event) {
    if (!g_initialized) {
        return;
    }

    switch (event.type) {
        case SDL_CONTROLLERDEVICEADDED:
            if (g_controller == nullptr) {
                open_controller_by_index(event.cdevice.which);
            }
            break;

        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_controller != nullptr && event.cdevice.which == g_instance_id) {
                std::cout << "[INPUT] Controle desconectado (instance_id="
                          << g_instance_id << ").\n";
                close_active_controller();
                scan_first_available_controller();
            }
            break;

        default:
            break;
    }
}

void poll_sdl2_input() {
    // Reseta para estado neutro (todos os botões soltos = 0xFFFF, eixos no centro = 128)
    PS2PadState next{};

    if (!g_initialized || g_controller == nullptr) {
        g_pad_state = next;
        return;
    }

    SDL_GameControllerUpdate();

    const RecompConfig& cfg = get_active_config();
    const int16_t trig_left = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    const int16_t trig_right = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);

    auto is_binding_pressed = [&](int binding) -> bool {
        if (binding == -2) return trig_left > kTriggerPressThreshold;
        if (binding == -3) return trig_right > kTriggerPressThreshold;
        if (binding >= 0 && binding < SDL_CONTROLLER_BUTTON_MAX) {
            return SDL_GameControllerGetButton(g_controller, static_cast<SDL_GameControllerButton>(binding)) != 0;
        }
        return false;
    };

    auto is_pressed = [](SDL_GameControllerButton btn) -> bool {
        return SDL_GameControllerGetButton(g_controller, btn) != 0;
    };

    // Sticks clicáveis e D-Pad
    if (is_pressed(SDL_CONTROLLER_BUTTON_LEFTSTICK))  press_button(next.buttons, PS2ButtonBit::L3);
    if (is_pressed(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) press_button(next.buttons, PS2ButtonBit::R3);
    if (is_pressed(SDL_CONTROLLER_BUTTON_DPAD_UP))    press_button(next.buttons, PS2ButtonBit::DpadUp);
    if (is_pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) press_button(next.buttons, PS2ButtonBit::DpadRight);
    if (is_pressed(SDL_CONTROLLER_BUTTON_DPAD_DOWN))  press_button(next.buttons, PS2ButtonBit::DpadDown);
    if (is_pressed(SDL_CONTROLLER_BUTTON_DPAD_LEFT))  press_button(next.buttons, PS2ButtonBit::DpadLeft);

    // Ações remapeáveis
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Attack)]))    press_button(next.buttons, PS2ButtonBit::Square);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Jump)]))      press_button(next.buttons, PS2ButtonBit::Cross);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Transform)])) press_button(next.buttons, PS2ButtonBit::Triangle);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Guard)]))     press_button(next.buttons, PS2ButtonBit::Circle);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::SpecialL1)])) press_button(next.buttons, PS2ButtonBit::L1);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::SpecialR1)])) press_button(next.buttons, PS2ButtonBit::R1);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::L2)]))        press_button(next.buttons, PS2ButtonBit::L2);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::R2)]))        press_button(next.buttons, PS2ButtonBit::R2);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Start)]))     press_button(next.buttons, PS2ButtonBit::Start);
    if (is_binding_pressed(cfg.pad_bindings[static_cast<size_t>(RemapAction::Select)]))    press_button(next.buttons, PS2ButtonBit::Select);

    // Eixos analógicos com zona morta radial, sensibilidade e inversão da câmera
    sdl_stick_to_ps2(SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX),
                     SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY),
                     cfg.deadzone, 1.0f, false, false, next.lx, next.ly);
    // Altered Beast PS2 usa câmera X invertida por padrão no hardware original (eixo Y já é normal);
    // invertemos apenas o eixo X padrão do controle para comportamento moderno normal,
    // mantendo as opções "Inverter Câmera X / Y" do Menu F1 funcionais.
    sdl_stick_to_ps2(SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTX),
                     SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTY),
                     cfg.deadzone, cfg.camera_sensitivity,
                     !cfg.invert_camera_x, cfg.invert_camera_y,
                     next.rx, next.ry);

    {
        std::lock_guard<std::mutex> lk(g_pad_mutex);
        g_pad_state = next;
    }
}

const PS2PadState& get_ps2_pad_state() {
    static thread_local PS2PadState tls_copy{};
    std::lock_guard<std::mutex> lk(g_pad_mutex);
    tls_copy = g_pad_state;
    return tls_copy;
}

std::string get_active_controller_name() {
    if (g_controller == nullptr) {
        return "Nenhum controle conectado";
    }
    const char* name = SDL_GameControllerName(g_controller);
    return name != nullptr ? std::string(name) : std::string("Controle SDL2");
}

bool has_connected_controller() {
    return g_controller != nullptr;
}

void set_controller_rumble(float low_freq_motor, float high_freq_motor, uint32_t duration_ms) {
    if (!g_initialized || g_controller == nullptr) {
        return;
    }

    const float lo = std::clamp(low_freq_motor, 0.0f, 1.0f);
    const float hi = std::clamp(high_freq_motor, 0.0f, 1.0f);

    const uint16_t lo_u16 = static_cast<uint16_t>(lo * 65535.0f);
    const uint16_t hi_u16 = static_cast<uint16_t>(hi * 65535.0f);

    // Tenta primeiro a API moderna de rumble do SDL_GameController (funciona bem no DualSense/Xbox)
    if (SDL_GameControllerRumble(g_controller, lo_u16, hi_u16, duration_ms) == 0) {
        return;
    }

    // Fallback via SDL_Haptic tradicional
    if (g_haptic != nullptr) {
        const float strength = std::max(lo, hi);
        SDL_HapticRumblePlay(g_haptic, strength, duration_ms);
    }
}

void apply_ps2_pad_to_memory(uint8_t* ps2_ram_ptr, const PS2PadState& state) {
    if (ps2_ram_ptr == nullptr) {
        return;
    }

    std::memset(ps2_ram_ptr, 0, kPS2PadBufferSize);

    // Cabeçalho padrão do buffer retornado por scePadRead (libpad)
    ps2_ram_ptr[0] = 0x00; // ok == 0 significa leitura bem-sucedida
    ps2_ram_ptr[1] = 0x73; // Modo DualShock 2 analógico (ID 0x7, 3 halfwords)

    // Máscara de 16 botões (little-endian, lógica invertida: 0 = pressionado)
    ps2_ram_ptr[2] = static_cast<uint8_t>(state.buttons & 0x00FFu);
    ps2_ram_ptr[3] = static_cast<uint8_t>((state.buttons >> 8) & 0x00FFu);

    // Ordem nativa na estrutura padButtonStatus do PS2: rjoy_h, rjoy_v, ljoy_h, ljoy_v
    ps2_ram_ptr[4] = state.rx;
    ps2_ram_ptr[5] = state.ry;
    ps2_ram_ptr[6] = state.lx;
    ps2_ram_ptr[7] = state.ly;

    // Bytes de sensibilidade à pressão do DualShock 2 (8..19) derivados dos bits digitais
    auto pressure_for = [&](PS2ButtonBit bit) -> uint8_t {
        const bool pressed = (state.buttons & (1u << static_cast<uint8_t>(bit))) == 0;
        return pressed ? 0xFFu : 0x00u;
    };

    ps2_ram_ptr[8]  = pressure_for(PS2ButtonBit::DpadRight);
    ps2_ram_ptr[9]  = pressure_for(PS2ButtonBit::DpadLeft);
    ps2_ram_ptr[10] = pressure_for(PS2ButtonBit::DpadUp);
    ps2_ram_ptr[11] = pressure_for(PS2ButtonBit::DpadDown);
    ps2_ram_ptr[12] = pressure_for(PS2ButtonBit::Triangle);
    ps2_ram_ptr[13] = pressure_for(PS2ButtonBit::Circle);
    ps2_ram_ptr[14] = pressure_for(PS2ButtonBit::Cross);
    ps2_ram_ptr[15] = pressure_for(PS2ButtonBit::Square);
    ps2_ram_ptr[16] = pressure_for(PS2ButtonBit::L1);
    ps2_ram_ptr[17] = pressure_for(PS2ButtonBit::R1);
    ps2_ram_ptr[18] = pressure_for(PS2ButtonBit::L2);
    ps2_ram_ptr[19] = pressure_for(PS2ButtonBit::R2);
}

void apply_ps2_pad_to_memory(uint8_t* ps2_ram_ptr) {
    apply_ps2_pad_to_memory(ps2_ram_ptr, g_pad_state);
}

MenuPadNav poll_menu_pad_nav() {
    MenuPadNav nav{};
    if (!g_initialized || g_controller == nullptr) {
        return nav;
    }
    SDL_Event ev{};
    while (SDL_PollEvent(&ev) != 0) {
        handle_sdl2_input_event(ev);
    }
    if (g_controller == nullptr) return nav;
    SDL_GameControllerUpdate();

    auto btn = [](SDL_GameControllerButton b) {
        return SDL_GameControllerGetButton(g_controller, b) != 0;
    };
    nav.select_and_start = btn(SDL_CONTROLLER_BUTTON_BACK) && btn(SDL_CONTROLLER_BUTTON_START);
    nav.dpad_up    = btn(SDL_CONTROLLER_BUTTON_DPAD_UP);
    nav.dpad_down  = btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN);
    nav.dpad_left  = btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    nav.dpad_right = btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    nav.confirm    = btn(SDL_CONTROLLER_BUTTON_A);
    nav.cancel     = btn(SDL_CONTROLLER_BUTTON_B);
    nav.tab_prev   = btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    nav.tab_next   = btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    nav.ls_x       = static_cast<float>(SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX)) / 32767.0f;
    nav.ls_y       = static_cast<float>(SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY)) / 32767.0f;
    // Atualiza o snapshot de gameplay na própria Main Thread (evita data race de SDL2 na GameThread)
    poll_sdl2_input();
    return nav;
}

int poll_any_pressed_pad_button() {
    if (!g_initialized || g_controller == nullptr) return -1;
    SDL_GameControllerUpdate();
    if (SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > kTriggerPressThreshold) return -2;
    if (SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > kTriggerPressThreshold) return -3;
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b) {
        if (SDL_GameControllerGetButton(g_controller, static_cast<SDL_GameControllerButton>(b)) != 0) {
            return b;
        }
    }
    return -1;
}

void set_game_input_blocked(bool blocked) {
    g_game_input_blocked.store(blocked, std::memory_order_release);
}

bool is_game_input_blocked() {
    return g_game_input_blocked.load(std::memory_order_acquire);
}

std::string pad_binding_name(int binding, int icon_set) {
    const bool ps = (icon_set == static_cast<int>(ButtonIconSet::PlayStation));
    if (binding == -2) return ps ? "L2" : "LT";
    if (binding == -3) return ps ? "R2" : "RT";
    switch (binding) {
        case SDL_CONTROLLER_BUTTON_A:             return ps ? "Cruz (X)" : "A";
        case SDL_CONTROLLER_BUTTON_B:             return ps ? "Circulo (O)" : "B";
        case SDL_CONTROLLER_BUTTON_X:             return ps ? "Quadrado" : "X";
        case SDL_CONTROLLER_BUTTON_Y:             return ps ? "Triangulo" : "Y";
        case SDL_CONTROLLER_BUTTON_BACK:          return ps ? "Select / Share" : "View / Back";
        case SDL_CONTROLLER_BUTTON_START:         return ps ? "Start / Options" : "Menu / Start";
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return ps ? "L1" : "LB";
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return ps ? "R1" : "RB";
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return ps ? "L3" : "LS";
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return ps ? "R3" : "RS";
        case SDL_CONTROLLER_BUTTON_DPAD_UP:       return "D-Pad Cima";
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return "D-Pad Baixo";
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return "D-Pad Esq";
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return "D-Pad Dir";
        default: return "Btn " + std::to_string(binding);
    }
}

std::string key_binding_name(int rl_key) {
    if (rl_key >= 65 && rl_key <= 90) return std::string(1, static_cast<char>(rl_key));
    if (rl_key >= 48 && rl_key <= 57) return std::string(1, static_cast<char>(rl_key));
    switch (rl_key) {
        case 32:  return "Espaco";
        case 257: return "Enter";
        case 258: return "Tab";
        case 259: return "Backspace";
        case 262: return "Seta Dir";
        case 263: return "Seta Esq";
        case 264: return "Seta Baixo";
        case 265: return "Seta Cima";
        case 340: return "Shift Esq";
        case 341: return "Ctrl Esq";
        case 342: return "Alt Esq";
        case 344: return "Shift Dir";
        case 345: return "Ctrl Dir";
        default:  return "Key#" + std::to_string(rl_key);
    }
}

} // namespace ab_runtime
