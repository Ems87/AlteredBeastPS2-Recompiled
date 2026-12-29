#!/usr/bin/env python3
"""
Modular VU1-to-C++ static recompiler for PS2 VU1 microprograms captured in %TEMP%.
Splits each microprogram into small basic-block functions so MSVC /O2 can fully
optimize each block with SSE2/register allocation (no giant single-function goto soup).

Generates build/vu1_recomp/ps2_vu1_recomp_gen.inc (never committed to git).
"""
import glob
import os
import pathlib
import struct

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT_PATH = ROOT / "build" / "vu1_recomp" / "ps2_vu1_recomp_gen.inc"


def fnv1a64(data: bytes) -> int:
    h = 14695981039346656037
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def s11(instr: int) -> int:
    v = instr & 0x7FF
    return v - 0x800 if (v & 0x400) else v


def s5(instr: int) -> int:
    v = (instr >> 6) & 0x1F
    return v - 0x20 if (v & 0x10) else v


def lane_assign(dst: str, src: str, dest: int) -> list[str]:
    if dest == 0xF:
        return [f"{dst}[0]={src}[0]; {dst}[1]={src}[1]; {dst}[2]={src}[2]; {dst}[3]={src}[3];"]
    out = []
    for c in range(4):
        if dest & (0x8 >> c):
            out.append(f"{dst}[{c}]={src}[{c}];")
    return out


