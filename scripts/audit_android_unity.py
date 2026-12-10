#!/usr/bin/env python3
"""Static auditor for Android ARM32 ELF (.so) and Unity Mono (.dll) binaries.

Pure-stdlib implementation (no readelf, monodis, or pip packages required),
designed to run identically on macOS (Apple Silicon) and Linux hosts.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any


# ---------------------------------------------------------------------------
# ELF32 ARM Constants & Helpers
# ---------------------------------------------------------------------------

ELF_MAGIC = b"\x7fELF"
EM_ARM = 40
PT_LOAD = 1
PT_DYNAMIC = 2
PT_TLS = 7
PT_ARM_EXIDX = 0x70000001

SHT_DYNSYM = 11
SHT_INIT_ARRAY = 14
SHT_REL = 9
SHT_ARM_ATTRIBUTES = 0x70000003

DT_NEEDED = 1
DT_PLTRELSZ = 2
DT_STRTAB = 5
DT_SYMTAB = 6
DT_INIT = 12
DT_FINI = 13
DT_SONAME = 14
DT_REL = 17
DT_RELSZ = 18
DT_JMPREL = 23
DT_INIT_ARRAY = 25
DT_FINI_ARRAY = 26
DT_INIT_ARRAYSZ = 27
DT_FINI_ARRAYSZ = 28

ARM_RELOC_NAMES = {
    0: "R_ARM_NONE",
    2: "R_ARM_ABS32",
    3: "R_ARM_REL32",
    17: "R_ARM_TLS_DTPMOD32",
    18: "R_ARM_TLS_DTPOFF32",
    19: "R_ARM_TLS_TPOFF32",
    20: "R_ARM_COPY",
    21: "R_ARM_GLOB_DAT",
    22: "R_ARM_JUMP_SLOT",
    23: "R_ARM_RELATIVE",
}

BIONIC_INTERNALS = {
    "__errno",
    "__sF",
    "__isthreaded",
    "__android_log_print",
    "__android_log_vprint",
    "__android_log_write",
    "__android_log_assert",
    "__aeabi_read_tp",
    "__stack_chk_fail",
    "__stack_chk_guard",
    "__gnu_Unwind_Find_exidx",
    "_ctype_",
    "_tolower_tab_",
    "_toupper_tab_",
    "cacheflush",
    "__clear_cache",
    "sysconf",
    "setjmp",
    "_setjmp",
    "longjmp",
    "_longjmp",
    "sigsetjmp",
    "siglongjmp",
    "sigaction",
    "sigemptyset",
    "sigfillset",
    "sigaddset",
    "sigdelset",
    "sigismember",
    "sigsuspend",
    "sigprocmask",
    "sigwait",
    "opendir",
    "readdir",
    "readdir_r",
    "closedir",
    "dlopen",
    "dlsym",
    "dlclose",
    "dlerror",
    "dladdr",
    "dl_iterate_phdr",
}

BIONIC_PREFIXES = (
    "__emutls_",
    "__cxa_",
    "__aeabi_",
    "__gnu_Unwind",
    "__bionic_",
    "__system_property_",
)

STAT_SYMBOLS = {"stat", "fstat", "lstat", "stat64", "fstat64", "lstat64", "statfs", "fstatfs"}

EGL_GLES_PREFIXES = ("egl", "gl")

OPENSL_PREFIXES = ("slCreateEngine", "slQuery", "SL_IID_")

NDK_PREFIXES = (
    "ANativeWindow_",
    "AAssetManager_",
    "AAsset_",
    "AAssetDir_",
    "AConfiguration_",
    "ALooper_",
    "AInputQueue_",
    "AInputEvent_",
    "AKeyEvent_",
    "AMotionEvent_",
    "ASensor",
    "ANativeActivity_",
)


def read_cstr(buf: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(buf):
        return ""
    end = buf.find(b"\x00", offset)
    if end == -1:
        end = len(buf)
    return buf[offset:end].decode("utf-8", errors="replace")


def read_uleb128(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while pos < len(buf):
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            break
        shift += 7
    return val, pos


def categorize_symbol(name: str) -> str:
    if name in BIONIC_INTERNALS or name in STAT_SYMBOLS or name.startswith(BIONIC_PREFIXES):
        return "bionic_abi_internals"
    if name.startswith(("pthread_", "sem_", "sched_")):
        return "pthread_sched"
    if name.startswith(EGL_GLES_PREFIXES):
        return "egl_gles"
    if name.startswith(OPENSL_PREFIXES):
        return "opensl_es"
    if name.startswith(NDK_PREFIXES):
        return "android_ndk"
    if name.startswith(("mono_", "GC_")):
        return "mono_gc_cross"
    if name.startswith(("FMOD", "_ZN4FMOD")):
        return "fmod_audio"
    return "libc_posix_math"


def parse_arm_attributes(data: bytes) -> dict[str, Any]:
    """Parse .ARM.attributes section to check Tag_ABI_VFP_args (softfp vs hardfp)."""
    result: dict[str, Any] = {}
    if not data or data[0:1] != b"A":
        return result
    pos = 1
    while pos + 4 <= len(data):
        sec_len = struct.unpack_from("<I", data, pos)[0]
        if sec_len < 4 or pos + sec_len > len(data):
            break
        sec_end = pos + sec_len
        pos += 4
        vendor_end = data.find(b"\x00", pos, sec_end)
        if vendor_end == -1:
            break
        vendor = data[pos:vendor_end].decode("ascii", errors="replace")
        pos = vendor_end + 1
        if vendor != "aeabi":
            pos = sec_end
            continue
        while pos + 5 <= sec_end:
            sub_tag = data[pos]
            sub_size = struct.unpack_from("<I", data, pos + 1)[0]
            sub_end = min(pos + sub_size, sec_end)
            p = pos + 5
            if sub_tag == 1:  # Tag_File
                while p < sub_end:
                    tag, p = read_uleb128(data, p)
                    if tag in (4, 5, 67):  # NTBS string tags
                        nul = data.find(b"\x00", p, sub_end)
                        if nul == -1:
                            break
                        s = data[p:nul].decode("utf-8", errors="replace")
                        p = nul + 1
                        if tag == 5:
                            result["Tag_CPU_name"] = s
                    elif tag == 32:  # Tag_compatibility: uleb128 + ntbs
                        _, p = read_uleb128(data, p)
                        nul = data.find(b"\x00", p, sub_end)
                        if nul == -1:
                            break
                        p = nul + 1
                    elif tag == 65:  # Tag_also_compatible_with: uleb/subtag + payload
                        _, p = read_uleb128(data, p)
                        nul = data.find(b"\x00", p, sub_end)
                        p = sub_end if nul == -1 else nul + 1
                    elif tag > 32 and (tag % 2 == 1):
                        nul = data.find(b"\x00", p, sub_end)
                        if nul == -1:
                            break
                        p = nul + 1
                    else:
                        val, p = read_uleb128(data, p)
                        if tag == 6:
                            result["Tag_CPU_arch"] = val
                        elif tag == 28:
                            abi_map = {
                                0: "softfp/AAPCS (base registers)",
                                1: "hardfp/VFP (aapcs-vfp)",
                                2: "toolchain-specific",
                                3: "compatible",
                            }
                            result["Tag_ABI_VFP_args"] = abi_map.get(val, f"unknown({val})")
            pos = sub_end
    return result


def scan_arm_tls_and_strings(data: bytes, sections: list[dict[str, Any]]) -> dict[str, Any]:
    """Scan .text for inline MRC TPIDRURO reads and .rodata/.data for JNI/kernel markers."""
    mrc_arm_hits: list[int] = []
    mrc_thumb_hits: list[int] = []
    magic_tls_hits: list[int] = []
    jni_strings: set[str] = set()

    text_sec = next((s for s in sections if s["name"] == ".text"), None)
    if text_sec:
        off = text_sec["offset"]
        size = text_sec["size"]
        vaddr = text_sec["addr"]
        chunk = data[off : off + size]
        # ARM encoding: mrc p15, 0, Rt, c13, c0, 3 => (word & 0x0FFF0FFF) == 0x0E1D0F70
        for i in range(0, len(chunk) - 3, 4):
            word = struct.unpack_from("<I", chunk, i)[0]
            if (word & 0x0FFF0FFF) == 0x0E1D0F70:
                mrc_arm_hits.append(vaddr + i)
        # Thumb-2 encoding: hw1 == 0xEE1D, (hw2 & 0x0FFF) == 0x0F70
        for i in range(0, len(chunk) - 3, 2):
            hw1, hw2 = struct.unpack_from("<HH", chunk, i)
            if hw1 == 0xEE1D and (hw2 & 0x0FFF) == 0x0F70:
                mrc_thumb_hits.append(vaddr + i)

    jni_re = re.compile(
        rb"(?:com/(?:unity3d|madfingergames|android|google|sonyericsson|bda|immersion)/[A-Za-z0-9_/$]+|"
        rb"org/fmod/[A-Za-z0-9_/$]+|"
        rb"android/(?:app|content|media|os|view|opengl|provider)/[A-Za-z0-9_/$]+|"
        rb"\([\[ZBCSIJFDLV;A-Za-z0-9_/$]*\)(?:V|Z|B|C|S|I|J|F|D|L[A-Za-z0-9_/$]+;|\[+[ZBCSIJFDL][A-Za-z0-9_/$;]*))"
    )
    for sec in sections:
        if sec["name"] in (".rodata", ".data", ".data.rel.ro"):
            chunk = data[sec["offset"] : sec["offset"] + sec["size"]]
            for i in range(0, len(chunk) - 3, 4):
                w = struct.unpack_from("<I", chunk, i)[0]
                if w in (0xFFFF0FF0, 0xFFFF0FE0):
                    magic_tls_hits.append(sec["addr"] + i)
            for m in jni_re.finditer(chunk):
                s = m.group(0).decode("utf-8", errors="replace")
                if len(s) >= 4:
                    jni_strings.add(s)

    return {
        "mrc_tpidruro_arm_addrs": [hex(a) for a in mrc_arm_hits[:50]],
        "mrc_tpidruro_arm_total": len(mrc_arm_hits),
        "mrc_tpidruro_thumb_addrs": [hex(a) for a in mrc_thumb_hits[:50]],
        "mrc_tpidruro_thumb_total": len(mrc_thumb_hits),
        "kernel_magic_tls_ptrs": [hex(a) for a in magic_tls_hits[:20]],
        "jni_strings": sorted(jni_strings),
    }


def audit_elf32(path: Path) -> dict[str, Any]:
    """Audit a 32-bit ARM Android ELF shared library."""
    data = path.read_bytes()
    if len(data) < 52 or data[:4] != ELF_MAGIC:
        raise ValueError(f"{path} is not a valid ELF file")
    ei_class, ei_data = data[4], data[5]
    if ei_class != 1 or ei_data != 1:
        raise ValueError(f"{path} is not little-endian ELF32 (class={ei_class}, data={ei_data})")

    (
        _e_type,
        e_machine,
        _e_ver,
        _e_entry,
        e_phoff,
        e_shoff,
        _e_flags,
        _e_ehsize,
        e_phentsize,
        e_phnum,
        e_shentsize,
        e_shnum,
        e_shstrndx,
    ) = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)

    if e_machine != EM_ARM:
        raise ValueError(f"{path} is not EM_ARM (e_machine={e_machine})")

    phdr_flags = {"has_pt_tls": False, "has_pt_arm_exidx": False, "pt_load_segments": []}
    for i in range(e_phnum):
        poff = e_phoff + i * e_phentsize
        p_type, _p_off, p_vaddr, _p_paddr, p_filesz, p_memsz, p_flags, _p_align = struct.unpack_from("<IIIIIIII", data, poff)
        if p_type == PT_TLS:
            phdr_flags["has_pt_tls"] = True
        elif p_type == PT_ARM_EXIDX:
            phdr_flags["has_pt_arm_exidx"] = True
        elif p_type == PT_LOAD:
            phdr_flags["pt_load_segments"].append(
                {
                    "vaddr": hex(p_vaddr),
                    "filesz": p_filesz,
                    "memsz": p_memsz,
                    "rwx": f"{'R' if p_flags & 4 else '-'}{'W' if p_flags & 2 else '-'}{'X' if p_flags & 1 else '-'}",
                }
            )

    raw_secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        fields = struct.unpack_from("<IIIIIIIIII", data, off)
        raw_secs.append(
            {
                "sh_name": fields[0],
                "type": fields[1],
                "flags": fields[2],
                "addr": fields[3],
                "offset": fields[4],
                "size": fields[5],
                "link": fields[6],
                "info": fields[7],
                "entsize": fields[9],
            }
        )

    shstr_sec = raw_secs[e_shstrndx] if e_shstrndx < len(raw_secs) else None
    shstr = data[shstr_sec["offset"] : shstr_sec["offset"] + shstr_sec["size"]] if shstr_sec else b""
    for s in raw_secs:
        s["name"] = read_cstr(shstr, s["sh_name"])

    dynstr_sec = next((s for s in raw_secs if s["name"] == ".dynstr"), None)
    dynstr = data[dynstr_sec["offset"] : dynstr_sec["offset"] + dynstr_sec["size"]] if dynstr_sec else b""

    needed: list[str] = []
    soname: str | None = None
    init_arraysz = 0
    dyn_sec = next((s for s in raw_secs if s["name"] == ".dynamic"), None)
    if dyn_sec:
        for p in range(dyn_sec["offset"], dyn_sec["offset"] + dyn_sec["size"], 8):
            d_tag, d_val = struct.unpack_from("<iI", data, p)
            if d_tag == 0:
                break
            if d_tag == DT_NEEDED:
                needed.append(read_cstr(dynstr, d_val))
            elif d_tag == DT_SONAME:
                soname = read_cstr(dynstr, d_val)
            elif d_tag == DT_INIT_ARRAYSZ:
                init_arraysz = d_val

    und_by_cat: dict[str, list[str]] = defaultdict(list)
    exported_java: list[str] = []
    exported_key: list[str] = []

    dynsym_sec = next((s for s in raw_secs if s["type"] == SHT_DYNSYM), None)
    if dynsym_sec:
        link_sec = raw_secs[dynsym_sec["link"]] if dynsym_sec["link"] < len(raw_secs) else dynstr_sec
        sym_str = data[link_sec["offset"] : link_sec["offset"] + link_sec["size"]] if link_sec else dynstr
        entsize = dynsym_sec["entsize"] or 16
        for p in range(dynsym_sec["offset"], dynsym_sec["offset"] + dynsym_sec["size"], entsize):
            st_name, st_value, _st_size, st_info, _st_other, st_shndx = struct.unpack_from("<IIIBBH", data, p)
            if st_name == 0:
                continue
            sym_name = read_cstr(sym_str, st_name)
            bind = st_info >> 4
            if st_shndx == 0:
                und_by_cat[categorize_symbol(sym_name)].append(sym_name)
            elif bind in (1, 2):  # STB_GLOBAL / STB_WEAK
                if sym_name.startswith("Java_"):
                    exported_java.append(sym_name)
                elif (
                    sym_name in ("JNI_OnLoad", "JNI_OnUnload", "ANativeActivity_onCreate", "GC_stop_init", "GC_add_roots", "GC_register_data_segments")
                    or sym_name.startswith(("mono_", "il2cpp_", "Unity", "FMOD", "apk", "ANativeActivity_", "_MotionEvent_"))
                    or "Obb" in sym_name
                ):
                    exported_key.append(sym_name)

    reloc_counts: Counter[str] = Counter()
    for sec in raw_secs:
        if sec["type"] == SHT_REL:
            entsize = sec["entsize"] or 8
            for p in range(sec["offset"], sec["offset"] + sec["size"], entsize):
                _r_off, r_info = struct.unpack_from("<II", data, p)
                rtype = r_info & 0xFF
                reloc_counts[ARM_RELOC_NAMES.get(rtype, f"R_ARM_{rtype}")] += 1

    arm_attr_sec = next((s for s in raw_secs if s["type"] == SHT_ARM_ATTRIBUTES), None)
    arm_attrs = parse_arm_attributes(
        data[arm_attr_sec["offset"] : arm_attr_sec["offset"] + arm_attr_sec["size"]]
    ) if arm_attr_sec else {}

    scan = scan_arm_tls_and_strings(data, raw_secs)

    for cat in und_by_cat:
        und_by_cat[cat].sort()

    return {
        "file": str(path),
        "soname": soname,
        "program_headers": phdr_flags,
        "arm_attributes": arm_attrs,
        "dt_needed": needed,
        "init_array_entries": init_arraysz // 4,
        "relocations": dict(reloc_counts),
        "undefined_symbols": dict(und_by_cat),
        "exported_java": sorted(exported_java),
        "exported_lifecycle_or_mono": sorted(exported_key),
        "text_and_rodata_scan": scan,
    }


# ---------------------------------------------------------------------------
# ECMA-335 (.NET / Mono Managed Assembly) Metadata Parser
# ---------------------------------------------------------------------------

def _rva_to_offset(sections: list[tuple[int, int, int]], rva: int) -> int:
    for vaddr, vsize, raw_ptr in sections:
        if vaddr <= rva < vaddr + vsize:
            return raw_ptr + (rva - vaddr)
    raise ValueError(f"RVA 0x{rva:x} not mapped to any PE section")


def _idx_size(counts: dict[int, int], tables: tuple[int, ...], bits_for_tag: int) -> int:
    max_rows = max((counts.get(t, 0) for t in tables), default=0)
    return 2 if max_rows < (1 << (16 - bits_for_tag)) else 4


def _simple_idx(counts: dict[int, int], table: int) -> int:
    return 2 if counts.get(table, 0) < 0x10000 else 4


def parse_us_strings(us_heap: bytes) -> list[str]:
    """Decode ECMA-335 #US (User Strings) UTF-16LE blob heap."""
    strings: list[str] = []
    pos = 1  # byte 0 is empty entry
    while pos < len(us_heap):
        b0 = us_heap[pos]
        if (b0 & 0x80) == 0:
            length = b0
            pos += 1
        elif (b0 & 0xC0) == 0x80 and pos + 1 < len(us_heap):
            length = ((b0 & 0x3F) << 8) | us_heap[pos + 1]
            pos += 2
        elif (b0 & 0xE0) == 0xC0 and pos + 3 < len(us_heap):
            length = ((b0 & 0x1F) << 24) | (us_heap[pos + 1] << 16) | (us_heap[pos + 2] << 8) | us_heap[pos + 3]
            pos += 4
        else:
            break
        if length == 0:
            continue
        raw = us_heap[pos : pos + max(0, length - 1)]
        pos += length
        if len(raw) >= 2:
            strings.append(raw.decode("utf-16-le", errors="replace"))
    return strings


