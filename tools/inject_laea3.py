#!/usr/bin/env python3
"""Pure-RAM USB Service Mode injector for ILCE-7RM3 v3.10 LA-EA3 Video AF .ko modules.

Reuses `deploy_ram.py` and `win_usb_driver.py` from `a7r3-ram-extension-menu/tools`
(override via env `A7R3_EXT_TOOLS_DIR`). All camera operations are strictly limited
to `/tmp_bt/` (tmpfs) with zero Flash writes.
"""
from __future__ import annotations

import argparse
import os
import sys
import traceback
from contextlib import nullcontext
from pathlib import Path
from typing import TextIO

PROJECT_DIR = Path(__file__).resolve().parent.parent
BUILD_DIR = PROJECT_DIR / "build"
EXT_TOOLS_DIR = Path(
    os.environ.get(
        "A7R3_EXT_TOOLS_DIR",
        r"C:\Users\67137\.gemini\antigravity\scratch\la-ea3-fw-analysis\a7r3-ram-extension-menu\tools",
    )
)

MODULES: dict[str, tuple[Path, str]] = {
    "probe": (BUILD_DIR / "a7r3_laea3_probe.ko", "a7r3_laea3_probe"),
    "l1": (BUILD_DIR / "a7r3_laea3_vaf_l1.ko", "a7r3_laea3_vaf_l1"),
    "full": (BUILD_DIR / "a7r3_laea3_vaf.ko", "a7r3_laea3_vaf"),
}

# Exact module names ordered for clean teardown (avoid prefix collisions like vaf vs vaf_l1).
KNOWN_MODULE_NAMES: tuple[str, ...] = (
    "a7r3_laea3_vaf",
    "a7r3_laea3_vaf_l1",
    "a7r3_laea3_probe",
)


class _TeeStream:
    def __init__(self, primary: TextIO, log_fh: TextIO):
        self._primary = primary
        self._log_fh = log_fh

    def write(self, data: str) -> int:
        if not data:
            return 0
        try:
            self._primary.write(data)
            self._primary.flush()
        except Exception:
            pass
        self._log_fh.write(data)
        self._log_fh.flush()
        return len(data)

    def flush(self) -> None:
        try:
            self._primary.flush()
        except Exception:
            pass
        try:
            self._log_fh.flush()
        except Exception:
            pass

    def isatty(self) -> bool:
        try:
            return bool(self._primary.isatty())
        except Exception:
            return False


def _import_ext_tools():
    import types

    if not EXT_TOOLS_DIR.is_dir():
        raise FileNotFoundError(
            f"未找到参考工具目录: {EXT_TOOLS_DIR} (可通过环境变量 A7R3_EXT_TOOLS_DIR 指定)"
        )
    ext_str = str(EXT_TOOLS_DIR)
    if ext_str not in sys.path:
        sys.path.insert(0, ext_str)

    # .ko injection only needs ram_loader.terminal_shell; stub the keystone-dependent
    # userspace .so helpers before importing deploy_ram so keystone-engine is not required.
    import ram_loader  # type: ignore[import-not-found]  # noqa: F401
    if "ram_loader.build_mem_writer" not in sys.modules:
        stub_mw = types.ModuleType("ram_loader.build_mem_writer")
        stub_mw.build_mem_writer_elf = None  # type: ignore[attr-defined]
        sys.modules["ram_loader.build_mem_writer"] = stub_mw
    if "ram_loader.build_show_hex" not in sys.modules:
        stub_sh = types.ModuleType("ram_loader.build_show_hex")
        stub_sh.build_show_hex_elf = None  # type: ignore[attr-defined]
        sys.modules["ram_loader.build_show_hex"] = stub_sh

    import deploy_ram as d  # type: ignore[import-not-found]
    import win_usb_driver as w  # type: ignore[import-not-found]

    return d, w


def _loaded_module_names(sh) -> list[str]:
    mods_text = sh("/bin/busybox cat /proc/modules 2>/dev/null || true")
    loaded: list[str] = []
    for line in mods_text.splitlines():
        if not line:
            continue
        first = line.split()[0]
        if first in KNOWN_MODULE_NAMES:
            loaded.append(first)
    return loaded


def _unload_module_exact(sh, mod_name: str) -> str:
    cmd = (
        f"if /bin/busybox grep -q '^{mod_name} ' /proc/modules 2>/dev/null; then "
        f"/sbin/rmmod {mod_name} 2>&1 || rmmod {mod_name} 2>&1; echo RMMOD_RC_$?; "
        "else echo RMMOD_SKIP; fi"
    )
    return sh(cmd, timeout=20).strip()


