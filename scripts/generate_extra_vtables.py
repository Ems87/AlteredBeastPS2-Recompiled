#!/usr/bin/env python3
"""
Descobre todos os alvos de ponteiros de função / vtables na região de dados do
SLES_530.24 (0x0040E618..0x005EB980) que apontam para código real em
0x00140008..0x0040E618 e ainda não constam em src/generated/register_functions.cpp.

Recompila esses alvos via ps2_recomp.exe em src/generated_extra/ sem precisar
recompilar as 6.655 funções já prontas em AlteredBeastGenerated.lib.
"""

from __future__ import annotations

import bisect
import pathlib
import re
import struct
import subprocess
import sys

PROJECT_ROOT = pathlib.Path(__file__).resolve().parent.parent
ELF_PATH = PROJECT_ROOT / "data" / "SLES_530.24"
RECOMP_EXE = PROJECT_ROOT / "tools" / "PS2Recomp" / "build" / "ps2xRecomp" / "Release" / "ps2_recomp.exe"
GEN_DIR = PROJECT_ROOT / "src" / "generated"
MAIN_REG_CPP = GEN_DIR / "register_functions.cpp"
OUT_DIR = PROJECT_ROOT / "src" / "generated_extra"
CSV_PATH = PROJECT_ROOT / "build" / "extra_vtable_map.csv"
TOML_PATH = PROJECT_ROOT / "build" / "extra_vtable_recomp.toml"

CODE_START = 0x00140008
CODE_END = 0x0040E618
DATA_START = 0x0040E618
DATA_END = 0x005EB980


def load_registered_addresses() -> set[int]:
    reg_text = MAIN_REG_CPP.read_text(encoding="utf-8")
    m_base = re.search(r"g_ps2RecompiledFunctionTableBase\s*=\s*0x([0-9a-fA-F]+)u;", reg_text)
    assert m_base is not None
    base = int(m_base.group(1), 16)
    registered: set[int] = set()
    for m in re.finditer(r"\{(\d+)u,\s*(\d+)u,\s*[^}]+\}", reg_text):
        s, c = int(m.group(1)), int(m.group(2))
        for i in range(s, s + c):
            registered.add(base + i * 4)
    return registered


def load_existing_function_starts() -> set[int]:
    starts: set[int] = set()
    for f in GEN_DIR.glob("*.cpp"):
        m = re.search(r"_0x([0-9a-fA-F]+)\.cpp$", f.name)
        if m:
            addr = int(m.group(1), 16)
            if CODE_START <= addr < CODE_END:
                starts.add(addr)
    return starts


