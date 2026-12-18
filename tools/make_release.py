#!/usr/bin/env python3
"""Assemble a self-contained N-Gage SDK release package.

    python3 tools/make_release.py --platform linux   --out dist/
    python3 tools/make_release.py --platform windows --out dist/ \\
        --launcher build/ngage-launch.exe --llvm C:/llvm --python C:/python-standalone

The package has the classic $NGAGESDK layout, so existing projects keep using
$NGAGESDK/cmake/ngage-toolchain.cmake:

    cmake/  bin/  python/  include/  lib/  libexec/  runtime/  projects/
    sdk/sdk/6.1/  sdk/extras/  sdk/tools/  [llvm/  python-runtime/]  ngage-env.*

The setup step must have run first (runtime, import libraries, GCC2 backend,
legacy tools, extras).
"""
import argparse
import glob
import os
import shutil
import stat
import subprocess
import sys
import tarfile
import zipfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "python"))

LLVM_TOOLS = ["clang", "clang++", "ld.lld", "lld", "llvm-mc", "llvm-ar", "llvm-objdump", "llvm-nm", "llvm-readelf",
              "llvm-readobj", "llvm-objcopy", "llvm-strip"]
COMMANDS = ["ngage-cc", "ngage-c++", "ngage-g++2", "ngage-gcc2", "ngage-rcomp", "ngage-elf2e32", "ngage-implib",
            "ngage-coff2elf", "ngage-sdkfix", "ngage-setup", "ngage-png2mbm"]

# parts of the Nokia SDK that the new toolchain replaces or cannot use
SDK_PRUNE = [
    "6.1/Shared/EPOC32/gcc",                       # old GCC 2.95 (Cygwin) -> libexec/gcc2
    "6.1/Shared/EPOC32/ngagesdk/bin",              # old GCC 4.6.4 -> clang
    "6.1/Shared/EPOC32/ngagesdk/lib",
    "6.1/Shared/EPOC32/ngagesdk/arm-epoc-pe",
    "6.1/Shared/EPOC32/ngagesdk/libexec",
    "6.1/Series60/Epoc32/Release/wins",            # emulator binaries
    "6.1/Series60/Epoc32/Release/winc",
    "6.1/Shared/EPOC32/release",
]


def git_files():
    out = subprocess.check_output(["git", "-C", ROOT, "ls-files"]).decode().splitlines()
    return [f for f in out if not f.startswith(("sdk/",))]


def _force_remove(func, path, _exc):
    # git marks its object files read-only, which Windows refuses to delete
    os.chmod(path, stat.S_IWRITE)
    func(path)