def _unload_all_known(sh, remove_files: bool = True) -> None:
    loaded = _loaded_module_names(sh)
    for mod_name in KNOWN_MODULE_NAMES:
        if mod_name in loaded:
            print(f"[*] 正在卸载已加载模块: {mod_name}")
            out = _unload_module_exact(sh, mod_name)
            print(out)
            if "RMMOD_RC_0" not in out:
                raise RuntimeError(f"卸载模块 {mod_name} 失败:\n{out}")
    if remove_files:
        sh("rm -f /tmp_bt/a7r3_laea3_*.ko; true", timeout=15)


def _print_dmesg_and_modules(sh) -> None:
    print("=== /proc/modules (a7r3) ===")
    mods = sh("/bin/busybox grep 'a7r3' /proc/modules 2>/dev/null || true", timeout=15).strip()
    print(mods if mods else "(none)")
    print("=== dmesg (a7r3_laea3) ===")
    log = sh(
        "/bin/busybox dmesg | /bin/busybox grep a7r3_laea3 || true",
        timeout=20,
    ).strip()
    print(log if log else "(no a7r3_laea3 lines in dmesg)")


def _read_wake_locks(sh) -> str:
    try:
        out = sh("/bin/busybox cat /sys/power/wake_lock 2>/dev/null || true", timeout=10).strip()
        return out if out else "(empty)"
    except Exception as exc:
        return f"(read error: {exc})"


def _ensure_wake_unlocked(sh) -> str:
    """Never hold 'keepalive'; unlock any leftover lock from prior runs."""
    before = _read_wake_locks(sh)
    print(f"[*] /sys/power/wake_lock (before): {before}")
    if "keepalive" in before:
        try:
            sh("echo -n 'keepalive' > /sys/power/wake_unlock 2>/dev/null || true", timeout=10)
            after = _read_wake_locks(sh)
            print(f"[*] /sys/power/wake_lock (after unlock): {after}")
            return after
        except Exception as exc:
            print(f"[!] 释放 keepalive wake_unlock 失败: {exc}")
    return before


def _open_session(d, w, *, keep_driver: bool, no_driver_guard: bool, force: bool):
    d.require_usb_runtime()
    use_guard = w.is_windows() and not no_driver_guard
    guard_ctx = w.SonyDriverGuard(auto_restore=not keep_driver) if use_guard else nullcontext()
    seen_senser: set[int] = set()
    wait_cb = (lambda: w.ensure_service_mode_driver_ready(seen_senser)) if (w.is_windows() and not no_driver_guard) else None
    return guard_ctx, wait_cb


def _run_with_service_session(d, w, *, keep_driver: bool, no_driver_guard: bool, force: bool, fn) -> int:
    guard_ctx, wait_cb = _open_session(
        d,
        w,
        keep_driver=keep_driver,
        no_driver_guard=no_driver_guard,
        force=force,
    )
    with guard_ctx:
        with d.open_usb_drivers() as driver:
            dev = d.ensure_service_terminal(driver, force=force, on_wait_senser=wait_cb)
            cam = d.SonySenserCamera(dev)
            backend = d.SenserPlatformBackend(cam)
            sh = lambda cmd, timeout=15: d.shell_command(dev, cmd, timeout=timeout)
            try:
                return int(fn(backend, sh) or 0)
            finally:
                try:
                    cam.setTerminalEnable(False)
                    print("[*] 已关闭 Service Mode 终端 (setTerminalEnable(False))")
                except Exception as exc:
                    print(f"[!] 关闭 Service Mode 终端失败: {exc}")


def _cmd_status(d, w) -> int:
    print(f"Python: {sys.executable}")
    print(f"EXT_TOOLS_DIR: {EXT_TOOLS_DIR}")
    print(f"IS_ADMIN: {w.is_admin()}")
    print("=== Windows PnP / Driver Status ===")
    for line in w.format_status_lines():
        print(line)
    print("=== libusb / PMCA Diagnosis ===")
    print(d.diagnose_sony_usb_state())
    print("=== Local Module Binaries ===")
    for key, (path, mod_name) in MODULES.items():
        if path.is_file():
            data = d.validate_arm32_kmod_elf(path)
            print(f"  {key:5s}: {path.name} ({len(data)} B, mod={mod_name}) [ELF OK]")
        else:
            print(f"  {key:5s}: {path} [MISSING]")
    return 0