def main() -> int:
    data = ELF_PATH.read_bytes()
    (e_shoff,) = struct.unpack_from("<I", data, 32)
    (e_shentsize,) = struct.unpack_from("<H", data, 46)
    _, _, _, sh_addr, sh_offset, _ = struct.unpack_from(
        "<IIIIII", data, e_shoff + 4 * e_shentsize
    )

    def read_u32(addr: int) -> int:
        return struct.unpack_from("<I", data, sh_offset + (addr - sh_addr))[0]

    registered = load_registered_addresses()
    existing_starts = load_existing_function_starts()

    # Coleta todos os ponteiros de função na seção de dados ausentes na tabela
    missing: set[int] = set()
    for a in range(DATA_START, DATA_END, 4):
        v = read_u32(a)
        if CODE_START <= v < CODE_END and (v & 3) == 0 and v not in registered:
            prev1 = read_u32(v - 4)
            prev2 = read_u32(v - 8)
            prev3 = read_u32(v - 12)
            insn0 = read_u32(v)
            if (prev1 == 0 or prev2 == 0x03E00008 or prev3 == 0x03E00008) and insn0 != 0:
                missing.add(v)

    sorted_missing = sorted(missing)
    all_starts = sorted(existing_starts | missing | {CODE_END})
    print(f"[INFO] Encontrados {len(sorted_missing)} alvos indiretos/vtables ausentes.")

    CSV_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for p in OUT_DIR.iterdir():
        if p.is_file():
            p.unlink()

    csv_lines = ["name,start,end,size"]
    for start in sorted_missing:
        idx = bisect.bisect_right(all_starts, start)
        next_start = all_starts[idx] if idx < len(all_starts) else CODE_END
        # Limita o tamanho máximo de cada entrada extra para evitar sobreposição com blocos grandes
        end = min(next_start, start + 0x4000)
        if end > start:
            csv_lines.append(f"vfn_{start:08X},0x{start:08x},0x{end:08x},{end - start}")

    CSV_PATH.write_text("\n".join(csv_lines) + "\n", encoding="utf-8")

    # Usa stubs do recomp_config.toml para evitar chamadas quebradas a funções SCE
    main_toml = (PROJECT_ROOT / "build" / "recomp_config.toml").read_text(encoding="utf-8")
    m_stubs = re.search(r"(?s)(stubs\s*=\s*\[.*?\])", main_toml)
    stubs_block = m_stubs.group(1) if m_stubs else "stubs = []"

    toml_text = (
        "# Configuração dedicada aos alvos de vtables/callbacks indiretos de SLES_530.24\n"
        "[general]\n"
        f'input = "{ELF_PATH.resolve().as_posix()}"\n'
        f'ghidra_output = "{CSV_PATH.resolve().as_posix()}"\n'
        f'output = "{OUT_DIR.resolve().as_posix()}/"\n'
        "single_file_output = false\n"
        "patch_syscalls = false\n"
        "patch_cop0 = true\n"
        "patch_cache = true\n"
        f"{stubs_block}\n"
        "skip = []\n\n"
        "[patches]\n"
        "instructions = []\n"
    )
    TOML_PATH.write_text(toml_text, encoding="utf-8")

    print(f"[INFO] Executando ps2_recomp para {len(sorted_missing)} funções extras...")
    subprocess.call([str(RECOMP_EXE), str(TOML_PATH)], cwd=str(PROJECT_ROOT))

    gen_hdr = OUT_DIR / "ps2_recompiled_functions.h"
    if not gen_hdr.is_file():
        print("[ERRO] Cabeçalho gerado não encontrado em src/generated_extra/.", file=sys.stderr)
        return 1

    # Remove arquivos auxiliares que colidiriam com src/generated/
    for dup in ("register_functions.cpp", "ps2_recompiled_stubs.h"):
        p = OUT_DIR / dup
        if p.exists():
            p.unlink()

    # Mantém apenas funções vfn_* (descarta eventuais stubs sintetizados que já existem em src/generated/)
    hdr_lines_out = [
        "#ifndef AB_EXTRA_FUNCTIONS_H",
        "#define AB_EXTRA_FUNCTIONS_H",
        "#include <cstdint>",
        "struct R5900Context;",
        "class PS2Runtime;",
    ]
    for line in gen_hdr.read_text(encoding="utf-8").splitlines():
        if line.startswith("void vfn_"):
            hdr_lines_out.append(line)
    hdr_lines_out.append("#endif // AB_EXTRA_FUNCTIONS_H")
    (OUT_DIR / "ab_extra_functions.h").write_text("\n".join(hdr_lines_out) + "\n", encoding="utf-8")
    gen_hdr.unlink()

    fn_entries: list[tuple[int, str]] = []
    fn_def_re = re.compile(r"^void\s+(vfn_[0-9A-F]+_0x([0-9a-f]+))\(")
    case_re = re.compile(r"^\s*case\s+0x([0-9a-fA-F]+)u:\s+goto\s+label_")

    kept_cpp = 0
    for cpp in sorted(OUT_DIR.glob("*.cpp")):
        if not cpp.name.startswith("vfn_"):
            cpp.unlink()
            continue
        txt = cpp.read_text(encoding="utf-8")
        cur_fn: str | None = None
        for line in txt.splitlines():
            mf = fn_def_re.match(line)
            if mf:
                cur_fn = mf.group(1)
                fn_entries.append((int(mf.group(2), 16), cur_fn))
                continue
            if cur_fn is not None:
                mc = case_re.match(line)
                if mc:
                    addr = int(mc.group(1), 16)
                    if addr not in registered:
                        fn_entries.append((addr, cur_fn))

        txt = txt.replace(
            "#include <ps2_recompiled_functions.h>",
            '#include "ab_extra_functions.h"\n#include <ps2_recompiled_functions.h>',
        )
        cpp.write_text(txt, encoding="utf-8")
        kept_cpp += 1

    seen: set[int] = set()
    unique_entries: list[tuple[int, str]] = []
    for addr, name in fn_entries:
        if addr not in seen and addr not in registered:
            seen.add(addr)
            unique_entries.append((addr, name))

    reg_lines = [
        "#pragma once",
        '#include "ab_extra_functions.h"',
        '#include "ps2_runtime.h"',
        "",
        "namespace ab_runtime {",
        "struct ExtraFnRegistration {",
        "    uint32_t address;",
        "    PS2Runtime::RecompiledFunction fn;",
        "};",
        "inline constexpr ExtraFnRegistration kAlteredBeastExtraFunctions[] = {",
    ]
    for addr, name in unique_entries:
        reg_lines.append(f"    {{0x{addr:08x}u, {name}}},")
    reg_lines.extend([
        "};",
        "} // namespace ab_runtime",
        "",
    ])
    (OUT_DIR / "ab_extra_register.h").write_text("\n".join(reg_lines), encoding="utf-8")

    print(f"[SUCESSO] {kept_cpp} arquivos vfn_*.cpp e {len(unique_entries)} entradas indiretas prontas em {OUT_DIR}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
