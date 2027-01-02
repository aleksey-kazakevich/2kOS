#!/usr/bin/env python3
"""
2kOS Build System
─────────────────
• Auto-detects paths relative to this script (works anywhere — WSL, Linux, etc.)
• Preserves cmdline / timeout / quiet from existing limine.conf
• Pretty output with stages, timers and a summary banner
"""

import os
import sys
import time
import shutil
import hashlib
import re
import tempfile
import subprocess
import argparse
from pathlib import Path

# ═══════════════════════════════════════════════════════════════
# PATHS — auto-detected, no manual editing needed
# ═══════════════════════════════════════════════════════════════
SCRIPT_PATH  = Path(__file__).resolve()
PROJECT_ROOT = SCRIPT_PATH.parent.parent            # Build.py lives in Tools/
TOOLS_DIR    = PROJECT_ROOT / "Tools" / "Make"
KERNEL_DIR   = PROJECT_ROOT / "Kernel"
APPS_DIR     = PROJECT_ROOT / "Apps"
BUILD_TMP    = Path(tempfile.gettempdir()) / "2kOS_build"
ISO_OUT_DIR  = PROJECT_ROOT
APP_CONFIG_MK = APPS_DIR / "Build" / "AppConfig.mk"

HASHES_TOOL  = PROJECT_ROOT / "Tools" / "GenKernelHashes.py"
HASHES_C     = KERNEL_DIR / "Source" / "Security" / "KernelHashes.c"
KERNEL_BIN   = KERNEL_DIR / "Bin" / "kernel"
LIMINE_CONF  = TOOLS_DIR / "limine.conf"

ISO_BIOS_NAME = "2kOS-B.iso"
ISO_UEFI_NAME = "2kOS-U.iso"



# ═══════════════════════════════════════════════════════════════
# COLORS & PRETTY PRINTING
# ═══════════════════════════════════════════════════════════════
C_GREEN  = "\033[0;32m"
C_YELLOW = "\033[1;33m"
C_RED    = "\033[0;31m"
C_BLUE   = "\033[0;34m"
C_CYAN   = "\033[0;36m"
C_DIM    = "\033[2m"
C_BOLD   = "\033[1m"
C_NC     = "\033[0m"

W = 62   # banner width

def banner():
    print()
    print(f"{C_BOLD}{'═' * W}{C_NC}")
    print(f"{C_BOLD}  2kOS Build System{C_NC}")
    print(f"{C_BOLD}{'═' * W}{C_NC}")

def section(title):
    pad = W - len(title) - 2
    left = pad // 2
    right = pad - left
    print()
    print(f"{C_CYAN}╭{'─' * (W - 2)}╮{C_NC}")
    print(f"{C_CYAN}│{C_NC}{' ' * left}{C_BOLD}{title}{C_NC}{' ' * right}{C_CYAN}│{C_NC}")
    print(f"{C_CYAN}╰{'─' * (W - 2)}╯{C_NC}")

def ok(msg):    print(f"  {C_GREEN}✓{C_NC} {msg}")
def warn(msg):  print(f"  {C_YELLOW}!{C_NC} {msg}")
def err(msg):   print(f"  {C_RED}✗{C_NC} {msg}")
def info(msg):  print(f"  {C_BLUE}·{C_NC} {msg}")

def summary(lines):
    print()
    print(f"{C_BOLD}{'═' * W}{C_NC}")
    for line in lines:
        print(f"{C_BOLD}  {line}{C_NC}")
    print(f"{C_BOLD}{'═' * W}{C_NC}")
    print()

def fmt_duration(sec):
    if sec < 1:    return f"{sec * 1000:.0f}ms"
    if sec < 60:   return f"{sec:.1f}s"
    m, s = divmod(int(sec), 60)
    return f"{m}m{s:02d}s"

def fmt_size(b):
    if b < 1024:          return f"{b} B"
    if b < 1024 * 1024:   return f"{b / 1024:.1f} KB"
    return f"{b / 1024 / 1024:.2f} MB"

# ═══════════════════════════════════════════════════════════════
# PATH CHECKS
# ═══════════════════════════════════════════════════════════════
COMPONENTS   = [("Kernel", KERNEL_DIR)]
EXCLUDE_DIRS = {".git", ".svn", "__pycache__", "Build", "Bin", "Tools", "include"}

_SEC_RE = re.compile(
    r'^\s*\[\s*\d+\]\s+'
    r'(\S+)\s+'
    r'(\S+)\s+'
    r'([0-9a-fA-F]+)\s+'
    r'([0-9a-fA-F]+)\s+'
    r'([0-9a-fA-F]+)\s+'
    r'(\S+)\s+'
    r'(\S*)'
)

