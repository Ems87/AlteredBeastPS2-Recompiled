#pragma once

#include "video_config.h"

#include <string>

namespace ab_runtime {

/**
 * Executa o jogo recompilado Altered Beast (Europe) [SLES_530.24]
 * integrado ao PS2Runtime (ps2xRuntime + ps2xIOP), conectando:
 * - Camada de controle moderno SDL2 (DualSense, DS4, Xbox) nos hooks de scePadRead / scePadSetActDirect.
 * - VFS com suporte a override da pasta mods/ sobre data/assets/ nos hooks de sceOpen e IoPaths.
 * - Configurações de resolução, tela cheia e taxa PAL 50Hz / 60Hz de config.ini.
 *
 * @param elf_path    Caminho para data/SLES_530.24
 * @param video_cfg   Configuração carregada de config.ini
 * @param verify_only Se true, valida a tabela de funções recompiladas e encerra sem abrir janela
 * @return Código de saída do processo (0 = sucesso)
 */
int run_recompiled_game(const std::string& elf_path,
                        const VideoConfig& video_cfg,
                        bool verify_only);

} // namespace ab_runtime
