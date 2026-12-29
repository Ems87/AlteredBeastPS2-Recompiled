#include "ps2_bridge.h"

#include "config_manager.h"
#include "input_sdl2.h"
#include "recomp_menu_f1.h"
#include "vfs_mods.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <cstdlib>
#include <cstdio>

#if defined(ALTERED_BEAST_HAS_GENERATED_CODE) && ALTERED_BEAST_HAS_GENERATED_CODE

#include "ps2_runtime.h"
#include "ps2_stubs.h"
#include "ps2_recompiled_functions.h"
#include "raylib.h"
#if defined(ALTERED_BEAST_HAS_CTORS) && ALTERED_BEAST_HAS_CTORS
#include "ab_ctors_register.h"
#endif
#if defined(ALTERED_BEAST_HAS_EXTRA_VTABLES) && ALTERED_BEAST_HAS_EXTRA_VTABLES
#include "ab_extra_register.h"
#endif

extern void ps2xNotifySfdFile(const char* path);

namespace ab_runtime {

namespace {

// Endereços verificados no ELF SLES_530.24 (Altered Beast Europe)
constexpr uint32_t kAddrEntryStart       = 0x00140008u;
constexpr uint32_t kAddrSceOpen          = 0x001475E8u;
constexpr uint32_t kAddrScePadRead       = 0x0014EDF8u;
constexpr uint32_t kAddrScePadSetActDir  = 0x0014F488u;
constexpr uint32_t kAddrCriSetErrFunc    = 0x004013F8u;
constexpr uint32_t kAddrOptRet1          = 0x001D61E0u;

// Endereços verificados de gameplay/cheats em SLES_530.24
constexpr uint32_t kAddrCheatActorAddHp  = 0x00158B90u; // Actor::AddHP (inimigos e entidades)
constexpr uint32_t kAddrCheatAddHp       = 0x0015C2E0u; // Player::AddHP
constexpr uint32_t kAddrCheatAddSpirit   = 0x0015C330u; // Player::AddSpirit
constexpr uint32_t kAddrCheatPlayerUpd   = 0x0015F300u; // Player::Update
constexpr uint32_t kAddrGlobalGodFlag    = 0x01BB4AD0u;
constexpr uint32_t kAddrGlobalSavePtr    = 0x005EBB38u;
constexpr uint32_t kAddrGlobalGameMgrPtr = 0x005EBB9Cu; // gp - 0x3954 (GameManager*)
constexpr uint32_t kAddrGlobalPalFlag    = 0x005EBAF0u; // gp - 0x3A00 (PAL 50Hz 512px flag)
constexpr uint32_t kAddrHudDraw          = 0x00393D60u; // HUD::Draw (a0 = player HUD object*)
constexpr uint32_t kAddrBeastSelDraw     = 0x0039A6B0u; // GameUIBeastSelectScreen::Draw (a0 = beastSel*)
constexpr uint32_t kAddrSpriteRender     = 0x00384450u; // Sprite2D::Render (a0 = sprData*)
constexpr uint32_t kHudScratchBase       = 0x000E8000u; // 64 slots x 128B em RAM livre (< 0x140000)
constexpr int      kBeastSlotCount       = 8;           // 0x37C..0x398 (inclui Weretiger e U.W.H.)

inline uint8_t* guest_ram_ptr(uint8_t* rdram, uint32_t vaddr) {
    if (rdram == nullptr || vaddr == 0u) {
        return nullptr;
    }
    const uint32_t phys = vaddr & PS2_RAM_MASK;
    return (phys < PS2_RAM_SIZE) ? (rdram + phys) : nullptr;
}

inline bool is_valid_rdram_range(uint32_t vaddr, uint32_t size) {
    if (vaddr == 0u) return false;
    const uint32_t phys = vaddr & PS2_RAM_MASK;
    return (phys >= 0x00100000u) && (phys + size <= PS2_RAM_SIZE);
}

inline int32_t read_guest_i32(uint8_t* rdram, uint32_t vaddr) {
    int32_t val = 0;
    if (uint8_t* p = guest_ram_ptr(rdram, vaddr)) {
        std::memcpy(&val, p, sizeof(val));
    }
    return val;
}

inline void write_guest_i32(uint8_t* rdram, uint32_t vaddr, int32_t val) {
    if (uint8_t* p = guest_ram_ptr(rdram, vaddr)) {
        std::memcpy(p, &val, sizeof(val));
    }
}

inline uint32_t read_guest_u32(uint8_t* rdram, uint32_t vaddr) {
    uint32_t val = 0;
    if (uint8_t* p = guest_ram_ptr(rdram, vaddr)) {
        std::memcpy(&val, p, sizeof(val));
    }
    return val;
}

inline float read_guest_f32(uint8_t* rdram, uint32_t vaddr) {
    float val = 0.0f;
    if (uint8_t* p = guest_ram_ptr(rdram, vaddr)) {
        std::memcpy(&val, p, sizeof(val));
    }
    return val;
}

inline void write_guest_f32(uint8_t* rdram, uint32_t vaddr, float val) {
    if (uint8_t* p = guest_ram_ptr(rdram, vaddr)) {
        std::memcpy(p, &val, sizeof(val));
    }
}

uint32_t g_live_player_ptr = 0u;

// Backups para desfazer cada cheat perfeitamente quando desativado
bool g_beasts_applied = false;
uint32_t g_beasts_backup_ptr = 0u;
int32_t g_orig_beasts[kBeastSlotCount] = {};

bool g_max_stats_applied = false;
int32_t g_orig_max_hp = 0;
int32_t g_orig_max_spirit = 0;
int32_t g_orig_special_stats = 0;

bool g_inf_spirit_applied = false;
int32_t g_orig_special_spirit = 0;

uint32_t g_speed_prev_player = 0u;
float g_speed_prev_x = 0.0f;
float g_speed_prev_z = 0.0f;
bool g_speed_has_prev = false;

// Estado de teleporte (warp) solicitado pelo Console F2
std::atomic<int> g_dev_pending_warp{-1};
int g_warp_phase2_stage = -1;
int g_warp_phase2_delay = 0;

int target_state_for_stage(int stage_id) {
    if (stage_id >= 18 && stage_id <= 25) return 4; // Elevator of Doom
    if (stage_id >= 26 && stage_id <= 38) return 3; // Boss Time Attack
    return 2;                                        // Story Mode (0..17)
}

void process_dev_warp(uint8_t* rdram) {
    const uint32_t mgr = read_guest_u32(rdram, kAddrGlobalGameMgrPtr);
    if (!is_valid_rdram_range(mgr, 0x60u)) return;

    if (g_warp_phase2_stage >= 0) {
        if (g_warp_phase2_delay > 0) {
            --g_warp_phase2_delay;
            return;
        }
        const int st = g_warp_phase2_stage;
        g_warp_phase2_stage = -1;
        const int cur_state = read_guest_i32(rdram, mgr + 0x08u);
        const int tgt_state = target_state_for_stage(st);
        write_guest_i32(rdram, mgr + 0x1Cu, st);
        write_guest_i32(rdram, mgr + 0x30u, st); // next_stage (lido em 0x19d140)
        write_guest_i32(rdram, mgr + 0x34u, st); // spawn padrao da propria area
        write_guest_i32(rdram, mgr + 0x0Cu, cur_state);
        write_guest_i32(rdram, mgr + 0x08u, tgt_state);
        std::cout << "[WARP] Fase " << st << " carregada (estado " << tgt_state << ")\n";
        return;
    }

    const int req = g_dev_pending_warp.exchange(-1, std::memory_order_acq_rel);
    if (req < 0 || req > 38) return;

    const int cur_state = read_guest_i32(rdram, mgr + 0x08u);
    const int tgt_state = target_state_for_stage(req);
    write_guest_i32(rdram, mgr + 0x1Cu, req);
    write_guest_i32(rdram, mgr + 0x30u, req); // next_stage (copiado para 0x1C em 0x19d140..0x19d148)
    write_guest_i32(rdram, mgr + 0x34u, req); // spawn padrao da propria area

    if (tgt_state == 2 && cur_state == 2) {
        // Flag nativa mgr+0x2C=1 (verificada em 0x19D300): dispara unload limpo (estado 7 -> 2)
        // e recarrega a nova area req com spawn padrao.
        write_guest_i32(rdram, mgr + 0x2Cu, 1);
        std::cout << "[WARP] Flag nativa mgr+0x2C=1 disparada para area " << req << "\n";
    } else if (cur_state == tgt_state) {
        write_guest_i32(rdram, mgr + 0x0Cu, cur_state);
        write_guest_i32(rdram, mgr + 0x08u, 1);
        g_warp_phase2_stage = req;
        g_warp_phase2_delay = 2;
        std::cout << "[WARP] Recarregando modo " << tgt_state << " para area " << req << "...\n";
    } else {
        write_guest_i32(rdram, mgr + 0x0Cu, cur_state);
        write_guest_i32(rdram, mgr + 0x08u, tgt_state);
        std::cout << "[WARP] Teleportando diretamente para area " << req << " (estado " << tgt_state << ")\n";
    }
}

void apply_save_beasts_cheat(uint8_t* rdram, const CheatSnapshot& ch) {
    const uint32_t save_ptr = read_guest_u32(rdram, kAddrGlobalSavePtr);
    if (!is_valid_rdram_range(save_ptr, 0x400u)) return;

    if (ch.all_beasts) {
        if (!g_beasts_applied || g_beasts_backup_ptr != save_ptr) {
            for (int i = 0; i < kBeastSlotCount; ++i) {
                g_orig_beasts[i] = read_guest_i32(rdram, save_ptr + 0x37Cu + static_cast<uint32_t>(i) * 4u);
            }
            g_beasts_backup_ptr = save_ptr;
            g_beasts_applied = true;
        }
        // Offsets 0x37C..0x398 (8 slots: inclui todas as bestas, Weretiger e U.W.H.)
        for (int i = 0; i < kBeastSlotCount; ++i) {
            write_guest_i32(rdram, save_ptr + 0x37Cu + static_cast<uint32_t>(i) * 4u, 1);
        }
    } else if (g_beasts_applied) {
        if (g_beasts_backup_ptr == save_ptr) {
            for (int i = 0; i < kBeastSlotCount; ++i) {
                write_guest_i32(rdram, save_ptr + 0x37Cu + static_cast<uint32_t>(i) * 4u, g_orig_beasts[i]);
            }
        }
        g_beasts_applied = false;
        g_beasts_backup_ptr = 0u;
    }
}

inline void press_pad_bit(uint16_t& buttons, PS2ButtonBit bit) {
    buttons &= static_cast<uint16_t>(~(1u << static_cast<uint8_t>(bit)));
}

void merge_keyboard_into_pad_state(PS2PadState& state) {
    if (!IsWindowReady()) {
        return;
    }

    const RecompConfig& cfg = get_active_config();
    auto key_for = [&](RemapAction act) -> int {
        return cfg.key_bindings[static_cast<size_t>(act)];
    };

    // D-Pad (menus e seleção de transformação): Setas
    if (IsKeyDown(KEY_UP))    press_pad_bit(state.buttons, PS2ButtonBit::DpadUp);
    if (IsKeyDown(KEY_RIGHT)) press_pad_bit(state.buttons, PS2ButtonBit::DpadRight);
    if (IsKeyDown(KEY_DOWN))  press_pad_bit(state.buttons, PS2ButtonBit::DpadDown);
    if (IsKeyDown(KEY_LEFT))  press_pad_bit(state.buttons, PS2ButtonBit::DpadLeft);

    // Ações remapeáveis do teclado (com fallbacks extras de conforto)
    if (IsKeyDown(key_for(RemapAction::Attack)))                           press_pad_bit(state.buttons, PS2ButtonBit::Square);
    if (IsKeyDown(key_for(RemapAction::Jump)) || IsKeyDown(KEY_SPACE))     press_pad_bit(state.buttons, PS2ButtonBit::Cross);
    if (IsKeyDown(key_for(RemapAction::Guard)) || IsKeyDown(KEY_BACKSPACE)) press_pad_bit(state.buttons, PS2ButtonBit::Circle);
    if (IsKeyDown(key_for(RemapAction::Transform)) || IsKeyDown(KEY_F))    press_pad_bit(state.buttons, PS2ButtonBit::Triangle);
    if (IsKeyDown(key_for(RemapAction::SpecialL1)))                        press_pad_bit(state.buttons, PS2ButtonBit::L1);
    if (IsKeyDown(key_for(RemapAction::SpecialR1)))                        press_pad_bit(state.buttons, PS2ButtonBit::R1);
    if (IsKeyDown(key_for(RemapAction::L2)) || IsKeyDown(KEY_LEFT_SHIFT))  press_pad_bit(state.buttons, PS2ButtonBit::L2);
    if (IsKeyDown(key_for(RemapAction::R2)) || IsKeyDown(KEY_RIGHT_SHIFT)) press_pad_bit(state.buttons, PS2ButtonBit::R2);
    if (IsKeyDown(key_for(RemapAction::Start)))                            press_pad_bit(state.buttons, PS2ButtonBit::Start);
    if (IsKeyDown(key_for(RemapAction::Select)))                           press_pad_bit(state.buttons, PS2ButtonBit::Select);
    if (IsKeyDown(KEY_LEFT_CONTROL))  press_pad_bit(state.buttons, PS2ButtonBit::L3);
    if (IsKeyDown(KEY_RIGHT_CONTROL)) press_pad_bit(state.buttons, PS2ButtonBit::R3);

    // Analógico Esquerdo (movimentação + menus): W/A/S/D
    const int lx_dir = (IsKeyDown(KEY_D) ? 1 : 0) - (IsKeyDown(KEY_A) ? 1 : 0);
    const int ly_dir = (IsKeyDown(KEY_S) ? 1 : 0) - (IsKeyDown(KEY_W) ? 1 : 0);
    if (lx_dir != 0) state.lx = (lx_dir < 0) ? 0u : 255u;
    if (ly_dir != 0) state.ly = (ly_dir < 0) ? 0u : 255u;

    // Analógico Direito (câmera): I/J/K/L respeitando inversão X/Y
    int rx_dir = (IsKeyDown(KEY_L) ? 1 : 0) - (IsKeyDown(KEY_J) ? 1 : 0);
    int ry_dir = (IsKeyDown(KEY_K) ? 1 : 0) - (IsKeyDown(KEY_I) ? 1 : 0);
    if (cfg.invert_camera_x) rx_dir = -rx_dir;
    if (cfg.invert_camera_y) ry_dir = -ry_dir;
    if (rx_dir != 0) state.rx = (rx_dir < 0) ? 0u : 255u;
    if (ry_dir != 0) state.ry = (ry_dir < 0) ? 0u : 255u;
}

/**
 * Hook de scePadRead para Altered Beast (SLES_530.24).
 * Combina controle SDL2 (DualSense/DS4/Xbox) + teclado (Setas, WASD, IJKL, Z/X/C/V/Espaço/Enter)
 * mantendo compatibilidade total com o ciclo de abertura de porta do libpad.
 */
void altered_beast_scePadRead(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const int port = static_cast<int>(getRegU32(ctx, 4));
    const int slot = static_cast<int>(getRegU32(ctx, 5));
    const uint32_t data_addr = getRegU32(ctx, 6);

    ps2_stubs::scePadRead(rdram, ctx, runtime);

    if (port == 0 && slot == 0 && static_cast<int32_t>(getRegU32(ctx, 2)) != 0) {
        uint8_t* pad_mem = guest_ram_ptr(rdram, data_addr);
        if (pad_mem != nullptr) {
            PS2PadState state{};
            if (!is_game_input_blocked()) {
                if (has_connected_controller()) {
                    // Snapshot thread-safe atualizado na Main Thread (nunca chama SDL_PollEvent aqui)
                    state = get_ps2_pad_state();
                }
                merge_keyboard_into_pad_state(state);
            }
            apply_ps2_pad_to_memory(pad_mem, state);
            apply_save_beasts_cheat(rdram, get_cheat_snapshot());
            process_dev_warp(rdram);
        }
    }
}

/**
 * Hook de scePadSetActDirect para repassar vibração (DualShock 2) ao DualSense/Xbox via SDL2.
 */
void altered_beast_scePadSetActDirect(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const int port = static_cast<int>(getRegU32(ctx, 4));
    const uint32_t data_addr = getRegU32(ctx, 6);

    if (port == 0 && has_connected_controller()) {
        const uint8_t* act_buf = guest_ram_ptr(rdram, data_addr);
        if (act_buf != nullptr) {
            const float small_motor = (act_buf[0] != 0) ? 0.6f : 0.0f;
            const float large_motor = static_cast<float>(act_buf[1]) / 255.0f;
            set_controller_rumble(large_motor, small_motor, 120);
        }
    }

    ps2_stubs::scePadSetActDirect(rdram, ctx, runtime);
}

/**
 * Hook de sceOpen que consulta nossa camada VFS (mods/) antes de abrir o arquivo
 * original em data/assets/. Se existir override em mods/, redireciona transparentemente.
 */
void altered_beast_sceOpen(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t path_addr = getRegU32(ctx, 4);
    const uint32_t flags = getRegU32(ctx, 5);
    const char* raw_path = reinterpret_cast<const char*>(guest_ram_ptr(rdram, path_addr));

    if (raw_path != nullptr && raw_path[0] != '\0') {
        ps2xNotifySfdFile(raw_path);
        const std::string req(raw_path);
        const std::string normalized = vfs_normalize_relative_path(req);
        const std::filesystem::path mod_candidate = std::filesystem::path("mods") / normalized;
        std::error_code ec;

        if (!normalized.empty() &&
            std::filesystem::exists(mod_candidate, ec) &&
            std::filesystem::is_regular_file(mod_candidate, ec)) {
            const std::string resolved = resolve_game_file(req);
            const PS2Runtime::IoPaths& io_paths = PS2Runtime::getIoPaths();
            PS2VfsMounts mounts{io_paths.hostRoot, io_paths.cdRoot, io_paths.mcRoot};
            const int32_t fd = runtime->vfs().open(resolved, flags, mounts, runtime->romDevice());
            if (fd >= 0) {
                setReturnS32(ctx, fd);
                return;
            }
        }
    }

    ps2_stubs::sceOpen(rdram, ctx, runtime);
}

/**
 * Entrada indireta 0x004013F8 (5 instruções no final de sub_00401398):
 * registra callback de erro CRI em 0x005003B4 e userdata em 0x005003B8.
 */
void altered_beast_cri_0x4013f8(uint8_t* rdram, R5900Context* ctx, PS2Runtime* /*runtime*/) {
    const uint32_t a0 = getRegU32(ctx, 4);
    const uint32_t a1 = getRegU32(ctx, 5);
    if (uint8_t* p0 = guest_ram_ptr(rdram, 0x005003B4u)) {
        std::memcpy(p0, &a0, sizeof(a0));
    }
    if (uint8_t* p1 = guest_ram_ptr(rdram, 0x005003B8u)) {
        std::memcpy(p1, &a1, sizeof(a1));
    }
    ctx->pc = getRegU32(ctx, 31);
}

/**
 * Entrada direta 0x001D61E0 (ausente em src/generated/, chamada via `j 0x1d61e0` em 0x1c4734):
 * retorna 1 (`jr $ra; addiu $v0, $zero, 1`). Usada ao abrir a tela de Options.
 */
void altered_beast_ret1_0x1d61e0(uint8_t* /*rdram*/, R5900Context* ctx, PS2Runtime* /*runtime*/) {
    setReturnS32(ctx, 1);
    ctx->pc = getRegU32(ctx, 31);
}

/**
 * Hook de cheats em 0x00158B90 (Actor::AddHP base em sub_00158A80: a0 = actor*, a1 = delta HP).
 * Usada por inimigos e entidades gerais — implementa One-Hit Kill real!
 */
void altered_beast_cheat_actor_add_hp(uint8_t* rdram, R5900Context* ctx, PS2Runtime* /*runtime*/) {
    const uint32_t ra = getRegU32(ctx, 31);
    const uint32_t entity = getRegU32(ctx, 4);
    int32_t delta = static_cast<int32_t>(getRegU32(ctx, 5));
    if (!is_valid_rdram_range(entity, 0xB0u)) {
        ctx->pc = ra;
        return;
    }

    const CheatSnapshot ch = get_cheat_snapshot();
    const bool is_player = (g_live_player_ptr != 0u && entity == g_live_player_ptr);

    if (is_player) {
        if ((ch.infinite_health || ch.invincibility) && delta < 0) {
            delta = 0;
        }
    } else if (ch.one_hit_kill && delta < 0) {
        delta = -999999;
    }

    int32_t hp = read_guest_i32(rdram, entity + 0xA0u) + delta;
    if (!is_player && ch.one_hit_kill && delta < 0 && hp > 0) {
        hp = 0;
    }
    write_guest_i32(rdram, entity + 0xA0u, hp);
    ctx->pc = ra;
}

/**
 * Hook de cheats em 0x0015C2E0 (AddEntityHP: a0 = entity*, a1 = delta HP).
 * Implementa Infinite Health / Invincibility no jogador e One-Hit Kill em inimigos.
 */
void altered_beast_cheat_add_hp(uint8_t* rdram, R5900Context* ctx, PS2Runtime* /*runtime*/) {
    const uint32_t ra = getRegU32(ctx, 31);
    if (read_guest_i32(rdram, kAddrGlobalGodFlag) == 1) {
        ctx->pc = ra;
        return;
    }

    const uint32_t entity = getRegU32(ctx, 4);
    int32_t delta = static_cast<int32_t>(getRegU32(ctx, 5));
    if (!is_valid_rdram_range(entity, 0xB0u)) {
        ctx->pc = ra;
        return;
    }

    const CheatSnapshot ch = get_cheat_snapshot();
    const bool is_player = (g_live_player_ptr != 0u && entity == g_live_player_ptr);

    if (is_player) {
        if ((ch.infinite_health || ch.invincibility) && delta < 0) {
            const int32_t max_hp = read_guest_i32(rdram, entity + 0xA4u);
            if (max_hp > 0) {
                write_guest_i32(rdram, entity + 0xA0u, max_hp);
            }
            ctx->pc = ra;
            return;
        }
    } else if (ch.one_hit_kill && delta < 0) {
        delta = -999999;
    }

    int32_t hp = read_guest_i32(rdram, entity + 0xA0u) + delta;
    const int32_t max_hp = read_guest_i32(rdram, entity + 0xA4u);
    if (hp > max_hp) {
        hp = max_hp;
    }
    write_guest_i32(rdram, entity + 0xA0u, hp);
    ctx->pc = ra;
}

/**
 * Hook de cheats em 0x0015C330 (AddPlayerSpirit: a0 = player*, a1 = delta Spirit).
 * Implementa Infinite Spirit / Beast Gauge.
 */
void altered_beast_cheat_add_spirit(uint8_t* rdram, R5900Context* ctx, PS2Runtime* /*runtime*/) {
    const uint32_t ra = getRegU32(ctx, 31);
    if (read_guest_i32(rdram, kAddrGlobalGodFlag) == 1) {
        ctx->pc = ra;
        return;
    }

    const uint32_t entity = getRegU32(ctx, 4);
    int32_t delta = static_cast<int32_t>(getRegU32(ctx, 5));
    if (!is_valid_rdram_range(entity, 0x200u)) {
        ctx->pc = ra;
        return;
    }

    const CheatSnapshot ch = get_cheat_snapshot();
    const int32_t max_sp = read_guest_i32(rdram, entity + 0x1F8u);
    if (ch.infinite_spirit && delta < 0) {
        if (max_sp > 0) {
            write_guest_i32(rdram, entity + 0x1F4u, max_sp);
        }
        ctx->pc = ra;
        return;
    }

    int32_t sp = read_guest_i32(rdram, entity + 0x1F4u) + delta;
    if (sp > max_sp) sp = max_sp;
    if (sp < 0) sp = 0;
    write_guest_i32(rdram, entity + 0x1F4u, sp);
    ctx->pc = ra;
}

/**
 * Hook de cheats em 0x0015F300 (PlayerUpdate em sub_0015F220: a0 = player*).
 * Captura o ponteiro vivo do jogador e aplica os cheats contínuos por frame.
 */
void altered_beast_cheat_player_update(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t player = getRegU32(ctx, 4);
    if (is_valid_rdram_range(player, 0x340u)) {
        g_live_player_ptr = player;
    }

    // Executa a função original do jogador normalmente
    ctx->pc = kAddrCheatPlayerUpd;
    sub_0015F220_0x15f220(rdram, ctx, runtime);

    if (!is_valid_rdram_range(player, 0x340u)) {
        return;
    }

    const CheatSnapshot ch = get_cheat_snapshot();
    apply_save_beasts_cheat(rdram, ch);

    // Max Beast Stats: eleva apenas MaxHP e MaxSpirit (300) sem travar HP/Spirit/Special todo frame,
    // enchendo uma unica vez ao ativar e restaurando os valores originais ao desativar.
    if (ch.max_beast_stats) {
        const int32_t cur_max_hp = read_guest_i32(rdram, player + 0xA4u);
        const int32_t cur_max_sp = read_guest_i32(rdram, player + 0x1F8u);
        const bool first_apply = !g_max_stats_applied;
        if (first_apply && cur_max_hp > 0 && cur_max_hp < 10000) {
            g_orig_max_hp = cur_max_hp;
            g_orig_max_spirit = cur_max_sp;
            g_orig_special_stats = read_guest_i32(rdram, player + 0x32Cu);
            g_max_stats_applied = true;
        }
        const int32_t target_hp = std::max(g_orig_max_hp, 300);
        const int32_t target_sp = std::max(g_orig_max_spirit, 300);
        write_guest_i32(rdram, player + 0xA4u, target_hp);
        write_guest_i32(rdram, player + 0x1F8u, target_sp);
        if (first_apply) {
            write_guest_i32(rdram, player + 0xA0u, target_hp);
            write_guest_i32(rdram, player + 0x1F4u, target_sp);
        }
    } else if (g_max_stats_applied) {
        if (g_orig_max_hp > 0) {
            write_guest_i32(rdram, player + 0xA4u, g_orig_max_hp);
            if (read_guest_i32(rdram, player + 0xA0u) > g_orig_max_hp) {
                write_guest_i32(rdram, player + 0xA0u, g_orig_max_hp);
            }
        }
        if (g_orig_max_spirit > 0) {
            write_guest_i32(rdram, player + 0x1F8u, g_orig_max_spirit);
            if (read_guest_i32(rdram, player + 0x1F4u) > g_orig_max_spirit) {
                write_guest_i32(rdram, player + 0x1F4u, g_orig_max_spirit);
            }
        }
        g_max_stats_applied = false;
    }

    // Infinite Health / Invincibility
    if (ch.infinite_health || ch.invincibility) {
        const int32_t max_hp = read_guest_i32(rdram, player + 0xA4u);
        if (max_hp > 0 && max_hp <= 100000) {
            write_guest_i32(rdram, player + 0xA0u, max_hp);
        }
    }

    // Infinite Spirit / Beast Gauge + Special Meter (restaura Special ao desligar)
    if (ch.infinite_spirit) {
        if (!g_inf_spirit_applied) {
            g_orig_special_spirit = read_guest_i32(rdram, player + 0x32Cu);
            g_inf_spirit_applied = true;
        }
        const int32_t max_sp = read_guest_i32(rdram, player + 0x1F8u);
        if (max_sp > 0 && max_sp <= 100000) {
            write_guest_i32(rdram, player + 0x1F4u, max_sp);
        }
        write_guest_i32(rdram, player + 0x32Cu, 200);
    } else if (g_inf_spirit_applied) {
        if (!ch.max_beast_stats) {
            write_guest_i32(rdram, player + 0x32Cu, g_orig_special_spirit);
        }
        g_inf_spirit_applied = false;
    }

    // Speed Multiplier (escala deslocamento horizontal X/Z de forma segura; desfaz imediatamente em 1.0x)
    if (ch.speed_multiplier > 1.01f) {
        const float cur_x = read_guest_f32(rdram, player + 0x60u);
        const float cur_z = read_guest_f32(rdram, player + 0x68u);
        if (std::isfinite(cur_x) && std::isfinite(cur_z)) {
            if (g_speed_has_prev && g_speed_prev_player == player) {
                const float dx = cur_x - g_speed_prev_x;
                const float dz = cur_z - g_speed_prev_z;
                const float dist2 = dx * dx + dz * dz;
                if (dist2 > 0.0001f && dist2 < 4.0f) {
                    const float extra = ch.speed_multiplier - 1.0f;
                    const float nx = cur_x + dx * extra;
                    const float nz = cur_z + dz * extra;
                    write_guest_f32(rdram, player + 0x60u, nx);
                    write_guest_f32(rdram, player + 0x68u, nz);
                    g_speed_prev_x = nx;
                    g_speed_prev_z = nz;
                } else {
                    g_speed_prev_x = cur_x;
                    g_speed_prev_z = cur_z;
                }
            } else {
                g_speed_prev_x = cur_x;
                g_speed_prev_z = cur_z;
                g_speed_prev_player = player;
                g_speed_has_prev = true;
            }
        }
    } else {
        g_speed_has_prev = false;
    }
}

uint32_t g_live_hud_ptr = 0u;
uint32_t g_live_beast_sel_ptr = 0u;
uint32_t g_hud_scratch_slot = 0u;

/**
 * Captura o ponteiro vivo do objeto HUD do jogador (48 sprites 0x60B em [hud+0x008 .. hud+0x1208)).
 */
void altered_beast_hud_draw(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t hud = getRegU32(ctx, 4);
    if (is_valid_rdram_range(hud, 0x1210u)) {
        g_live_hud_ptr = hud;
    }
    ctx->pc = kAddrHudDraw;
    sub_00393D60_0x393d60(rdram, ctx, runtime);
}

/**
 * Captura o ponteiro vivo da tela de seleção de transformação (GameUIBeastSelectScreen).
 */
void altered_beast_sel_draw(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t sel = getRegU32(ctx, 4);
    if (is_valid_rdram_range(sel, 0x1300u)) {
        g_live_beast_sel_ptr = sel;
    }
    ctx->pc = kAddrBeastSelDraw;
    sub_0039A6B0_0x39a6b0(rdram, ctx, runtime);
}

/**
 * Hook em 0x00384450 (Sprite2D::Render, a0 = sprData*).
 * Escala:
 *  - HUD do jogador ([hud+0x008 .. hud+0x1208)) ancorada no canto superior esquerdo (8, 8).
 *  - Tela de seleção de transformação ([beastSel+0x008 .. beastSel+0x1300)) ancorada no centro da tela.
 */
void altered_beast_sprite_render(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t sprData = getRegU32(ctx, 4);
    const float hudScale = get_game_hud_scale();
    if (std::abs(hudScale - 1.0f) > 0.005f && is_valid_rdram_range(sprData, 0x60u)) {
        const bool isPlayerHud = (g_live_hud_ptr != 0u) &&
                                 (sprData >= (g_live_hud_ptr + 0x008u)) &&
                                 (sprData < (g_live_hud_ptr + 0x1208u));
        const bool isBeastSel  = !isPlayerHud &&
                                 (g_live_beast_sel_ptr != 0u) &&
                                 (sprData >= (g_live_beast_sel_ptr + 0x008u)) &&
                                 (sprData < (g_live_beast_sel_ptr + 0x1300u));
        if (isPlayerHud || isBeastSel) {
            const float origX  = read_guest_f32(rdram, sprData + 0x0Cu);
            const float origY  = read_guest_f32(rdram, sprData + 0x10u);
            const float origSx = read_guest_f32(rdram, sprData + 0x18u);
            const float origSy = read_guest_f32(rdram, sprData + 0x1Cu);

            // Não puxa sprites estacionados fora da tela (ex: "NO CHIP" oculto em x/y negativo) para dentro!
            bool skipScale = (origX < -16.0f || origX > 656.0f || origY < -16.0f || origY > 528.0f);

            // Na tela de seleção de feras, mantém o fundo/vinheta branca em tela cheia (não reduz).
            if (!skipScale && isBeastSel) {
                uint64_t tex0 = 0ull;
                if (const uint8_t* p = guest_ram_ptr(rdram, sprData)) {
                    std::memcpy(&tex0, p, sizeof(tex0));
                }
                const float tw = static_cast<float>(1u << ((tex0 >> 26u) & 0xFu));
                const float th = static_cast<float>(1u << ((tex0 >> 30u) & 0xFu));
                const float drawW = tw * std::abs(origSx);
                const float drawH = th * std::abs(origSy);
                if (drawW >= 400.0f || drawH >= 240.0f) {
                    skipScale = true;
                }
            }

            if (!skipScale) {
                const uint32_t dst = kHudScratchBase + ((g_hud_scratch_slot++ & 63u) << 7u);
                std::memcpy(rdram + dst, rdram + (sprData & PS2_RAM_MASK), 0x60u);

                float srcAnchorX = 8.0f, srcAnchorY = 8.0f;
                float dstAnchorX = 8.0f, dstAnchorY = 8.0f;
                if (isBeastSel) {
                    const uint8_t* palPtr = guest_ram_ptr(rdram, kAddrGlobalPalFlag);
                    const bool isPal512 = (palPtr != nullptr && *palPtr != 0u);
                    // Centraliza o conjunto de hexágonos da seleção de feras no meio exato da tela
                    srcAnchorX = 356.0f;
                    srcAnchorY = isPal512 ? 306.0f : 268.0f;
                    dstAnchorX = 320.0f;
                    dstAnchorY = isPal512 ? 256.0f : 224.0f;
                }
                write_guest_f32(rdram, dst + 0x0Cu, dstAnchorX + (origX - srcAnchorX) * hudScale);
                write_guest_f32(rdram, dst + 0x10u, dstAnchorY + (origY - srcAnchorY) * hudScale);
                write_guest_f32(rdram, dst + 0x18u, origSx * hudScale);
                write_guest_f32(rdram, dst + 0x1Cu, origSy * hudScale);

                ctx->r[4] = _mm_cvtsi32_si128(static_cast<int>(dst));
            }
        }
    }

    ctx->pc = kAddrSpriteRender;
    sub_00384450_0x384450(rdram, ctx, runtime);
}

void install_altered_beast_hooks(PS2Runtime& runtime) {
#if defined(ALTERED_BEAST_HAS_CTORS) && ALTERED_BEAST_HAS_CTORS
    size_t ctors_registered = 0;
    for (const auto& entry : kAlteredBeastCtors) {
        if (runtime.replaceFunction(entry.address, entry.fn)) {
            ++ctors_registered;
        }
    }
    std::cout << "[BRIDGE] Construtores globais C++ (.ctors) registrados: "
              << ctors_registered << " entradas\n";
#endif
#if defined(ALTERED_BEAST_HAS_EXTRA_VTABLES) && ALTERED_BEAST_HAS_EXTRA_VTABLES
    size_t extra_registered = 0;
    for (const auto& entry : kAlteredBeastExtraFunctions) {
        if (!runtime.hasFunction(entry.address) && runtime.replaceFunction(entry.address, entry.fn)) {
            ++extra_registered;
        }
    }
    std::cout << "[BRIDGE] Funções extras de vtables/callbacks registradas: "
              << extra_registered << " entradas\n";
#endif
    if (runtime.replaceFunction(kAddrScePadRead, altered_beast_scePadRead)) {
        std::cout << "[BRIDGE] Hook SDL2 instalado em scePadRead (0x0014EDF8)\n";
    }
    if (runtime.replaceFunction(kAddrScePadSetActDir, altered_beast_scePadSetActDirect)) {
        std::cout << "[BRIDGE] Hook Rumble SDL2 instalado em scePadSetActDirect (0x0014F488)\n";
    }
    if (runtime.replaceFunction(kAddrSceOpen, altered_beast_sceOpen)) {
        std::cout << "[BRIDGE] Hook VFS/Mods instalado em sceOpen (0x001475E8)\n";
    }
    if (runtime.replaceFunction(kAddrCriSetErrFunc, altered_beast_cri_0x4013f8)) {
        std::cout << "[BRIDGE] Entrada indireta CRI registrada em 0x004013F8\n";
    }
    if (!runtime.hasFunction(kAddrOptRet1) && runtime.replaceFunction(kAddrOptRet1, altered_beast_ret1_0x1d61e0)) {
        std::cout << "[BRIDGE] Função ausente registrada em 0x001D61E0\n";
    }
    if (runtime.replaceFunction(kAddrCheatActorAddHp, altered_beast_cheat_actor_add_hp)) {
        std::cout << "[BRIDGE] Hook de Cheats Actor::AddHP (OHK) instalado em 0x00158B90\n";
    }
    if (runtime.replaceFunction(kAddrCheatAddHp, altered_beast_cheat_add_hp)) {
        std::cout << "[BRIDGE] Hook de Cheats HP/OHK instalado em 0x0015C2E0\n";
    }
    if (runtime.replaceFunction(kAddrCheatAddSpirit, altered_beast_cheat_add_spirit)) {
        std::cout << "[BRIDGE] Hook de Cheats Spirit instalado em 0x0015C330\n";
    }
    if (runtime.replaceFunction(kAddrCheatPlayerUpd, altered_beast_cheat_player_update)) {
        std::cout << "[BRIDGE] Hook de Cheats PlayerUpdate instalado em 0x0015F300\n";
    }
    if (runtime.replaceFunction(kAddrHudDraw, altered_beast_hud_draw)) {
        std::cout << "[BRIDGE] Hook nativo HUD::Draw instalado em 0x00393D60\n";
    }
    if (runtime.replaceFunction(kAddrBeastSelDraw, altered_beast_sel_draw)) {
        std::cout << "[BRIDGE] Hook nativo BeastSelect::Draw instalado em 0x0039A6B0\n";
    }
    if (runtime.replaceFunction(kAddrSpriteRender, altered_beast_sprite_render)) {
        std::cout << "[BRIDGE] Hook nativo Sprite2D::Render instalado em 0x00384450\n";
    }
}

void configure_altered_beast_io_paths(const std::filesystem::path& elf_path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path abs_elf = fs::absolute(elf_path, ec).lexically_normal();
    const fs::path elf_dir = abs_elf.parent_path();

    // Suporta layout self-contained do Launcher (<launcher_root>/game/ + <launcher_root>/saves/)
    // e mantém compatibilidade com o workspace de desenvolvimento (data/assets/ + data/mc0/).
    const bool is_launcher_game_dir = (elf_dir.filename() == "game" || elf_dir.filename() == "GAME");
    const fs::path root_dir = is_launcher_game_dir ? elf_dir.parent_path() : elf_dir;
    const fs::path assets_dir = is_launcher_game_dir ? elf_dir : (elf_dir / "assets");
    const fs::path mc0_dir = is_launcher_game_dir ? (root_dir / "saves") : (elf_dir / "mc0");

    fs::create_directories(mc0_dir, ec);

    PS2Runtime::IoPaths paths{};
    paths.elfPath = abs_elf;
    paths.elfDirectory = elf_dir;
    paths.cdRoot = fs::exists(assets_dir, ec) ? assets_dir : elf_dir;
    paths.hostRoot = paths.cdRoot;
    paths.mcRoot = mc0_dir;
    PS2Runtime::setIoPaths(paths);

    std::cout << "[BRIDGE] cdRoot / hostRoot : " << paths.cdRoot.string() << "\n";
    std::cout << "[BRIDGE] Memory Card mc0   : " << paths.mcRoot.string() << "\n";
}

} // namespace

int run_recompiled_game(const std::string& elf_path,
                        const VideoConfig& video_cfg,
                        bool verify_only) {
    const std::filesystem::path elf_fs(elf_path);

    if (verify_only) {
        std::cout << "[VERIFY] Tabela recompilada: base=0x" << std::hex
                  << g_ps2RecompiledFunctionTableBase
                  << " end=0x" << g_ps2RecompiledFunctionTableEnd
                  << " slots=" << std::dec << g_ps2RecompiledFunctionTableSlotCount << "\n";

        auto runtime = std::make_unique<PS2Runtime>();
        const bool has_entry = runtime->hasFunction(kAddrEntryStart);
        const bool has_pad   = runtime->hasFunction(kAddrScePadRead);
        const bool has_open  = runtime->hasFunction(kAddrSceOpen);

        std::cout << "[VERIFY] _start (0x00140008)     : " << (has_entry ? "OK" : "AUSENTE") << "\n";
        std::cout << "[VERIFY] scePadRead (0x0014EDF8) : " << (has_pad ? "OK" : "AUSENTE") << "\n";
        std::cout << "[VERIFY] sceOpen (0x001475E8)    : " << (has_open ? "OK" : "AUSENTE") << "\n";

        if (!has_entry) {
            std::cerr << "[ERRO] Ponto de entrada _start (0x00140008) não registrado!\n";
            return 1;
        }
        if (std::filesystem::is_regular_file(elf_fs)) {
            std::cout << "[VERIFY] ELF encontrado em disco : " << elf_fs.string() << "\n";
        } else {
            std::cout << "[VERIFY] ELF ainda não extraído  : " << elf_fs.string() << "\n";
        }
        std::cout << "[VERIFY] Auto-teste completo (runtime + código recompilado) concluído com sucesso.\n";
        return 0;
    }

    if (!std::filesystem::is_regular_file(elf_fs)) {
        std::cerr << "[ERRO] ELF do jogo não encontrado em: " << elf_fs.string() << "\n"
                  << "Extraia sua ISO original primeiro:\n"
                  << "  python scripts/extract_iso.py --iso \"caminho.iso\" --out \"data/\"\n";
        return 1;
    }

    auto runtime = std::make_unique<PS2Runtime>();

    const std::string title =
        "Altered Beast (Europe) [SLES_530.24] | PC Port (" +
        std::to_string(video_cfg.target_region_hz) + "Hz)";

    if (!runtime->initialize(title.c_str())) {
        std::cerr << "[ERRO] Falha ao inicializar PS2Runtime.\n";
        return 1;
    }

    // Aplica configurações de config.ini na janela criada pelo PS2Runtime
    SetWindowSize(video_cfg.width, video_cfg.height);
    if (video_cfg.fullscreen && !IsWindowFullscreen()) {
        ToggleFullscreen();
    }
    SetTargetFPS(video_cfg.target_region_hz);

    if (!runtime->loadELF(elf_fs.string())) {
        std::cerr << "[ERRO] Falha ao carregar o ELF no PS2Runtime: " << elf_fs.string() << "\n";
        return 1;
    }

    // Reaplica IoPaths apontando cdrom0: para data/assets/ (loadELF chama configureIoPathsFromElf)
    configure_altered_beast_io_paths(elf_fs);
    install_altered_beast_hooks(*runtime);
    install_recomp_menu_f1(*runtime);

    std::cout << "[BOOT]   Iniciando execução de Altered Beast (Europe) [SLES_530.24]...\n";
    runtime->run();
    return 0;
}

} // namespace ab_runtime

void ps2xDevRequestWarp(int stageId) {
    ab_runtime::g_dev_pending_warp.store(stageId, std::memory_order_release);
}

#else

void ps2xDevRequestWarp(int /*stageId*/) {}

extern void ps2xNotifySfdFile(const char* path);

namespace ab_runtime {

int run_recompiled_game(const std::string& /*elf_path*/,
                        const VideoConfig& /*video_cfg*/,
                        bool /*verify_only*/) {
    std::cerr << "[BRIDGE] Código recompilado ainda não linkado nesta build.\n";
    return 1;
}

} // namespace ab_runtime

#endif