def check_paths():
    paths = [
        (PROJECT_ROOT, "Project root"),
        (KERNEL_DIR,   "Kernel directory"),
        (TOOLS_DIR,    "Tools/Make directory"),
        (HASHES_TOOL,  "GenKernelHashes.py"),
    ]
    ok_flag = True
    for path, name in paths:
        p = Path(path)
        if not p.exists():
            err(f"{name} does not exist: {p}")
            ok_flag = False
    return ok_flag

# ═══════════════════════════════════════════════════════════════
# MAKEFILE DISCOVERY & BUILD
# ═══════════════════════════════════════════════════════════════
def find_makefiles(root_dir):
    makefiles = []
    root = Path(root_dir).resolve()
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in EXCLUDE_DIRS]
        for name in ("Makefile", "makefile"):
            if name in filenames:
                makefiles.append(Path(dirpath) / name)
    return sorted(makefiles)

def find_all_makefiles():
    all_makefiles = []
    for name, path in COMPONENTS:
        if not Path(path).exists():
            warn(f"Component '{name}' not found: {path}")
            continue
        all_makefiles.extend(find_makefiles(path))
    return all_makefiles

def build_makefile(makefile_path, verbose=False, force=False):
    build_dir = makefile_path.parent
    try:
        rel_path = build_dir.relative_to(PROJECT_ROOT)
    except ValueError:
        rel_path = build_dir
    tag = f"{C_DIM}(forced){C_NC}" if force else ""
    print(f"  {C_CYAN}→{C_NC} {rel_path} {tag}")
    os.chdir(build_dir)
    cmd = ["make", f"-j{os.cpu_count()}"]
    if force:    cmd.append("-B")
    if verbose:  cmd.append("V=1")
    try:
        t0 = time.time()
        result = subprocess.run(cmd, capture_output=True, text=True)
        dur = time.time() - t0
        if result.returncode == 0:
            ok(f"{rel_path}  {C_DIM}({fmt_duration(dur)}){C_NC}")
            return True
        err(f"{rel_path} failed  {C_DIM}({fmt_duration(dur)}){C_NC}")
        if result.stderr:
            for line in result.stderr.splitlines()[:10]:
                print(f"      {C_DIM}{line}{C_NC}")
        return False
    except Exception as e:
        err(f"{rel_path} exception: {e}")
        return False

def build_all(verbose=False, force_dirs=None):
    makefiles = find_all_makefiles()
    if not makefiles:
        err("No Makefiles found")
        return False
    info(f"Makefiles: {len(makefiles)}")
    makefiles.sort(key=lambda x: len(x.parent.parents))
    force_dirs = force_dirs or set()
    success = 0
    failed = []
    for mf in makefiles:
        force = mf.parent in force_dirs
        if build_makefile(mf, verbose, force):
            success += 1
        else:
            failed.append(mf)
    if failed:
        warn(f"Failed: {len(failed)}/{len(makefiles)}")
        for f in failed:
            try:
                rel = f.parent.relative_to(PROJECT_ROOT)
            except ValueError:
                rel = f.parent
            warn(f"  {rel}")
        return False
    return True

# ═══════════════════════════════════════════════════════════════
# APPS
# ═══════════════════════════════════════════════════════════════
def parse_app_config():
    enabled = []
    flags = {}
    if not APP_CONFIG_MK.exists():
        return enabled, flags
    content = APP_CONFIG_MK.read_text()
    for line in content.splitlines():
        line = line.strip()
        if line.startswith("APP_") and ":=" in line:
            key, val = line.split(":=", 1)
            key = key.strip()
            val = val.strip().lower()
            if key.startswith("APP_") and not key.startswith("APP_BINARIES") and not key.startswith("APP_SRCS"):
                app_name = key[4:].lower()
                flags[app_name] = val
                if val == 'y':
                    enabled.append(app_name)
    return enabled, flags

def find_app_dirs():
    enabled_apps, _ = parse_app_config()
    if not enabled_apps:
        info("No apps enabled in AppConfig.mk")
        return []
    
    apps = []
    if not APPS_DIR.exists():
        return apps
    for entry in sorted(APPS_DIR.iterdir()):
        if not entry.is_dir():
            continue
        if not (entry / "Makefile").exists():
            continue
        if entry.name.lower() in enabled_apps:
            apps.append(entry)
        else:
            info(f"Skipping disabled app: {entry.name}")
    return apps

