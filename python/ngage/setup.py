"""ngage-setup: configure the toolchain for an installed N-Gage SDK.

  ngage-setup --sdk <path to sdk/6.1> [--llvm-bin DIR] [--with-gcc2 SRC]

Steps:
  1. write config.json
  2. build the target runtime (crt0, C++ ABI, fixed-point math, GCC2 shims,
     compiler-rt builtins) with clang
  3. generate the SDK header overlay (case-insensitive VFS + compat patches)
  4. convert every SDK import library into an ELF import library
  5. build the GCC 2.9x cc1plus backend and the legacy host tools (rcomp, ...)
     from source; the sources are fetched unless --legacy-sources is given
"""
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

from .config import Config, ROOT, EXE

LLVM_TOOLS = ("clang", "clang++", "ld.lld", "llvm-mc", "llvm-ar")

RT_CFLAGS = ["--target=arm-none-eabi", "-march=armv4t", "-mtune=arm920t", "-mabi=apcs-gnu", "-mfloat-abi=soft",
             "-marm", "-fno-pic", "-ffreestanding", "-fno-builtin", "-ffunction-sections", "-fdata-sections",
             "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-O2", "-Wall", "-Wno-unused-function"]

BUILTINS = ["divsi3", "udivsi3", "modsi3", "umodsi3", "divmodsi4", "udivmodsi4", "divdi3", "udivdi3", "moddi3",
            "umoddi3", "divmoddi4", "udivmoddi4", "muldi3", "ashldi3", "ashrdi3", "lshrdi3", "negdi2", "cmpdi2",
            "ucmpdi2", "clzsi2", "clzdi2", "ctzsi2", "ctzdi2", "popcountsi2", "popcountdi2", "ffssi2", "ffsdi2",
            "bswapsi2", "bswapdi2", "addsf3", "subsf3", "mulsf3", "divsf3", "negsf2", "comparesf2", "adddf3",
            "subdf3", "muldf3", "divdf3", "negdf2", "comparedf2", "extendsfdf2", "truncdfsf2", "fixsfsi", "fixdfsi",
            "fixunssfsi", "fixunsdfsi", "fixsfdi", "fixdfdi", "fixunssfdi", "fixunsdfdi", "floatsisf", "floatsidf",
            "floatunsisf", "floatunsidf", "floatdisf", "floatdidf", "floatundisf", "floatundidf", "powisf2",
            "powidf2", "fp_mode", "arm/aeabi_div0", "arm/aeabi_drsub", "arm/aeabi_frsub", "arm/aeabi_idivmod.S",
            "arm/aeabi_uidivmod.S", "arm/aeabi_ldivmod.S", "arm/aeabi_uldivmod.S", "arm/aeabi_memcpy.S",
            "arm/aeabi_memset.S", "arm/aeabi_memmove.S", "arm/aeabi_memcmp.S", "arm/aeabi_dcmp.S",
            "arm/aeabi_fcmp.S", "arm/aeabi_cdcmp.S", "arm/aeabi_cfcmp.S", "arm/aeabi_cdcmpeq_check_nan",
            "arm/aeabi_cfcmpeq_check_nan"]


def sh(cmd, verbose=False, **kw):
    if verbose:
        print(" ".join(cmd))
    subprocess.check_call(cmd, **kw)


def build_runtime(cfg, verbose=False):
    clang = cfg.tool("clang")
    ar = cfg.tool("llvm-ar")
    lib = cfg.lib_dir
    os.makedirs(lib, exist_ok=True)
    rt = os.path.join(ROOT, "runtime")
    inc = ["-I", os.path.join(ROOT, "include")]
    shutil.copy(os.path.join(rt, "ngage.ld"), os.path.join(lib, "ngage.ld"))
    with tempfile.TemporaryDirectory(prefix="ngage-rt-") as td:
        def cc(src, out, extra=()):
            sh([clang] + RT_CFLAGS + inc + list(extra) + ["-c", src, "-o", out], verbose)
            return out

        cc(os.path.join(rt, "crt", "crt0_exe.c"), os.path.join(lib, "crt0_exe.o"))
        cc(os.path.join(rt, "crt", "crt0_dll.c"), os.path.join(lib, "crt0_dll.o"))

        def archive(name, objs):
            p = os.path.join(lib, name)
            if os.path.exists(p):
                os.remove(p)
            sh([ar, "rcs", p] + objs, verbose)

        archive("libngage_rt.a", [cc(os.path.join(rt, "cxx", "cxxabi.c"), os.path.join(td, "cxxabi.o")),
                                  cc(os.path.join(rt, "rt", "symbian_glue.c"), os.path.join(td, "glue.o")),
                                  cc(os.path.join(rt, "rt", "atomics.c"), os.path.join(td, "atomics.o"),
                                     ["-Wno-builtin-requires-header", "-Wno-incompatible-library-redeclaration",
                                      "-fno-builtin"])])
        archive("libngage_fixmath.a", [cc(os.path.join(rt, "fixmath", "fixmath.c"), os.path.join(td, "fixmath.o"))])
        archive("libngage_m.a", [cc(os.path.join(rt, "m", "libm_euser.c"), os.path.join(td, "libm.o"),
                                    ["-fno-builtin", "-Wno-incompatible-library-redeclaration"])])
        shutil.copy(os.path.join(lib, "libngage_m.a"), os.path.join(lib, "libm.a"))  # -lm
        archive("libngage_gcc2.a", [cc(os.path.join(rt, "gcc2shim", "fpa_shims.S"), os.path.join(td, "fpa.o")),
                                    cc(os.path.join(rt, "gcc2shim", "gccmain.S"), os.path.join(td, "gccmain.o"))])
        crt_src = os.path.join(ROOT, "third_party", "compiler-rt")
        objs = []
        for b in BUILTINS:
            src = os.path.join(crt_src, b if b.endswith(".S") else b + ".c")
            objs.append(cc(src, os.path.join(td, "crt_" + b.replace("/", "_").replace(".S", "") + ".o"),
                           ["-I", crt_src, "-w"]))
        archive("libclang_rt.builtins-armv4t.a", objs)


