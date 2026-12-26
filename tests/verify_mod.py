#!/usr/bin/env python3
"""
Automated verification test suite for War Wind II: Reborn (dsound.dll).
Runs cleanly both in CI (DLL export/import/arch checks) and locally against
a user-supplied WARWIND2.EXE (byte-for-byte patch signature & overlap verification).
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

EXPECTED_EXPORTS = [
    "DirectSoundCreate",
    "DirectSoundEnumerateA",
    "DirectSoundEnumerateW",
    "DllCanUnloadNow",
    "DllGetClassObject",
    "DirectSoundCaptureCreate",
    "DirectSoundCaptureEnumerateA",
    "DirectSoundCaptureEnumerateW",
    "GetDeviceID",
    "DirectSoundFullDuplexCreate",
    "DirectSoundCreate8",
    "DirectSoundCaptureCreate8",
]

ALLOWED_IMPORTS = {
    "KERNEL32.dll",
    "USER32.dll",
    "GDI32.dll",
    "ADVAPI32.dll",
    "msvcrt.dll",
}


def find_objdump() -> str:
    for cand in [
        "i686-w64-mingw32-objdump",
        "llvm-objdump",
        "objdump",
    ]:
        found = shutil.which(cand)
        if found:
            return found
    return "objdump"


def check_dll(dll_path: Path) -> list[str]:
    errors: list[str] = []
    if not dll_path.exists():
        return [f"DLL not found: {dll_path}"]

    data = dll_path.read_bytes()
    if data[:2] != b"MZ":
        return [f"Not a valid PE file: {dll_path}"]

    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        return [f"Missing PE signature in {dll_path}"]

    machine = struct.unpack_from("<H", data, pe_off + 4)[0]
    if machine != 0x014C:  # IMAGE_FILE_MACHINE_I386
        errors.append(f"Expected 32-bit x86 (0x014C), got 0x{machine:04X}")

    objdump = find_objdump()
    out = subprocess.check_output([objdump, "-p", str(dll_path)], text=True, errors="replace")

    # 1. Check imports
    imports = set(re.findall(r"DLL Name:\s*(\S+)", out))
    forbidden = {d for d in imports if d not in ALLOWED_IMPORTS and d.lower() not in {a.lower() for a in ALLOWED_IMPORTS}}
    if forbidden:
        errors.append(f"Disallowed runtime DLL dependencies: {sorted(forbidden)}")

    # 2. Check all 12 dsound.dll exports
    missing = [exp for exp in EXPECTED_EXPORTS if exp not in out]
    if missing:
        errors.append(f"Missing dsound.dll exports: {missing}")

    print(f"[DLL]  Arch=x86 (32-bit), Size={len(data)//1024} KB, Imports={sorted(imports)}, Exports={len(EXPECTED_EXPORTS) - len(missing)}/{len(EXPECTED_EXPORTS)}")
    return errors


def parse_pe_sections(exe_bytes: bytes):
    pe_off = struct.unpack_from("<I", exe_bytes, 0x3C)[0]
    num_sec = struct.unpack_from("<H", exe_bytes, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", exe_bytes, pe_off + 20)[0]
    image_base = struct.unpack_from("<I", exe_bytes, pe_off + 24 + 28)[0]
    sec_off = pe_off + 24 + opt_size
    sections = []
    for i in range(num_sec):
        off = sec_off + i * 40
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", exe_bytes, off + 8)
        sections.append((image_base + vaddr, vsize, rptr, rsize))
    return image_base, sections


def va_to_offset(va: int, sections) -> int | None:
    for sec_va, vsize, rptr, rsize in sections:
        span = max(vsize, rsize)
        if sec_va <= va < sec_va + span:
            off = rptr + (va - sec_va)
            if off < rptr + rsize:
                return off
    return None


def parse_patches_from_source(src_dir: Path):
    """Extract all static byte arrays and PatchBytes/InstallDetour/PatchRelCall sites."""
    patches = []
    for cpp in sorted(src_dir.glob("*.cpp")):
        text = cpp.read_text(encoding="utf-8")

        # Map local const uint8_t array names -> bytes (per-file; handle duplicates by last def before call)
        array_defs: dict[str, list[tuple[int, bytes]]] = {}
        for m in re.finditer(
            r"(?:static\s+)?const\s+uint8_t\s+(\w+)\s*\[[^\]]*\]\s*=\s*\{([^}]+)\}",
            text,
            re.S,
        ):
            name = m.group(1)
            raw_vals = re.findall(r"0x[0-9A-Fa-f]+|\d+", m.group(2))
            b = bytes(int(v, 0) & 0xFF for v in raw_vals)
            array_defs.setdefault(name, []).append((m.start(), b))

        def resolve_array(name: str, pos: int) -> bytes | None:
            defs = array_defs.get(name, [])
            best = None
            for dpos, b in defs:
                if dpos < pos:
                    best = b
            return best

        # PatchBytes(addr, expectedArr, replacement, len, label)
        for m in re.finditer(
            r'PatchBytes\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)\s*,\s*[^,]+,\s*(\d+)\s*,\s*"([^"]+)"',
            text,
        ):
            va = int(m.group(1), 16)
            arr_name = m.group(2)
            length = int(m.group(3))
            label = m.group(4)
            expected = resolve_array(arr_name, m.start())
            if expected is not None:
                patches.append((cpp.name, va, expected[:length], length, label))

        # InstallDetour(addr, origArr, len, ..., label)
        for m in re.finditer(
            r'InstallDetour\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)\s*,\s*(\d+)\s*,[^"]*"([^"]+)"',
            text,
            re.S,
        ):
            va = int(m.group(1), 16)
            arr_name = m.group(2)
            length = int(m.group(3))
            label = m.group(4)
            expected = resolve_array(arr_name, m.start())
            if expected is not None:
                patches.append((cpp.name, va, expected[:length], length, label))

        # PatchRelCall(addr, orig5, ..., label)
        for m in re.finditer(
            r'PatchRelCall\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)\s*,[^"]*"([^"]+)"',
            text,
            re.S,
        ):
            va = int(m.group(1), 16)
            arr_name = m.group(2)
            label = m.group(3)
            expected = resolve_array(arr_name, m.start())
            if expected is not None:
                patches.append((cpp.name, va, expected[:5], 5, label))

        # patchCall(addr, orig5, ..., label)
        for m in re.finditer(
            r'patchCall\(\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)\s*,[^"]*"([^"]+)"',
            text,
            re.S,
        ):
            va = int(m.group(1), 16)
            arr_name = m.group(2)
            label = m.group(3)
            expected = resolve_array(arr_name, m.start())
            if expected is not None:
                patches.append((cpp.name, va, expected[:5], 5, label))

    return patches


def check_patches_against_exe(src_dir: Path, exe_path: Path) -> list[str]:
    errors: list[str] = []
    exe_bytes = exe_path.read_bytes()
    _, sections = parse_pe_sections(exe_bytes)
    patches = parse_patches_from_source(src_dir)

    if not patches:
        return ["No patches parsed from src/*.cpp!"]

    # 1. Byte-for-byte signature verification
    ranges = []
    for fname, va, expected, length, label in patches:
        off = va_to_offset(va, sections)
        if off is None:
            errors.append(f"[{fname}] VA 0x{va:08X} ({label}) not found in PE sections")
            continue
        actual = exe_bytes[off:off + length]
        if actual != expected:
            errors.append(
                f"[{fname}] Signature MISMATCH at 0x{va:08X} ({label}): "
                f"expected={expected.hex(' ')} actual={actual.hex(' ')}"
            )
        ranges.append((va, va + length, label, fname))

    # 2. Overlap detection (ignoring known mutually-exclusive config branches)
    MUTUALLY_EXCLUSIVE_VAS = {
        0x0044C1D0,  # HardwareCursor=1 disables DrawSoftwareCursor vs HardwareCursor=0 detours it
    }
    ranges.sort(key=lambda r: r[0])
    overlaps = 0
    for i in range(len(ranges) - 1):
        a_start, a_end, a_lbl, a_f = ranges[i]
        b_start, b_end, b_lbl, b_f = ranges[i + 1]
        if a_end > b_start:
            if a_start in MUTUALLY_EXCLUSIVE_VAS and b_start in MUTUALLY_EXCLUSIVE_VAS:
                continue
            overlaps += 1
            errors.append(
                f"Patch OVERLAP: 0x{a_start:08X}..0x{a_end:08X} ({a_f}: {a_lbl}) "
                f"overlaps 0x{b_start:08X}..0x{b_end:08X} ({b_f}: {b_lbl})"
            )

    print(f"[EXE]  Verified {len(patches)} runtime patch signatures & detours against {exe_path.name} ({overlaps} overlaps)")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify War Wind II: Reborn DLL & patch signatures.")
    parser.add_argument("--dll", default="build/dsound.dll", help="Path to compiled dsound.dll")
    parser.add_argument("--src", default="src", help="Path to C++ source directory")
    parser.add_argument("--exe", default=None, help="Optional path to original WARWIND2.EXE v1.2 for byte verification")
    args = parser.parse_args()

    repo = Path(__file__).resolve().parent.parent
    dll_path = (repo / args.dll) if not os.path.isabs(args.dll) else Path(args.dll)
    src_dir = (repo / args.src) if not os.path.isabs(args.src) else Path(args.src)

    all_errors: list[str] = []
    all_errors.extend(check_dll(dll_path))

    exe_path = Path(args.exe) if args.exe else None
    if exe_path is None:
        env_exe = os.environ.get("WW2_EXE")
        if env_exe:
            cand = Path(env_exe)
            if cand.exists():
                exe_path = cand

    if exe_path and exe_path.exists():
        all_errors.extend(check_patches_against_exe(src_dir, exe_path))
    else:
        print("[EXE]  Skipped binary signature check (no WARWIND2.EXE provided — CI mode)")

    if all_errors:
        print("\nFAILED:")
        for e in all_errors:
            print(f"  - {e}")
        return 1

    print("\nALL CHECKS PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