def emit_upper(hi: int) -> tuple[list[str], int]:
    """Returns (lines, written_vf_reg_or_0)."""
    if (hi & 0x07FFFFFF) == 0x000002FF:
        return ([], 0)
    dest = (hi >> 21) & 0xF
    ft = (hi >> 16) & 0x1F
    fs = (hi >> 11) & 0x1F
    fd = (hi >> 6) & 0x1F
    op = hi & 0x3F
    bc = op & 3

    def fmac_wr(target: str, expr_fn) -> list[str]:
        if dest == 0:
            return []
        out = ["{ float _r[4];"]
        for c in range(4):
            if dest & (0x8 >> c):
                out.append(f"  _r[{c}] = {expr_fn(c)};")
        out.extend("  " + x for x in lane_assign(target, "_r", dest))
        out.append(f"  vu1_rc_fmac_flags(ctx, _r, {dest}u); }}")
        return out

    if op < 0x3C:
        if 0x00 <= op <= 0x03: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] + vf[{ft}][{bc}]"), fd)
        if 0x04 <= op <= 0x07: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] - vf[{ft}][{bc}]"), fd)
        if 0x08 <= op <= 0x0B: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] + vf[{fs}][{c}] * vf[{ft}][{bc}]"), fd)
        if 0x0C <= op <= 0x0F: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] - vf[{fs}][{c}] * vf[{ft}][{bc}]"), fd)
        if 0x10 <= op <= 0x13:
            out = [f"{{ float _r[4]; float _bc=vf[{ft}][{bc}];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] > _bc) ? vf[{fs}][{c}] : _bc;")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)
        if 0x14 <= op <= 0x17:
            out = [f"{{ float _r[4]; float _bc=vf[{ft}][{bc}];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] < _bc) ? vf[{fs}][{c}] : _bc;")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)
        if 0x18 <= op <= 0x1B: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] * vf[{ft}][{bc}]"), fd)
        if op == 0x1C: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] * st.q"), fd)
        if op == 0x1D:
            out = ["{ float _r[4];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] > st.i) ? vf[{fs}][{c}] : st.i;")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)
        if op == 0x1E: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] * st.i"), fd)
        if op == 0x1F:
            out = ["{ float _r[4];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] < st.i) ? vf[{fs}][{c}] : st.i;")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)
        if op == 0x20: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] + st.q"), fd)
        if op == 0x21: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] + vf[{fs}][{c}] * st.q"), fd)
        if op == 0x22: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] + st.i"), fd)
        if op == 0x23: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] + vf[{fs}][{c}] * st.i"), fd)
        if op == 0x24: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] - st.q"), fd)
        if op == 0x25: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] - vf[{fs}][{c}] * st.q"), fd)
        if op == 0x26: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] - st.i"), fd)
        if op == 0x27: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] - vf[{fs}][{c}] * st.i"), fd)
        if op == 0x28: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] + vf[{ft}][{c}]"), fd)
        if op == 0x29: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] + vf[{fs}][{c}] * vf[{ft}][{c}]"), fd)
        if op == 0x2A: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] * vf[{ft}][{c}]"), fd)
        if op == 0x2B:
            out = ["{ float _r[4];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] > vf[{ft}][{c}]) ? vf[{fs}][{c}] : vf[{ft}][{c}];")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)
        if op == 0x2C: return (fmac_wr(f"vf[{fd}]", lambda c: f"vf[{fs}][{c}] - vf[{ft}][{c}]"), fd)
        if op == 0x2D: return (fmac_wr(f"vf[{fd}]", lambda c: f"acc[{c}] - vf[{fs}][{c}] * vf[{ft}][{c}]"), fd)
        if op == 0x2E:
            ex = [f"acc[0] - vf[{fs}][1]*vf[{ft}][2]", f"acc[1] - vf[{fs}][2]*vf[{ft}][0]", f"acc[2] - vf[{fs}][0]*vf[{ft}][1]", "0.0f"]
            return (fmac_wr(f"vf[{fd}]", lambda c: ex[c]), fd)
        if op == 0x2F:
            out = ["{ float _r[4];"]
            for c in range(4):
                if dest & (0x8 >> c): out.append(f"  _r[{c}] = (vf[{fs}][{c}] < vf[{ft}][{c}]) ? vf[{fs}][{c}] : vf[{ft}][{c}];")
            out.extend("  " + x for x in lane_assign(f"vf[{fd}]", "_r", dest))
            out.append("}")
            return (out, fd)

    sp = (hi & 3) | ((hi >> 4) & 0x7C)
    sbc = sp & 3
    if 0x00 <= sp <= 0x03: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] + vf[{ft}][{sbc}]"), 0)
    if 0x04 <= sp <= 0x07: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] - vf[{ft}][{sbc}]"), 0)
    if 0x08 <= sp <= 0x0B: return (fmac_wr("acc", lambda c: f"acc[{c}] + vf[{fs}][{c}] * vf[{ft}][{sbc}]"), 0)
    if 0x0C <= sp <= 0x0F: return (fmac_wr("acc", lambda c: f"acc[{c}] - vf[{fs}][{c}] * vf[{ft}][{sbc}]"), 0)
    if 0x10 <= sp <= 0x13:
        sc = {0x10: "1.0f", 0x11: "(1.0f/16.0f)", 0x12: "(1.0f/4096.0f)", 0x13: "(1.0f/32768.0f)"}[sp]
        out = ["{ float _r[4]; int32_t _iv;"]
        for c in range(4):
            if dest & (0x8 >> c): out.append(f"  std::memcpy(&_iv, &vf[{fs}][{c}], 4); _r[{c}] = (float)_iv * {sc};")
        out.extend("  " + x for x in lane_assign(f"vf[{ft}]", "_r", dest))
        out.append("}")
        return (out, ft)
    if 0x14 <= sp <= 0x17:
        sc = {0x14: "1.0f", 0x15: "16.0f", 0x16: "4096.0f", 0x17: "32768.0f"}[sp]
        out = ["{ float _r[4]; int32_t _iv;"]
        for c in range(4):
            if dest & (0x8 >> c): out.append(f"  _iv = vu1_rc_ftoi(vf[{fs}][{c}], {sc}); std::memcpy(&_r[{c}], &_iv, 4);")
        out.extend("  " + x for x in lane_assign(f"vf[{ft}]", "_r", dest))
        out.append("}")
        return (out, ft)
    if 0x18 <= sp <= 0x1B: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] * vf[{ft}][{sbc}]"), 0)
    if sp == 0x1C: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] * st.q"), 0)
    if sp == 0x1D:
        out = ["{ float _r[4];"]
        for c in range(4):
            if dest & (0x8 >> c): out.append(f"  _r[{c}] = std::fabs(vf[{fs}][{c}]);")
        out.extend("  " + x for x in lane_assign(f"vf[{ft}]", "_r", dest))
        out.append("}")
        return (out, ft)
    if sp == 0x1E: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] * st.i"), 0)
    if sp == 0x1F: return ([f"vu1_rc_clip(ctx, vf[{fs}], vf[{ft}][3]);"], 0)
    if sp == 0x20: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] + st.q"), 0)
    if sp == 0x21: return (fmac_wr("acc", lambda c: f"acc[{c}] + vf[{fs}][{c}] * st.q"), 0)
    if sp == 0x22: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] + st.i"), 0)
    if sp == 0x23: return (fmac_wr("acc", lambda c: f"acc[{c}] + vf[{fs}][{c}] * st.i"), 0)
    if sp == 0x24: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] - st.q"), 0)
    if sp == 0x25: return (fmac_wr("acc", lambda c: f"acc[{c}] - vf[{fs}][{c}] * st.q"), 0)
    if sp == 0x26: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] - st.i"), 0)
    if sp == 0x27: return (fmac_wr("acc", lambda c: f"acc[{c}] - vf[{fs}][{c}] * st.i"), 0)
    if sp == 0x28: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] + vf[{ft}][{c}]"), 0)
    if sp == 0x29: return (fmac_wr("acc", lambda c: f"acc[{c}] + vf[{fs}][{c}] * vf[{ft}][{c}]"), 0)
    if sp == 0x2A: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] * vf[{ft}][{c}]"), 0)
    if sp == 0x2C: return (fmac_wr("acc", lambda c: f"vf[{fs}][{c}] - vf[{ft}][{c}]"), 0)
    if sp == 0x2D: return (fmac_wr("acc", lambda c: f"acc[{c}] - vf[{fs}][{c}] * vf[{ft}][{c}]"), 0)
    if sp == 0x2E:
        ex = [f"vf[{fs}][1]*vf[{ft}][2]", f"vf[{fs}][2]*vf[{ft}][0]", f"vf[{fs}][0]*vf[{ft}][1]", "0.0f"]
        return (fmac_wr("acc", lambda c: ex[c]), 0)
    if sp in (0x2F, 0x30): return ([], 0)
    return ([f"ctx.vu.execUpper(0x{hi:08x}u);"], 0)