def build_gcc2(src, prefix, verbose=False):
    """Build cc1/cc1plus from the Symbian GCC 2.9x (build 539) source tree or tarball."""
    script = os.path.join(ROOT, "gcc2", "build-cc1plus.sh")
    sh(["sh", script, src, prefix], verbose)


class Progress:
    """One status line, "  <what>  45%  123.4 / 982.0 MB", updated in place on a console and
    every 10% when the output is a log (CI, IDE)."""

    def __init__(self, what, total):
        self.what, self.total, self.done = what, total or 0, 0
        # setup.cmd runs Python through cmake -P, whose pipe still ends in a console
        self.tty = sys.stdout.isatty() or os.environ.get("NGAGE_SETUP_CONSOLE") == "1"
        self.last = -1

    def add(self, n):
        self.done += n
        mb = self.done / 1048576.0
        if self.total:
            pct = int(self.done * 100 / self.total)
            step = pct if self.tty else pct // 10 * 10
            text = "%3d%%  %.1f / %.1f MB" % (pct, mb, self.total / 1048576.0)
        else:
            step = int(mb) if self.tty else int(mb) // 100 * 100
            text = "%.1f MB" % mb
        if step != self.last:
            self.last = step
            print(("\r  %s  %s" if self.tty else "  %s  %s") % (self.what, text),
                  end="" if self.tty else "\n", flush=True)

    def finish(self):
        if self.tty and self.last != -1:
            print(flush=True)


def download(url, dest):
    import urllib.request
    print("  downloading", url)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    with urllib.request.urlopen(url) as r, open(dest, "wb") as f:
        p = Progress("download", int(r.headers.get("Content-Length") or 0))
        while True:
            buf = r.read(1 << 20)
            if not buf:
                break
            f.write(buf)
            p.add(len(buf))
        p.finish()


class _CountingReader:
    """File wrapper that reports how much of the compressed archive has been read."""

    def __init__(self, f, progress):
        self.f, self.progress = f, progress

    def read(self, n=-1):
        buf = self.f.read(n)
        self.progress.add(len(buf))
        return buf

    def __getattr__(self, name):
        return getattr(self.f, name)


# Windows source checkout without a full LLVM: the release archive CI bundles.
# The official LLVM installer (and winget) lacks llvm-mc, so it cannot be used.
WINDOWS_LLVM_VERSION = "23.1.7"
WINDOWS_LLVM_URL = ("https://github.com/llvm/llvm-project/releases/download/llvmorg-{v}/"
                    "clang+llvm-{v}-x86_64-pc-windows-msvc.tar.xz").format(v=WINDOWS_LLVM_VERSION)
# what the release package keeps of it (tools/make_release.py), plus llvm-dwarfdump for the tests
WINDOWS_LLVM_KEEP = ("clang", "clang++", "ld.lld", "lld", "llvm-mc", "llvm-ar", "llvm-objdump", "llvm-nm",
                     "llvm-readelf", "llvm-readobj", "llvm-objcopy", "llvm-strip", "llvm-dwarfdump")


def fetch_llvm_windows(dest):
    """Download LLVM for Windows into <dest> (bin/ tools, clang headers, license); about 1 GB once."""
    import tarfile
    parent = os.path.dirname(dest)
    os.makedirs(parent, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="ngage-llvm-", dir=parent)
    try:
        archive = os.path.join(tmp, "llvm.tar.xz")
        download(WINDOWS_LLVM_URL, archive)
        print("  unpacking the LLVM tools into", dest)
        keep_bin = {"bin/%s.exe" % t for t in WINDOWS_LLVM_KEEP}
        stage = os.path.join(tmp, "llvm")
        p = Progress("unpack", os.path.getsize(archive))
        with open(archive, "rb") as raw, \
                tarfile.open(fileobj=_CountingReader(raw, p), mode="r|xz") as tf:
            for m in tf:
                rel = m.name.split("/", 1)[1] if "/" in m.name else ""
                if not (rel in keep_bin or rel == "LICENSE.TXT" or
                        re.match(r"lib/clang/[^/]+/include/", rel)) or not (m.isfile() or m.issym()):
                    continue
                m.name = rel
                if hasattr(tarfile, "data_filter"):
                    tf.extract(m, stage, filter="data")
                else:
                    tf.extract(m, stage)
        p.finish()
        missing = [t for t in WINDOWS_LLVM_KEEP if not os.path.isfile(os.path.join(stage, "bin", t + ".exe"))]
        if missing or not os.path.isdir(os.path.join(stage, "lib", "clang", WINDOWS_LLVM_VERSION.split(".")[0], "include")):
            raise OSError("LLVM archive is incomplete: " + ", ".join(missing or ["Clang headers"]))
        output = subprocess.check_output([os.path.join(stage, "bin", "clang.exe"), "--version"], text=True)
        if not re.search(r"\bclang version " + re.escape(WINDOWS_LLVM_VERSION) + r"\b", output):
            raise OSError("LLVM archive contains an unexpected clang version")
        backup = None
        if os.path.exists(dest):
            backup = tempfile.mkdtemp(prefix="llvm-backup-", dir=parent)
            os.rename(dest, os.path.join(backup, "llvm"))
        try:
            os.rename(stage, dest)
        except OSError:
            if backup:
                os.rename(os.path.join(backup, "llvm"), dest)
            raise
        if backup:
            print("  previous LLVM preserved in", os.path.join(backup, "llvm"))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def managed_windows_llvm_outdated(cfg, data, offline):
    """Only upgrade the default SDK LLVM, never an explicitly selected toolchain."""
    if offline or os.environ.get("NGAGE_LLVM_BIN") or data.get("llvm_bin"):
        return False
    managed = os.path.join(ROOT, "llvm", "bin")
    if not cfg.llvm_bin or os.path.normcase(os.path.abspath(cfg.llvm_bin)) != os.path.normcase(managed):
        return False
    clang = os.path.join(managed, "clang.exe")
    if not os.path.isfile(clang):
        return False
    output = subprocess.check_output([clang, "--version"], text=True)
    match = re.search(r"\bclang version (\d+)\.(\d+)\.(\d+)\b", output)
    if not match:
        raise OSError("cannot determine bundled clang version: " + clang)
    return tuple(map(int, match.groups())) < tuple(map(int, WINDOWS_LLVM_VERSION.split(".")))


