#pragma once

class PS2Runtime;

namespace ab_runtime {

/// Snapshot thread-safe dos cheats ativos no Menu F1.
struct CheatSnapshot {
    bool infinite_health = false;
    bool infinite_spirit = false;
    bool one_hit_kill = false;
    bool invincibility = false;
    bool all_beasts = false;
    bool max_beast_stats = false;
    float speed_multiplier = 1.0f;
};

/// Inicializa o Menu de Opções Recomp (F1 / Select+Start), aplica o config.ini atual
/// e registra os callbacks de desenho/encerramento no PS2Runtime.
void install_recomp_menu_f1(PS2Runtime& runtime);

/// Aplica imediatamente todas as opções suportadas em tempo real do RecompConfig ativo.
void apply_recomp_config_runtime();

/// Retorna true se o Menu F1 estiver atualmente aberto.
bool is_recomp_menu_open();

/// Retorna um snapshot thread-safe do estado atual dos cheats para os hooks da EE.
CheatSnapshot get_cheat_snapshot();

/// Retorna a escala configurada para a HUD in-game (0.50 .. 1.25).
float get_game_hud_scale();

} // namespace ab_runtime