def build_apps():
    app_dirs = find_app_dirs()
    if not app_dirs:
        info("No apps to build (all disabled or no AppConfig.mk)")
        return []
    info(f"Building {len(app_dirs)} enabled app(s)...")
    built_bins = []
    for app_dir in app_dirs:
        app_name = app_dir.name
        os.chdir(app_dir)
        cmd = ["make", f"-j{os.cpu_count()}"]
        try:
            t0 = time.time()
            result = subprocess.run(cmd, capture_output=True, text=True)
            dur = time.time() - t0
            if result.returncode != 0:
                err(f"{app_name}  {C_DIM}({fmt_duration(dur)}){C_NC}")
                if result.stderr:
                    print(f"      {C_DIM}{result.stderr.splitlines()[0]}{C_NC}")
                continue
            bin_path = app_dir / app_name
            if bin_path.exists() and bin_path.is_file():
                built_bins.append((app_name, bin_path))
                ok(f"{app_name:<14} {C_DIM}({fmt_duration(dur)}){C_NC}")
            else:
                warn(f"{app_name}: binary not found at {bin_path}")
        except Exception as e:
            err(f"{app_name}: {e}")
    return built_bins

# ═══════════════════════════════════════════════════════════════
# LIMINE.CONF — preserves cmdline / timeout / quiet
# ═══════════════════════════════════════════════════════════════
def read_existing_limine_config():
    """Read user settings from existing limine.conf (if any)."""
    defaults = {"cmdline": "", "timeout": "0", "quiet": "yes"}
    if not LIMINE_CONF.exists():
        return defaults
    try:
        content = LIMINE_CONF.read_text()
    except OSError:
        return defaults
    for line in content.splitlines():
        s = line.strip()
        if s.startswith("cmdline:"):
            defaults["cmdline"] = s[len("cmdline:"):].strip()
        elif s.startswith("timeout:"):
            defaults["timeout"] = s[len("timeout:"):].strip()
        elif s.startswith("quiet:"):
            defaults["quiet"] = s[len("quiet:"):].strip()
    return defaults

def generate_limine_conf(built_apps):
    """Generate limine.conf, preserving user's cmdline / timeout / quiet."""
    cfg = read_existing_limine_config()
    lines = [
        f"timeout: {cfg['timeout']}",
        f"quiet: {cfg['quiet']}",
        "/2kOS",
        "    protocol: limine",
        "    path: boot():/kernel",
        f"    cmdline: {cfg['cmdline']}",
        "",
    ]
    
    startup_path = TOOLS_DIR / "STARTUP"
    if startup_path.exists():
        lines.append(f"    module_path: boot():/STARTUP")
        lines.append(f"    module_string: STARTUP")
        lines.append("")
        ok(f"STARTUP module will be included")
    else:
        info("No STARTUP file found, skipping")
    
    for app_name, _ in built_apps:
        lines.append(f"    module_path: boot():/apps/app_{app_name}")
        lines.append(f"    module_string: app_{app_name}")
    lines.append("")

    LIMINE_CONF.parent.mkdir(parents=True, exist_ok=True)
    LIMINE_CONF.write_text("\n".join(lines))
    return cfg

# ═══════════════════════════════════════════════════════════════
# INTEGRITY — ELF helpers
# ═══════════════════════════════════════════════════════════════
def _read_symbols(elf_path):
    try:
        out = subprocess.check_output(["readelf", "-sW", str(elf_path)], text=True)
    except subprocess.CalledProcessError as e:
        err(f"readelf -sW failed: {e}")
        return {}
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 8:
            continue
        try:
            value = int(parts[1], 16)
            size  = int(parts[2], 0)
        except ValueError:
            continue
        syms[parts[7]] = (value, size)
    return syms

def _read_sections(elf_path):
    try:
        out = subprocess.check_output(["readelf", "-SW", str(elf_path)], text=True)
    except subprocess.CalledProcessError as e:
        err(f"readelf -SW failed: {e}")
        return {}
    secs = {}
    for line in out.splitlines():
        m = _SEC_RE.match(line)
        if not m:
            continue
        name = m.group(1)
        addr = int(m.group(3), 16)
        off  = int(m.group(4), 16)
        size = int(m.group(5), 16)
        secs[name] = (addr, off, size)
    return secs

def _read_segments(elf_path):
    try:
        out = subprocess.check_output(["readelf", "-lW", str(elf_path)], text=True)
    except subprocess.CalledProcessError as e:
        err(f"readelf -lW failed: {e}")
        return []
    segs = []
    for line in out.splitlines():
        line = line.strip()
        if not line.startswith("LOAD"):
            continue
        parts = line.split()
        try:
            off    = int(parts[1], 16)
            vaddr  = int(parts[2], 16)
            filesz = int(parts[4], 16)
            memsz  = int(parts[5], 16)
        except (ValueError, IndexError):
            continue
        segs.append((vaddr, off, filesz, memsz))
    return segs

