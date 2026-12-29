#!/usr/bin/env python3
"""
Script de automação da recompilação estática via PS2Recomp para
Altered Beast (Europe) [SLES_530.24].

Funcionalidades:
1. Verifica a presença do ELF extraído em data/SLES_530.24.
2. Localiza o executável compilado do PS2Recomp (ps2_recomp.exe / PS2Recomp.exe)
   e o analisador auxiliar (ps2_analyzer.exe) dentro de tools/PS2Recomp/build/.
3. Gera (ou utiliza) o arquivo de configuração TOML direcionando a saída C++
   para src/generated/.
4. Executa o PS2Recomp e grava um relatório detalhado em build_recomp_log.txt
   destacando avisos, instruções MIPS não suportadas e syscalls/stubs pendentes.
"""

from __future__ import annotations

import argparse
import datetime
import re
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple


PROJECT_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_ELF = PROJECT_ROOT / "data" / "SLES_530.24"
DEFAULT_BUILD_DIR = PROJECT_ROOT / "tools" / "PS2Recomp" / "build"
DEFAULT_GENERATED_DIR = PROJECT_ROOT / "src" / "generated"
DEFAULT_CONFIG_PATH = PROJECT_ROOT / "build" / "recomp_config.toml"
DEFAULT_LOG_PATH = PROJECT_ROOT / "build_recomp_log.txt"


def find_executable(build_dir: Path, candidate_names: List[str]) -> Optional[Path]:
    """
    Procura por executáveis compilados dentro de build_dir,
    priorizando diretórios 'Release'.
    """
    if not build_dir.exists():
        return None

    lower_candidates = {name.lower() for name in candidate_names}
    matches: List[Path] = []

    for path in build_dir.rglob("*"):
        if path.is_file() and path.name.lower() in lower_candidates:
            matches.append(path)

    if not matches:
        return None

    def score(p: Path) -> Tuple[int, int, str]:
        parts_lower = [part.lower() for part in p.parts]
        is_release = 0 if "release" in parts_lower else 1
        return (is_release, len(p.parts), str(p))

    matches.sort(key=score)
    return matches[0]


def escape_toml_path(path: Path) -> str:
    """Formata um caminho para inclusão segura em strings TOML."""
    return path.resolve().as_posix()


def patch_toml_general_fields(
    toml_text: str,
    elf_path: Path,
    output_dir: Path,
    ghidra_csv: Optional[Path] = None,
    single_file: Optional[bool] = None,
) -> str:
    """
    Atualiza campos da seção [general] do TOML gerado pelo ps2_analyzer
    para garantir que input e output apontem exatamente para os caminhos do projeto.
    """
    elf_str = escape_toml_path(elf_path)
    out_str = escape_toml_path(output_dir).rstrip("/") + "/"

    def replace_or_keep(text: str, key: str, value_literal: str) -> str:
        pattern = rf'(?m)^(\s*{re.escape(key)}\s*=\s*).*$'
        if re.search(pattern, text):
            return re.sub(pattern, rf"\g<1>{value_literal}", text, count=1)
        return re.sub(
            r"(?m)^(\[general\]\s*\n)",
            rf"\g<1>{key} = {value_literal}\n",
            text,
            count=1,
        )

    updated = replace_or_keep(toml_text, "input", f'"{elf_str}"')
    updated = replace_or_keep(updated, "output", f'"{out_str}"')

    if ghidra_csv is not None:
        updated = replace_or_keep(
            updated, "ghidra_output", f'"{escape_toml_path(ghidra_csv)}"'
        )
    if single_file is not None:
        updated = replace_or_keep(
            updated, "single_file_output", "true" if single_file else "false"
        )

    # Remove falsos positivos de "Potential self-modifying code" gerados pelo
    # ps2_analyzer quando .text e .data compartilham a mesma seção RWX do ELF.
    updated = re.sub(
        r'(?m)^\s*\{[^\n]*#\s*Potential self-modifying code[^\n]*\n',
        "",
        updated,
    )

    return updated