def _cmd_probe(d, w, args) -> int:
    ko_path, mod_name = MODULES["probe"]
    ko_bytes = d.validate_arm32_kmod_elf(ko_path)
    print(f"[*] 阶段 0 只读探针: {ko_path} ({len(ko_bytes)} B, mod={mod_name})")

    def body(backend, sh) -> int:
        _ensure_wake_unlocked(sh)
        d.check_tmpbt_space(sh, len(ko_bytes) + 4096)
        if mod_name in _loaded_module_names(sh):
            print(f"[*] 发现残留模块 {mod_name}，先卸载...")
            out = _unload_module_exact(sh, mod_name)
            print(out)
        remote_ko = f"/tmp_bt/{ko_path.name}"
        print(f"[*] 上传 {remote_ko} ...")
        d.upload_tmpbt(backend, sh, remote_ko, ko_bytes)
        try:
            print(f"[*] 加载 {mod_name} ...")
            ins_out = d._run_insmod(sh, remote_ko, mod_name)
            print(ins_out.strip())
            _print_dmesg_and_modules(sh)
        finally:
            print(f"[*] 卸载并清理 {mod_name} ...")
            rm_out = sh(
                f"if /bin/busybox grep -q '^{mod_name} ' /proc/modules 2>/dev/null; then "
                f"/sbin/rmmod {mod_name} 2>&1 || rmmod {mod_name} 2>&1; echo RMMOD_RC_$?; "
                "else echo RMMOD_SKIP; fi; "
                f"rm -f {remote_ko}; true",
                timeout=20,
            )
            print(rm_out.strip())
        return 0

    return _run_with_service_session(
        d,
        w,
        keep_driver=args.keep_driver,
        no_driver_guard=args.no_driver_guard,
        force=args.force,
        fn=body,
    )


def _cmd_load_patch(d, w, args, key: str) -> int:
    ko_path, mod_name = MODULES[key]
    ko_bytes = d.validate_arm32_kmod_elf(ko_path)
    print(f"[*] 加载补丁模块 [{key}]: {ko_path} ({len(ko_bytes)} B, mod={mod_name})")

    def body(backend, sh) -> int:
        _ensure_wake_unlocked(sh)
        d.check_tmpbt_space(sh, len(ko_bytes) + 4096)
        _unload_all_known(sh, remove_files=True)
        remote_ko = f"/tmp_bt/{ko_path.name}"
        print(f"[*] 上传 {remote_ko} ...")
        d.upload_tmpbt(backend, sh, remote_ko, ko_bytes)
        print(f"[*] 加载 {mod_name} ...")
        ins_out = d._run_insmod(sh, remote_ko, mod_name)
        print(ins_out.strip())
        _print_dmesg_and_modules(sh)
        after = _read_wake_locks(sh)
        print(f"[*] /sys/power/wake_lock (final): {after}")
        return 0

    return _run_with_service_session(
        d,
        w,
        keep_driver=args.keep_driver,
        no_driver_guard=args.no_driver_guard,
        force=args.force,
        fn=body,
    )


def _cmd_probe_then_full(d, w, args) -> int:
    probe_path, probe_mod = MODULES["probe"]
    full_path, full_mod = MODULES["full"]
    probe_bytes = d.validate_arm32_kmod_elf(probe_path)
    full_bytes = d.validate_arm32_kmod_elf(full_path)
    print(
        f"[*] 组合任务: 先只读抓拍 ({probe_path.name}, {len(probe_bytes)} B)，"
        f"再切到阶段 2 完整版 ({full_path.name}, {len(full_bytes)} B)"
    )

    def body(backend, sh) -> int:
        _ensure_wake_unlocked(sh)
        d.check_tmpbt_space(sh, len(probe_bytes) + len(full_bytes) + 8192)

        if probe_mod in _loaded_module_names(sh):
            print(f"[*] 发现残留模块 {probe_mod}，先卸载...")
            out = _unload_module_exact(sh, probe_mod)
            print(out)
        remote_probe = f"/tmp_bt/{probe_path.name}"
        print(f"[*] 上传 {remote_probe} ...")
        d.upload_tmpbt(backend, sh, remote_probe, probe_bytes)
        try:
            print(f"[*] 加载 {probe_mod} ...")
            ins_out = d._run_insmod(sh, remote_probe, probe_mod)
            print(ins_out.strip())
            print("=== [STAGE 1 LIVE SNAPSHOT] ===")
            _print_dmesg_and_modules(sh)
        finally:
            print(f"[*] 卸载并清理 {probe_mod} ...")
            rm_out = sh(
                f"if /bin/busybox grep -q '^{probe_mod} ' /proc/modules 2>/dev/null; then "
                f"/sbin/rmmod {probe_mod} 2>&1 || rmmod {probe_mod} 2>&1; echo RMMOD_RC_$?; "
                "else echo RMMOD_SKIP; fi; "
                f"rm -f {remote_probe}; true",
                timeout=20,
            )
            print(rm_out.strip())

        print("[*] 卸载阶段 1/旧补丁模块并切到阶段 2 完整版 ...")
        _unload_all_known(sh, remove_files=True)
        remote_full = f"/tmp_bt/{full_path.name}"
        print(f"[*] 上传 {remote_full} ...")
        d.upload_tmpbt(backend, sh, remote_full, full_bytes)
        print(f"[*] 加载 {full_mod} ...")
        ins_out = d._run_insmod(sh, remote_full, full_mod)
        print(ins_out.strip())
        print("=== [STAGE 2 LOADED] ===")
        _print_dmesg_and_modules(sh)
        return 0

    return _run_with_service_session(
        d,
        w,
        keep_driver=args.keep_driver,
        no_driver_guard=args.no_driver_guard,
        force=args.force,
        fn=body,
    )