def _read_vaddr(elf_path, vaddr, size):
    segs = _read_segments(elf_path)
    with open(elf_path, "rb") as f:
        data = f.read()
    end = vaddr + size
    for (vaddr_seg, off_seg, filesz, memsz) in segs:
        if vaddr >= vaddr_seg and end <= vaddr_seg + filesz:
            delta = vaddr - vaddr_seg
            return data[off_seg + delta: off_seg + delta + size]
    raise RuntimeError(
        f"vaddr 0x{vaddr:x}+0x{size:x} not covered by any PT_LOAD in {elf_path}"
    )

def _text_region_sha(elf_path):
    syms = _read_symbols(elf_path)
    if "KernelTextStart" not in syms or "KernelTextEnd" not in syms:
        err(f"{elf_path}: KernelTextStart/End not found")
        return None
    start, _ = syms["KernelTextStart"]
    end, _   = syms["KernelTextEnd"]
    length = end - start
    if length <= 0:
        err(f"{elf_path}: KernelTextStart >= KernelTextEnd")
        return None
    h = hashlib.sha256()
    off = 0
    CH = 1 << 20
    while off < length:
        n = min(CH, length - off)
        h.update(_read_vaddr(elf_path, start + off, n))
        off += n
    return h.hexdigest()

def _hashdata_section_present(elf_path):
    secs = _read_sections(elf_path)
    if ".hashdata" not in secs:
        return False, "section .hashdata not found"
    if ".rodata" not in secs:
        return False, "section .rodata not found"
    rh_addr, _, rh_sz = secs[".rodata"]
    hh_addr, _, hh_sz = secs[".hashdata"]
    if hh_addr < rh_addr + rh_sz:
        return False, (f".hashdata (0x{hh_addr:x}) overlaps .rodata "
                       f"(0x{rh_addr:x}+0x{rh_sz:x})")
    return True, "ok"

# ═══════════════════════════════════════════════════════════════
# INTEGRITY — two-pass build
# ═══════════════════════════════════════════════════════════════
def _write_hashes_stub():
    HASHES_C.parent.mkdir(parents=True, exist_ok=True)
    bin_sec = KERNEL_DIR / "Bin" / "Source" / "Security"
    if bin_sec.exists():
        for pat in ("KernelHashes.c.o", "KernelHashes.c.d"):
            p = bin_sec / pat
            if p.exists():
                try:
                    p.unlink()
                except OSError:
                    pass
    HASHES_C.write_text(
        "/* Build.py bootstrap stub. Overwritten by GenKernelHashes.py. */\n"
        "#include <Types.h>\n"
        "#include <Security/Integrity.h>\n"
        "__attribute__((section(\".hashdata\"), used, aligned(4096)))\n"
        "IntegrityRegion GKernelRegions[INTEGRITY_MAX_REGIONS];\n"
        "__attribute__((section(\".hashdata\"), used))\n"
        "UINT32 GKernelRegionCount = 0;\n"
    )

def _hashdata_size(elf_path):
    secs = _read_sections(elf_path)
    if ".hashdata" not in secs:
        return None
    return secs[".hashdata"][2]