def write_default_toml(
    config_path: Path,
    elf_path: Path,
    output_dir: Path,
    ghidra_csv: Optional[Path] = None,
    single_file: bool = False,
) -> None:
    """Cria uma configuração TOML padrão compatível com PS2Recomp."""
    config_path.parent.mkdir(parents=True, exist_ok=True)
    ghidra_str = escape_toml_path(ghidra_csv) if ghidra_csv else ""
    out_str = escape_toml_path(output_dir).rstrip("/") + "/"
    single_str = "true" if single_file else "false"

    content = (
        "# Configuração gerada automaticamente por scripts/run_recomp.py\n"
        "# Jogo: Altered Beast (Europe) [SLES_530.24]\n\n"
        "[general]\n"
        f'input = "{escape_toml_path(elf_path)}"\n'
        f'ghidra_output = "{ghidra_str}"\n'
        f'output = "{out_str}"\n'
        f"single_file_output = {single_str}\n"
        "patch_syscalls = false\n"
        "patch_cop0 = true\n"
        "patch_cache = true\n"
        "stubs = []\n"
        "skip = []\n\n"
        "[patches]\n"
        "instructions = []\n"
    )
    config_path.write_text(content, encoding="utf-8")


def run_process_capture(cmd: List[str], cwd: Path) -> Tuple[int, str]:
    """Executa um processo exibindo a saída em tempo real e retornando (rc, log)."""
    print(f"[CMD] {' '.join(cmd)}")
    lines: List[str] = []

    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )

    assert proc.stdout is not None
    for line in proc.stdout:
        sys.stdout.write(line)
        lines.append(line)

    rc = proc.wait()
    return rc, "".join(lines)


def analyze_recomp_output(log_text: str) -> Dict[str, List[str]]:
    """
    Classifica linhas relevantes da saída do PS2Recomp para facilitar
    a implementação manual na camada de runtime.
    """
    categories: Dict[str, List[str]] = {
        "warnings": [],
        "unsupported_mips": [],
        "syscalls": [],
        "stubs_todo": [],
        "errors": [],
    }

    for raw_line in log_text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        low = line.lower()

        if any(tok in low for tok in ("unsupported", "unimplemented", "unknown instruction", "unknown opcode", "decode failed")):
            categories["unsupported_mips"].append(line)
        if any(tok in low for tok in ("syscall", "scepad", "scecd", "scegs", "scesif", "scefio")):
            categories["syscalls"].append(line)
        if any(tok in low for tok in ("todo_named", "stub", "skip", "unresolved", "lookupfunction")):
            categories["stubs_todo"].append(line)
        if "warning" in low or "[warn" in low:
            categories["warnings"].append(line)
        if "error" in low or "failed" in low or "exception" in low:
            categories["errors"].append(line)

    # Remove duplicatas preservando a ordem
    for key, items in categories.items():
        seen = set()
        deduped = []
        for item in items:
            if item not in seen:
                seen.add(item)
                deduped.append(item)
        categories[key] = deduped

    return categories