def fetch_github_zip(repo, branch, dest):
    """Fetch github.com/<repo> at <branch> into <dest> (shallow git clone, or zip download)."""
    import zipfile
    git = shutil.which("git")
    if git:
        if os.path.exists(dest):
            shutil.rmtree(dest)
        r = subprocess.run([git, "clone", "-q", "--depth", "1", "--branch", branch,
                            "https://github.com/%s.git" % repo, dest])
        if r.returncode == 0:
            shutil.rmtree(os.path.join(dest, ".git"), ignore_errors=True)
            return
        print("  git clone failed, trying the zip archive")
    tmp = tempfile.mkdtemp(prefix="ngage-fetch-")
    z = os.path.join(tmp, "src.zip")
    download("https://github.com/%s/archive/refs/heads/%s.zip" % (repo, branch), z)
    with zipfile.ZipFile(z) as zf:
        zf.extractall(tmp)
    top = [d for d in os.listdir(tmp) if os.path.isdir(os.path.join(tmp, d))][0]
    if os.path.exists(dest):
        shutil.rmtree(dest)
    shutil.move(os.path.join(tmp, top), dest)
    shutil.rmtree(tmp, ignore_errors=True)


# Sources of the GCC2 backend and the classic host tools, fetched when no
# --legacy-sources directory is given (see docs/LEGACY-SOURCES.md)
GCC2_SOURCE_REPO = ("ngagesdk/gcc-539-2aeh-source", "main")
LEGACY_TOOLS_REPO = ("ngagesdk/gnupoc-package", "master")
LEGACY_TOOL_DIRS = ("rcomp-7.0.1", "bmconv-1.1.0-2", "makesis-2.0.0", "petran-1.1.0")


def fetch_legacy_sources(dest, need_gcc2, need_tools):
    """Download what --legacy-sources would provide into <dest>; returns <dest>."""
    os.makedirs(dest, exist_ok=True)
    gdir = os.path.join(dest, "gcc-539-2aeh-source")
    if need_gcc2 and not os.path.isfile(os.path.join(gdir, "src", "gcc", "cp", "class.c")):
        print("      fetching the GCC 2.9x source (github.com/%s)" % GCC2_SOURCE_REPO[0])
        fetch_github_zip(GCC2_SOURCE_REPO[0], GCC2_SOURCE_REPO[1], gdir)
    if need_tools and not all(os.path.isdir(os.path.join(dest, d)) for d in LEGACY_TOOL_DIRS):
        print("      fetching rcomp, bmconv, makesis and petran sources (github.com/%s)" % LEGACY_TOOLS_REPO[0])
        tmp = os.path.join(dest, "_gnupoc")
        fetch_github_zip(LEGACY_TOOLS_REPO[0], LEGACY_TOOLS_REPO[1], tmp)
        for d in LEGACY_TOOL_DIRS:
            if os.path.exists(os.path.join(dest, d)):
                shutil.rmtree(os.path.join(dest, d))
            shutil.move(os.path.join(tmp, "tools", d), os.path.join(dest, d))
        shutil.rmtree(tmp, ignore_errors=True)
    return dest


def build_sdk_tools(tools_dir, verbose=False):
    """packer and genaif from the ngagesdk/tools sources, for this host."""
    if os.name == "nt" and os.path.exists(os.path.join(tools_dir, "packer.exe")):
        return  # the repository ships Windows builds
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if not cc or not cxx:
        print("  no host C/C++ compiler: keeping the prebuilt packer/genaif")
        return
    sh([cc, "-O2", "-o", os.path.join(tools_dir, "genaif" + EXE), os.path.join(tools_dir, "genaif.c")], verbose)
    sh([cxx, "-O2", "-o", os.path.join(tools_dir, "packer" + EXE), os.path.join(tools_dir, "packer.cpp")], verbose)


def convert_static_libs(cfg, verbose=False):
    """SDK static libraries compiled by GCC2 (NRenderer.lib, 3dtypes.a, ...) -> ELF."""
    from .coff import read_import_library
    from . import coff2elf
    out_dir = os.path.join(cfg.lib_dir, "coff2elf")
    os.makedirs(out_dir, exist_ok=True)
    n = 0
    for f in sorted(glob.glob(os.path.join(cfg.sdk_lib, "*.lib")) + glob.glob(os.path.join(cfg.sdk_lib, "*.a"))):
        try:
            dll, _ = read_import_library(open(f, "rb").read())
        except Exception:  # noqa: BLE001
            dll = None
        if dll:
            continue
        stem = os.path.splitext(os.path.basename(f))[0].lower()
        if stem in ("eexe", "edll", "ecrt0", "wecrt0", "mcrt0", "wmcrt0"):
            continue  # replaced by the toolchain's crt0
        try:
            coff2elf.convert_library(f, os.path.join(out_dir, stem + ".a"), llvm_ar=cfg.tool("llvm-ar"),
                                     llvm_mc=cfg.tool("llvm-mc"), clang=cfg.tool("clang++"))
            n += 1
        except coff2elf.CoffError as e:
            print("  skipped %s: %s" % (os.path.basename(f), e))
    print("  converted %d static libraries" % n)


LAUNCHER_COMMANDS = ("ngage-cc", "ngage-c++", "ngage-g++2", "ngage-gcc2", "ngage-rcomp", "ngage-elf2e32",
                     "ngage-implib", "ngage-coff2elf", "ngage-sdkfix", "ngage-setup", "ngage-png2mbm")