def run_integrity_pass():
    _write_hashes_stub()
    info("Integrity pass-1 (bootstrap)...")
    if not build_all(verbose=False, force_dirs={KERNEL_DIR}):
        err("pass-1 build failed")
        return False
    if not KERNEL_BIN.exists():
        err(f"kernel binary not found: {KERNEL_BIN}")
        return False

    text_before = _text_region_sha(KERNEL_BIN)
    if text_before is None:
        err("cannot hash .text before gen")
        return False
    info(f".text sha256 (before): {text_before[:16]}...")

    hashdata_before = _hashdata_size(KERNEL_BIN)
    info(f".hashdata size (before): {hashdata_before} bytes")

    info(f"Generating {HASHES_C.name}...")
    HASHES_C.parent.mkdir(parents=True, exist_ok=True)
    try:
        rc = subprocess.run(
            [sys.executable, str(HASHES_TOOL), str(KERNEL_BIN), str(HASHES_C),
             "--chunk-size", "4096",
             "--max-regions", "256"],
            capture_output=True, text=True,
        )
    except Exception as e:
        err(f"cannot run {HASHES_TOOL}: {e}")
        return False
    if rc.returncode != 0:
        err("GenKernelHashes.py failed:")
        if rc.stdout:  print(rc.stdout)
        if rc.stderr:  print(rc.stderr)
        return False
    ok(f"{HASHES_C.name} generated")

    info("Integrity pass-2 (relink)...")
    if not build_all(verbose=False, force_dirs={KERNEL_DIR}):
        err("pass-2 build failed")
        return False

    text_after = _text_region_sha(KERNEL_BIN)
    if text_after is None:
        err("cannot hash .text after gen")
        return False
    info(f".text sha256 (after):  {text_after[:16]}...")

    hashdata_after = _hashdata_size(KERNEL_BIN)
    info(f".hashdata size (after):  {hashdata_after} bytes")

    if hashdata_before != hashdata_after:
        err(f".hashdata size changed: {hashdata_before} -> {hashdata_after}")
        err("stub and generated KernelHashes.c have different array sizes")
        err("check INTEGRITY_MAX_REGIONS in Integrity.h and --max-regions")
        return False

    if text_after != text_before:
        print(f"  {C_YELLOW}{'─' * (W - 4)}{C_NC}")
        warn(".text CHANGED between pass-1 and pass-2.")
        warn("ksyschk WILL Fatal on first tick. Fix Link.ld /")
        warn("KernelHashes.c before shipping this build.")
        print(f"  {C_YELLOW}{'─' * (W - 4)}{C_NC}")
        return False

    ok_flag, why = _hashdata_section_present(KERNEL_BIN)
    if not ok_flag:
        warn(f"integrity sanity check: {why}")
    else:
        ok(".hashdata layout ok")

    ok(".text stable, hashes valid")
    return True

# ═══════════════════════════════════════════════════════════════
# ISO CREATION
# ═══════════════════════════════════════════════════════════════
def prepare_iso_root_bios(iso_root, built_apps):
    if iso_root.exists():
        shutil.rmtree(iso_root)
    iso_root.mkdir(parents=True, exist_ok=True)

    required_files = ["limine-bios.sys", "limine-bios-cd.bin", "limine.conf"]
    for f in required_files:
        src = TOOLS_DIR / f
        if not src.exists():
            err(f"Required file not found: {f}")
            return False
        shutil.copy2(src, iso_root / f)

    kernel_src = KERNEL_DIR / "Bin" / "kernel"
    if not kernel_src.exists():
        kernel_src = KERNEL_DIR / "mkernel"
    if not kernel_src.exists():
        err(f"Kernel binary not found at: {kernel_src}")
        return False
    shutil.copy2(kernel_src, iso_root / "kernel")

    startup_src = TOOLS_DIR / "STARTUP"
    if startup_src.exists():
        shutil.copy2(startup_src, iso_root / "STARTUP")
        ok(f"Copied STARTUP to ISO root")
    else:
        info("No STARTUP file found, skipping")

    if built_apps:
        apps_dir = iso_root / "apps"
        apps_dir.mkdir(parents=True, exist_ok=True)
        for app_name, app_path in built_apps:
            shutil.copy2(app_path, apps_dir / f"app_{app_name}")
    return True

def prepare_iso_root_uefi(iso_root, built_apps):
    if iso_root.exists():
        shutil.rmtree(iso_root)
    iso_root.mkdir(parents=True, exist_ok=True)

    shutil.copy2(TOOLS_DIR / "limine.conf", iso_root / "limine.conf")

    kernel_src = KERNEL_DIR / "Bin" / "kernel"
    if not kernel_src.exists():
        kernel_src = KERNEL_DIR / "mkernel"
    shutil.copy2(kernel_src, iso_root / "kernel")

    efi_boot_dir = iso_root / "EFI" / "BOOT"
    efi_boot_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(TOOLS_DIR / "EFI" / "BOOT" / "BOOTX64.EFI",
                 efi_boot_dir / "BOOTX64.EFI")

    uefi_cd_bin = TOOLS_DIR / "limine-uefi-cd.bin"
    if not uefi_cd_bin.exists():
        err("limine-uefi-cd.bin not found")
        return False
    boot_dir = iso_root / "boot"
    boot_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(uefi_cd_bin, boot_dir / "limine-uefi-cd.bin")

    startup_src = TOOLS_DIR / "STARTUP"
    if startup_src.exists():
        shutil.copy2(startup_src, iso_root / "STARTUP")
        ok(f"Copied STARTUP to ISO root")

    if built_apps:
        apps_dir = iso_root / "apps"
        apps_dir.mkdir(parents=True, exist_ok=True)
        for app_name, app_path in built_apps:
            shutil.copy2(app_path, apps_dir / f"app_{app_name}")
    return True