def emit_lower(lo: int, hi: int, pc: int, code_size: int) -> tuple[list[str], dict | None, int]:
    if (hi & 0x80000000) != 0:
        return ([f"{{ uint32_t _ib=0x{lo:08x}u; std::memcpy(&st.i, &_ib, 4); }}"], None, 0)
    if lo == 0 or lo == 0x8000033C:
        return ([], None, 0)

    op_hi = (lo >> 25) & 0x7F
    vf_t = (lo >> 16) & 0x1F
    vf_s = (lo >> 11) & 0x1F
    vi_t = (lo >> 16) & 0x1F
    vi_s = (lo >> 11) & 0x1F
    vi_d = (lo >> 6) & 0x1F
    dest = (lo >> 21) & 0xF
    imm11 = s11(lo)
    imm12 = (((lo >> 21) & 1) << 11) | (lo & 0x7FF)
    imm15 = ((lo >> 10) & 0x7800) | (lo & 0x7FF)
    imm24 = lo & 0xFFFFFF
    tgt = (pc + 8 + imm11 * 8) & (code_size - 1)

    if op_hi == 0x00:
        out = [f"{{ uint32_t _a = ((uint32_t)(int16_t)(vi[{vi_s}] + ({imm11}))) * 16u & _dm; float _t[4]; std::memcpy(_t, vd + _a, 16);"]
        out.extend("  " + x for x in lane_assign(f"vf[{vf_t}]", "_t", dest))
        out.append("}")
        return (out, None, 0)
    if op_hi == 0x01:
        if dest == 0xF:
            return ([f"{{ uint32_t _a = ((uint32_t)(int16_t)(vi[{vi_t}] + ({imm11}))) * 16u & _dm; std::memcpy(vd + _a, vf[{vf_s}], 16); }}"], None, 0)
        out = [f"{{ uint32_t _a = ((uint32_t)(int16_t)(vi[{vi_t}] + ({imm11}))) * 16u & _dm; float _t[4]; std::memcpy(_t, vd + _a, 16);"]
        out.extend("  " + x for x in lane_assign("_t", f"vf[{vf_s}]", dest))
        out.append("  std::memcpy(vd + _a, _t, 16); }")
        return (out, None, 0)
    if op_hi == 0x04:
        if vi_t == 0: return ([], None, 0)
        off = 0 if (dest & 8) else 4 if (dest & 4) else 8 if (dest & 2) else 12
        return ([f"{{ uint32_t _a = ((uint32_t)(int16_t)(vi[{vi_s}] + ({imm11}))) * 16u & _dm; uint16_t _v; std::memcpy(&_v, vd + _a + {off}, 2); vi[{vi_t}] = (int16_t)_v; }}"], None, 0)
    if op_hi == 0x05:
        out = [f"{{ uint32_t _a = ((uint32_t)(int16_t)(vi[{vi_s}] + ({imm11}))) * 16u & _dm; uint32_t _v = (uint32_t)(uint16_t)vi[{vi_t}];"]
        for c in range(4):
            if dest & (0x8 >> c): out.append(f"  std::memcpy(vd + _a + {c*4}, &_v, 4);")
        out.append("}")
        return (out, None, 0)
    if op_hi in (0x08, 0x09):
        if vi_t == 0: return ([], None, 0)
        return ([f"vi[{vi_t}] = (int16_t)(vi[{vi_s}] {'+' if op_hi == 0x08 else '-'} {imm15});"], None, vi_t)
    if op_hi == 0x10: return ([f"vi[1] = ((st.clip & 0xFFFFFFu) == 0x{imm24:06x}u) ? 1 : 0;"], None, 0)
    if op_hi == 0x11: return ([f"ctx.cq.head = ctx.cq.tail = 0u; st.clip = 0x{imm24:06x}u;"], None, 0)
    if op_hi == 0x12: return ([f"vi[1] = ((st.clip & 0x{imm24:06x}u) != 0u) ? 1 : 0;"], None, 0)
    if op_hi == 0x13: return ([f"vi[1] = ((st.clip | 0x{imm24:06x}u) == 0xFFFFFFu) ? 1 : 0;"], None, 0)
    if op_hi == 0x14: return ([f"vi[{vi_t}] = ((st.status & 0xFFFu) == 0x{imm12:03x}u) ? 1 : 0;"] if vi_t else [], None, 0)
    if op_hi == 0x16: return ([f"vi[{vi_t}] = (int32_t)(st.status & 0x{imm12:03x}u);"] if vi_t else [], None, 0)
    if op_hi == 0x17: return ([f"vi[{vi_t}] = (int32_t)(st.status | 0x{imm12:03x}u);"] if vi_t else [], None, 0)
    if op_hi == 0x18: return ([f"vi[{vi_t}] = ((st.mac & 0xFFFFu) == (uint32_t)(uint16_t)vi[{vi_s}]) ? 1 : 0;"] if vi_t else [], None, 0)
    if op_hi == 0x1A: return ([f"vi[{vi_t}] = (int32_t)(st.mac & (uint32_t)(uint16_t)vi[{vi_s}]);"] if vi_t else [], None, 0)
    if op_hi == 0x1B: return ([f"vi[{vi_t}] = (int32_t)(st.mac | (uint32_t)(uint16_t)vi[{vi_s}]);"] if vi_t else [], None, 0)
    if op_hi == 0x1C: return ([f"vi[{vi_t}] = (int32_t)(st.clip & 0xFFFu);"] if vi_t else [], None, 0)
    if op_hi == 0x20: return ([], {"kind": "B", "target": tgt}, 0)
    if op_hi == 0x21: return ([f"vi[{vi_t}] = {(pc + 16) // 8};"] if vi_t else [], {"kind": "B", "target": tgt}, 0)
    if op_hi == 0x24: return ([], {"kind": "JR", "reg": vi_s}, 0)
    if op_hi == 0x25: return ([f"vi[{vi_t}] = {(pc + 16) // 8};"] if vi_t else [], {"kind": "JR", "reg": vi_s}, 0)
    if op_hi in (0x28, 0x29):
        cmp = "==" if op_hi == 0x28 else "!="
        return ([], {"kind": "COND", "cond": f"((int16_t)ctx.bvi({vi_s}) {cmp} (int16_t)ctx.bvi({vi_t}))", "target": tgt}, 0)
    if op_hi == 0x2C: return ([], {"kind": "COND", "cond": f"((int16_t)ctx.bvi({vi_s}) < 0)", "target": tgt}, 0)
    if op_hi == 0x2D: return ([], {"kind": "COND", "cond": f"((int16_t)ctx.bvi({vi_s}) > 0)", "target": tgt}, 0)
    if op_hi == 0x2E: return ([], {"kind": "COND", "cond": f"((int16_t)ctx.bvi({vi_s}) <= 0)", "target": tgt}, 0)
    if op_hi == 0x2F: return ([], {"kind": "COND", "cond": f"((int16_t)ctx.bvi({vi_s}) >= 0)", "target": tgt}, 0)
    if op_hi == 0x40:
        d = lo & 0x3F
        if d == 0x30: return ([f"vi[{vi_d}] = (int16_t)(vi[{vi_s}] + vi[{vi_t}]);"] if vi_d else [], None, vi_d)
        if d == 0x31: return ([f"vi[{vi_d}] = (int16_t)(vi[{vi_s}] - vi[{vi_t}]);"] if vi_d else [], None, vi_d)
        if d == 0x32: return ([f"vi[{vi_t}] = (int16_t)(vi[{vi_s}] + ({s5(lo)}));"] if vi_t else [], None, vi_t)
        if d == 0x34: return ([f"vi[{vi_d}] = vi[{vi_s}] & vi[{vi_t}];"] if vi_d else [], None, vi_d)
        if d == 0x35: return ([f"vi[{vi_d}] = vi[{vi_s}] | vi[{vi_t}];"] if vi_d else [], None, vi_d)
        if d >= 0x3C:
            sp = (lo & 3) | ((lo >> 4) & 0x7C)
            if sp == 0x30:
                out = [f"{{ float _t[4]; std::memcpy(_t, vf[{vf_s}], 16);"]
                out.extend("  " + x for x in lane_assign(f"vf[{vf_t}]", "_t", dest))
                out.append("}")
                return (out, None, 0)
            if sp == 0x31:
                out = [f"{{ float _t[4]={{vf[{vf_s}][1], vf[{vf_s}][2], vf[{vf_s}][3], vf[{vf_s}][0]}};"]
                out.extend("  " + x for x in lane_assign(f"vf[{vf_t}]", "_t", dest))
                out.append("}")
                return (out, None, 0)
            if sp == 0x34:
                out = [f"{{ uint32_t _a = ((uint32_t)(uint16_t)vi[{vi_s}]) * 16u & _dm; float _t[4]; std::memcpy(_t, vd + _a, 16);"]
                out.extend("  " + x for x in lane_assign(f"vf[{vf_t}]", "_t", dest))
                if vi_s != 0: out.append(f"  vi[{vi_s}] = (int16_t)(vi[{vi_s}] + 1);")
                out.append("}")
                return (out, None, vi_s)
            if sp == 0x35:
                out = [f"{{ uint32_t _a = ((uint32_t)(uint16_t)vi[{vi_t}]) * 16u & _dm;"]
                if dest == 0xF: out.append(f"  std::memcpy(vd + _a, vf[{vf_s}], 16);")
                else:
                    out.append("  float _t[4]; std::memcpy(_t, vd + _a, 16);")
                    out.extend("  " + x for x in lane_assign("_t", f"vf[{vf_s}]", dest))
                    out.append("  std::memcpy(vd + _a, _t, 16);")
                if vi_t != 0: out.append(f"  vi[{vi_t}] = (int16_t)(vi[{vi_t}] + 1);")
                out.append("}")
                return (out, None, vi_t)
            if sp == 0x36:
                out = ["{"]
                if vi_s != 0: out.append(f"  vi[{vi_s}] = (int16_t)(vi[{vi_s}] - 1);")
                out.append(f"  uint32_t _a = ((uint32_t)(uint16_t)vi[{vi_s}]) * 16u & _dm; float _t[4]; std::memcpy(_t, vd + _a, 16);")
                out.extend("  " + x for x in lane_assign(f"vf[{vf_t}]", "_t", dest))
                out.append("}")
                return (out, None, vi_s)
            if sp == 0x37:
                out = ["{"]
                if vi_t != 0: out.append(f"  vi[{vi_t}] = (int16_t)(vi[{vi_t}] - 1);")
                out.append(f"  uint32_t _a = ((uint32_t)(uint16_t)vi[{vi_t}]) * 16u & _dm;")
                if dest == 0xF: out.append(f"  std::memcpy(vd + _a, vf[{vf_s}], 16);")
                else:
                    out.append("  float _t[4]; std::memcpy(_t, vd + _a, 16);")
                    out.extend("  " + x for x in lane_assign("_t", f"vf[{vf_s}]", dest))
                    out.append("  std::memcpy(vd + _a, _t, 16);")
                out.append("}")
                return (out, None, vi_t)
            if sp == 0x38: return ([f"vu1_rc_div(ctx, vf[{vf_s}][{(lo>>21)&3}], vf[{vf_t}][{(lo>>23)&3}]);"], None, 0)
            if sp == 0x39: return ([f"vu1_rc_sqrt(ctx, vf[{vf_t}][{(lo>>23)&3}]);"], None, 0)
            if sp == 0x3A: return ([f"vu1_rc_rsqrt(ctx, vf[{vf_s}][{(lo>>21)&3}], vf[{vf_t}][{(lo>>23)&3}]);"], None, 0)
            if sp == 0x3B: return ([f"ctx.fdiv.wait(ctx.cyc, st); ctx.commit(ctx.cyc);"], None, 0)
            if sp == 0x3C:
                if vi_t == 0: return ([], None, 0)
                return ([f"{{ uint32_t _u; std::memcpy(&_u, &vf[{vf_s}][{(lo>>21)&3}], 4); vi[{vi_t}] = (int16_t)(_u & 0xFFFFu); }}"], None, vi_t)
            if sp == 0x3D:
                out = [f"{{ float _f; int32_t _iv = (int16_t)vi[{vi_s}]; std::memcpy(&_f, &_iv, 4);"]
                for c in range(4):
                    if dest & (0x8 >> c): out.append(f"  vf[{vf_t}][{c}] = _f;")
                out.append("}")
                return (out, None, 0)
            if sp == 0x64:
                return ([f"{{ float _p = st.p;"] + [f"  vf[{vf_t}][{c}] = _p;" for c in range(4) if (dest & (0x8 >> c))] + ["}"], None, 0)
            if sp == 0x68: return ([f"vi[{vi_t}] = (int16_t)st.top;"] if vi_t else [], None, 0)
            if sp == 0x69: return ([f"vi[{vi_t}] = (int16_t)st.itop;"] if vi_t else [], None, 0)
            if sp == 0x6C: return ([f"vu1_rc_xgkick(vd, ctx.dataSize, ctx.gs, ctx.mem, (uint32_t)(uint16_t)vi[{vi_s}]);"], None, 0)
            if sp == 0x72: return ([f"st.p = std::sqrt(vf[{vf_s}][0]*vf[{vf_s}][0] + vf[{vf_s}][1]*vf[{vf_s}][1] + vf[{vf_s}][2]*vf[{vf_s}][2]);"], None, 0)
            if sp == 0x78: return ([f"st.p = std::sqrt(std::fabs(vf[{vf_s}][{(lo>>21)&3}]));"], None, 0)
    return ([f"ctx.vu.execLower(0x{lo:08x}u, vd, ctx.dataSize, ctx.gs, ctx.mem, 0x{hi:08x}u);"], None, 0)