def _windows_host_compilers(cfg):
    errors = []
    compilers = []
    try:
        env = _emulator_build_env()
        compilers.append((cfg.tool("clang"), ["-fuse-ld=link"], env, True))
    except (OSError, subprocess.SubprocessError) as e:
        errors.append("Visual Studio C++ environment: %s" % e)
    gcc = shutil.which("gcc")
    if gcc:
        try:
            target = subprocess.check_output([gcc, "-dumpmachine"], stderr=subprocess.STDOUT, text=True).strip()
            if not any(name in target.lower() for name in ("mingw", "windows", "cygwin")):
                errors.append("%s: skipped non-Windows compiler target %s" % (gcc, target))
                gcc = None
        except (OSError, subprocess.SubprocessError) as e:
            errors.append("%s: could not determine compiler target (%s); trying it anyway" % (gcc, e))
    for cc in (cfg.tool("clang"), os.environ.get("CC"), shutil.which("clang"), gcc):
        if cc:
            compilers.append((cc, [], None, False))
    return compilers, errors


def build_windows_launchers(cfg, verbose=False):
    """Windows source checkout: compile bin/ngage-*.exe (CMake and Ninja need real executables)."""
    if os.name != "nt":
        return
    bindir = os.path.join(ROOT, "bin")
    if all(os.path.exists(os.path.join(bindir, c + ".exe")) for c in LAUNCHER_COMMANDS):
        return
    src = os.path.join(ROOT, "tools", "launcher", "ngage-launch.c")
    out = os.path.join(ROOT, "build", "ngage-launch.exe")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    compilers, errors = _windows_host_compilers(cfg)
    for cc, flags, env, msvc in compilers:
        try:
            sh([cc] + flags + ["-O2"] + ([] if msvc else ["-municode", "-static"]) +
               [src, "-o", out], verbose, env=env)
            break
        except (subprocess.CalledProcessError, OSError) as e:
            errors.append("%s: %s" % (cc, e))
    else:
        raise SystemExit("ngage-setup: cannot build the Windows launchers (need Visual Studio C++ Build Tools "
                         "or a host MinGW compiler):\n  " + "\n  ".join(errors))
    for c in LAUNCHER_COMMANDS:
        shutil.copy2(out, os.path.join(bindir, c + ".exe"))
    print("      built bin/ngage-*.exe launchers")


def build_ngage_link(cfg, verbose=False):
    """bin/ngage-link: host side of the Bluetooth deploy tool (plain C, built with the host compiler).

    A compiler only counts if the program it built runs: an old gcc on PATH (such as the SDK's
    GCC 2.9 on Windows) can return 0 without producing anything usable."""
    src = os.path.join(ROOT, "tools", "ngage-link")
    out = os.path.join(ROOT, "bin", "ngage-link" + EXE)
    srcs = [os.path.join(src, f) for f in
            ("ngage-link.c", "bt_common.c", "bt_windows.c" if os.name == "nt" else "bt_linux.c")]
    deps = srcs + [os.path.join(src, "bt.h")]
    gdb = os.path.join(ROOT, "bin", "ngage-gdb" + EXE)

    def copy_gdb_wrapper():
        # the same program as ngage-gdb starts the ARM gdb found on this computer (IDE files name it)
        shutil.copy2(out, gdb)

    if os.path.exists(out) and all(os.path.getmtime(out) >= os.path.getmtime(d) for d in deps):
        if not os.path.exists(gdb) or os.path.getmtime(gdb) < os.path.getmtime(out):
            copy_gdb_wrapper()
        return True
    if os.name == "nt":
        cands, errors = _windows_host_compilers(cfg)
    else:
        cands = [(cc, [], None, False) for cc in
                 (os.environ.get("CC"), shutil.which("cc"), shutil.which("gcc"), shutil.which("clang"),
                  cfg.tool("clang")) if cc]
        errors = []
    tried = set()
    for cc, flags, env, msvc in cands:
        cc = cc if os.path.isabs(cc) else (shutil.which(cc) or cc)
        key = (os.path.normcase(cc), tuple(flags))
        if key in tried or not os.path.exists(cc):
            continue
        tried.add(key)
        cmd = [cc] + flags + ["-std=c99", "-O2", "-o", out] + srcs
        if os.name == "nt":
            cmd.append("-lws2_32")
            if not msvc and "gcc" in os.path.basename(cc).lower():
                cmd.append("-static")       # no MinGW runtime DLLs next to bin/ngage-link.exe
        if os.path.exists(out):
            os.remove(out)
        try:
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        except OSError as e:
            errors.append("%s: %s" % (cc, e))
            continue
        msg = r.stdout.decode(errors="replace").strip()
        ok = r.returncode == 0 and os.path.exists(out)
        if ok:
            try:
                ok = b"ngage-link" in subprocess.run([out, "--version"], stdout=subprocess.PIPE,
                                                     stderr=subprocess.STDOUT, timeout=30).stdout
            except (OSError, subprocess.SubprocessError):
                ok = False
        if ok:
            if verbose and msg:
                print(msg)
            copy_gdb_wrapper()
            print("      built bin/ngage-link%s and bin/ngage-gdb%s (%s)" % (EXE, EXE, os.path.basename(cc)))
            return True
        if os.path.exists(out):
            os.remove(out)
        errors.append("%s:\n          %s" % (cc, "\n          ".join((msg or "no output").splitlines()[:6])))
    print("ngage-setup: error: cannot build bin/ngage-link%s. Tried:\n        %s" %
          (EXE, "\n        ".join(errors) or "no C compiler found"), file=sys.stderr)
    return False


# ARM gdb for on-phone debugging (ngage-link debug, F5 in the IDEs): the gdb from the xPack GNU Arm
# toolchain, unpacked to libexec/gdb, where ngage-gdb looks first. Only gdb and what it needs is kept.
GDB_XPACK_REPO = "xpack-dev-tools/arm-none-eabi-gcc-xpack"
GDB_XPACK_FALLBACK = "14.2.1-1.1"