def create_iso_bios(iso_root, iso_path):
    try:
        cmd = [
            "xorriso", "-as", "mkisofs",
            "-b", "limine-bios-cd.bin",
            "-no-emul-boot",
            "-boot-load-size", "4",
            "-boot-info-table",
            "-R", "-r", "-J",
            "-V", "2KOS_BIOS",
            str(iso_root),
            "-o", str(iso_path),
        ]
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode != 0:
            err(f"xorriso failed: {result.stderr}")
            return False
        subprocess.run(
            [str(PROJECT_ROOT / "Tools" / "limine"),
             "bios-install", "--force", str(iso_path)],
            check=True, capture_output=True,
        )
        return True
    except Exception as e:
        err(f"Failed: {e}")
        return False

def create_iso_uefi(iso_root, iso_path):
    try:
        result = subprocess.run([
            "xorriso", "-as", "mkisofs",
            "-R", "-r", "-J",
            "--efi-boot", "boot/limine-uefi-cd.bin",
            "-efi-boot-part",
            "--efi-boot-image",
            "-no-emul-boot",
            "-V", "2KOS_UEFI",
            str(iso_root),
            "-o", str(iso_path),
        ], capture_output=True, text=True)
        if result.returncode != 0:
            err(f"xorriso failed: {result.stderr}")
            return False
        return True
    except Exception as e:
        err(f"Failed to create UEFI ISO: {e}")
        return False

# ═══════════════════════════════════════════════════════════════
# ENTRY POINT
# ═══════════════════════════════════════════════════════════════

def run_kconfig(auto_deps=False):
    cmd = [sys.executable, str(PROJECT_ROOT / "Tools" / "2kResolve.py")]
    if auto_deps:
        cmd.append("--auto-deps")
    result = subprocess.run(cmd, cwd=str(PROJECT_ROOT))
    if result.returncode != 0:
        print("ERROR: Kernel configuration failed validation", file=sys.stderr)
        sys.exit(1)

def generate_canary():
    import random
    
    canary = [random.randint(0, 255) for _ in range(32)]
    canary_hex = ', '.join(f'0x{b:02x}' for b in canary)
    
    canary_c = KERNEL_DIR / "Source" / "Security" / "Canary.c"
    canary_c.parent.mkdir(parents=True, exist_ok=True)
    canary_c.write_text(f"""/* AUTO-GENERATED by Build.py. DO NOT EDIT. */
#include <Types.h>

__attribute__((section(".canary"), used, aligned(32)))
CONST UINT8 GCanary[32] = {{
    {canary_hex}
}};
""")
    
    vrf_c = PROJECT_ROOT / "2kvrf" / "Src" / "2kvrf.c"
    if vrf_c.exists():
        content = vrf_c.read_text()
        import re
        pattern = r'(CONST UINT8 GVrfCanary\[32\] = \{)[^}]+(\};)'
        replacement = f'\\1\n    {canary_hex}\n\\2'
        content = re.sub(pattern, replacement, content, flags=re.DOTALL)
        vrf_c.write_text(content)
    
    info(f"Canary generated: {canary_hex[:30]}...")

def build_2kvrf():
    vrf_src = PROJECT_ROOT / "2kvrf" / "Src" / "2kvrf.c"
    vrf_obj = KERNEL_DIR / "Build" / "2kvrf.o"

    if not vrf_src.exists():
        err(f"2kvrf source not found: {vrf_src}")
        return False

    vrf_obj.parent.mkdir(parents=True, exist_ok=True)

    cflags = [
        "-ggdb3", "-gstrict-dwarf", "-mcmodel=kernel", "-m64",
        "-fno-merge-constants", "-fno-ident",
        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fno-omit-frame-pointer", "-fno-builtin",
        "-ffunction-sections", "-fdata-sections",
        "-I", str(KERNEL_DIR / "Include"),
        "-Os", "-ffreestanding",
        "-fstack-protector-strong",
        "-mstack-protector-guard=global",
        "-fcf-protection=none", "-mno-red-zone",
        "-fno-pie",
        "-fno-allow-store-data-races",
        "-fno-delete-null-pointer-checks",
        "-fno-optimize-sibling-calls",
        "-fno-common", "-fno-strict-aliasing",
        "-Wno-address-of-packed-member", "-Wno-unused-parameter",
        "-freorder-blocks-algorithm=stc",
        "-mindirect-branch=thunk-extern",
        "-fpartial-inlining",
        "-MMD", "-MP",
        "-include", str(KERNEL_DIR / "Include" / "AutoConfig.h"),
    ]

    cmd = ["gcc", *cflags, "-c", str(vrf_src), "-o", str(vrf_obj)]

    try:
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode != 0:
            err(f"2kvrf compilation failed:")
            if result.stderr:
                for line in result.stderr.splitlines()[:5]:
                    print(f"      {C_DIM}{line}{C_NC}")
            return False
        ok(f"2kvrf.o  {C_DIM}({vrf_src.name}){C_NC}")
        return True
    except Exception as e:
        err(f"2kvrf compilation exception: {e}")
        return False

