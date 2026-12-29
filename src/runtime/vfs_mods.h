#pragma once

#include <filesystem>
#include <string>

namespace ab_runtime {

/**
 * Configura os diretórios base do Sistema de Arquivos Virtual (VFS).
 * Por padrão utiliza "mods" e "data/assets" relativos ao diretório de trabalho.
 */
void vfs_set_directories(const std::filesystem::path& mods_root,
                         const std::filesystem::path& assets_root);

/**
 * Normaliza caminhos no estilo PS2 (ex.: "cdrom0:\\DATA\\TEXT.BIN;1")
 * removendo prefixos de dispositivo e sufixo de versão ISO 9660.
 */
std::string vfs_normalize_relative_path(const std::string& raw_path);

/**
 * Resolve o caminho real no sistema de arquivos para um asset do jogo.
 *
 * Ordem de prioridade (override):
 *   1. mods/<relative_path>         (se existir, registra no log e retorna este caminho)
 *   2. data/assets/<relative_path>  (asset original extraído da ISO do usuário)
 *
 * Permite aplicar traduções PT-BR, texturas HD ou áudio customizado sem
 * modificar os arquivos extraídos da ISO original.
 */
std::string resolve_game_file(const std::string& relative_path);

/**
 * Retorna true caso o caminho resolvido exista em disco (em mods/ ou data/assets/).
 */
bool vfs_file_exists(const std::string& relative_path);

} // namespace ab_runtime