def _gdb_works(gdb):
    try:
        r = subprocess.run([gdb, "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        return r.returncode == 0 and b"GNU gdb" in r.stdout
    except (OSError, subprocess.SubprocessError):
        return False


def _xpack_platform():
    import platform
    m = platform.machine().lower()
    arm = m in ("arm64", "aarch64")
    if os.name == "nt":
        return "win32-x64", ".zip"
    if sys.platform == "darwin":
        return ("darwin-arm64" if arm else "darwin-x64"), ".tar.gz"
    return ("linux-arm64" if arm else "linux-x64"), ".tar.gz"


def fetch_gdb(verbose=False):
    """Make sure ngage-gdb finds an ARM gdb; download one into libexec/gdb if this computer has none."""
    dest = os.path.join(ROOT, "libexec", "gdb")
    mine = os.path.join(dest, "bin", "arm-none-eabi-gdb" + EXE)
    if os.path.exists(mine) and _gdb_works(mine):
        return True
    wrapper = os.path.join(ROOT, "bin", "ngage-gdb" + EXE)
    if os.path.exists(wrapper) and _gdb_works(wrapper):
        return True                       # an installed arm-none-eabi-gdb / gdb-multiarch is used
    import json
    import hashlib
    import urllib.request
    plat, ext = _xpack_platform()
    version = GDB_XPACK_FALLBACK
    try:
        with urllib.request.urlopen("https://api.github.com/repos/%s/releases/latest" % GDB_XPACK_REPO,
                                    timeout=30) as r:
            tag = json.load(r)["tag_name"]
        if re.match(r"v\d+\.\d+\.\d+-\d+\.\d+$", tag):
            version = tag[1:]
    except Exception as e:      # rate limit or no API access: the pinned version still works
        if verbose:
            print("      (latest xPack version unknown: %s)" % e)
    name = "xpack-arm-none-eabi-gcc-%s-%s%s" % (version, plat, ext)
    url = "https://github.com/%s/releases/download/v%s/%s" % (GDB_XPACK_REPO, version, name)
    tmp = tempfile.mkdtemp(prefix="ngage-gdb-")
    try:
        archive = os.path.join(tmp, name)
        download(url, archive)
        try:
            with urllib.request.urlopen(url + ".sha", timeout=30) as r:
                want = r.read().decode().split()[0].lower()
            h = hashlib.sha256()
            with open(archive, "rb") as f:
                for blk in iter(lambda: f.read(1 << 20), b""):
                    h.update(blk)
            if h.hexdigest() != want:
                print("ngage-setup: error: %s: SHA-256 mismatch" % name, file=sys.stderr)
                return False
        except OSError as e:
            if verbose:
                print("      (no checksum file: %s)" % e)

        def wanted(rel, everything):
            if everything:
                return True
            b = rel.split("/")
            return (rel.startswith("bin/arm-none-eabi-gdb") or
                    (b[0] == "bin" and rel.lower().endswith(".dll")) or
                    rel.startswith("share/gdb/") or
                    (b[0] == "libexec" and not rel.startswith("libexec/gcc/")))

        def safe_link(m, rel):
            # links that point outside the unpacked tree (lib/bfd-plugins -> ../../libexec/gcc/...,
            # which is not unpacked) are left out: gdb does not need them
            t = m.linkname
            if m.islnk():
                t = t.split("/", 1)[1] if "/" in t else t
                return not t.startswith(("/", "../")) and wanted(t, everything)
            if t.startswith("/"):
                return False
            target = os.path.normpath(os.path.join(os.path.dirname(rel), t)).replace(os.sep, "/")
            return not target.startswith("../") and target != ".." and wanted(target, everything)

        for everything in (False, True):
            stage = os.path.join(tmp, "gdb")
            shutil.rmtree(stage, ignore_errors=True)
            print("  unpacking %s into libexec/gdb" % ("gdb" if not everything else "the toolchain"))
            if ext == ".zip":
                import zipfile
                with zipfile.ZipFile(archive) as z:
                    for m in z.infolist():
                        rel = m.filename.split("/", 1)[1] if "/" in m.filename else ""
                        if not rel or m.is_dir() or not wanted(rel, everything):
                            continue
                        out = os.path.join(stage, *rel.split("/"))
                        os.makedirs(os.path.dirname(out), exist_ok=True)
                        with z.open(m) as src, open(out, "wb") as f:
                            shutil.copyfileobj(src, f)
            else:
                import tarfile
                with tarfile.open(archive) as tf:
                    for m in tf.getmembers():
                        rel = m.name.split("/", 1)[1] if "/" in m.name else ""
                        if not rel or m.isdir() or not wanted(rel, everything):
                            continue
                        if (m.issym() or m.islnk()) and not safe_link(m, rel):
                            continue
                        m.name = rel
                        if m.islnk():
                            m.linkname = m.linkname.split("/", 1)[1]
                        try:
                            if hasattr(tarfile, "data_filter"):
                                tf.extract(m, stage, filter="data")
                            else:
                                tf.extract(m, stage)
                        except tarfile.TarError as e:      # anything else the filter refuses
                            if verbose:
                                print("      skipped %s (%s)" % (rel, e))
            for f in glob.glob(os.path.join(stage, "bin", "arm-none-eabi-gdb*")):
                os.chmod(f, 0o755)
            if _gdb_works(os.path.join(stage, "bin", "arm-none-eabi-gdb" + EXE)):
                if os.path.exists(dest):
                    shutil.rmtree(dest)
                shutil.move(stage, dest)
                print("      ARM gdb %s in libexec/gdb (for ngage-gdb)" % version)
                return True
        print("ngage-setup: error: the downloaded gdb does not run", file=sys.stderr)
        return False
    except OSError as e:
        print("ngage-setup: warning: cannot download an ARM gdb (%s).\n"
              "  Debugging on the phone needs one: install the Arm GNU Toolchain or gdb-multiarch." % e,
              file=sys.stderr)
        return False
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def build_ngage_link_agent(cfg, verbose=False):
    """lib/ngagelink/ngagelink.sis: the phone side of ngage-link, built with this toolchain."""
    if not os.path.exists(cfg.gcc2_cc1plus):
        print("      ngage-link agent: skipped (needs the GCC2 backend)")
        return False
    cmake = shutil.which("cmake")
    if not cmake or not shutil.which("ninja"):
        print("      ngage-link agent: skipped (needs cmake and ninja)")
        return False
    build = os.path.join(ROOT, "build", "ngagelink")
    out = os.path.join(ROOT, "lib", "ngagelink")
    env = dict(os.environ, NGAGESDK=ROOT)
    try:
        sh([cmake, "-G", "Ninja", "-S", os.path.join(ROOT, "device", "ngagelink"), "-B", build,
            "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(ROOT, "cmake", "ngage-toolchain.cmake"),
            "-DNGAGE_LINK_TARGETS=OFF"], verbose, env=env,
           stdout=None if verbose else subprocess.DEVNULL)
        sh([cmake, "--build", build], verbose, env=env, stdout=None if verbose else subprocess.DEVNULL)
    except (subprocess.CalledProcessError, OSError) as e:
        print("      ngage-link agent: build failed (%s); run with -v for details" % e)
        return False
    os.makedirs(out, exist_ok=True)
    for f in ("ngagelink.sis", "ngagelinksrv.exe", "ngagelink.mdl", "ngage_debugstub.lib"):
        shutil.copy2(os.path.join(build, f), os.path.join(out, f))
    print("      built lib/ngagelink/ngagelink.sis (phone agent)")
    return True


def _emulator_build_env():
    env = os.environ.copy()
    if os.name != "nt" or env.get("VSCMD_VER"):
        return env
    vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", ""), "Microsoft Visual Studio", "Installer", "vswhere.exe")
    if not os.path.isfile(vswhere):
        raise OSError("Visual Studio C++ Build Tools not found (vswhere.exe is missing)")
    path = subprocess.check_output([vswhere, "-latest", "-prerelease", "-products", "*", "-requires",
                                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                    "-property", "installationPath"], text=True).strip()
    vcvars = os.path.join(path, "VC", "Auxiliary", "Build", "vcvars64.bat")
    if not path or not os.path.isfile(vcvars):
        raise OSError("Visual Studio C++ Build Tools not found; install the Desktop C++ workload")
    cmd = '"%s" /d /s /c "call "%s" >nul && set"' % (env.get("COMSPEC", "cmd.exe"), vcvars)
    output = subprocess.check_output(cmd, text=True, errors="replace")
    for line in output.splitlines():
        if "=" in line and not line.startswith("="):
            key, value = line.split("=", 1)
            env[key.upper()] = value
    return env


def build_ngage_emu(source=None, offline=False, verbose=False):
    """Build the native emulator and install it beside the other SDK tools."""
    cmake = shutil.which("cmake")
    if not cmake:
        print("ngage-setup: error: ngage-emu needs CMake", file=sys.stderr)
        return False
    supplied = source is not None
    source = os.path.abspath(source) if supplied else os.path.join(ROOT, "build", "ngage-emu-checkout")
    if not supplied and not offline:
        git = shutil.which("git")
        if not git:
            print("ngage-setup: error: git is required to fetch and update ngage-emu", file=sys.stderr)
            return False
        try:
            if not os.path.exists(source):
                os.makedirs(os.path.dirname(source), exist_ok=True)
                sh([git, "clone", "--depth", "1", "--branch", "main",
                    "https://github.com/ngagesdk/ngage-emu.git", source], verbose)
            else:
                if not os.path.isdir(os.path.join(source, ".git")):
                    print("ngage-setup: error: managed emulator source is not a git checkout: %s" % source,
                          file=sys.stderr)
                    return False
                dirty = subprocess.check_output([git, "-C", source, "status", "--porcelain"])
                if dirty:
                    print("ngage-setup: error: emulator checkout has local changes; update it manually: %s" % source,
                          file=sys.stderr)
                    return False
                sh([git, "-C", source, "pull", "--ff-only"], verbose)
        except (OSError, subprocess.SubprocessError) as e:
            print("ngage-setup: error: cannot update ngage-emu source (%s)" % e, file=sys.stderr)
            return False
    if not os.path.isfile(os.path.join(source, "CMakeLists.txt")):
        print("ngage-setup: error: ngage-emu source not found at %s" % source, file=sys.stderr)
        return False
    import hashlib
    try:
        env = _emulator_build_env()
        if not shutil.which("ninja", path=env.get("PATH")):
            raise OSError("ngage-emu needs Ninja on PATH")
        cfg = Config()
        cc = shutil.which(cfg.tool("clang"), path=env.get("PATH"))
        cxx = shutil.which(cfg.tool("clang++"), path=env.get("PATH"))
        if not cc or not cxx:
            raise OSError("ngage-emu needs the configured LLVM clang and clang++")
        if os.name == "nt":
            clang_cl = os.path.join(os.path.dirname(cc), "clang-cl.exe")
            if not os.path.exists(clang_cl):
                try:
                    os.link(cc, clang_cl)
                except FileExistsError:
                    pass
                except OSError:
                    try:
                        with open(cc, "rb") as src, open(clang_cl, "xb") as dst:
                            shutil.copyfileobj(src, dst)
                    except FileExistsError:
                        pass
            clang_version = subprocess.check_output([cc, "--version"])
            cl_version = subprocess.check_output([clang_cl, "--version"])
            if clang_version != cl_version:
                raise OSError("configured clang-cl does not match clang: " + clang_cl)
            cc = cxx = clang_cl
        env["PATH"] = os.path.dirname(cc) + os.pathsep + os.path.dirname(cxx) + os.pathsep + env.get("PATH", "")
        compiler_version = subprocess.check_output([cc, "--version"], env=env)
        identity = (os.path.normcase(source) + "|" + cc + "|" + cxx).encode("utf-8") + compiler_version
        key = hashlib.sha256(identity).hexdigest()[:12]
        build = os.path.join(ROOT, "build", "ngage-emu-ninja-" + key)
        configure = [cmake, "-G", "Ninja", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                     "-DCMAKE_C_COMPILER=" + os.path.basename(cc),
                     "-DCMAKE_CXX_COMPILER=" + os.path.basename(cxx),
                     "-DFETCHCONTENT_FULLY_DISCONNECTED=" + ("ON" if offline else "OFF")]
        if sys.platform.startswith("linux"):
            configure.append("-DCMAKE_PROJECT_SDL3_net_INCLUDE=" +
                             os.path.join(ROOT, "cmake", "ngage-emu-sdl3-net.cmake"))
            configure.append("-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld")
        sh(configure, verbose, env=env)
        sh([cmake, "--build", build, "--config", "Release", "--target", "ngage-emu"], verbose, env=env)
        exe = os.path.join(build, "ngage-emu" + EXE)
        helptext = subprocess.run([exe, "run", "--help"], stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=30).stdout
        if any(option not in helptext for option in (b"--app", b"--gdb-wait", b"--gdb-app")):
            print("ngage-setup: error: ngage-emu source lacks application debugging support; update it", file=sys.stderr)
            return False
        os.makedirs(os.path.join(ROOT, "bin"), exist_ok=True)
        try:
            shutil.copy2(exe, os.path.join(ROOT, "bin", "ngage-emu" + EXE))
        except PermissionError as e:
            print("ngage-setup: error: cannot install ngage-emu (%s); close any running emulator "
                  "and check write permissions" % e, file=sys.stderr)
            return False
    except (OSError, subprocess.SubprocessError) as e:
        print("ngage-setup: error: cannot build ngage-emu (%s)" % e, file=sys.stderr)
        return False
    print("      built bin/ngage-emu%s" % EXE)
    return True


def install_sdk_windows_backend(cfg):
    """Windows: use the SDK's own GCC 2.9x cc1/cc1plus (Cygwin build) and Win32 tools when nothing was built."""
    if os.name != "nt" or not cfg.sdk:
        return
    g = os.path.join(cfg.sdk, "Shared", "EPOC32", "gcc")
    lib = os.path.join(g, "lib", "gcc-lib", "arm-epoc-pe", "2.9-psion-98r2")
    gdir = os.path.join(ROOT, "libexec", "gcc2")
    srcs = [os.path.join(lib, "cc1plus.exe"), os.path.join(lib, "cc1.exe"), os.path.join(g, "bin", "cygwin1.dll")]
    if not os.path.exists(cfg.gcc2_cc1plus) and all(os.path.exists(f) for f in srcs):
        os.makedirs(gdir, exist_ok=True)
        for f in srcs:
            shutil.copy2(f, gdir)
        print("      GCC2 backend: using the SDK's cc1plus.exe (Cygwin build)")
    tdir = os.path.join(ROOT, "libexec", "tools")
    for t in ("rcomp", "makesis", "bmconv", "uidcrc", "petran"):
        src = os.path.join(cfg.sdk, "Shared", "EPOC32", "Tools", t + ".exe")
        dst = os.path.join(tdir, t + ".exe")
        if os.path.exists(src) and not os.path.exists(dst):
            os.makedirs(tdir, exist_ok=True)
            shutil.copy2(src, dst)


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Set up the N-Gage SDK toolchain (source checkout)")
    ap.add_argument("--sdk", help="use an existing SDK 6.1 directory instead of downloading ngagesdk/sdk")
    ap.add_argument("--llvm-bin", default="", help="directory with clang, ld.lld, llvm-ar, llvm-mc")
    ap.add_argument("--legacy-sources", metavar="DIR",
                    help="directory with the gcc-539 source (tarball or gcc-539-2aeh-source checkout) and the "
                         "rcomp, bmconv, makesis and petran sources (tarballs or directories)")
    ap.add_argument("--with-gcc2", metavar="SRC",
                    help="build the GCC2 backend from this gcc-539 tarball, 'src' tree or checkout")
    ap.add_argument("--gcc2-cc1plus", metavar="PATH", help="use an existing GCC2 cc1plus binary")
    ap.add_argument("--with-extras", action="store_true",
                    help="(re)build SDL3, SDL3_mixer and zlib into sdk/extras (default: when missing)")
    ap.add_argument("--no-extras", action="store_true", help="do not build SDL3, SDL3_mixer and zlib")
    ap.add_argument("--runtime-only", action="store_true")
    ap.add_argument("--ngage-link-only", action="store_true",
                    help="only (re)build ngage-link: bin/ngage-link and the phone agent lib/ngagelink/ngagelink.sis")
    ap.add_argument("--refresh-tools", action="store_true", help="refresh ngage-link and ngage-emu only")
    ap.add_argument("--ngage-emu-source", metavar="DIR", help="build ngage-emu from this source checkout")
    ap.add_argument("--no-emu", action="store_true", help="do not build ngage-emu")
    ap.add_argument("--offline", action="store_true", help="never download anything")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args(argv)
    cfgp = os.path.join(ROOT, "config.json")
    data = json.load(open(cfgp)) if os.path.exists(cfgp) else {}
    if a.sdk:
        data["sdk"] = os.path.abspath(a.sdk)
    if a.llvm_bin:
        data["llvm_bin"] = os.path.abspath(a.llvm_bin)
    elif not data.get("llvm_bin") and not os.path.isdir(os.path.join(ROOT, "llvm", "bin")):
        # Remember the LLVM found on PATH now: IDEs such as Visual Studio run the toolchain with a
        # different PATH, where another clang may come first (often without llvm-mc / ld.lld).
        # Debian/Ubuntu only put versioned names (llvm-mc-21, ...) on PATH: also look in /usr/lib/llvm-N/bin.
        found = shutil.which("clang")
        cands = [os.path.dirname(os.path.realpath(found))] if found else []
        ver = lambda d: int(re.sub(r"\D", "", os.path.basename(os.path.dirname(d))) or 0)
        cands += sorted(glob.glob("/usr/lib/llvm-*/bin"), key=ver, reverse=True)
        exe = ".exe" if os.name == "nt" else ""
        for d in cands:
            if all(os.path.exists(os.path.join(d, t + exe)) for t in LLVM_TOOLS):
                data["llvm_bin"] = d
                break
    if a.gcc2_cc1plus:
        data["gcc2_cc1plus"] = os.path.abspath(a.gcc2_cc1plus)
    if data:
        json.dump(data, open(cfgp, "w"), indent=1)
    cfg = Config()
    missing = [t for t in LLVM_TOOLS if not os.path.isabs(cfg.tool(t)) and not shutil.which(cfg.tool(t))]
    try:
        update = os.name == "nt" and managed_windows_llvm_outdated(cfg, data, a.offline)
        selected = data.get("llvm_bin") or os.environ.get("NGAGE_LLVM_BIN")
        if os.name == "nt" and not a.offline and not selected and (missing or update):
            print("[0/8] LLVM %s (%s; about 1 GB)" %
                  (WINDOWS_LLVM_VERSION, "updating bundled LLVM" if update else "no full LLVM found"))
            fetch_llvm_windows(os.path.join(ROOT, "llvm"))
            cfg = Config()
            missing = [t for t in LLVM_TOOLS if not os.path.isabs(cfg.tool(t)) and not shutil.which(cfg.tool(t))]
    except (OSError, subprocess.SubprocessError) as e:
        print("ngage-setup: error: cannot install LLVM (%s)" % e, file=sys.stderr)
        return 1
    if missing:
        print("ngage-setup: LLVM tools not found: %s\n"
              "  Install a full LLVM (Debian/Ubuntu: apt install clang lld llvm) or pass --llvm-bin DIR.\n"
              "  On Windows, run without --offline to download it."
              % ", ".join(missing), file=sys.stderr)
        return 1
    if a.ngage_link_only or a.refresh_tools:
        build_runtime(cfg, a.verbose)        # crt0 and the linker script carry the debug stub hook
        print("ngage-link (Bluetooth deploy tool and phone agent)")
        ok = build_ngage_link(cfg, a.verbose)
        if ok and not a.offline:
            fetch_gdb(a.verbose)
        agent_ok = build_ngage_link_agent(cfg, a.verbose)
        if not ok or not agent_ok:
            return 1
        if a.refresh_tools and not a.no_emu:
            print("ngage-emu")
            if not build_ngage_emu(a.ngage_emu_source, a.offline, a.verbose):
                return 1
        return 0
    print("[1/8] runtime libraries")
    build_windows_launchers(cfg, a.verbose)
    build_runtime(cfg, a.verbose)
    if a.runtime_only:
        return 0
    if not cfg.sdk:
        if a.offline:
            print("ngage-setup: SDK missing and --offline given", file=sys.stderr)
            return 1
        print("[2/8] fetching the N-Gage SDK (github.com/ngagesdk/sdk)")
        fetch_github_zip("ngagesdk/sdk", "main", os.path.join(ROOT, "sdk", "sdk"))
        cfg = Config()
    else:
        print("[2/8] SDK: %s" % cfg.sdk)
    tools_dir = os.path.join(ROOT, "sdk", "tools")
    if not os.path.isdir(tools_dir) and not a.offline:
        print("[3/8] fetching SDK tools (github.com/ngagesdk/tools)")
        fetch_github_zip("ngagesdk/tools", "main", tools_dir)
        build_sdk_tools(tools_dir, a.verbose)
    else:
        print("[3/8] SDK tools: %s" % (tools_dir if os.path.isdir(tools_dir) else "not installed"))
    print("[4/8] import libraries and static libraries")
    from . import implib
    args = ["--sdk-lib", cfg.sdk_lib, "--out", cfg.implib_dir, "--vfsoverlay", cfg.vfs]
    for d in cfg.sdk_include:
        args += ["--sdk-include", d]
    if cfg.llvm_bin:
        args += ["--llvm-bin", cfg.llvm_bin]
    implib.main(args)
    convert_static_libs(cfg, a.verbose)
    print("[5/8] GCC2 backend and legacy tools")
    tools_out = os.path.join(ROOT, "libexec", "tools")
    if not a.legacy_sources and not a.with_gcc2 and not a.offline and os.name != "nt":
        # Windows uses the SDK's own compiler and tool binaries (install_sdk_windows_backend);
        # elsewhere build them from source, fetched automatically
        need_gcc2 = not os.path.exists(cfg.gcc2_cc1plus)
        need_tools = not all(os.path.exists(os.path.join(tools_out, t + EXE))
                             for t in ("rcomp", "bmconv", "makesis", "uidcrc"))
        if need_gcc2 or need_tools:
            a.legacy_sources = fetch_legacy_sources(os.path.join(ROOT, "build", "legacy-sources"),
                                                    need_gcc2, need_tools)
    if a.legacy_sources:
        if glob.glob(os.path.join(a.legacy_sources, "rcomp[-_]*")):
            sh([sys.executable, os.path.join(ROOT, "tools", "build_legacy_tools.py"),
                os.path.abspath(a.legacy_sources), tools_out], a.verbose)
        if not a.with_gcc2:
            # tarball, or a checkout of github.com/ngagesdk/gcc-539-2aeh-source
            tb = sorted(glob.glob(os.path.join(a.legacy_sources, "gcc-539*source*.tar.*")) +
                        [d for d in glob.glob(os.path.join(a.legacy_sources, "gcc-539*"))
                         if os.path.isfile(os.path.join(d, "src", "gcc", "cp", "class.c"))])
            if tb and not os.path.exists(cfg.gcc2_cc1plus):
                a.with_gcc2 = tb[-1]
    if a.with_gcc2:
        build_gcc2(os.path.abspath(a.with_gcc2), os.path.join(ROOT, "libexec", "gcc2"), a.verbose)
    install_sdk_windows_backend(Config())
    print("      GCC2 backend: %s" % ("installed" if os.path.exists(Config().gcc2_cc1plus) else
                                       "missing (C++ needs it by default; see docs/LEGACY-SOURCES.md)"))
    if a.with_extras or (not a.no_extras and not a.offline and not Config().extras):
        print("[6/8] building SDL3 and SDL3_mixer")
        sh([sys.executable, os.path.join(ROOT, "tools", "build_extras.py")], a.verbose)
    else:
        print("[6/8] extras: %s" % ("present" if Config().extras else "not built (--no-extras / --offline)"))
    print("[7/8] ngage-link (Bluetooth deploy tool and phone agent)")
    link_ok = build_ngage_link(Config(), a.verbose)
    if link_ok and not a.offline:
        fetch_gdb(a.verbose)
    agent_ok = build_ngage_link_agent(Config(), a.verbose)
    if not link_ok or not agent_ok:
        return 1
    if not a.no_emu:
        print("[8/8] ngage-emu")
        if not build_ngage_emu(a.ngage_emu_source, a.offline, a.verbose):
            return 1
    print("ngage-setup: done.  CMake toolchain file: %s" % os.path.join(ROOT, "cmake", "ngage-toolchain.cmake"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
