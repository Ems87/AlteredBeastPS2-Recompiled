#!/usr/bin/env python3
"""
Filtra funções falsas da região .rodata/.data (endereços >= 0x0040E618) no
SLES_530.24, atualiza o campo `skip` de build/recomp_config.toml, limpa
src/generated/ e compacta entradas contíguas repetidas em register_functions.cpp.
"""

from __future__ import annotations

import pathlib
import re
import subprocess
import sys

PROJECT_ROOT = pathlib.Path(__file__).resolve().parent.parent
GEN_DIR = PROJECT_ROOT / "src" / "generated"
TOML_PATH = PROJECT_ROOT / "build" / "recomp_config.toml"
DATA_REGION_START = 0x0040E618


def update_skip_list() -> int:
    skip_names = []
    for f in sorted(GEN_DIR.glob("*.cpp")):
        m = re.match(r"^(.+)_0x([0-9a-fA-F]+)\.cpp$", f.name)
        if m and int(m.group(2), 16) >= DATA_REGION_START:
            skip_names.append(m.group(1))
    skip_names = sorted(set(skip_names))

    if not skip_names:
        print("[INFO] Nenhum arquivo >= 0x0040E618 encontrado em src/generated/.")
        return 0

    text = TOML_PATH.read_text(encoding="utf-8")
    skip_block = "skip = [\n" + "".join(f'  "{name}",\n' for name in skip_names) + "]"
    new_text, count = re.subn(
        r"(?m)^skip\s*=\s*\[[^\]]*\]", skip_block, text, count=1
    )
    if count == 0:
        raise RuntimeError("Campo 'skip = [...]' não encontrado em recomp_config.toml")

    TOML_PATH.write_text(new_text, encoding="utf-8")
    print(f"[OK] {len(skip_names)} falsas funções da região de dados (>= 0x{DATA_REGION_START:08X}) adicionadas a 'skip'.")
    return len(skip_names)


def clear_generated() -> None:
    removed = 0
    for p in GEN_DIR.iterdir():
        if p.is_file():
            p.unlink()
            removed += 1
    print(f"[OK] Removidos {removed} arquivos antigos de src/generated/.")


def compact_register_functions() -> None:
    """
    Substitui as atribuições repetitivas no construtor de register_functions.cpp
    por uma tabela estática de intervalos {start, count, fn} percorrida por um
    único loop `for`. Isso reduz drasticamente o tamanho do arquivo, acelera a
    compilação e elimina estouro de pilha (0xC00000FD) no inicializador estático.
    """
    reg_path = GEN_DIR / "register_functions.cpp"
    if not reg_path.is_file():
        return

    orig_size = reg_path.stat().st_size
    lines = reg_path.read_text(encoding="utf-8").splitlines()

    assign_re = re.compile(
        r"^\s*g_ps2RecompiledFunctionTable\[(\d+)\]\s*=\s*([^;]+);\s*(?://.*)?$"
    )
    fill_re = re.compile(
        r"^\s*std::fill_n\(&g_ps2RecompiledFunctionTable\[(\d+)\],\s*(\d+)u?,\s*([^)]+)\);\s*$"
    )

    header_lines = []
    in_namespace = False
    ranges = []  # list of [start, count, fn]

    for line in lines:
        if not in_namespace:
            if line.strip().startswith("namespace {"):
                in_namespace = True
                continue
            header_lines.append(line)
            continue

        m = assign_re.match(line)
        if m:
            idx, fn = int(m.group(1)), m.group(2).strip()
            if ranges and ranges[-1][2] == fn and ranges[-1][0] + ranges[-1][1] == idx:
                ranges[-1][1] += 1
            else:
                ranges.append([idx, 1, fn])
            continue

        mf = fill_re.match(line)
        if mf:
            idx, cnt, fn = int(mf.group(1)), int(mf.group(2)), mf.group(3).strip()
            if ranges and ranges[-1][2] == fn and ranges[-1][0] + ranges[-1][1] == idx:
                ranges[-1][1] += cnt
            else:
                ranges.append([idx, cnt, fn])
            continue

    if not ranges:
        print("[INFO] register_functions.cpp já está no formato compacto de tabela.")
        return

    out_lines = list(header_lines)
    out_lines.extend([
        "namespace {",
        "struct FunctionTableRange {",
        "    uint32_t start;",
        "    uint32_t count;",
        "    PS2Runtime::RecompiledFunction fn;",
        "};",
        "",
        "static const FunctionTableRange kGeneratedTableRanges[] = {",
    ])
    for start, count, fn in ranges:
        out_lines.append(f"    {{{start}u, {count}u, {fn}}},")
    out_lines.extend([
        "};",
        "",
        "struct GeneratedFunctionTableInitializer {",
        "    GeneratedFunctionTableInitializer() {",
        "        for (const auto& entry : kGeneratedTableRanges) {",
        "            for (uint32_t i = 0; i < entry.count; ++i) {",
        "                g_ps2RecompiledFunctionTable[entry.start + i] = entry.fn;",
        "            }",
        "        }",
        "    }",
        "};",
        "static const GeneratedFunctionTableInitializer g_generatedFunctionTableInitializer;",
        "}",
    ])

    reg_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8")
    new_size = reg_path.stat().st_size
    print(
        f"[OK] register_functions.cpp compactado em tabela estática: "
        f"{orig_size / (1024*1024):.2f} MB -> {new_size / (1024*1024):.2f} MB "
        f"({len(ranges)} intervalos)"
    )


def main() -> int:
    update_skip_list()
    clear_generated()

    rc = subprocess.call(
        [sys.executable, str(PROJECT_ROOT / "scripts" / "run_recomp.py"), "--config", str(TOML_PATH)],
        cwd=str(PROJECT_ROOT),
    )
    if rc != 0:
        return rc

    compact_register_functions()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