def _cmd_unload(d, w, args) -> int:
    def body(_backend, sh) -> int:
        _unload_all_known(sh, remove_files=True)
        sh("echo -n 'keepalive' > /sys/power/wake_unlock 2>/dev/null || true", timeout=10)
        _print_dmesg_and_modules(sh)
        return 0

    return _run_with_service_session(
        d,
        w,
        keep_driver=args.keep_driver,
        no_driver_guard=args.no_driver_guard,
        force=args.force,
        fn=body,
    )


def _cmd_dmesg(d, w, args) -> int:
    def body(_backend, sh) -> int:
        _print_dmesg_and_modules(sh)
        return 0

    return _run_with_service_session(
        d,
        w,
        keep_driver=args.keep_driver,
        no_driver_guard=args.no_driver_guard,
        force=args.force,
        fn=body,
    )


def _cmd_restore_driver(w) -> int:
    res = w.restore_all_sony_drivers(verbose=True)
    return 0 if (not res["errors"] and not res["remaining"]) else 1


def _build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="ILCE-7RM3 v3.10 LA-EA3 Video AF pure-RAM .ko injector"
    )
    ap.add_argument(
        "action",
        choices=("status", "probe", "l1", "full", "probe-then-full", "unload", "dmesg", "restore-driver"),
    )
    ap.add_argument(
        "--keep-driver",
        action="store_true",
        help="Keep temporary Windows libusb-win32 driver after finishing (for multi-step debugging)",
    )
    ap.add_argument(
        "--no-driver-guard",
        action="store_true",
        help="Do not auto-switch/restore Windows USB driver (assumes libusb0 is already bound)",
    )
    ap.add_argument(
        "--force",
        action="store_true",
        help="Pass --force to ensure_service_terminal model safety check",
    )
    ap.add_argument(
        "--log-file",
        type=Path,
        default=None,
        help="Tee stdout/stderr into UTF-8 log file (used for elevated UAC runs)",
    )
    return ap


def main() -> int:
    args = _build_parser().parse_args()
    log_fh: TextIO | None = None
    orig_stdout, orig_stderr = sys.stdout, sys.stderr
    try:
        if args.log_file is not None:
            args.log_file.parent.mkdir(parents=True, exist_ok=True)
            log_fh = args.log_file.open("w", encoding="utf-8", errors="replace", newline="\n")
            sys.stdout = _TeeStream(orig_stdout, log_fh)  # type: ignore[assignment]
            sys.stderr = _TeeStream(orig_stderr, log_fh)  # type: ignore[assignment]

        d, w = _import_ext_tools()
        if args.action == "status":
            return _cmd_status(d, w)
        if args.action == "probe":
            return _cmd_probe(d, w, args)
        if args.action in ("l1", "full"):
            return _cmd_load_patch(d, w, args, args.action)
        if args.action == "probe-then-full":
            return _cmd_probe_then_full(d, w, args)
        if args.action == "unload":
            return _cmd_unload(d, w, args)
        if args.action == "dmesg":
            return _cmd_dmesg(d, w, args)
        if args.action == "restore-driver":
            return _cmd_restore_driver(w)
        return 2
    except Exception:
        traceback.print_exc()
        return 1
    finally:
        try:
            sys.stdout.flush()
            sys.stderr.flush()
        except Exception:
            pass
        sys.stdout = orig_stdout
        sys.stderr = orig_stderr
        if log_fh is not None:
            try:
                log_fh.flush()
                log_fh.close()
            except Exception:
                pass


if __name__ == "__main__":
    raise SystemExit(main())
