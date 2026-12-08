#!/usr/bin/env python3
"""Collect every non-Windows DLL required by TermX and stage it for shipping.

The tool walks the PE import tables of TermX.exe and all DLLs already present
in the output directory, resolves non-system dependencies from the toolchain
(or any --search path), copies them into the output directory, and repeats
until the closure is complete.  Every DLL is then mirrored into the test
output directory so test executables resolve the same imports.

Usage:
  collect_runtime_deps.py --bin DIR --test-dir DIR --objdump PATH
      [--search DIR ...] [--verify]

With --verify the tool only reports missing dependencies and exits non-zero;
no files are copied.
"""

import argparse
import os
import re
import shutil
import sys

# Windows-provided DLLs.  api-ms-* / ext-ms-* are handled separately.
SYSTEM_DLLS = {
    "advapi32.dll", "bcrypt.dll", "bcryptprimitives.dll", "cfgmgr32.dll",
    "comctl32.dll", "comdlg32.dll", "crypt32.dll", "devobj.dll", "dsound.dll", "dwmapi.dll",
    "d2d1.dll", "dwrite.dll",
    "gdi32.dll", "gdiplus.dll", "hal.dll", "imm32.dll", "iphlpapi.dll",
    "kernel32.dll", "msvcrt.dll", "msvcp_win.dll", "mswsock.dll", "ntdll.dll",
    "ole32.dll", "oleaut32.dll", "opengl32.dll", "powrprof.dll",
    "profapi.dll", "psapi.dll", "rpcrt4.dll", "sechost.dll", "setupapi.dll",
    "shell32.dll", "shlwapi.dll", "sspicli.dll", "ucrtbase.dll",
    "user32.dll", "userenv.dll", "version.dll", "win32u.dll", "winhttp.dll",
    "wininet.dll", "winmm.dll", "winspool.drv", "ws2_32.dll", "wsock32.dll",
}

DLL_NAME_RE = re.compile(r"DLL Name:\s*(\S+)", re.IGNORECASE)


def imported_dlls(objdump: str, path: str) -> set:
    """Return the lower-cased DLL names imported by a PE file."""
    try:
        output = subprocess_check([objdump, "-p", path])
    except OSError as exc:
        raise SystemExit("cannot run objdump: %s" % exc)
    return {m.group(1).lower() for m in DLL_NAME_RE.finditer(output)}


def subprocess_check(argv):
    # Kept separate for easy substitution in tests.
    import subprocess
    return subprocess.check_output(argv, text=True, errors="replace")


def is_system_dll(name: str) -> bool:
    return name in SYSTEM_DLLS or name.startswith(("api-ms-", "ext-ms-"))


def find_dll(name: str, search_dirs) -> str:
    for directory in search_dirs:
        candidate = os.path.join(directory, name)
        if os.path.isfile(candidate):
            return candidate
    return None


def list_dlls(directory: str):
    return sorted(
        f for f in os.listdir(directory) if f.lower().endswith(".dll")
    )


def same_file(src: str, dst: str) -> bool:
    if not os.path.isfile(dst):
        return False
    if os.path.getsize(src) != os.path.getsize(dst):
        return False
    with open(src, "rb") as a, open(dst, "rb") as b:
        while True:
            ca, cb = a.read(65536), b.read(65536)
            if ca != cb:
                return False
            if not ca:
                return True


def copy_if_changed(src: str, dst: str) -> bool:
    if same_file(src, dst):
        return False
    shutil.copy2(src, dst)
    return True


def collect(args) -> int:
    bin_dir = os.path.abspath(args.bin)
    test_dir = os.path.abspath(args.test_dir)
    exe = os.path.join(bin_dir, "TermX.exe")
    if not os.path.isfile(exe):
        raise SystemExit("TermX.exe not found in %s" % bin_dir)
    if not args.verify:
        os.makedirs(test_dir, exist_ok=True)

    search_dirs = [bin_dir] + [os.path.abspath(d) for d in args.search]
    for directory in os.environ.get("PATH", "").split(os.pathsep):
        if directory and os.path.isdir(directory):
            search_dirs.append(directory)

    known = {name.lower() for name in list_dlls(bin_dir)}
    queue = [exe] + [os.path.join(bin_dir, f) for f in list_dlls(bin_dir)]
    visited = set()
    copied = []
    missing = []

    while queue:
        current = queue.pop(0)
        key = os.path.abspath(current).lower()
        if key in visited:
            continue
        visited.add(key)

        for dep in sorted(imported_dlls(args.objdump, current)):
            if is_system_dll(dep) or dep in known:
                continue
            if args.verify:
                missing.append("%s (not bundled)" % dep)
                continue
            source = find_dll(dep, search_dirs)
            if source is None:
                missing.append(dep)
                continue
            destination = os.path.join(bin_dir, os.path.basename(source))
            if copy_if_changed(source, destination):
                copied.append(os.path.basename(destination))
            known.add(dep)
            queue.append(destination)

    if missing:
        for name in missing:
            print("MISSING: %s" % name, file=sys.stderr)
        return 2

    if args.verify:
        print("runtime deps OK: %d DLLs in %s" % (len(list_dlls(bin_dir)), bin_dir))
        return 0

    mirrored = []
    for dll in list_dlls(bin_dir):
        if copy_if_changed(os.path.join(bin_dir, dll), os.path.join(test_dir, dll)):
            mirrored.append(dll)

    all_dlls = list_dlls(bin_dir)
    print("runtime DLLs (%d): %s" % (len(all_dlls), ", ".join(all_dlls)))
    if copied:
        print("staged into bin/: %s" % ", ".join(copied))
    if mirrored:
        print("mirrored into bin/tests/: %s" % ", ".join(mirrored))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, help="directory holding TermX.exe")
    parser.add_argument("--test-dir", required=True, help="test output directory")
    parser.add_argument("--objdump", required=True, help="path to objdump")
    parser.add_argument("--search", action="append", default=[],
                        help="extra directory to search for DLLs (repeatable)")
    parser.add_argument("--verify", action="store_true",
                        help="only check dependency completeness")
    return collect(parser.parse_args())


if __name__ == "__main__":
    sys.exit(main())