def run_build(args):
    total_start = time.time()
    banner()

    # ── CONFIG ───────────────────────────────────────────────
    section("CONFIG")
    info(f"Project root : {PROJECT_ROOT}")
    info(f"Tools dir    : {TOOLS_DIR}")
    info(f"Apps dir     : {APPS_DIR}")
    info(f"Build tmp    : {BUILD_TMP}")
    info(f"ISO output   : {ISO_OUT_DIR}")

    if not check_paths():
        err("Path check failed")
        sys.exit(1)
    ok("All paths valid")

    # ── ISO-ONLY MODE ────────────────────────────────────────
    if getattr(args, 'iso', False):
        warn("--iso: rebuilding ISO only (skipping kernel, apps, kconfig)")
        
        # Проверяем, что ядро уже собрано
        kernel_src = KERNEL_DIR / "Bin" / "kernel"
        if not kernel_src.exists():
            err(f"Kernel binary not found: {kernel_src}")
            err("Run full build first: ./Build.py")
            sys.exit(1)
        ok(f"Kernel found: {kernel_src}")
        
        # Собираем приложения (если нужно)
        section("APPS")
        apps_start = time.time()
        built_apps = build_apps()
        apps_dur = time.time() - apps_start
        if built_apps:
            ok(f"Built {len(built_apps)} app(s) in {fmt_duration(apps_dur)}")
        else:
            warn("No apps built (using existing binaries)")
        
        # Генерируем limine.conf
        section("LIMINE")
        cfg = generate_limine_conf(built_apps)
        if cfg["cmdline"]:
            print(f"  {C_BLUE}·{C_NC} cmdline : {C_DIM}{cfg['cmdline']}{C_NC}  "
                  f"{C_GREEN}(preserved){C_NC}")
        else:
            info("cmdline : (empty)")
        info(f"timeout : {cfg['timeout']}")
        info(f"quiet   : {cfg['quiet']}")
        info(f"modules : {len(built_apps)}")
        
        # Собираем ISO
        section("ISO")
        try:
            BUILD_TMP.mkdir(parents=True, exist_ok=True)

            # BIOS
            iso_root_bios = BUILD_TMP / "iso_bios_root"
            iso_path_bios = BUILD_TMP / ISO_BIOS_NAME
            if not prepare_iso_root_bios(iso_root_bios, built_apps):
                err("Failed to prepare BIOS ISO root")
                sys.exit(1)
            if not create_iso_bios(iso_root_bios, iso_path_bios):
                err("Failed to create BIOS ISO")
                sys.exit(1)
            bios_size = iso_path_bios.stat().st_size
            dst_bios = ISO_OUT_DIR / ISO_BIOS_NAME
            shutil.copyfile(iso_path_bios, dst_bios)
            ok(f"{ISO_BIOS_NAME:<12} {fmt_size(bios_size):>10}  →  {dst_bios}")

            # UEFI
            iso_root_uefi = BUILD_TMP / "iso_uefi_root"
            iso_path_uefi = BUILD_TMP / ISO_UEFI_NAME
            if not prepare_iso_root_uefi(iso_root_uefi, built_apps):
                err("Failed to prepare UEFI ISO root")
                sys.exit(1)
            if not create_iso_uefi(iso_root_uefi, iso_path_uefi):
                err("Failed to create UEFI ISO")
                sys.exit(1)
            uefi_size = iso_path_uefi.stat().st_size
            dst_uefi = ISO_OUT_DIR / ISO_UEFI_NAME
            shutil.copyfile(iso_path_uefi, dst_uefi)
            ok(f"{ISO_UEFI_NAME:<12} {fmt_size(uefi_size):>10}  →  {dst_uefi}")
        finally:
            if BUILD_TMP.exists():
                shutil.rmtree(BUILD_TMP, ignore_errors=True)

        # ── SUMMARY ──────────────────────────────────────────
        total_dur = time.time() - total_start
        summary([
            "ISO REBUILD SUCCESSFUL",
            f"Total time : {fmt_duration(total_dur)}",
            f"BIOS ISO   : {ISO_OUT_DIR / ISO_BIOS_NAME}",
            f"UEFI ISO   : {ISO_OUT_DIR / ISO_UEFI_NAME}",
            f"Apps       : {len(built_apps)} binary(ies)",
        ])
        return

    # ── KCONFIG ──────────────────────────────────────────────
    section("KCONFIG")
    run_kconfig(auto_deps=getattr(args, 'auto_deps', False))

    section("CANARY")
    generate_canary()
    ok("Canary generated")

    # ── APPS ─────────────────────────────────────────────────
    section("APPS")
    apps_start = time.time()
    built_apps = build_apps()
    apps_dur = time.time() - apps_start
    if built_apps:
        ok(f"Built {len(built_apps)} app(s) in {fmt_duration(apps_dur)}")
    else:
        warn("No apps built")

    # ── LIMINE ───────────────────────────────────────────────
    section("LIMINE")
    cfg = generate_limine_conf(built_apps)
    if cfg["cmdline"]:
        print(f"  {C_BLUE}·{C_NC} cmdline : {C_DIM}{cfg['cmdline']}{C_NC}  "
              f"{C_GREEN}(preserved){C_NC}")
    else:
        info("cmdline : (empty)")
    info(f"timeout : {cfg['timeout']}")
    info(f"quiet   : {cfg['quiet']}")
    info(f"modules : {len(built_apps)}")

    # ── 2KVRF ────────────────────────────────────────────────
    section("2KVRF")
    if not build_2kvrf():
        err("2kvrf compilation failed")
        sys.exit(1)

    # ── KERNEL ───────────────────────────────────────────────
    section("KERNEL")
    kernel_start = time.time()
    skip_integrity = "--skip-integrity" in sys.argv
    if skip_integrity:
        warn("--skip-integrity: building without hash regeneration")
        if not build_all(verbose=False):
            err("Build failed")
            sys.exit(1)
    else:
        if not run_integrity_pass():
            err("Build failed")
            sys.exit(1)
    kernel_dur = time.time() - kernel_start
    ok(f"Kernel built in {fmt_duration(kernel_dur)}")

    # ── ISO ──────────────────────────────────────────────────
    section("ISO")
    try:
        BUILD_TMP.mkdir(parents=True, exist_ok=True)

        # BIOS
        iso_root_bios = BUILD_TMP / "iso_bios_root"
        iso_path_bios = BUILD_TMP / ISO_BIOS_NAME
        if not prepare_iso_root_bios(iso_root_bios, built_apps):
            err("Failed to prepare BIOS ISO root")
            sys.exit(1)
        if not create_iso_bios(iso_root_bios, iso_path_bios):
            err("Failed to create BIOS ISO")
            sys.exit(1)
        bios_size = iso_path_bios.stat().st_size
        dst_bios = ISO_OUT_DIR / ISO_BIOS_NAME
        shutil.copyfile(iso_path_bios, dst_bios)
        ok(f"{ISO_BIOS_NAME:<12} {fmt_size(bios_size):>10}  →  {dst_bios}")

        # UEFI
        iso_root_uefi = BUILD_TMP / "iso_uefi_root"
        iso_path_uefi = BUILD_TMP / ISO_UEFI_NAME
        if not prepare_iso_root_uefi(iso_root_uefi, built_apps):
            err("Failed to prepare UEFI ISO root")
            sys.exit(1)
        if not create_iso_uefi(iso_root_uefi, iso_path_uefi):
            err("Failed to create UEFI ISO")
            sys.exit(1)
        uefi_size = iso_path_uefi.stat().st_size
        dst_uefi = ISO_OUT_DIR / ISO_UEFI_NAME
        shutil.copyfile(iso_path_uefi, dst_uefi)
        ok(f"{ISO_UEFI_NAME:<12} {fmt_size(uefi_size):>10}  →  {dst_uefi}")
    finally:
        if BUILD_TMP.exists():
            shutil.rmtree(BUILD_TMP, ignore_errors=True)

    # ── SUMMARY ──────────────────────────────────────────────
    total_dur = time.time() - total_start
    summary([
        "BUILD SUCCESSFUL",
        f"Total time : {fmt_duration(total_dur)}",
        f"BIOS ISO   : {ISO_OUT_DIR / ISO_BIOS_NAME}",
        f"UEFI ISO   : {ISO_OUT_DIR / ISO_UEFI_NAME}",
        f"Apps       : {len(built_apps)} binary(ies)",
    ])

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="2kOS build system")
    parser.add_argument('--auto-deps', action='store_true',
                        help='Auto-enable missing dependencies')
    parser.add_argument('--iso', action='store_true',
                        help='Rebuild ISO only (skip kernel, apps, kconfig)')
    args = parser.parse_args()
    try:
        run_build(args)
    except KeyboardInterrupt:
        print(f"\n{C_YELLOW}Build interrupted by user{C_NC}")
        sys.exit(130)