def rmtree(path):
    shutil.rmtree(path, onerror=_force_remove)


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.isdir(src):
        shutil.copytree(src, dst, symlinks=False, dirs_exist_ok=True)
    else:
        shutil.copy2(src, dst)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--platform", choices=("linux", "windows"), required=True)
    ap.add_argument("--out", default=os.path.join(ROOT, "dist"))
    ap.add_argument("--name", default=None)
    ap.add_argument("--launcher", help="Windows: compiled tools/launcher/ngage-launch.c")
    ap.add_argument("--llvm", help="LLVM installation to bundle (its bin/ is copied selectively)")
    ap.add_argument("--python", help="Windows: standalone Python installation to bundle")
    ap.add_argument("--full-sdk", action="store_true", help="do not prune the Nokia SDK")
    a = ap.parse_args(argv)

    from ngage.config import Config
    cfg = Config()
    missing = [p for p in (os.path.join(cfg.implib_dir, "euser.a"), os.path.join(cfg.lib_dir, "crt0_exe.o"),
                           cfg.gcc2_cc1plus, cfg.extras or "<extras>") if not os.path.exists(p)]
    if missing:
        print("make_release: run ngage-setup first; missing: %s" % missing,
              file=sys.stderr)
        return 1
    exe = ".exe" if a.platform == "windows" else ""
    name = a.name or "ngagesdk-%s-x64" % a.platform
    stage = os.path.join(a.out, name)
    if os.path.exists(stage):
        rmtree(stage)
    os.makedirs(stage)
    for f in git_files():
        if f.startswith("bin/") and a.platform == "windows":
            continue
        copy(os.path.join(ROOT, f), os.path.join(stage, f))
    # generated parts
    for d in ("lib", "include"):
        copy(os.path.join(ROOT, d), os.path.join(stage, d))
    gcc2 = os.path.dirname(cfg.gcc2_cc1plus)
    for f in glob.glob(os.path.join(gcc2, "*")):
        copy(f, os.path.join(stage, "libexec", "gcc2", os.path.basename(f)))
    # ngage-link: native host tool (built by ngage-setup or the release workflow); the phone agent is in lib/
    link = os.path.join(ROOT, "bin", "ngage-link" + exe)
    if not os.path.exists(link) or not os.path.exists(os.path.join(ROOT, "lib", "ngagelink", "ngagelink.sis")):
        print("make_release: bin/ngage-link%s or lib/ngagelink/ngagelink.sis missing: run ngage-setup --ngage-link-only"
              % exe, file=sys.stderr)
        return 1
    copy(link, os.path.join(stage, "bin", "ngage-link" + exe))
    copy(link, os.path.join(stage, "bin", "ngage-gdb" + exe))      # the same program, starts the ARM gdb
    emu = os.path.join(ROOT, "bin", "ngage-emu" + exe)
    if not os.path.isfile(emu):
        print("make_release: bin/ngage-emu%s missing: run ngage-setup" % exe, file=sys.stderr)
        return 1
    copy(emu, os.path.join(stage, "bin", "ngage-emu" + exe))
    tools = os.path.join(ROOT, "libexec", "tools")
    if os.path.isdir(tools):
        copy(tools, os.path.join(stage, "libexec", "tools"))
    gdb = os.path.join(ROOT, "libexec", "gdb")      # ARM gdb from ngage-setup, for on-phone debugging
    if os.path.isdir(gdb):
        copy(gdb, os.path.join(stage, "libexec", "gdb"))
    # SDK
    sdk_src = os.path.dirname(cfg.sdk)  # .../sdk (contains 6.1)
    sdk_dst = os.path.join(stage, "sdk", "sdk")

    def ignore(d, names):
        rel = os.path.relpath(d, sdk_src).replace(os.sep, "/")
        return [n for n in names if not a.full_sdk and ("%s/%s" % (rel, n)).lstrip("./") in SDK_PRUNE] + \
            [n for n in names if n == ".git"]

    shutil.copytree(sdk_src, sdk_dst, ignore=ignore, symlinks=False)
    copy(cfg.extras, os.path.join(stage, "sdk", "extras"))
    if cfg.sdk_tools:
        # git checkouts (sdk/tools and anything inside it) stay out of the package
        shutil.copytree(cfg.sdk_tools, os.path.join(stage, "sdk", "tools"), symlinks=False, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns(".git"))
    # Windows: launchers, LLVM, Python
    if a.platform == "windows":
        if not (a.launcher and a.llvm and a.python):
            print("make_release: --launcher, --llvm and --python are required for Windows", file=sys.stderr)
            return 1
        for c in COMMANDS:
            copy(a.launcher, os.path.join(stage, "bin", c + ".exe"))
        copy(os.path.join(ROOT, "setup", "setup.cmd"), os.path.join(stage, "setup", "setup.cmd"))
        copy(a.python, os.path.join(stage, "python-runtime"))
    if a.llvm:
        for t in LLVM_TOOLS:
            src = os.path.join(a.llvm, "bin", t + exe)
            if os.path.exists(src):
                copy(src, os.path.join(stage, "llvm", "bin", t + exe))
        # clang's own headers (stddef.h, stdarg.h, ...) and shared libraries the binaries need
        for inc in glob.glob(os.path.join(a.llvm, "lib", "clang", "*", "include")):
            copy(inc, os.path.join(stage, "llvm", os.path.relpath(inc, a.llvm)))
        for so in glob.glob(os.path.join(a.llvm, "lib", "libtinfo.so*")):
            copy(so, os.path.join(stage, "llvm", "lib", os.path.basename(so)))
        for lic in ("LICENSE.TXT",):
            for p in glob.glob(os.path.join(a.llvm, "**", lic), recursive=True)[:1]:
                copy(p, os.path.join(stage, "llvm", lic))
    for pyc in glob.glob(os.path.join(stage, "**", "__pycache__"), recursive=True):
        shutil.rmtree(pyc, ignore_errors=True)
    for f in ("config.json",):
        p = os.path.join(stage, f)
        if os.path.exists(p):
            os.remove(p)
    with open(os.path.join(stage, "VERSION"), "w") as f:
        rev = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "--short", "HEAD"]).decode().strip()
        f.write("ngagesdk %s (%s)\n" % (rev, a.platform))
    # archive
    if a.platform == "windows":
        arc = stage + ".zip"
        with zipfile.ZipFile(arc, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for dp, _dn, fns in os.walk(stage):
                for fn in fns:
                    p = os.path.join(dp, fn)
                    z.write(p, os.path.relpath(p, a.out))
    else:
        arc = stage + ".tar.xz"
        with tarfile.open(arc, "w:xz") as t:
            t.add(stage, arcname=name)
    print("make_release: %s (%.1f MB)" % (arc, os.path.getsize(arc) / 1e6))
    return 0


if __name__ == "__main__":
    sys.exit(main())
