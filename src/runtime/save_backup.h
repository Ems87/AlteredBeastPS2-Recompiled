#pragma once

#include <string>

namespace ab_runtime {

struct SaveBackupResult {
    bool success = false;
    size_t files_copied = 0;
    std::string destination_path;
    std::string message;
};

/// Abre o diálogo nativo do Windows (IFileDialog) para selecionar uma pasta de backup.
/// Retorna true se o usuário escolheu uma pasta (preenchendo out_folder).
bool browse_backup_folder(std::string& out_folder);

/// Copia todos os saves do memory card virtual (data/mc0) e save states locais
/// para <destination_root>/backup_YYYY-MM-DD_HH-MM-SS/.
SaveBackupResult perform_save_backup(const std::string& destination_root);

/// Abre o diálogo nativo do Windows para escolher um arquivo de save (Memory Card PCSX2 .ps2/.mcd/.mcr ou .abstate).
bool browse_import_save_file(std::string& out_file);

/// Importa um arquivo de save (ex.: Memory Card .ps2/.mcd/.mcr do PCSX2 -> data/mc0.ps2, ou .abstate -> savestates/).
SaveBackupResult import_save_file(const std::string& source_file);

/// Importa uma pasta de save inteira (ex.: BESLES-53024...) para dentro de data/mc0/.
SaveBackupResult import_save_folder(const std::string& source_folder);

} // namespace ab_runtime
