#!/usr/bin/env python3
"""Build & strictly verify Pure-RAM A7R3 v3.10 LA-EA3 Video AF kernel modules.

Targets:
  - build/a7r3_laea3_probe.ko   (read-only telemetry + 21-site pre-flight check)
  - build/a7r3_laea3_vaf_l1.ko  (Stage 1: Layer 1 only, 8 sites / 32 B)
  - build/a7r3_laea3_vaf.ko     (Stage 2: Layer 1 + Layer 2, 31 sites / 100 B)

Toolchain auto-detection order:
  1. --llvm-bin / A7R3_LLVM_BIN / PATH / C:\\Program Files\\LLVM\\bin
  2. zig in PATH
  3. Python `ziglang` package (`<python> -m ziglang cc` / `ld.lld`)
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
ROOT_DIR = TOOLS_DIR.parent
SRC_DIR = ROOT_DIR / "src"
BUILD_DIR = ROOT_DIR / "build"

AVCAM_BASE = 0x635C6000
EXPECTED_VERMAGIC = b"vermagic=3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7 \x00"
EXPECTED_LICENSE = b"license=GPL\x00"
EXPECTED_DEPENDS = b"depends=\x00"
EXPECTED_THIS_MOD_SIZE = 0x13C

REL_NAMES = {
    0: "R_ARM_NONE",
    2: "R_ARM_ABS32",
    3: "R_ARM_REL32",
    28: "R_ARM_CALL",
    29: "R_ARM_JUMP24",
    40: "R_ARM_V4BX",
    42: "R_ARM_PREL31",
    43: "R_ARM_MOVW_ABS_NC",
    44: "R_ARM_MOVT_ABS",
    47: "R_ARM_THM_CALL",
    48: "R_ARM_THM_JUMP24",
}
ALLOWED_RELOC_IDS = {2, 28, 29, 40}  # ABS32, CALL, JUMP24, V4BX
ALLOWED_UND_SYMS = {
    "printk", "stop_machine", "on_each_cpu",
    "kthread_create_on_node", "wake_up_process", "kthread_should_stop",
    "kthread_stop", "msleep", "do_gettimeofday",
}

COMMON_CFLAGS = [
    "-marm",
    "-mfloat-abi=soft",
    "-Os",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-pic",
    "-fno-stack-protector",
    "-fno-unwind-tables",
    "-fno-asynchronous-unwind-tables",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-Wno-unused-parameter",
]


def exe_name(base: str) -> str:
    return f"{base}.exe" if os.name == "nt" else base


def resolve_toolchain(llvm_bin: Path | None) -> tuple[str, list[str], list[str], list[str] | None]:
    """Return (label, cc_prefix, lld_prefix, objcopy_prefix_or_none)."""
    candidates: list[Path] = []
    if llvm_bin is not None:
        candidates.append(llvm_bin)
    env_bin = os.environ.get("A7R3_LLVM_BIN")
    if env_bin:
        candidates.append(Path(env_bin))
    clang_in_path = shutil.which("clang")
    if clang_in_path:
        candidates.append(Path(clang_in_path).resolve().parent)
    if os.name == "nt":
        candidates.append(Path(r"C:\Program Files\LLVM\bin"))
    for d in candidates:
        cc = d / exe_name("clang")
        ld = d / exe_name("ld.lld")
        oc = d / exe_name("llvm-objcopy")
        if cc.is_file() and ld.is_file():
            return (f"LLVM ({d})", [str(cc)], [str(ld)], [str(oc)] if oc.is_file() else None)

    zig_path = shutil.which("zig")
    if zig_path:
        return (f"zig ({zig_path})", [zig_path, "cc"], [zig_path, "ld.lld"], None)

    try:
        res = subprocess.run(
            [sys.executable, "-m", "ziglang", "version"],
            check=True,
            capture_output=True,
            text=True,
        )
        ver = res.stdout.strip()
        return (
            f"ziglang {ver} ({sys.executable})",
            [sys.executable, "-m", "ziglang", "cc"],
            [sys.executable, "-m", "ziglang", "ld.lld"],
            None,
        )
    except Exception:
        pass

    raise RuntimeError(
        "No ARM cross-compiler found. Install LLVM (clang/ld.lld) or `pip install ziglang`."
    )


def run_checked(cmd: list[str]) -> None:
    print("[*]", " ".join(cmd))
    subprocess.run(cmd, check=True)


def get_cstr(blob: bytes, off: int) -> str:
    end = blob.find(b"\x00", off)
    if end == -1:
        end = len(blob)
    return blob[off:end].decode("ascii", errors="replace")


def verify_ko_elf(ko_path: Path, mod_name: str) -> None:
    """Pure-Python ELF32 ARM relocatable kernel module verifier."""
    data = ko_path.read_bytes()
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise RuntimeError(f"{ko_path.name}: not an ELF file")
    ei_class, ei_data, ei_ver = data[4], data[5], data[6]
    if ei_class != 1 or ei_data != 1 or ei_ver != 1:
        raise RuntimeError(
            f"{ko_path.name}: expected ELF32 little-endian v1 (got {ei_class},{ei_data},{ei_ver})"
        )
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_type != 1 or e_machine != 40:
        raise RuntimeError(
            f"{ko_path.name}: expected ET_REL(1)/EM_ARM(40) (got {e_type}/{e_machine})"
        )
    e_shoff, e_flags = struct.unpack_from("<II", data, 32)
    if (e_flags & 0xFF000000) != 0x05000000:
        raise RuntimeError(
            f"{ko_path.name}: expected ARM EABI v5 e_flags (0x05xxxxxx), got {e_flags:#010x}"
        )
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 46)
    if e_shoff == 0 or e_shnum == 0 or e_shentsize < 40:
        raise RuntimeError(f"{ko_path.name}: invalid section header table")

    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh = struct.unpack_from("<10I", data, off)
        secs.append(sh)
    shstr_off = secs[e_shstrndx][4]
    sec_by_name: dict[str, tuple[int, tuple[int, ...]]] = {}
    for i, sh in enumerate(secs):
        name = get_cstr(data, shstr_off + sh[0])
        sec_by_name[name] = (i, sh)
        if name in (".ARM.exidx", ".rel.ARM.exidx", ".ARM.extab", ".rel.ARM.extab"):
            raise RuntimeError(f"{ko_path.name}: forbidden unwind section present: {name}")

    # Verify .modinfo
    if ".modinfo" not in sec_by_name:
        raise RuntimeError(f"{ko_path.name}: missing .modinfo")
    _, mi_sh = sec_by_name[".modinfo"]
    modinfo = data[mi_sh[4] : mi_sh[4] + mi_sh[5]]
    for tok in (EXPECTED_LICENSE, EXPECTED_DEPENDS, EXPECTED_VERMAGIC):
        if tok not in modinfo:
            raise RuntimeError(f"{ko_path.name}: .modinfo missing {tok!r} (got {modinfo!r})")

    # Verify .gnu.linkonce.this_module
    if ".gnu.linkonce.this_module" not in sec_by_name:
        raise RuntimeError(f"{ko_path.name}: missing .gnu.linkonce.this_module")
    tm_idx, tm_sh = sec_by_name[".gnu.linkonce.this_module"]
    if tm_sh[5] != EXPECTED_THIS_MOD_SIZE:
        raise RuntimeError(
            f"{ko_path.name}: .gnu.linkonce.this_module size={tm_sh[5]:#x}, expected {EXPECTED_THIS_MOD_SIZE:#x}"
        )
    tm_data = data[tm_sh[4] : tm_sh[4] + tm_sh[5]]
    actual_name = get_cstr(tm_data, 0x0C)
    if actual_name != mod_name:
        raise RuntimeError(
            f"{ko_path.name}: __this_module name={actual_name!r}, expected {mod_name!r}"
        )

    # Parse symbol table
    if ".symtab" not in sec_by_name:
        raise RuntimeError(f"{ko_path.name}: missing .symtab")
    _, sym_sh = sec_by_name[".symtab"]
    str_sh = secs[sym_sh[6]]
    str_base = str_sh[4]
    sym_entsize = sym_sh[9] or 16
    sym_count = sym_sh[5] // sym_entsize

    symbols: list[tuple[str, int, int, int]] = []
    und_syms: set[str] = set()
    has_this_mod = False
    has_init = False
    has_cleanup = False
    for i in range(sym_count):
        st_name, st_val, st_size, st_info, st_other, st_shndx = struct.unpack_from(
            "<IIIBBH", data, sym_sh[4] + i * sym_entsize
        )
        name = get_cstr(data, str_base + st_name)
        bind = st_info >> 4
        symbols.append((name, bind, st_shndx, st_val))
        if st_shndx == 0 and name:
            und_syms.add(name)
        elif name == "__this_module" and bind == 1 and st_shndx == tm_idx:
            has_this_mod = True
        elif name == "init_module" and bind == 1 and st_shndx != 0:
            has_init = True
        elif name == "cleanup_module" and bind == 1 and st_shndx != 0:
            has_cleanup = True

    bad_und = und_syms - ALLOWED_UND_SYMS
    if bad_und:
        raise RuntimeError(f"{ko_path.name}: forbidden undefined symbols: {sorted(bad_und)}")
    if not (has_this_mod and has_init and has_cleanup):
        raise RuntimeError(
            f"{ko_path.name}: missing globals __this_module={has_this_mod} init={has_init} cleanup={has_cleanup}"
        )

    # Verify all SHT_REL entries and check __this_module init/cleanup relocs
    rel_types: set[str] = set()
    bad_rels: set[str] = set()
    tm_rel_targets: dict[int, str] = {}
    for name, (_, sh) in sec_by_name.items():
        sh_type, _, _, sh_off, sh_size, _, sh_info, _, sh_entsize = sh[1:]
        if sh_type == 4:  # SHT_RELA
            raise RuntimeError(f"{ko_path.name}: unexpected SHT_RELA section {name}")
        if sh_type != 9:  # SHT_REL
            continue
        entsize = sh_entsize or 8
        for j in range(sh_size // entsize):
            r_offset, r_info = struct.unpack_from("<II", data, sh_off + j * entsize)
            r_type = r_info & 0xFF
            r_sym = r_info >> 8
            r_name = REL_NAMES.get(r_type, f"R_ARM_{r_type}")
            rel_types.add(r_name)
            if r_type not in ALLOWED_RELOC_IDS:
                bad_rels.add(f"{name}+{r_offset:#x}:{r_name}")
            if sh_info == tm_idx and r_type == 2 and r_sym < len(symbols):
                tm_rel_targets[r_offset] = symbols[r_sym][0]

    if bad_rels:
        raise RuntimeError(f"{ko_path.name}: unsupported Linux 3.0 relocations: {sorted(bad_rels)}")
    if tm_rel_targets.get(0xBC) != "init_module" or tm_rel_targets.get(0x134) != "cleanup_module":
        raise RuntimeError(
            f"{ko_path.name}: __this_module relocs mismatch: {tm_rel_targets!r} "
            "(expected {0xbc: 'init_module', 0x134: 'cleanup_module'})"
        )

    sha = hashlib.sha256(data).hexdigest()
    print(f"[+] Verified {ko_path.name} ({len(data)} B, e_flags={e_flags:#010x}, sha256={sha[:16]}...)")
    print(f"    mod={mod_name!r} relocs={sorted(rel_types)} und={sorted(und_syms)}")


def parse_patches_from_header(hdr_path: Path) -> list[tuple[int, int, int, bytes, bytes]]:
    text = hdr_path.read_text(encoding="utf-8")
    m = re.search(r"g_laea3_patches\s*\[.*?\]\s*=\s*\{(.*?)\n\};", text, re.S)
    if not m:
        raise RuntimeError(f"Could not locate g_laea3_patches[] in {hdr_path}")
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    pat = re.compile(
        r"\{\s*(0x[0-9a-fA-F]+)u?\s*,\s*(\d+)u?\s*,\s*(A7R3_LAEA3_LAYER[12])\s*,"
        r"\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}\s*\}"
    )
    recs = []
    for va_s, len_s, layer_s, orig_s, repl_s in pat.findall(body):
        va = int(va_s, 16)
        ln = int(len_s, 10)
        layer = 1 if layer_s.endswith("1") else 2
        orig = bytes(int(x.strip(), 0) for x in orig_s.split(",") if x.strip())[:ln]
        repl = bytes(int(x.strip(), 0) for x in repl_s.split(",") if x.strip())[:ln]
        if len(orig) != ln or len(repl) != ln:
            raise RuntimeError(f"Bad patch byte count @ {va:#x}")
        recs.append((va, ln, layer, orig, repl))
    tm = re.search(r"#define\s+A7R3_LAEA3_TOTAL_COUNT\s+(\d+)u?", text)
    if not tm:
        raise RuntimeError(f"Could not locate A7R3_LAEA3_TOTAL_COUNT in {hdr_path}")
    expected_total = int(tm.group(1), 10)
    if len(recs) != expected_total:
        raise RuntimeError(f"Expected {expected_total} patch records in header, parsed {len(recs)}")
    return recs


def verify_against_avcam(avcam_path: Path) -> None:
    recs = parse_patches_from_header(SRC_DIR / "a7r3_laea3_patches.h")
    stock = avcam_path.read_bytes()
    stock_sha = hashlib.sha256(stock).hexdigest()
    work = bytearray(stock)

    print(f"\n[*] Verifying {len(recs)} patch records against {avcam_path} ({len(stock)} B, sha256={stock_sha[:16]}...)")
    l1_bytes = 0
    l2_bytes = 0
    for i, (va, ln, layer, orig, repl) in enumerate(recs):
        off = va - AVCAM_BASE
        if off < 0 or off + ln > len(stock):
            raise RuntimeError(f"Patch #{i} @ {va:#x} out of bounds for av-cam.bin")
        actual = stock[off : off + ln]
        if actual != orig:
            raise RuntimeError(
                f"Patch #{i} @ {va:#x} orig mismatch: actual={actual.hex()} != header={orig.hex()}"
            )
        if layer == 1:
            l1_bytes += ln
        else:
            l2_bytes += ln
        work[off : off + ln] = repl
        print(f"    [OK] #{i:2d} L{layer} 0x{va:08x} ({ln:2d}B): {orig.hex()} -> {repl.hex()}")

    # Double-check Thumb-2 unconditional branch at 0x63892b82 -> 0x63892c04
    hw = struct.unpack_from("<H", work, 0x63892B82 - AVCAM_BASE)[0]
    imm11 = hw & 0x7FF
    if imm11 & 0x400:
        imm11 -= 0x800
    target = 0x63892B82 + 4 + (imm11 << 1)
    if target != 0x63892C04:
        raise RuntimeError(f"Bad Thumb branch target @ 0x63892b82: {target:#x} != 0x63892c04")

    # Double-check Thumb-2 unconditional branch at 0x637d20b8 -> 0x637d20cc
    hw_b8 = struct.unpack_from("<H", work, 0x637D20B8 - AVCAM_BASE)[0]
    imm11_b8 = hw_b8 & 0x7FF
    if imm11_b8 & 0x400:
        imm11_b8 -= 0x800
    target_b8 = 0x637D20B8 + 4 + (imm11_b8 << 1)
    if target_b8 != 0x637D20CC:
        raise RuntimeError(f"Bad Thumb branch target @ 0x637d20b8: {target_b8:#x} != 0x637d20cc")

    # Double-check the validated Movie State-2/4 Phase-AF entry gate.
    hw_c5fa = struct.unpack_from("<H", work, 0x6381C5FA - AVCAM_BASE)[0]
    if hw_c5fa != 0xBF00:
        raise RuntimeError(
            f"Unexpected instruction at 0x6381c5fa after patches: {hw_c5fa:#06x} != 0xbf00"
        )

    # Double-check the early FPPD-enable compatibility guard bypass.
    hw_fppd_6844 = struct.unpack_from("<H", work, 0x637D6844 - AVCAM_BASE)[0]
    if hw_fppd_6844 != 0xBF00:
        raise RuntimeError(
            f"Unexpected instruction at 0x637d6844 after patches: {hw_fppd_6844:#06x} != 0xbf00"
        )

    # Double-check Movie-AF 0x637e9800() gate & Power Save kill15-preserve patches (#23a/#23b/#24..#26).
    for va, exp_hw in (
        (0x637E432E, 0xE034),  # b #0x637e439a
        (0x637E43A6, 0xD117),  # bne #0x637e43d8 (keep kill15=1 for 0x0283 suspend)
        (0x637F78B8, 0xBF00),
        (0x637F90C4, 0xBF00),
        (0x637CE9CE, 0x2000),
        (0x637CE9D0, 0xBF00),
    ):
        hw_v6 = struct.unpack_from("<H", work, va - AVCAM_BASE)[0]
        if hw_v6 != exp_hw:
            raise RuntimeError(
                f"Unexpected instruction at {va:#010x} after patches: {hw_v6:#06x} != {exp_hw:#06x}"
            )

    # Confirm raw unguarded #27 (0x637ea574 -> bl 0x63d004e8) is NOT applied (stock bl 0x63d0043c).
    hw1_574, hw2_574 = struct.unpack_from("<HH", work, 0x637EA574 - AVCAM_BASE)
    if hw1_574 != 0xF115 or hw2_574 != 0xF762:
        raise RuntimeError(
            f"Expected stock BL 0x63d0043c at 0x637ea574, got {hw1_574:#06x} {hw2_574:#06x}"
        )

    # Double-check native A-mount SSM FSM fast-path patches (#28..#30: v6g_ssm_fast).
    for va, exp_hw in (
        (0x6385672A, 0xBF00),  # nop (was bl #0x63855be4 cancel)
        (0x6385672C, 0xBF00),  # nop
        (0x63856268, 0xBF00),  # nop (skip msg 0x1C detour)
        (0x63856274, 0xD022),  # beq #0x638562bc (State 1 abs -> State 3 UART-gated msg 0x1D)
    ):
        hw_ssm = struct.unpack_from("<H", work, va - AVCAM_BASE)[0]
        if hw_ssm != exp_hw:
            raise RuntimeError(
                f"Unexpected instruction at {va:#010x} after patches: {hw_ssm:#06x} != {exp_hw:#06x}"
            )





    # Double-check raw[7] DMF_NONE patch and neighbors (beq 0x63892c96; movs r3,#0; strb r3,[r4,#7])
    hw_92 = struct.unpack_from("<H", work, 0x63892C92 - AVCAM_BASE)[0]
    hw_94 = struct.unpack_from("<H", work, 0x63892C94 - AVCAM_BASE)[0]
    hw_96 = struct.unpack_from("<H", work, 0x63892C96 - AVCAM_BASE)[0]
    if hw_92 != 0xD000 or hw_94 != 0x2300 or hw_96 != 0x71E3:
        raise RuntimeError(
            f"Unexpected instructions at 0x63892c92..0x63892c96: "
            f"92={hw_92:#06x} (exp 0xd000), 94={hw_94:#06x} (exp 0x2300), "
            f"96={hw_96:#06x} (exp 0x71e3)"
        )

    # Reverse-apply all patches and verify exact SHA-256 identity
    for va, ln, _, orig, repl in reversed(recs):
        off = va - AVCAM_BASE
        if bytes(work[off : off + ln]) != repl:
            raise RuntimeError(f"Forward read-back mismatch @ {va:#x}")
        work[off : off + ln] = orig
    rev_sha = hashlib.sha256(bytes(work)).hexdigest()
    if rev_sha != stock_sha:
        raise RuntimeError(f"Reverse-apply SHA-256 mismatch: {rev_sha} != {stock_sha}")

    print(
        f"[+] av-cam.bin dry-run PASSED: {len(recs)}/{len(recs)} orig exact "
        f"(L1={l1_bytes} B, L2={l2_bytes} B, total={l1_bytes+l2_bytes} B), "
        f"branch 0x63892b82->0x63892c04 exact, reverse sha256={rev_sha[:16]}..."
    )


def build_ko(
    cc: list[str],
    ld: list[str],
    objcopy: list[str] | None,
    c_src: Path,
    s_src: Path,
    out_ko: Path,
    mod_name: str,
    extra_cflags: list[str],
) -> None:
    obj_dir = BUILD_DIR / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    is_zig = "zig" in os.path.basename(cc[0]).lower() or "ziglang" in cc
    target_flag = ["-target", "arm-freestanding-eabi", "-mcpu=arm926ej_s"] if is_zig else ["--target=arm-linux-gnueabi", "-march=armv5te"]

    c_obj = obj_dir / f"{mod_name}.o"
    s_obj = obj_dir / f"meta_{mod_name}.o"
    run_checked([*cc, *target_flag, *COMMON_CFLAGS, *extra_cflags, f"-I{SRC_DIR}", "-c", str(c_src), "-o", str(c_obj)])
    run_checked([*cc, *target_flag, "-marm", "-fno-pic", "-c", str(s_src), "-o", str(s_obj)])
    discard_ld = obj_dir / "discard_exidx.ld"
    discard_ld.write_text("SECTIONS { /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) } }\n", encoding="ascii")
    run_checked([*ld, "-r", "-T", str(discard_ld), "-o", str(out_ko), str(c_obj), str(s_obj)])
    if objcopy is not None:
        run_checked([
            *objcopy,
            "-R", ".ARM.exidx",
            "-R", ".rel.ARM.exidx",
            "-R", ".ARM.extab",
            "-R", ".rel.ARM.extab",
            str(out_ko),
        ])
    verify_ko_elf(out_ko, mod_name)


def main() -> int:
    ap = argparse.ArgumentParser(description="Build A7R3 v3.10 Pure-RAM LA-EA3 Video AF kernel modules.")
    ap.add_argument("--llvm-bin", type=Path, default=None, help="Directory with clang/ld.lld/llvm-objcopy")
    ap.add_argument("--verify-avcam", type=Path, default=None, help="Read-only stock ILCE-7RM3 v3.10 av-cam.bin for dry-run check")
    args = ap.parse_args()

    label, cc, ld, objcopy = resolve_toolchain(args.llvm_bin)
    print(f"[*] Using toolchain: {label}")
    BUILD_DIR.mkdir(parents=True, exist_ok=True)

    targets = [
        ("a7r3_laea3_probe", SRC_DIR / "a7r3_laea3_probe.c", SRC_DIR / "meta_laea3_probe.S", []),
        ("a7r3_laea3_vaf_l1", SRC_DIR / "a7r3_laea3_vaf.c", SRC_DIR / "meta_laea3_vaf_l1.S", ["-DA7R3_LAEA3_ENABLE_L2=0"]),
        ("a7r3_laea3_vaf", SRC_DIR / "a7r3_laea3_vaf.c", SRC_DIR / "meta_laea3_vaf.S", ["-DA7R3_LAEA3_ENABLE_L2=1"]),
    ]
    for mod_name, c_src, s_src, extra in targets:
        build_ko(cc, ld, objcopy, c_src, s_src, BUILD_DIR / f"{mod_name}.ko", mod_name, extra)

    if args.verify_avcam is not None:
        verify_against_avcam(args.verify_avcam)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
