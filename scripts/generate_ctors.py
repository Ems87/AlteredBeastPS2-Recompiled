#!/usr/bin/env python3
"""
Extrai os 39 construtores globais C++ (.ctors) de data/SLES_530.24
(tabela de ponteiros 0x005D7A60..0x005D7AFC -> código em 0x005D4100..0x005D7A60),
gera build/ctors_map.csv + build/ctors_recomp.toml, compila esses construtores
via ps2_recomp.exe em src/generated_ctors/ab_ctors.cpp e gera o cabeçalho
ab_ctors_register.h (incluindo os pontos de retorno internos).
"""

from __future__ import annotations

import pathlib
import re
import struct
import subprocess
import sys

PROJECT_ROOT = pathlib.Path(__file__).resolve().parent.parent
ELF_PATH = PROJECT_ROOT / "data" / "SLES_530.24"
RECOMP_EXE = PROJECT_ROOT / "tools" / "PS2Recomp" / "build" / "ps2xRecomp" / "Release" / "ps2_recomp.exe"
CSV_PATH = PROJECT_ROOT / "build" / "ctors_map.csv"
TOML_PATH = PROJECT_ROOT / "build" / "ctors_recomp.toml"
OUT_DIR = PROJECT_ROOT / "src" / "generated_ctors"
MAIN_REG_CPP = PROJECT_ROOT / "src" / "generated" / "register_functions.cpp"

CTORS_TABLE_START = 0x005D7A60
CTORS_TABLE_END = 0x005D7AFC
CTORS_CODE_END = 0x005D7A60


def read_ctor_addresses() -> list[int]:
    data = ELF_PATH.read_bytes()
    (e_shoff,) = struct.unpack_from("<I", data, 32)
    (e_shentsize,) = struct.unpack_from("<H", data, 46)
    _, _, _, sh_addr, sh_offset, _ = struct.unpack_from(
        "<IIIIII", data, e_shoff + 4 * e_shentsize
    )

    ptrs: list[int] = []
    for addr in range(CTORS_TABLE_START, CTORS_TABLE_END, 4):
        (val,) = struct.unpack_from("<I", data, sh_offset + (addr - sh_addr))
        if val != 0:
            ptrs.append(val)
    return sorted(set(ptrs))


def expand_main_function_table_end(new_end: int) -> None:
    """Expande o limite superior de g_ps2RecompiledFunctionTable em register_functions.cpp."""
    if not MAIN_REG_CPP.is_file():
        return
    text = MAIN_REG_CPP.read_text(encoding="utf-8")
    m_base = re.search(r"g_ps2RecompiledFunctionTableBase\s*=\s*0x([0-9a-fA-F]+)u;", text)
    if not m_base:
        return
    base = int(m_base.group(1), 16)
    new_slots = (new_end - base) >> 2

    text = re.sub(
        r"(g_ps2RecompiledFunctionTableEnd\s*=\s*)0x[0-9a-fA-F]+u;",
        rf"\g<1>0x{new_end:x}u;",
        text,
        count=1,
    )
    text = re.sub(
        r"(g_ps2RecompiledFunctionTableSlotCount\s*=\s*)\d+u;",
        rf"\g<1>{new_slots}u;",
        text,
        count=1,
    )
    text = re.sub(
        r"(g_ps2RecompiledFunctionTable\[)\d+u(\]\s*=\s*\{\};)",
        rf"\g<1>{new_slots}u\g<2>",
        text,
        count=1,
    )
    MAIN_REG_CPP.write_text(text, encoding="utf-8")
    print(f"[OK] Tabela principal expandida até 0x{new_end:08X} ({new_slots} slots).")