def audit_ecma335(path: Path) -> dict[str, Any]:
    """Parse ECMA-335 PE/CLR metadata tables from a Mono/.NET DLL."""
    data = path.read_bytes()
    if data[:2] != b"MZ":
        raise ValueError(f"{path} is not a PE file")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off : pe_off + 4] != b"PE\x00\x00":
        raise ValueError(f"{path} missing PE signature")

    _machine, num_secs, _ts, _sym, _nsym, opt_size, _chars = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic == 0x10B:  # PE32
        dd_off = opt_off + 96
    elif magic == 0x20B:  # PE32+
        dd_off = opt_off + 112
    else:
        raise ValueError(f"{path} unknown PE optional magic 0x{magic:x}")

    cli_rva, _cli_size = struct.unpack_from("<II", data, dd_off + 14 * 8)
    if cli_rva == 0:
        raise ValueError(f"{path} has no CLR CLI header")

    sec_off = opt_off + opt_size
    sections: list[tuple[int, int, int]] = []
    for i in range(num_secs):
        so = sec_off + i * 40
        vsize, vaddr, raw_sz, raw_ptr = struct.unpack_from("<IIII", data, so + 8)
        sections.append((vaddr, max(vsize, raw_sz), raw_ptr))

    cli_off = _rva_to_offset(sections, cli_rva)
    meta_rva, _meta_sz = struct.unpack_from("<II", data, cli_off + 8)
    meta_off = _rva_to_offset(sections, meta_rva)
    if data[meta_off : meta_off + 4] != b"BSJB":
        raise ValueError(f"{path} missing BSJB CLR metadata signature")

    ver_len = struct.unpack_from("<I", data, meta_off + 12)[0]
    flags_off = meta_off + 16 + ver_len
    num_streams = struct.unpack_from("<H", data, flags_off + 2)[0]

    streams: dict[str, bytes] = {}
    sp = flags_off + 4
    for _ in range(num_streams):
        s_off, s_size = struct.unpack_from("<II", data, sp)
        sp += 8
        nul = data.find(b"\x00", sp)
        name = data[sp:nul].decode("ascii", errors="replace")
        aligned = (nul - sp + 1 + 3) & ~3
        sp += aligned
        streams[name] = data[meta_off + s_off : meta_off + s_off + s_size]

    str_heap = streams.get("#Strings", b"")
    us_heap = streams.get("#US", b"")
    tbl = streams.get("#~") or streams.get("#-")
    if not tbl:
        return {"file": str(path), "error": "Missing #~/#- metadata stream"}

    heap_sizes = tbl[6]
    str_sz = 4 if (heap_sizes & 0x01) else 2
    guid_sz = 4 if (heap_sizes & 0x02) else 2
    blob_sz = 4 if (heap_sizes & 0x04) else 2
    valid_mask, _sorted = struct.unpack_from("<QQ", tbl, 8)

    pos = 24
    counts: dict[int, int] = {}
    for tid in range(64):
        if valid_mask & (1 << tid):
            counts[tid] = struct.unpack_from("<I", tbl, pos)[0]
            pos += 4

    # Table row sizes up through 0x1C (ImplMap) per ECMA-335 II.22
    res_scope_sz = _idx_size(counts, (0x00, 0x1A, 0x23, 0x01), 2)
    typedef_or_ref_sz = _idx_size(counts, (0x02, 0x01, 0x1B), 2)
    has_const_sz = _idx_size(counts, (0x04, 0x08, 0x17), 2)
    has_cattr_sz = _idx_size(counts, (0x06, 0x04, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x00, 0x0E, 0x17, 0x14, 0x11, 0x1A, 0x1B, 0x20, 0x23, 0x26, 0x27, 0x28), 5)
    has_marshal_sz = _idx_size(counts, (0x04, 0x08), 1)
    has_declsec_sz = _idx_size(counts, (0x02, 0x06, 0x20), 2)
    memberref_parent_sz = _idx_size(counts, (0x02, 0x01, 0x1A, 0x06, 0x1B), 3)
    has_sem_sz = _idx_size(counts, (0x14, 0x17), 1)
    method_def_or_ref_sz = _idx_size(counts, (0x06, 0x0A), 1)
    member_forwarded_sz = _idx_size(counts, (0x04, 0x06), 1)
    impl_sz = _idx_size(counts, (0x26, 0x23, 0x27), 2)
    cattr_type_sz = _idx_size(counts, (0x06, 0x0A), 3)

    row_sizes = {
        0x00: 2 + str_sz + guid_sz * 3,  # Module
        0x01: res_scope_sz + str_sz * 2,  # TypeRef
        0x02: 4 + str_sz * 2 + typedef_or_ref_sz + _simple_idx(counts, 0x04) + _simple_idx(counts, 0x06),  # TypeDef
        0x03: _simple_idx(counts, 0x04),  # FieldPtr
        0x04: 2 + str_sz + blob_sz,  # Field
        0x05: _simple_idx(counts, 0x06),  # MethodPtr
        0x06: 4 + 2 + 2 + str_sz + blob_sz + _simple_idx(counts, 0x08),  # MethodDef
        0x07: _simple_idx(counts, 0x08),  # ParamPtr
        0x08: 2 + 2 + str_sz,  # Param
        0x09: _simple_idx(counts, 0x02) + typedef_or_ref_sz,  # InterfaceImpl
        0x0A: memberref_parent_sz + str_sz + blob_sz,  # MemberRef
        0x0B: 2 + has_const_sz + blob_sz,  # Constant
        0x0C: has_cattr_sz + cattr_type_sz + blob_sz,  # CustomAttribute
        0x0D: has_marshal_sz + blob_sz,  # FieldMarshal
        0x0E: 2 + has_declsec_sz + blob_sz,  # DeclSecurity
        0x0F: 2 + 4 + _simple_idx(counts, 0x02),  # ClassLayout
        0x10: 4 + _simple_idx(counts, 0x04),  # FieldLayout
        0x11: blob_sz,  # StandAloneSig
        0x12: _simple_idx(counts, 0x02) + _simple_idx(counts, 0x14),  # EventMap
        0x13: _simple_idx(counts, 0x14),  # EventPtr
        0x14: 2 + str_sz + typedef_or_ref_sz,  # Event
        0x15: _simple_idx(counts, 0x02) + _simple_idx(counts, 0x17),  # PropertyMap
        0x16: _simple_idx(counts, 0x17),  # PropertyPtr
        0x17: 2 + str_sz + blob_sz,  # Property
        0x18: 2 + _simple_idx(counts, 0x06) + has_sem_sz,  # MethodSemantics
        0x19: _simple_idx(counts, 0x02) + method_def_or_ref_sz * 2,  # MethodImpl
        0x1A: str_sz,  # ModuleRef
        0x1B: blob_sz,  # TypeSpec
        0x1C: 2 + member_forwarded_sz + str_sz + _simple_idx(counts, 0x1A),  # ImplMap
        0x1D: 4 + _simple_idx(counts, 0x04),  # FieldRVA
        0x20: 4 + 8 + 4 + blob_sz + str_sz * 2,  # Assembly
        0x23: 8 + 4 + blob_sz + str_sz * 2 + blob_sz,  # AssemblyRef
        0x26: 4 + str_sz + blob_sz,  # File
        0x27: 4 + 4 + str_sz * 2 + impl_sz,  # ExportedType
    }

    offsets: dict[int, int] = {}
    for tid in range(0x28):
        rc = counts.get(tid, 0)
        if rc == 0:
            continue
        offsets[tid] = pos
        if tid not in row_sizes:
            break
        pos += rc * row_sizes[tid]

    def read_idx(buf: bytes, p: int, sz: int) -> int:
        return struct.unpack_from("<I" if sz == 4 else "<H", buf, p)[0]

    # Parse TypeRef (0x01)
    typerefs: list[tuple[str, str]] = []
    if 0x01 in offsets:
        p = offsets[0x01]
        for _ in range(counts[0x01]):
            t_name = read_cstr(str_heap, read_idx(tbl, p + res_scope_sz, str_sz))
            t_ns = read_cstr(str_heap, read_idx(tbl, p + res_scope_sz + str_sz, str_sz))
            typerefs.append((t_ns, t_name))
            p += row_sizes[0x01]

    # Parse ModuleRef (0x1A)
    modulerefs: list[str] = []
    if 0x1A in offsets:
        p = offsets[0x1A]
        for _ in range(counts[0x1A]):
            modulerefs.append(read_cstr(str_heap, read_idx(tbl, p, str_sz)))
            p += row_sizes[0x1A]

    # Parse MethodDef names (0x06)
    method_names: list[str] = []
    if 0x06 in offsets:
        p = offsets[0x06]
        for _ in range(counts[0x06]):
            method_names.append(read_cstr(str_heap, read_idx(tbl, p + 8, str_sz)))
            p += row_sizes[0x06]

    # Parse ImplMap (0x1C) -> P/Invoke declarations
    pinvokes: list[dict[str, str]] = []
    if 0x1C in offsets:
        p = offsets[0x1C]
        for _ in range(counts[0x1C]):
            mf = read_idx(tbl, p + 2, member_forwarded_sz)
            import_name = read_cstr(str_heap, read_idx(tbl, p + 2 + member_forwarded_sz, str_sz))
            scope_idx = read_idx(tbl, p + 2 + member_forwarded_sz + str_sz, _simple_idx(counts, 0x1A))
            mod_name = modulerefs[scope_idx - 1] if 1 <= scope_idx <= len(modulerefs) else f"Module#{scope_idx}"
            tag = mf & 1
            row = mf >> 1
            managed_name = method_names[row - 1] if (tag == 1 and 1 <= row <= len(method_names)) else f"Method#{row}"
            pinvokes.append({"module": mod_name, "import": import_name, "managed_method": managed_name})
            p += row_sizes[0x1C]

    # Parse MemberRef (0x0A) against interesting TypeRefs
    watch_tokens = ("Android", "Input", "Screen", "Touch", "Handheld", "WWW", "PlayerPrefs", "Xperia", "Moga", "Ouya", "Flurry", "Tapjoy", "Billing", "Licens")
    interesting_typerefs = {
        idx + 1: f"{ns}.{nm}" if ns else nm
        for idx, (ns, nm) in enumerate(typerefs)
        if any(tok.lower() in f"{ns}.{nm}".lower() for tok in watch_tokens)
    }
    member_calls: list[str] = []
    if 0x0A in offsets:
        p = offsets[0x0A]
        for _ in range(counts[0x0A]):
            parent = read_idx(tbl, p, memberref_parent_sz)
            mname = read_cstr(str_heap, read_idx(tbl, p + memberref_parent_sz, str_sz))
            if (parent & 0x7) == 1:  # TypeRef
                tr_idx = parent >> 3
                if tr_idx in interesting_typerefs:
                    member_calls.append(f"{interesting_typerefs[tr_idx]}::{mname}")
            p += row_sizes[0x0A]

    user_strings = parse_us_strings(us_heap)
    interesting_us = sorted(
        {
            s
            for s in user_strings
            if any(
                k in s.lower()
                for k in ("obb", "sdcard", "android", "com.unity3d", "madfinger", "xperia", "moga", "ouya", "tegra", "http://", "https://", "licensing", "billing")
            )
            and len(s) <= 240
        }
    )

    return {
        "file": str(path),
        "pinvokes": pinvokes,
        "watched_typerefs": sorted(set(interesting_typerefs.values())),
        "watched_member_calls": sorted(set(member_calls)),
        "interesting_user_strings": interesting_us,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit Android ARM32 ELF and Unity Mono DLL files.")
    parser.add_argument("--elf", nargs="*", default=[], help="Paths to armeabi-v7a .so files")
    parser.add_argument("--dll", nargs="*", default=[], help="Paths to Managed .dll files")
    parser.add_argument("--out", required=True, help="Output JSON report path")
    args = parser.parse_args()

    report: dict[str, Any] = {"elves": [], "managed_dlls": [], "errors": []}

    for p_str in args.elf:
        p = Path(p_str)
        try:
            report["elves"].append(audit_elf32(p))
        except Exception as exc:
            report["errors"].append({"file": str(p), "error": str(exc)})

    for p_str in args.dll:
        p = Path(p_str)
        try:
            report["managed_dlls"].append(audit_ecma335(p))
        except Exception as exc:
            report["errors"].append({"file": str(p), "error": str(exc)})

    Path(args.out).write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"Wrote static audit report to {args.out} ({len(report['elves'])} ELFs, {len(report['managed_dlls'])} DLLs, {len(report['errors'])} errors)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