def emit_pair_body(up_lines, up_vf, lo_lines, wr_vi, ind="    ", force_commit=False) -> list[str]:
    needs_flag = any(("st.status" in x or "st.mac" in x or "st.clip" in x or "st.q" in x or "vu1_rc_div" in x or "vu1_rc_sqrt" in x or "vu1_rc_rsqrt" in x) for x in lo_lines)
    up_needs_q = any(("st.q" in x) for x in up_lines)
    up_writes_flag = any(("vu1_rc_fmac_flags" in x or "vu1_rc_clip" in x) for x in up_lines)
    out: list[str] = []
    if force_commit or needs_flag or up_needs_q or up_writes_flag:
        out.append(f"{ind}ctx.commit(ctx.cyc);")
    if wr_vi != 0:
        out.append(f"{ind}{{ int32_t _oldVi = vi[{wr_vi}];")
    if up_lines and up_vf != 0 and lo_lines:
        out.append(f"{ind}{{ float _svO[4], _svN[4]; std::memcpy(_svO, vf[{up_vf}], 16);")
        for x in up_lines: out.append(ind + "  " + x)
        out.append(f"{ind}  std::memcpy(_svN, vf[{up_vf}], 16); std::memcpy(vf[{up_vf}], _svO, 16);")
        for x in lo_lines: out.append(ind + "  " + x)
        out.append(f"{ind}  std::memcpy(vf[{up_vf}], _svN, 16); }}")
    else:
        for x in up_lines: out.append(ind + x)
        if up_lines and up_vf == 0 and any("vf[0]" in x for x in up_lines):
            out.append(f"{ind}vf[0][0]=0.0f; vf[0][1]=0.0f; vf[0][2]=0.0f; vf[0][3]=1.0f;")
        for x in lo_lines: out.append(ind + x)
    if wr_vi != 0:
        out.append(f"{ind}  ctx.bkV=true; ctx.bkR={wr_vi}u; ctx.bkVal=_oldVi; }}")
    else:
        out.append(f"{ind}ctx.bkV=false;")
    if any(("vf[0][" in x and "=" in x) for x in up_lines + lo_lines):
        out.append(f"{ind}vf[0][0]=0.0f; vf[0][1]=0.0f; vf[0][2]=0.0f; vf[0][3]=1.0f;")
    if any(("vi[0]" in x and "=" in x) for x in lo_lines):
        out.append(f"{ind}vi[0]=0;")
    return out