def main() -> int:
    ptrs = read_ctor_addresses()
    if not ptrs:
        print("[ERRO] Nenhum construtor encontrado na tabela .ctors.", file=sys.stderr)
        return 1

    CSV_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for p in OUT_DIR.iterdir():
        if p.is_file():
            p.unlink()

    csv_lines = ["name,start,end,size"]
    for i, start in enumerate(ptrs):
        end = ptrs[i + 1] if (i + 1 < len(ptrs)) else CTORS_CODE_END
        csv_lines.append(f"ctor_{start:08X},0x{start:08x},0x{end:08x},{end - start}")
    CSV_PATH.write_text("\n".join(csv_lines) + "\n", encoding="utf-8")

    toml_text = (
        "# Configuração dedicada aos 39 construtores globais C++ (.ctors) de SLES_530.24\n"
        "[general]\n"
        f'input = "{ELF_PATH.resolve().as_posix()}"\n'
        f'ghidra_output = "{CSV_PATH.resolve().as_posix()}"\n'
        f'output = "{OUT_DIR.resolve().as_posix()}/"\n'
        "single_file_output = true\n"
        "patch_syscalls = false\n"
        "patch_cop0 = true\n"
        "patch_cache = true\n"
        "stubs = []\n"
        "skip = []\n\n"
        "[patches]\n"
        "instructions = []\n"
    )
    TOML_PATH.write_text(toml_text, encoding="utf-8")

    print(f"[INFO] Executando ps2_recomp para os {len(ptrs)} construtores...")
    subprocess.call([str(RECOMP_EXE), str(TOML_PATH)], cwd=str(PROJECT_ROOT))

    gen_cpp = OUT_DIR / "ps2_recompiled_functions.cpp"
    gen_hdr = OUT_DIR / "ps2_recompiled_functions.h"
    if not gen_cpp.is_file() or not gen_hdr.is_file():
        print("[ERRO] Arquivos gerados dos construtores não encontrados.", file=sys.stderr)
        return 1

    # Remove register_functions.cpp se existir
    dup_reg = OUT_DIR / "register_functions.cpp"
    if dup_reg.exists():
        dup_reg.unlink()

    # Renomeia header com guarda própria para não colidir com src/generated/ps2_recompiled_functions.h
    hdr_text = gen_hdr.read_text(encoding="utf-8")
    hdr_text = hdr_text.replace("PS2_RECOMPILED_FUNCTIONS_H", "AB_CTORS_FUNCTIONS_H")
    (OUT_DIR / "ab_ctors_functions.h").write_text(hdr_text, encoding="utf-8")
    gen_hdr.unlink()

    # Extrai cada função e seus pontos de retorno (case 0x...u: goto label_...)
    cpp_text = gen_cpp.read_text(encoding="utf-8")
    fn_entries: list[tuple[int, str]] = []
    current_fn: str | None = None
    fn_def_re = re.compile(r"^void\s+(ctor_[0-9A-F]+_0x([0-9a-f]+))\(")
    case_re = re.compile(r"^\s*case\s+0x([0-9a-fA-F]+)u:\s+goto\s+label_")

    for line in cpp_text.splitlines():
        mf = fn_def_re.match(line)
        if mf:
            current_fn = mf.group(1)
            fn_entries.append((int(mf.group(2), 16), current_fn))
            continue
        if current_fn is not None:
            mc = case_re.match(line)
            if mc:
                fn_entries.append((int(mc.group(1), 16), current_fn))

    # Ajusta includes no arquivo C++ combinado e renomeia para ab_ctors.cpp
    cpp_text = cpp_text.replace(
        "#include <ps2_recompiled_functions.h>",
        '#include "ab_ctors_functions.h"\n#include <ps2_recompiled_functions.h>',
    )
    (OUT_DIR / "ab_ctors.cpp").write_text(cpp_text, encoding="utf-8")
    gen_cpp.unlink()

    # Deduplica entradas mantendo a ordem
    seen: set[int] = set()
    unique_entries: list[tuple[int, str]] = []
    for addr, name in fn_entries:
        if addr not in seen:
            seen.add(addr)
            unique_entries.append((addr, name))

    reg_lines = [
        "#pragma once",
        '#include "ab_ctors_functions.h"',
        '#include "ps2_runtime.h"',
        "",
        "namespace ab_runtime {",
        "struct CtorRegistration {",
        "    uint32_t address;",
        "    PS2Runtime::RecompiledFunction fn;",
        "};",
        "inline constexpr CtorRegistration kAlteredBeastCtors[] = {",
    ]
    for addr, name in unique_entries:
        reg_lines.append(f"    {{0x{addr:08x}u, {name}}},")
    reg_lines.extend([
        "};",
        "} // namespace ab_runtime",
        "",
    ])
    (OUT_DIR / "ab_ctors_register.h").write_text("\n".join(reg_lines), encoding="utf-8")

    expand_main_function_table_end(CTORS_CODE_END)
    print(f"[SUCESSO] {len(ptrs)} construtores + {len(unique_entries) - len(ptrs)} pontos de retorno prontos em {OUT_DIR}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
