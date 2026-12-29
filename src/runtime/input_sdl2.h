#pragma once

#include <SDL.h>
#include <cstdint>
#include <string>

namespace ab_runtime {

/**
 * Estado completo de um controle DualShock 2 (PS2).
 *
 * Convenção nativa da libpad do PlayStation 2:
 * - buttons usa lógica invertida: bit 0 = pressionado, bit 1 = solto (padrão 0xFFFF).
 * - eixos analógicos variam de 0 a 255, com centro em 128.
 */
struct PS2PadState {
    uint16_t buttons = 0xFFFF;  ///< Máscara de 16 botões (bit 0 = pressionado, 1 = solto)
    uint8_t lx = 128;           ///< Analógico esquerdo X (0..255, centro 128)
    uint8_t ly = 128;           ///< Analógico esquerdo Y (0..255, centro 128)
    uint8_t rx = 128;           ///< Analógico direito X  (0..255, centro 128)
    uint8_t ry = 128;           ///< Analógico direito Y  (0..255, centro 128)
};

/**
 * Índices dos bits de botão no padrão DualShock 2.
 */
enum class PS2ButtonBit : uint8_t {
    Select   = 0,
    L3       = 1,
    R3       = 2,
    Start    = 3,
    DpadUp   = 4,
    DpadRight= 5,
    DpadDown = 6,
    DpadLeft = 7,
    L2       = 8,
    R2       = 9,
    L1       = 10,
    R1       = 11,
    Triangle = 12,
    Circle   = 13,
    Cross    = 14,
    Square   = 15
};

/// Limiar de ativação dos gatilhos analógicos L2/R2 para registro digital no DualShock 2.
constexpr int16_t kTriggerPressThreshold = 8000;

/// Zona morta padrão para os sticks analógicos (em unidades SDL int16_t).
constexpr int16_t kAnalogDeadzone = 2400;

/// Tamanho do buffer padrão retornado por scePadRead (libpad do PS2).
constexpr size_t kPS2PadBufferSize = 32;

/**
 * Inicializa os subsistemas SDL2 de GameController e Haptic (DualSense, DS4, Xbox).
 * Retorna true em caso de sucesso.
 */
bool init_sdl2_input();

/**
 * Encerra o controle ativo, haptic e recursos de input.
 */
void shutdown_sdl2_input();

/**
 * Processa eventos de conexão/desconexão (hot-plug) de controles SDL2.
 */
void handle_sdl2_input_event(const SDL_Event& event);

/**
 * Atualiza o estado interno PS2PadState lendo o SDL_GameController conectado.
 */
void poll_sdl2_input();

/**
 * Retorna uma cópia constante do estado atual do controle DualShock 2 (Porta 0).
 */
const PS2PadState& get_ps2_pad_state();

/**
 * Retorna o nome do controle conectado atualmente (ou "Nenhum controle conectado").
 */
std::string get_active_controller_name();

/**
 * Retorna true se houver um controle físico conectado.
 */
bool has_connected_controller();

/**
 * Dispara vibração (rumble) no controle conectado, se suportado.
 * @param low_freq_motor  Intensidade do motor de baixa frequência (0.0 a 1.0)
 * @param high_freq_motor Intensidade do motor de alta frequência (0.0 a 1.0)
 * @param duration_ms     Duração em milissegundos
 */
void set_controller_rumble(float low_freq_motor, float high_freq_motor, uint32_t duration_ms);

/**
 * Escreve o estado atual do controle DualShock 2 diretamente na memória RAM do PS2,
 * no formato esperado pelos stubs de scePadRead / libpad (32 bytes).
 *
 * Layout gravado em ps2_ram_ptr:
 *   [0]     = 0x00 (status OK)
 *   [1]     = 0x73 (modo DualShock 2 analógico)
 *   [2]     = buttons & 0xFF        (Select..DpadLeft)
 *   [3]     = (buttons >> 8) & 0xFF (L2..Square)
 *   [4]     = rx
 *   [5]     = ry
 *   [6]     = lx
 *   [7]     = ly
 *   [8..19] = níveis de pressão (0x00 ou 0xFF)
 *   [20..31]= reservado (0x00)
 */
void apply_ps2_pad_to_memory(uint8_t* ps2_ram_ptr);

/**
 * Sobrecarga que permite gravar um PS2PadState arbitrário na RAM do PS2.
 */
void apply_ps2_pad_to_memory(uint8_t* ps2_ram_ptr, const PS2PadState& state);

/// Estado cru de navegação de menu pelo controle (independente de remapeamento).
struct MenuPadNav {
    bool select_and_start = false;
    bool dpad_up = false;
    bool dpad_down = false;
    bool dpad_left = false;
    bool dpad_right = false;
    bool confirm = false;   // A / Cross
    bool cancel = false;    // B / Circle
    bool tab_prev = false;  // L1 / LB
    bool tab_next = false;  // R1 / RB
    float ls_x = 0.0f;
    float ls_y = 0.0f;
};

/// Lê estado de navegação do menu diretamente do controle SDL2 conectado.
MenuPadNav poll_menu_pad_nav();

/// Retorna o botão SDL pressionado no momento (-2=L2, -3=R2, >=0=SDL_GameControllerButton, -1=nenhum).
int poll_any_pressed_pad_button();

/// Bloqueia/desbloqueia o envio de inputs para o jogo (usado quando o Menu F1 está aberto).
void set_game_input_blocked(bool blocked);
bool is_game_input_blocked();

/// Nomes amigáveis de botões de controle e teclas conforme o conjunto de ícones escolhido.
std::string pad_binding_name(int binding, int icon_set);
std::string key_binding_name(int rl_key);

} // namespace ab_runtime