def compile_image_modular(data: bytes) -> tuple[str, str, str]:
    h = fnv1a64(data)
    code_size = len(data)
    pairs = [struct.unpack_from("<II", data, pc) for pc in range(0, code_size, 8)]
    valid_pcs = [i * 8 for i, (lo, hi) in enumerate(pairs) if not (lo == 0 and hi == 0)]

    # Split into small basic-block functions (max 16 pairs per function OR terminate on branch/ebit)
    leaders = set(valid_pcs[:1])
    for pc in valid_pcs:
        lo, hi = pairs[pc // 8]
        if (hi & 0x40000000) != 0:
            nxt = (pc + 8) & (code_size - 1)
            if nxt in valid_pcs: leaders.add(nxt)
            continue
        if (hi & 0x80000000) == 0:
            op = (lo >> 25) & 0x7F
            if op in (0x20, 0x21, 0x24, 0x25, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F):
                imm11 = s11(lo)
                tgt = (pc + 8 + imm11 * 8) & (code_size - 1)
                if op != 0x24 and op != 0x25:
                    leaders.add(tgt)
                if op in (0x21, 0x25):
                    leaders.add((pc + 16) & (code_size - 1))
                after = (pc + 16) & (code_size - 1)
                leaders.add(after)

    # Also keep every 0x0000..0x0060 entry point as a leader
    for ep in range(0, 0x68, 8):
        if ep in valid_pcs: leaders.add(ep)

    sorted_leaders = sorted(leaders & set(valid_pcs))
    fn_decls = []
    fn_defs = []
    table_entries = []
    prefix = f"vu1b_{h:016x}"

    for idx, start_pc in enumerate(sorted_leaders):
        fn_name = f"{prefix}_{start_pc:04x}"
        fn_decls.append(f"static uint32_t {fn_name}(Vu1RcCtx &ctx);")
        table_entries.append((start_pc, fn_name))
        body = [
            f"static uint32_t {fn_name}(Vu1RcCtx &ctx) {{",
            "    auto &st = ctx.st;",
            "    auto *vf = st.vf;",
            "    auto *acc = st.acc;",
            "    auto *vi = st.vi;",
            "    uint8_t *vd = ctx.vuData;",
            "    const uint32_t _dm = ctx.dm;",
        ]
        pc = start_pc
        steps = 0
        while True:
            if pc >= code_size or (pc != start_pc and pc in leaders):
                body.append(f"    return 0x{pc:04x}u;")
                break
            lo, hi = pairs[pc // 8]
            if lo == 0 and hi == 0:
                body.append("    return 0xFFFFFFFFu;")
                break
            ebit = (hi & 0x40000000) != 0
            up_lines, up_vf = emit_upper(hi)
            lo_lines, br, wr_vi = emit_lower(lo, hi, pc, code_size)
            body.append("    ++ctx.cyc;")
            body.extend(emit_pair_body(up_lines, up_vf, lo_lines, wr_vi))
            steps += 1
            if ebit:
                body.append("    return 0xFFFFFFFFu;")
                break
            if br is not None:
                dpc = (pc + 8) & (code_size - 1)
                dlo, dhi = pairs[dpc // 8]
                dup_l, dup_vf = emit_upper(dhi)
                dlo_l, _, dwr_vi = emit_lower(dlo, dhi, dpc, code_size)
                body.append("    ++ctx.cyc;")
                if br["kind"] == "COND":
                    body.append(f"    {{ bool _tk = {br['cond']};")
                    body.extend(emit_pair_body(dup_l, dup_vf, dlo_l, dwr_vi, "      "))
                    if (dhi & 0x40000000) != 0:
                        body.append("      return 0xFFFFFFFFu;")
                    else:
                        body.append(f"      return _tk ? 0x{br['target']:04x}u : 0x{(pc+16)&(code_size-1):04x}u;")
                    body.append("    }")
                elif br["kind"] == "B":
                    body.extend(emit_pair_body(dup_l, dup_vf, dlo_l, dwr_vi))
                    body.append("    return 0xFFFFFFFFu;" if (dhi & 0x40000000) else f"    return 0x{br['target']:04x}u;")
                elif br["kind"] == "JR":
                    body.append(f"    uint32_t _jt = ((uint32_t)(uint16_t)ctx.bvi({br['reg']}) * 8u) & 0x3FF8u;")
                    body.extend(emit_pair_body(dup_l, dup_vf, dlo_l, dwr_vi))
                    body.append("    return 0xFFFFFFFFu;" if (dhi & 0x40000000) else "    return _jt;")
                break
            pc = (pc + 8) & (code_size - 1)
            if steps >= 512:
                body.append(f"    return 0x{pc:04x}u;")
                break
        body.append("}")
        fn_defs.append("\n".join(body))

    tbl_name = f"{prefix}_tbl"
    tbl_lines = [f"static const Vu1BlockFn {tbl_name}[2048] = {{"]
    tmap = {pc: fn for pc, fn in table_entries}
    for i in range(0, 2048):
        fn = tmap.get(i * 8)
        tbl_lines.append(f"    {fn if fn else 'nullptr'},")
    tbl_lines.append("};")

    runner = f"""
static bool vu1_recomp_{h:016x}(VU1Interpreter &vu, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t startPC, uint32_t maxCycles) {{
    Vu1RcCtx ctx{{vu, vu.state(), vuData, dataSize, dataSize - 1u, gs, memory, 0u, false, 0u, 0}};
    uint32_t pc = startPC & 0x3FF8u;
    while (pc != 0xFFFFFFFFu && ctx.cyc < maxCycles) {{
        Vu1BlockFn fn = {tbl_name}[pc >> 3u];
        if (!fn) {{ ctx.st.pc = pc; return false; }}
        pc = fn(ctx);
    }}
    ctx.commit(0xFFFFFFFFu);
    ctx.st.cycles += ctx.cyc;
    return true;
}}"""
    full = "\n".join(fn_decls) + "\n\n" + "\n\n".join(fn_defs) + "\n\n" + "\n".join(tbl_lines) + "\n" + runner
    return f"0x{h:016x}ull", f"vu1_recomp_{h:016x}", full


def main():
    tmp = os.environ["TEMP"]
    bins = sorted(glob.glob(os.path.join(tmp, "ab_vu1_code_*.bin")))
    if not bins:
        print("No ab_vu1_code_*.bin found in TEMP!")
        return 1
    out = [
        "// Auto-generated locally by scripts/gen_vu1_recomp.py (modular blocks) — do not commit.",
        "#include <cmath>",
        "#include <cstring>",
        "#include <limits>",
        "namespace {",
        "struct Vu1RcFlagQ {",
        "    uint32_t ready[8]; uint32_t mac[8]; uint32_t status[8]; uint32_t head = 0, tail = 0;",
        "    inline void push(uint32_t r, uint32_t m, uint32_t s) { uint32_t i = tail & 7u; ready[i]=r; mac[i]=m; status[i]=s; ++tail; }",
        "    inline void flush(uint32_t cyc, VU1State &st) {",
        "        while (head != tail && ready[head & 7u] <= cyc) {",
        "            uint32_t i = head & 7u;",
        "            st.mac = mac[i];",
        "            st.status = (st.status & 0xFF0u) | (status[i] & 0xFu) | ((status[i] & 0xFu) << 6);",
        "            ++head;",
        "        }",
        "    }",
        "};",
        "struct Vu1RcClipQ {",
        "    uint32_t ready[8]; uint32_t val[8]; uint32_t head = 0, tail = 0;",
        "    inline void push(uint32_t r, uint32_t v) { uint32_t i = tail & 7u; ready[i]=r; val[i]=v; ++tail; }",
        "    inline void flush(uint32_t cyc, VU1State &st) {",
        "        while (head != tail && ready[head & 7u] <= cyc) {",
        "            uint32_t i = head & 7u;",
        "            st.clip = ((st.clip << 6) | val[i]) & 0xFFFFFFu;",
        "            ++head;",
        "        }",
        "    }",
        "};",
        "struct Vu1RcFdiv {",
        "    bool valid = false; uint32_t ready = 0u; float val = 0.0f; uint32_t statusDi = 0u;",
        "    inline void push(uint32_t r, float v, uint32_t s) { valid = true; ready = r; val = v; statusDi = s; }",
        "    inline void flush(uint32_t cyc, VU1State &st) {",
        "        if (valid && ready <= cyc) {",
        "            st.q = val;",
        "            st.status = (st.status & ~0x30u) | statusDi | (statusDi << 6);",
        "            valid = false;",
        "        }",
        "    }",
        "    inline void wait(uint32_t &cyc, VU1State &st) {",
        "        if (valid) { if (cyc < ready) cyc = ready; flush(cyc, st); }",
        "    }",
        "};",
        "struct Vu1RcCtx {",
        "    VU1Interpreter &vu;",
        "    VU1State &st;",
        "    uint8_t *vuData;",
        "    uint32_t dataSize;",
        "    uint32_t dm;",
        "    GS &gs;",
        "    PS2Memory *mem;",
        "    uint32_t cyc;",
        "    bool bkV;",
        "    uint8_t bkR;",
        "    int32_t bkVal;",
        "    Vu1RcFlagQ fq;",
        "    Vu1RcClipQ cq;",
        "    Vu1RcFdiv fdiv;",
        "    inline void commit(uint32_t c) { if (fq.head != fq.tail) fq.flush(c, st); if (cq.head != cq.tail) cq.flush(c, st); if (fdiv.valid) fdiv.flush(c, st); }",
        "    inline int32_t bvi(uint8_t r) const { if (r == 0u) return 0; return (bkV && bkR == r) ? bkVal : st.vi[r]; }",
        "};",
        "using Vu1BlockFn = uint32_t(*)(Vu1RcCtx&);",
        "inline int32_t vu1_rc_ftoi(float v, float s) {",
        "    const double sc = (double)v * (double)s;",
        "    if (sc >= (double)std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();",
        "    if (sc <= (double)std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();",
        "    return (int32_t)sc;",
        "}",
        "inline void vu1_rc_fmac_flags(Vu1RcCtx &ctx, const float r[4], uint8_t dest) {",
        "    uint32_t mac = 0u, status = 0u;",
        "    for (uint32_t c = 0; c < 4u; ++c) {",
        "        const uint8_t lane = (uint8_t)(0x8u >> c);",
        "        if (!(dest & lane)) continue;",
        "        uint32_t b; std::memcpy(&b, &r[c], 4);",
        "        uint32_t fl = (b & 0x80000000u) ? 0x2u : 0u;",
        "        if ((b & 0x7FFFFFFFu) == 0u) fl |= 0x1u;",
        "        if (fl & 1u) mac |= lane;",
        "        if (fl & 2u) mac |= (uint32_t)lane << 4;",
        "        status |= fl;",
        "    }",
        "    ctx.fq.push(ctx.cyc + 4u, mac, status);",
        "}",
        "inline void vu1_rc_clip(Vu1RcCtx &ctx, const float v[4], float w) {",
        "    uint32_t wb; std::memcpy(&wb, &w, 4);",
        "    const int32_t lim = (wb & 0x7F800000u) ? (int32_t)(wb & 0x7FFFFFFFu) : 0x007FFFFF;",
        "    auto ex = [lim](float x, uint32_t sm) { uint32_t b; std::memcpy(&b, &x, 4); b ^= sm; int32_t o; std::memcpy(&o, &b, 4); return o > lim; };",
        "    uint32_t fl = 0u;",
        "    if (ex(v[0], 0u)) fl |= 0x01u; if (ex(v[0], 0x80000000u)) fl |= 0x02u;",
        "    if (ex(v[1], 0u)) fl |= 0x04u; if (ex(v[1], 0x80000000u)) fl |= 0x08u;",
        "    if (ex(v[2], 0u)) fl |= 0x10u; if (ex(v[2], 0x80000000u)) fl |= 0x20u;",
        "    ctx.cq.push(ctx.cyc + 4u, fl);",
        "}",
        "inline void vu1_rc_div(Vu1RcCtx &ctx, float n, float d) {",
        "    if (ctx.fdiv.valid) { ctx.fdiv.wait(ctx.cyc, ctx.st); ctx.commit(ctx.cyc); }",
        "    float r; uint32_t s = 0u;",
        "    if (d == 0.0f) { r = (n < 0.0f) ? -3.402823466e38f : 3.402823466e38f; s = (n == 0.0f ? 0x10u : 0x20u); }",
        "    else r = n / d;",
        "    ctx.fdiv.push(ctx.cyc + 7u, r, s);",
        "}",
        "inline void vu1_rc_sqrt(Vu1RcCtx &ctx, float v) {",
        "    if (ctx.fdiv.valid) { ctx.fdiv.wait(ctx.cyc, ctx.st); ctx.commit(ctx.cyc); }",
        "    ctx.fdiv.push(ctx.cyc + 7u, std::sqrt(std::fabs(v)), v < 0.0f ? 0x10u : 0u);",
        "}",
        "inline void vu1_rc_rsqrt(Vu1RcCtx &ctx, float n, float d) {",
        "    if (ctx.fdiv.valid) { ctx.fdiv.wait(ctx.cyc, ctx.st); ctx.commit(ctx.cyc); }",
        "    float s = std::sqrt(std::fabs(d)); uint32_t st = d < 0.0f ? 0x10u : 0u;",
        "    float r; if (s == 0.0f) { r = (n < 0.0f) ? -3.402823466e38f : 3.402823466e38f; st |= (n == 0.0f ? 0x10u : 0x20u); } else r = n / s;",
        "    ctx.fdiv.push(ctx.cyc + 13u, r, st);",
        "}",
        "inline void vu1_rc_xgkick(uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t qwa) {",
        "    const uint32_t mask = dataSize - 1u;",
        "    const uint32_t src = (qwa * 16u) & mask;",
        "    uint32_t total = 0u;",
        "    while (total <= 0x10000u - 16u) {",
        "        const uint32_t s = (src + total) & mask;",
        "        uint64_t lo; std::memcpy(&lo, vuData + s, 8);",
        "        const uint32_t nloop = (uint32_t)(lo & 0x7FFFu);",
        "        const uint32_t fmt = (uint32_t)((lo >> 58) & 3u);",
        "        uint32_t nreg = (uint32_t)((lo >> 60) & 0xFu); if (!nreg) nreg = 16u;",
        "        uint64_t tb = 16u;",
        "        if (fmt == 0u) tb += (uint64_t)nloop * nreg * 16u;",
        "        else if (fmt == 1u) tb += (((uint64_t)nloop * nreg + 1u) & ~1ull) * 8u;",
        "        else tb += (uint64_t)nloop * 16u;",
        "        if (tb > 0x10000u - total) return;",
        "        total += (uint32_t)tb;",
        "        if (((lo >> 15) & 1u) != 0u) break;",
        "    }",
        "    if (total < 16u) return;",
        "    if (src + total <= dataSize) {",
        "        if (memory) memory->submitGifPacket(GifPathId::Path1, vuData + src, total);",
        "        else gs.processGIFPacket(vuData + src, total);",
        "        return;",
        "    }",
        "    static thread_local uint8_t pkt[0x10000];",
        "    const uint32_t first = dataSize - src;",
        "    std::memcpy(pkt, vuData + src, first);",
        "    uint32_t rem = total - first, dst = first;",
        "    while (rem > 0u) {",
        "        const uint32_t chunk = (rem < dataSize) ? rem : dataSize;",
        "        std::memcpy(pkt + dst, vuData, chunk);",
        "        dst += chunk; rem -= chunk;",
        "    }",
        "    if (memory) memory->submitGifPacket(GifPathId::Path1, pkt, total);",
        "    else gs.processGIFPacket(pkt, total);",
        "}",
    ]
    entries = []
    for bp in bins:
        data = pathlib.Path(bp).read_bytes()
        hhex, fn, body = compile_image_modular(data)
        out.append(body)
        entries.append((hhex, fn))
        print(f"Compiled {os.path.basename(bp)} -> {fn} (modular)")

    out.append("inline bool vu1_recomp_dispatch(VU1Interpreter &vu, const uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t startPC, uint32_t maxCycles, uint64_t codeGen) {")
    out.append("    if (codeSize != 0x4000u || !vuCode || !vuData) return false;")
    out.append("    static thread_local uint64_t s_lastGen = ~0ull; static thread_local uint64_t s_lastHash = 0ull;")
    out.append("    if (codeGen != s_lastGen) {")
    out.append("        uint64_t h = 14695981039346656037ull;")
    out.append("        for (uint32_t i = 0; i < 0x4000u; ++i) h = (h ^ vuCode[i]) * 1099511628211ull;")
    out.append("        s_lastGen = codeGen; s_lastHash = h;")
    out.append("    }")
    for hhex, fn in entries:
        out.append(f"    if (s_lastHash == {hhex}) return {fn}(vu, vuData, dataSize, gs, memory, startPC, maxCycles);")
    out.append("    return false;")
    out.append("}")
    out.append("}")

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUT_PATH.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"Wrote {OUT_PATH} ({OUT_PATH.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
