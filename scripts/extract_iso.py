#!/usr/bin/env python3
"""
Script de extração e validação de ISO do PlayStation 2 para o port nativo de PC
de Altered Beast (Europe) [SLES_530.24].

Funcionalidades:
- Lê a imagem ISO 9660/UDF usando pycdlib (sem depender de utilitários externos).
- Lê e valida o arquivo SYSTEM.CNF na raiz da ISO verificando BOOT2 -> SLES_530.24.
- Extrai o executável ELF principal para <out>/SLES_530.24 e calcula seu SHA-256
  em <out>/elf_sha256.txt.
- Extrai todos os demais arquivos e diretórios de assets para <out>/assets/.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import os
import re
import sys
from pathlib import Path
from typing import List, Optional, Tuple

try:
    import pycdlib
except ImportError as exc:
    print(
        "[ERRO] A biblioteca 'pycdlib' não está instalada.\n"
        "Instale com: python -m pip install pycdlib",
        file=sys.stderr,
    )
    raise SystemExit(1) from exc


EXPECTED_GAME_ID = "SLES_530.24"


def strip_iso_version(name: str) -> str:
    """Remove o sufixo de versão ISO 9660 (ex.: ';1') de um nome de arquivo."""
    return re.sub(r";\d+$", "", name)


def join_iso_path(parent: str, child: str) -> str:
    """Concatena caminhos internos de ISO garantindo separador '/'."""
    if parent == "/":
        return f"/{child}"
    return f"{parent.rstrip('/')}/{child}"


def parse_system_cnf(content: str) -> Tuple[Optional[str], Optional[str]]:
    """
    Analisa o conteúdo do SYSTEM.CNF e retorna (linha_boot2, elf_relativo).
    Exemplo esperado:
        BOOT2 = cdrom0:\\SLES_530.24;1
    """
    boot2_raw: Optional[str] = None
    elf_rel: Optional[str] = None

    for line in content.splitlines():
        cleaned = line.strip()
        if not cleaned or cleaned.startswith("#"):
            continue
        match = re.match(r"^BOOT2\s*=\s*(.+)$", cleaned, flags=re.IGNORECASE)
        if match:
            boot2_raw = match.group(1).strip()
            # Remove prefixo cdrom0:\ ou cdrom0:/
            rel = re.sub(r"^cdrom\d*:[\\/]*", "", boot2_raw, flags=re.IGNORECASE)
            rel = rel.replace("\\", "/")
            elf_rel = strip_iso_version(rel).lstrip("/")
            break

    return boot2_raw, elf_rel


def compute_sha256(file_path: Path) -> str:
    """Calcula o hash SHA-256 de um arquivo em blocos."""
    digest = hashlib.sha256()
    with file_path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def detect_filesystem_mode(iso: pycdlib.PyCdlib) -> str:
    """
    Determina o modo de árvore suportado pela ISO.
    Discos de PS2 obrigatoriamente possuem ISO 9660 para o boot da BIOS;
    se o modo padrão não contiver arquivos, usa Joliet ou UDF como fallback.
    """
    try:
        for _, dirs, files in iso.walk(iso_path="/"):
            if dirs or files:
                return "iso_path"
            break
    except Exception:
        pass

    if iso.has_joliet():
        return "joliet_path"
    if iso.has_udf():
        return "udf_path"
    return "iso_path"


def collect_iso_files(
    iso: pycdlib.PyCdlib, path_mode: str
) -> List[Tuple[str, Path]]:
    """
    Percorre recursivamente a ISO e retorna uma lista de tuplas:
    (caminho_interno_na_iso, caminho_relativo_limpo_para_extracao).
    """
    entries: List[Tuple[str, Path]] = []
    walk_kwargs = {path_mode: "/"}

    for dirname, _dirlist, filelist in iso.walk(**walk_kwargs):
        rel_dir_parts = [
            strip_iso_version(p) for p in dirname.strip("/").split("/") if p
        ]
        for filename in filelist:
            iso_full_path = join_iso_path(dirname, filename)
            clean_name = strip_iso_version(filename)
            rel_path = Path(*rel_dir_parts, clean_name) if rel_dir_parts else Path(clean_name)
            entries.append((iso_full_path, rel_path))

    return entries


def find_entry_case_insensitive(
    entries: List[Tuple[str, Path]], target_rel: str
) -> Optional[Tuple[str, Path]]:
    """Localiza um arquivo na lista de entradas ignorando maiúsculas/minúsculas."""
    normalized_target = target_rel.replace("\\", "/").lstrip("/").lower()
    for iso_full_path, rel_path in entries:
        if rel_path.as_posix().lower() == normalized_target:
            return (iso_full_path, rel_path)
    return None


def extract_single_file(
    iso: pycdlib.PyCdlib, path_mode: str, iso_full_path: str, dest_path: Path
) -> int:
    """Extrai um único arquivo da ISO para dest_path e retorna o tamanho em bytes."""
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    kwargs = {path_mode: iso_full_path}
    iso.get_file_from_iso(local_path=str(dest_path), **kwargs)
    return dest_path.stat().st_size


def read_iso_text_file(
    iso: pycdlib.PyCdlib, path_mode: str, iso_full_path: str
) -> str:
    """Lê o conteúdo de texto de um arquivo dentro da ISO em memória."""
    buf = io.BytesIO()
    kwargs = {path_mode: iso_full_path}
    iso.get_file_from_iso_fp(buf, **kwargs)
    return buf.getvalue().decode("utf-8", errors="replace")


def format_size(num_bytes: int) -> str:
    """Formata bytes em unidade legível (KB/MB/GB)."""
    units = ["B", "KB", "MB", "GB"]
    size = float(num_bytes)
    for unit in units:
        if size < 1024.0 or unit == units[-1]:
            return f"{size:.2f} {unit}"
        size /= 1024.0
    return f"{num_bytes} B"


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Valida e extrai a ISO do PlayStation 2 de Altered Beast (Europe) "
            f"[{EXPECTED_GAME_ID}] usando pycdlib."
        )
    )
    parser.add_argument(
        "--iso",
        required=True,
        help="Caminho para o arquivo .iso original do jogo.",
    )
    parser.add_argument(
        "--out",
        default="data",
        help="Diretório de saída para o ELF e os assets (padrão: data/).",
    )
    parser.add_argument(
        "--expected-id",
        default=EXPECTED_GAME_ID,
        help=f"ID esperado no BOOT2 do SYSTEM.CNF (padrão: {EXPECTED_GAME_ID}).",
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="Continua a extração sem pedir confirmação caso o ID do jogo seja diferente.",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Aborta imediatamente (código 2) se o ID no SYSTEM.CNF não corresponder ao esperado.",
    )
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    iso_path = Path(args.iso).resolve()
    out_dir = Path(args.out).resolve()
    assets_dir = out_dir / "assets"
    expected_id = args.expected_id.strip()

    if not iso_path.is_file():
        print(f"[ERRO] Arquivo ISO não encontrado: {iso_path}", file=sys.stderr)
        return 1

    print("=" * 68)
    print("  Altered Beast (Europe) - Extrator e Validador de ISO PS2")
    print("=" * 68)
    print(f"[INFO] ISO de origem : {iso_path}")
    print(f"[INFO] Pasta destino : {out_dir}")

    iso = pycdlib.PyCdlib()
    try:
        iso.open(str(iso_path))
    except Exception as exc:
        print(f"[ERRO] Falha ao abrir imagem ISO com pycdlib: {exc}", file=sys.stderr)
        return 1

    try:
        path_mode = detect_filesystem_mode(iso)
        print(f"[INFO] Sistema de arquivos da ISO detectado: {path_mode}")

        entries = collect_iso_files(iso, path_mode)
        if not entries:
            print("[ERRO] Nenhum arquivo encontrado dentro da ISO.", file=sys.stderr)
            return 1

        # 1. Ler e validar SYSTEM.CNF na raiz da ISO
        syscnf_entry = find_entry_case_insensitive(entries, "SYSTEM.CNF")
        if syscnf_entry is None:
            print(
                "[ERRO] Arquivo SYSTEM.CNF não encontrado na raiz da ISO. "
                "Esta imagem não parece ser um disco válido de PlayStation 2.",
                file=sys.stderr,
            )
            return 1

        syscnf_text = read_iso_text_file(iso, path_mode, syscnf_entry[0])
        boot2_raw, detected_elf_rel = parse_system_cnf(syscnf_text)

        if not boot2_raw or not detected_elf_rel:
            print(
                "[ERRO] Não foi possível localizar uma entrada 'BOOT2' válida em SYSTEM.CNF.",
                file=sys.stderr,
            )
            return 1

        detected_id = Path(detected_elf_rel).name
        print(f"[INFO] SYSTEM.CNF BOOT2: {boot2_raw}")
        print(f"[INFO] Executável identificado: {detected_id}")

        # 2. Validar se o BOOT2 aponta para SLES_530.24
        if detected_id.upper() != expected_id.upper():
            print("\n" + "!" * 68)
            print(f"[AVISO] O ID do jogo detectado ({detected_id}) difere do esperado ({expected_id})!")
            print("        Este port foi configurado para Altered Beast (Europe) [SLES_530.24].")
            print("!" * 68)

            if args.strict:
                print("[ERRO] Modo --strict ativo. Abortando extração.", file=sys.stderr)
                return 2

            if not args.force:
                if not sys.stdin.isatty():
                    print(
                        "[ERRO] Execução não interativa com ID divergente. "
                        "Use --force para prosseguir mesmo assim.",
                        file=sys.stderr,
                    )
                    return 2

                resp = input("Deseja continuar a extração mesmo assim? [s/N]: ").strip().lower()
                if resp not in {"s", "sim", "y", "yes"}:
                    print("[INFO] Extração cancelada pelo usuário.")
                    return 2
        else:
            print(f"[OK]   Validação concluída: {expected_id} confirmado.")

        # 3. Localizar e extrair o executável ELF principal para data/<ELF>
        elf_entry = find_entry_case_insensitive(entries, detected_elf_rel)
        if elf_entry is None:
            print(
                f"[ERRO] Executável principal '{detected_elf_rel}' referenciado no "
                "SYSTEM.CNF não foi encontrado na ISO.",
                file=sys.stderr,
            )
            return 1

        out_dir.mkdir(parents=True, exist_ok=True)
        assets_dir.mkdir(parents=True, exist_ok=True)

        elf_dest_name = expected_id if detected_id.upper() == expected_id.upper() else detected_id
        elf_dest_path = out_dir / elf_dest_name
        print(f"\n[1/2] Extraindo executável principal para: {elf_dest_path}")
        elf_size = extract_single_file(iso, path_mode, elf_entry[0], elf_dest_path)
        elf_sha256 = compute_sha256(elf_dest_path)

        sha_file = out_dir / "elf_sha256.txt"
        sha_file.write_text(f"{elf_sha256}  {elf_dest_name}\n", encoding="utf-8")

        print(f"[OK]  ELF extraído ({format_size(elf_size)})")
        print(f"[OK]  SHA-256: {elf_sha256}")
        print(f"[OK]  Hash salvo em: {sha_file}")

        # 4. Extrair todos os arquivos e diretórios restantes para data/assets/
        remaining_entries = [
            entry for entry in entries if entry[0] != elf_entry[0]
        ]
        total_files = len(remaining_entries)
        total_bytes = 0

        print(f"\n[2/2] Extraindo {total_files} arquivo(s) de assets para: {assets_dir}")
        for idx, (iso_full_path, rel_path) in enumerate(remaining_entries, start=1):
            dest_path = assets_dir / rel_path
            file_bytes = extract_single_file(iso, path_mode, iso_full_path, dest_path)
            total_bytes += file_bytes
            pct = (idx / total_files) * 100.0 if total_files else 100.0
            print(
                f"  [{idx:4d}/{total_files:4d}] ({pct:5.1f}%) "
                f"{rel_path.as_posix()} ({format_size(file_bytes)})"
            )

        print("\n" + "=" * 68)
        print("[SUCESSO] Extração finalizada com êxito!")
        print(f"  ELF principal : {elf_dest_path} ({format_size(elf_size)})")
        print(f"  SHA-256       : {sha_file}")
        print(f"  Assets        : {total_files} arquivo(s), {format_size(total_bytes)} em {assets_dir}")
        print("=" * 68)
        return 0
    finally:
        iso.close()


if __name__ == "__main__":
    raise SystemExit(main())