def write_report(
    log_path: Path,
    elf_path: Path,
    recomp_exe: Path,
    analyzer_exe: Optional[Path],
    config_path: Path,
    output_dir: Path,
    analyzer_rc: Optional[int],
    analyzer_out: str,
    recomp_rc: int,
    recomp_out: str,
) -> None:
    """Grava o relatório consolidado em build_recomp_log.txt."""
    combined = f"{analyzer_out}\n{recomp_out}"
    summary = analyze_recomp_output(combined)
    generated_cpp = sorted(output_dir.glob("*.cpp")) if output_dir.exists() else []
    now = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")

    report_lines: List[str] = [
        "=" * 78,
        "RELATÓRIO DE RECOMPILAÇÃO ESTÁTICA — Altered Beast (Europe) [SLES_530.24]",
        "=" * 78,
        f"Data/Hora         : {now}",
        f"ELF de entrada    : {elf_path}",
        f"PS2Recomp exe     : {recomp_exe}",
        f"PS2Analyzer exe   : {analyzer_exe if analyzer_exe else 'Não utilizado'}",
        f"Configuração TOML : {config_path}",
        f"Saída C++         : {output_dir}",
        f"Arquivos .cpp     : {len(generated_cpp)}",
        f"Exit Code Analyzer: {analyzer_rc if analyzer_rc is not None else 'N/A'}",
        f"Exit Code Recomp  : {recomp_rc}",
        "",
        "-" * 78,
        f"1. INSTRUÇÕES MIPS NÃO SUPORTADAS / DECODIFICAÇÃO ({len(summary['unsupported_mips'])})",
        "-" * 78,
    ]
    report_lines.extend(summary["unsupported_mips"] or ["  (Nenhuma ocorrência detectada)"])

    report_lines.extend([
        "",
        "-" * 78,
        f"2. SYSCALLS E BIBLIOTECAS SCE DETECTADAS ({len(summary['syscalls'])})",
        "-" * 78,
    ])
    report_lines.extend(summary["syscalls"] or ["  (Nenhuma ocorrência detectada)"])

    report_lines.extend([
        "",
        "-" * 78,
        f"3. STUBS / SKIPS / FUNÇÕES TODO PARA IMPLEMENTAÇÃO NO RUNTIME ({len(summary['stubs_todo'])})",
        "-" * 78,
    ])
    report_lines.extend(summary["stubs_todo"] or ["  (Nenhuma ocorrência detectada)"])

    report_lines.extend([
        "",
        "-" * 78,
        f"4. AVISOS GERAIS ({len(summary['warnings'])})",
        "-" * 78,
    ])
    report_lines.extend(summary["warnings"] or ["  (Nenhum aviso registrado)"])

    report_lines.extend([
        "",
        "-" * 78,
        f"5. ERROS ({len(summary['errors'])})",
        "-" * 78,
    ])
    report_lines.extend(summary["errors"] or ["  (Nenhum erro registrado)"])

    if analyzer_out.strip():
        report_lines.extend([
            "",
            "=" * 78,
            "LOG COMPLETO DO PS2_ANALYZER",
            "=" * 78,
            analyzer_out.rstrip(),
        ])

    report_lines.extend([
        "",
        "=" * 78,
        "LOG COMPLETO DO PS2_RECOMP",
        "=" * 78,
        recomp_out.rstrip() if recomp_out.strip() else "(Sem saída)",
        "",
    ])

    log_path.parent.mkdir(parents=True, exist_ok=True)
    log_path.write_text("\n".join(report_lines), encoding="utf-8")


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Automatiza a execução do PS2Recomp sobre data/SLES_530.24, "
            "direcionando os arquivos C++ gerados para src/generated/ e "
            "criando o relatório build_recomp_log.txt."
        )
    )
    parser.add_argument(
        "--elf",
        default=str(DEFAULT_ELF),
        help="Caminho para o ELF extraído do PS2 (padrão: data/SLES_530.24).",
    )
    parser.add_argument(
        "--recomp-build-dir",
        default=str(DEFAULT_BUILD_DIR),
        help="Diretório de build do PS2Recomp (padrão: tools/PS2Recomp/build).",
    )
    parser.add_argument(
        "--out",
        default=str(DEFAULT_GENERATED_DIR),
        help="Diretório de destino para os arquivos C++ gerados (padrão: src/generated).",
    )
    parser.add_argument(
        "--config",
        default=None,
        help="Arquivo config.toml personalizado (se omitido, gera automaticamente).",
    )
    parser.add_argument(
        "--ghidra-csv",
        default=None,
        help="Caminho opcional para o CSV de funções exportado pelo Ghidra.",
    )
    parser.add_argument(
        "--single-file",
        action="store_true",
        help="Configura single_file_output = true no TOML.",
    )
    parser.add_argument(
        "--skip-analyzer",
        action="store_true",
        help="Não executa o ps2_analyzer antes do ps2_recomp; gera TOML mínimo.",
    )
    parser.add_argument(
        "--log",
        default=str(DEFAULT_LOG_PATH),
        help="Arquivo de relatório final (padrão: build_recomp_log.txt).",
    )
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    elf_path = Path(args.elf).resolve()
    recomp_build_dir = Path(args.recomp_build_dir).resolve()
    output_dir = Path(args.out).resolve()
    log_path = Path(args.log).resolve()
    ghidra_csv = Path(args.ghidra_csv).resolve() if args.ghidra_csv else None

    # 1. Verificar se data/SLES_530.24 existe
    if not elf_path.is_file():
        print(
            f"[ERRO] Arquivo ELF não encontrado em: {elf_path}\n"
            "Execute primeiro o extrator de ISO:\n"
            '  python scripts/extract_iso.py --iso "caminho/para/AlteredBeast.iso" --out "data/"',
            file=sys.stderr,
        )
        return 1

    if ghidra_csv is not None and not ghidra_csv.is_file():
        print(f"[ERRO] Arquivo CSV do Ghidra não encontrado: {ghidra_csv}", file=sys.stderr)
        return 1

    # 2. Localizar o executável do PS2Recomp (e ps2_analyzer)
    recomp_exe = find_executable(
        recomp_build_dir,
        ["ps2_recomp.exe", "PS2Recomp.exe", "ps2recomp.exe", "ps2_recomp"],
    )
    if recomp_exe is None:
        print(
            f"[ERRO] Executável do PS2Recomp não encontrado em: {recomp_build_dir}\n"
            "Compile o PS2Recomp primeiro:\n"
            "  cmake -S tools/PS2Recomp -B tools/PS2Recomp/build\n"
            "  cmake --build tools/PS2Recomp/build --config Release",
            file=sys.stderr,
        )
        return 1

    analyzer_exe = find_executable(
        recomp_build_dir,
        ["ps2_analyzer.exe", "PS2Analyzer.exe", "ps2_analyzer"],
    )

    output_dir.mkdir(parents=True, exist_ok=True)
    print("=" * 68)
    print("  Altered Beast (Europe) - Automação de Recompilação PS2Recomp")
    print("=" * 68)
    print(f"[INFO] ELF       : {elf_path}")
    print(f"[INFO] PS2Recomp : {recomp_exe}")
    print(f"[INFO] Saída C++ : {output_dir}")
    print(f"[INFO] Relatório : {log_path}")

    analyzer_rc: Optional[int] = None
    analyzer_out = ""

    # 3. Preparar o config.toml
    if args.config:
        config_path = Path(args.config).resolve()
        if not config_path.is_file():
            print(f"[ERRO] Arquivo TOML informado não existe: {config_path}", file=sys.stderr)
            return 1
        print(f"[INFO] Usando configuração TOML existente: {config_path}")
    else:
        config_path = DEFAULT_CONFIG_PATH.resolve()
        config_path.parent.mkdir(parents=True, exist_ok=True)

        if analyzer_exe is not None and not args.skip_analyzer:
            print(f"\n[1/2] Executando analisador de ELF ({analyzer_exe.name})...")
            analyzer_rc, analyzer_out = run_process_capture(
                [str(analyzer_exe), str(elf_path), str(config_path)],
                cwd=PROJECT_ROOT,
            )
            if analyzer_rc != 0 or not config_path.is_file():
                print(
                    "[AVISO] ps2_analyzer falhou ou não gerou TOML; "
                    "usando configuração TOML padrão."
                )
                write_default_toml(
                    config_path,
                    elf_path,
                    output_dir,
                    ghidra_csv=ghidra_csv,
                    single_file=args.single_file,
                )
            else:
                patched = patch_toml_general_fields(
                    config_path.read_text(encoding="utf-8", errors="replace"),
                    elf_path=elf_path,
                    output_dir=output_dir,
                    ghidra_csv=ghidra_csv,
                    single_file=True if args.single_file else None,
                )
                config_path.write_text(patched, encoding="utf-8")
        else:
            print("[INFO] Gerando configuração TOML padrão...")
            write_default_toml(
                config_path,
                elf_path,
                output_dir,
                ghidra_csv=ghidra_csv,
                single_file=args.single_file,
            )

    # 4. Executar o PS2Recomp apontando para o TOML configurado
    print(f"\n[2/2] Executando {recomp_exe.name} com {config_path}...")
    recomp_rc, recomp_out = run_process_capture(
        [str(recomp_exe), str(config_path)],
        cwd=PROJECT_ROOT,
    )

    # 5. Gerar relatório build_recomp_log.txt
    write_report(
        log_path=log_path,
        elf_path=elf_path,
        recomp_exe=recomp_exe,
        analyzer_exe=analyzer_exe if not args.skip_analyzer and not args.config else None,
        config_path=config_path,
        output_dir=output_dir,
        analyzer_rc=analyzer_rc,
        analyzer_out=analyzer_out,
        recomp_rc=recomp_rc,
        recomp_out=recomp_out,
    )

    print(f"\n[INFO] Relatório salvo em: {log_path}")
    if recomp_rc == 0:
        print("[SUCESSO] Recompilação concluída.")
    else:
        print(
            f"[ERRO] PS2Recomp retornou código de saída {recomp_rc}. "
            f"Consulte {log_path} para detalhes.",
            file=sys.stderr,
        )
    return recomp_rc


if __name__ == "__main__":
    raise SystemExit(main())
