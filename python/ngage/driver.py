"""ngage-cc / ngage-c++ / ngage-g++2 : GCC-compatible compiler driver for the
Nokia N-Gage (Symbian OS 6.1, ARMv4T, EKA1).

Compilation:
  C, C++, assembly ............ upstream clang (Itanium C++ ABI inside the program)
  C++ with --gcc2 / ngage-g++2  original Symbian GCC 2.9x cc1plus -> llvm-mc
                                (exact Symbian C++ ABI, for code that derives
                                from or implements SDK framework classes)
Linking:
  ld.lld + ngage.ld --emit-relocs  ->  ngage-elf2e32  ->  E32Image (.exe/.app/.dll)

Toolchain-specific options:
  -ffixed-point / -fno-fixed-point   fixed-point mode (default on), see docs
  -mfloat=fixed|soft                 alias of the above
  --gcc2                             compile C++ sources with the GCC2 backend
  --uid1=X --uid2=X --uid3=X         E32 UIDs (also accepted: -s UID3=X)
  --stack=N --heap=MIN,MAX           process stack / heap sizes
  --dll / --app                      build a DLL / polymorphic .app DLL
  --exports=FILE                     export list (one symbol per line, ordinal order)
  --allow-dll-data                   permit writable static data in DLLs
  -v                                 print sub-commands
"""
import os
import subprocess
import sys
import tempfile

from .config import Config, die, EXE
from . import gcc2asm

C_EXT = {".c"}
CXX_EXT = {".cpp", ".cc", ".cxx", ".c++", ".cp", ".C"}
ASM_EXT = {".s"}
ASMPP_EXT = {".S", ".sx"}
OBJ_EXT = {".o", ".obj"}
LIB_EXT = {".a", ".lib"}

SYMBIAN_DEFINES = ["-D__SYMBIAN32__", "-D__GCC32__", "-D__EPOC32__", "-D__MARM__", "-D__MARM_ARMI__",
                   "-D_UNICODE", "-D__NGAGE__=1"]

TARGET_FLAGS = ["--target=arm-none-eabi", "-march=armv4t", "-mtune=arm920t", "-mabi=apcs-gnu",
                "-mfloat-abi=soft", "-fno-pic", "-fshort-wchar", "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables", "-ffunction-sections", "-fdata-sections"]

GCC2_CC1_FLAGS = ["-fno-leading-underscore", "-fvtable-thunks", "-fno-rtti", "-fno-exceptions", "-fcheck-new",
                  "-mapcs-32", "-mthumb-interwork", "-march=armv4t", "-msoft-float", "-mno-short-load-words",
                  "-mstructure-size-boundary=32"]

GCC2_PREDEFINES = ["-undef", "-D__GNUC__=2", "-D__GNUC_MINOR__=9", "-Darm", "-D__arm__", "-D__pe__",
                   "-D__declspec(x)=__attribute__((x))", "-D__ARM_ARCH_4T__", "-D__APCS_32__", "-D__CHAR_UNSIGNED__",
                   "-D__THUMB_INTERWORK__", "-D__GNUG__=2"]


class Options:
    def __init__(self):
        self.mode_cxx = False
        self.gcc2 = False
        self.compile_only = False
        self.preprocess_only = False
        self.asm_only = False
        self.output = None
        self.inputs = []  # (path, language or None)
        self.cflags = []  # passed to clang (and partially to gcc2)
        self.cpp_flags = []  # -I -D -U -include ... (shared by gcc2 preprocessing)
        self.opt = []
        self.dep_flags = []
        self.link_flags = []
        self.libs = []
        self.gcc2_c = False
        self.lib_dirs = []
        self.fixed_point = True
        self.verbose = False
        self.uid = [None, None, None]
        self.stack = 0x2000
        self.heap = (0x1000, 0x100000)
        self.dll = False
        self.app = False
        self.exports = None
        self.allow_dll_data = False
        self.thumb = False
        self.std = None
        self.lang = None
        self.sdk_compat = True
        self.nostdlib = False
        self.keep_elf = True
        self.debug_stub = False
        self.priority = "foreground"
        self.def_file = None
        self.export_all = False
        self.dll_name = None
        self.implib_out = None
        self.link_items = []  # ordered: ("obj", path) / ("lib", name) / ("flag", "--whole-archive")


def parse_int(v):
    return int(v, 0)


def parse_args(argv, cxx, gcc2):
    o = Options()
    o.mode_cxx = cxx
    o.gcc2 = gcc2
    i = 0
    lang = None
    while i < len(argv):
        a = argv[i]
        nxt = argv[i + 1] if i + 1 < len(argv) else None

        def take():
            nonlocal i
            i += 1
            if i >= len(argv):
                die("missing argument after %s" % a)
            return argv[i]

        if a == "-c":
            o.compile_only = True
        elif a == "-E":
            o.preprocess_only = True
        elif a == "-S":
            o.asm_only = True
        elif a == "-o":
            o.output = take()
        elif a.startswith("-o") and len(a) > 2:
            o.output = a[2:]
        elif a == "-v":
            o.verbose = True
        elif a in ("-ffixed-point", "-mfloat=fixed"):
            o.fixed_point = True
        elif a in ("-fno-fixed-point", "-mfloat=soft"):
            o.fixed_point = False
        elif a == "--gcc2":
            o.gcc2 = True
        elif a == "--no-sdk-compat":
            o.sdk_compat = False
        elif a.startswith("--uid1=") or a.startswith("--uid2=") or a.startswith("--uid3="):
            o.uid[int(a[5]) - 1] = parse_int(a.split("=", 1)[1])
        elif a == "-s" and nxt and "=" in nxt:
            # compatibility with the previous toolchain: -s UID3=0x... -s STACK_SIZE=...
            k, v = take().split("=", 1)
            k = k.upper()
            if k in ("UID1", "UID2", "UID3"):
                o.uid[int(k[3]) - 1] = parse_int(v)
            elif k == "STACK_SIZE":
                o.stack = parse_int(v)
            elif k == "HEAP_START":
                o.heap = (parse_int(v), o.heap[1])
            elif k == "HEAP_MAXIMUM":
                o.heap = (o.heap[0], parse_int(v))
            elif k in ("ENTRY", "MAIN_COMPAT", "DLLTOOL_LD_PETRAN"):
                pass
            else:
                sys.stderr.write("ngage: warning: ignoring setting %s\n" % k)
        elif a == "-s":
            pass  # strip: E32 images carry no symbols anyway
        elif a.startswith("--stack="):
            o.stack = parse_int(a.split("=", 1)[1])
        elif a.startswith("--heap="):
            mn, mx = a.split("=", 1)[1].split(",")
            o.heap = (parse_int(mn), parse_int(mx))
        elif a.startswith("--priority="):
            o.priority = a.split("=", 1)[1]
        elif a == "--dll" or a == "-shared":
            o.dll = True
        elif a == "--app":
            o.dll = True
            o.app = True
        elif a.startswith("--exports="):
            o.exports = a.split("=", 1)[1]
        elif a.startswith("--def="):
            o.def_file = a.split("=", 1)[1]
        elif a == "--export-all":
            o.export_all = True
        elif a.startswith("--dll-name="):
            o.dll_name = a.split("=", 1)[1]
        elif a == "--implib":
            o.implib_out = take()
        elif a in ("--whole-archive", "--no-whole-archive"):
            o.inputs.append((a, "__flag__"))
        elif a == "--allow-dll-data":
            o.allow_dll_data = True
        elif a == "--ngage-debug-stub":
            o.debug_stub = True     # Debug builds: ngage-link can debug this .exe (ignored for DLLs)
        elif a == "-mthumb":
            o.thumb = True
        elif a == "-marm":
            o.thumb = False
        elif a in ("-nostdlib", "-nodefaultlibs"):
            o.nostdlib = True
        elif a.startswith("-std="):
            o.std = a
        elif a == "-x":
            lang = take()
            if lang == "none":
                lang = None
        elif a.startswith("-x") and len(a) > 2:
            lang = a[2:]
        elif a in ("-I", "-D", "-U", "-include", "-isystem", "-iquote", "-idirafter"):
            v = take()
            o.cpp_flags += [a, v]
        elif a.startswith(("-I", "-D", "-U")):
            o.cpp_flags.append(a)
        elif a in ("-MD", "-MMD", "-MP", "-M", "-MM"):
            o.dep_flags.append(a)
        elif a in ("-MF", "-MT", "-MQ"):
            o.dep_flags += [a, take()]
        elif a.startswith("-O"):
            o.opt = [a]
        elif a == "-L":
            o.lib_dirs.append(take())
        elif a.startswith("-L"):
            o.lib_dirs.append(a[2:])
        elif a.startswith("-l"):
            o.inputs.append((a[2:], "__lib__"))
        elif a.startswith("-Wl,"):
            o.link_flags += a[4:].split(",")
        elif a == "-Xlinker":
            o.link_flags.append(take())
        elif a in ("-pipe", "-mthumb-interwork", "-fno-leading-underscore", "-mstructure-size-boundary=8",
                   "-nostdinc", "-mapcs-32", "-msoft-float"):
            pass  # legacy GCC flags from old build files; meaningless or implied here
        elif a in ("-fPIC", "-fpic", "-fPIE", "-fpie", "-pie", "-fno-plt", "-fvisibility=hidden",
                   "-fvisibility=default", "-fvisibility-inlines-hidden", "-rdynamic", "-pthread"):
            pass  # no position-independent code or ELF visibility on EKA1
        elif a.startswith("-march=") or a.startswith("-mcpu=") or a.startswith("-mabi="):
            pass  # target is fixed
        elif a.startswith("-"):
            o.cflags.append(a)
        else:
            o.inputs.append((a, lang))
        i += 1
    return o


def run(cmd, verbose, **kw):
    if verbose:
        sys.stderr.write(" ".join('"%s"' % c if " " in c else c for c in cmd) + "\n")
    r = subprocess.run(cmd, **kw)
    if r.returncode != 0:
        sys.exit(r.returncode)
    return r


def sdk_overlay_flags(cfg):
    """Patched SDK headers.  Linux: a case-insensitive VFS overlay over the SDK includes.  Windows: the
    file system is case-insensitive already and clang's VFS breaks relative '../' includes with Windows
    paths, so the patched headers are simply searched before the SDK's own include directories."""
    if not cfg.vfs:
        return []
    if os.name == "nt":
        inc = os.path.join(os.path.dirname(cfg.vfs), "include")
        if not os.path.isdir(inc):
            return []
        flags = ["-isystem", inc]
        # Patched headers that live in an SDK include *subdirectory* that is itself
        # on the search path (libc/stddef.h, reached as <stddef.h> from libc/string.h)
        # must be searched by that bare name too, ahead of the SDK's own directory.
        for sub in ("libc",):
            d = os.path.join(inc, sub)
            if os.path.isdir(d):
                flags += ["-isystem", d]
        return flags
    return ["-ivfsoverlay", cfg.vfs]


def user_vfs(o, src):
    """Case-insensitive view of the project's own include directories (legacy
    Symbian projects were written on Windows).  Cached per directory set."""
    if os.environ.get("NGAGE_CASE_SENSITIVE") == "1":
        return []
    if os.name == "nt":
        # Windows file systems are case-insensitive and accept backslashes already, and clang
        # cannot resolve "../" includes from inside a virtual directory with Windows paths.
        return []
    import hashlib
    import json
    dirs = []
    for i, f in enumerate(o.cpp_flags):
        if f in ("-I", "-iquote", "-isystem") and i + 1 < len(o.cpp_flags):
            dirs.append(o.cpp_flags[i + 1])
        elif f.startswith("-I") and len(f) > 2:
            dirs.append(f[2:])
    dirs.append(os.path.dirname(os.path.abspath(src)))
    dirs = sorted({os.path.abspath(d) for d in dirs if os.path.isdir(d)})
    if not dirs:
        return []
    key = hashlib.sha1()
    entries = {}
    for d in dirs:
        try:
            names = sorted(n for n in os.listdir(d) if os.path.isfile(os.path.join(d, n)))
        except OSError:
            continue
        entries[d] = names
        key.update(d.encode())
        key.update("\0".join(names).encode())
    cache = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache"), "ngage")
    path = os.path.join(cache, "vfs-%s.yaml" % key.hexdigest()[:16])
    if not os.path.exists(path):
        os.makedirs(cache, exist_ok=True)
        roots = [{"type": "directory", "name": d, "contents": [
            {"type": "file", "name": n, "external-contents": os.path.join(d, n)} for n in names]}
            for d, names in entries.items()]
        tmp = path + ".%d" % os.getpid()
        with open(tmp, "w") as f:
            json.dump({"version": 0, "case-sensitive": "false", "roots": roots}, f)
        os.replace(tmp, path)
    return ["-ivfsoverlay", path]


def cxx20_or_later(std):
    """True for -std=c++20/gnu++20 and newer (incl. 2a, 23, 2b, 26, 2c)."""
    if not std or "++" not in std:
        return False
    v = std.split("++", 1)[1]
    return v in ("2a", "2b", "2c") or (v.isdigit() and v not in ("98", "03", "11", "14", "17") and int(v) >= 20)


def common_clang_flags(cfg, o, lang):
    f = list(TARGET_FLAGS)
    f.append("-mthumb" if o.thumb else "-marm")
    f += ["-nostdinc", "-isystem", cfg.include_dir, "-Wno-nonportable-include-path"]
    if lang in ("c++", "c++-header"):
        f += ["-nostdinc++", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics", "-D__wchar_t=wchar_t"]
        if o.sdk_compat:
            f += ["-fms-extensions", "-fms-compatibility",
                  "-Wno-microsoft", "-Wno-ignored-attributes", "-Wno-nonportable-include-path"]
            # deprecated (and warned about) from C++20 on, where clang parses
            # templates the standard way anyway
            if not cxx20_or_later(o.std):
                f.append("-fdelayed-template-parsing")
    if lang in ("c", "c-header"):
        # code written for the previous GCC 4.6.4 C compiler relies on these being warnings
        f += ["-fdeclspec", "-Wno-ignored-attributes", "-Wno-error=implicit-function-declaration",
              "-Wno-error=int-conversion", "-Wno-error=incompatible-pointer-types", "-Wno-error=implicit-int",
              "-Wno-error=return-type"]
    f += SYMBIAN_DEFINES + ["-D__NGAGE_MODERN__", "-D__DLL__" if o.dll else "-D__EXE__"]
    if o.fixed_point:
        f += ["-ffixed-point", "-D__NGAGE_FIXED_POINT__=1", "-Wdouble-promotion"]
    f += sdk_overlay_flags(cfg)
    for d in cfg.sdk_include:
        f += ["-isystem", d]
    return f


def lang_of(path, forced, o):
    if forced:
        return forced
    ext = os.path.splitext(path)[1]
    if ext in CXX_EXT or (ext == ".c" and o.mode_cxx and False):
        return "c++"
    if ext in C_EXT:
        return "c++" if o.mode_cxx and ext != ".c" else "c"
    if ext in ASM_EXT:
        return "assembler"
    if ext in ASMPP_EXT:
        return "assembler-with-cpp"
    if ext in (".h", ".hpp"):
        return "c++-header" if o.mode_cxx else "c-header"
    return None


def compile_clang(cfg, o, src, lang, out):
    cmd = [cfg.tool("clang"), "-x", lang] + common_clang_flags(cfg, o, lang)
    if o.std and lang not in ("assembler", "assembler-with-cpp"):
        cmd.append(o.std)
    cmd += user_vfs(o, src) + o.opt + o.cpp_flags + o.cflags + o.dep_flags
    if o.preprocess_only:
        cmd += ["-E", src] + (["-o", out] if out else [])
    else:
        cmd += ["-S" if o.asm_only else "-c", src, "-o", out]
    run(cmd, o.verbose)


GCC2_SAFE_FLAGS = ("-w", "-Wall", "-W", "-g", "-pedantic", "-ansi", "-Wno-ctor-dtor-privacy")


def _gcc2_debug(cflags):
    """-g, -g2, -g3, -ggdb, -gdwarf-N ... (last one wins, -g0 turns it off)."""
    debug = False
    for x in cflags:
        if x.startswith("-g") and not x.startswith(("-gsplit", "-gcolumn", "-gno-", "-gz")):
            debug = x not in ("-g0", "-ggdb0")
    return debug


def compile_gcc2(cfg, o, src, out, lang="c++"):
    cc1 = cfg.gcc2_cc1plus if lang == "c++" else os.path.join(os.path.dirname(cfg.gcc2_cc1plus), "cc1" + EXE)
    if not os.path.exists(cc1):
        die("GCC2 backend not installed (%s); run ngage-setup --with-gcc2" % cc1)
    with tempfile.TemporaryDirectory(prefix="ngage-gcc2-") as td:
        ii = os.path.join(td, "t.ii")
        pp = [cfg.tool("clang"), "-E", "-x", lang, "-std=c++98" if lang == "c++" else "-std=gnu89", "-nostdinc",
              "-fms-compatibility", "-Wno-invalid-token-paste", "-Wno-microsoft", "-fshort-wchar", "-Wno-nonportable-include-path"] + GCC2_PREDEFINES + SYMBIAN_DEFINES + \
            ["-D__DLL__" if o.dll else "-D__EXE__"]
        if o.fixed_point:
            pp.append("-D__NGAGE_FIXED_POINT__=1")
        pp += sdk_overlay_flags(cfg)
        pp += ["-isystem", cfg.include_dir]
        for d in cfg.sdk_include:
            pp += ["-isystem", d]
        if lang == "c":
            pp = [x for x in pp if x != "-D__GNUG__=2"]
        pp += user_vfs(o, src) + o.cpp_flags + [f for f in o.dep_flags] + [src, "-o", ii]
        run(pp, o.verbose)
        s = os.path.join(td, "t.s")
        # no -O: -O2 as before, except for debug builds (-g without -O, e.g. CMake's
        # Debug configuration), where -O0 keeps variables in memory for stepping
        debug = _gcc2_debug(o.cflags)
        opt = o.opt or (["-O0"] if debug else ["-O2"])
        if opt[0] in ("-Os", "-Oz", "-O3", "-Ofast"):
            opt = ["-O2"]
        flags = GCC2_CC1_FLAGS if lang == "c++" else [f for f in GCC2_CC1_FLAGS if f not in (
            "-fvtable-thunks", "-fno-rtti", "-fno-exceptions", "-fcheck-new")]
        # -g: DWARF 2 (the backend's default, stabs, cannot be assembled for ELF)
        cmd = [cc1, "-quiet"] + flags + opt + [x for x in o.cflags if x in GCC2_SAFE_FLAGS and x != "-g"] + \
            (["-gdwarf-2"] if debug else []) + [ii, "-o", s]
        # (if the SDK's Cygwin build of cc1plus is used on Windows, silence its DOS-path warnings)
        run(cmd, o.verbose, env=dict(os.environ, CYGWIN="nodosfilewarning"))
        text = gcc2asm.translate(open(s, encoding="latin-1").read())
        # calls to FPA-converted C imports must reach the raw (FPA) entry
        fpa = cfg.fpa_c_functions()
        if fpa:
            import re
            text = re.sub(r"\b(bl|b|\.word)(\s+)(%s)\b" % "|".join(re.escape(x) for x in sorted(fpa)),
                          lambda m: m.group(1) + m.group(2) + "__ngage_gcc2_" + m.group(3), text)
        es = os.path.join(td, "t.elf.s")
        open(es, "w", encoding="latin-1").write(text)
        if o.asm_only:
            import shutil
            shutil.copy(es, out)
            return
        run([cfg.tool("llvm-mc"), "-triple=armv4t-none-eabi", "--no-deprecated-warn", "-filetype=obj", es, "-o", out],
            o.verbose)


# startup/support libraries of the previous toolchain, provided by our runtime
IGNORED_LIBS = {"eexe", "edll", "ecrt0", "wecrt0", "mcrt0", "wmcrt0", "libgcc", "gcc", "libgcc_ngage", "gcc_ngage",
                "libc_ngage", "c_ngage", "ngagesdk_entry"}


def _cache_dir():
    base = os.environ.get("LOCALAPPDATA") or os.environ.get("XDG_CACHE_HOME") or \
        os.path.join(os.path.expanduser("~"), ".cache")
    d = os.path.join(base, "ngage", "libs")
    os.makedirs(d, exist_ok=True)
    return d


def convert_foreign_lib(cfg, path, o):
    """A PE-COFF library from the old toolchain: import library -> ELF import
    library, static library -> ELF objects.  Cached by path and mtime."""
    import hashlib
    st = os.stat(path)
    key = hashlib.sha1(("%s|%d|%d" % (os.path.abspath(path), st.st_mtime_ns, st.st_size)).encode()).hexdigest()[:16]
    out = os.path.join(_cache_dir(), "%s-%s.a" % (os.path.splitext(os.path.basename(path))[0].lower(), key))
    if os.path.exists(out):
        return out
    from .coff import read_import_library
    data = open(path, "rb").read()
    try:
        dll, _imps = read_import_library(data)
    except Exception:  # noqa: BLE001
        dll = None
    if o.verbose:
        sys.stderr.write("ngage: converting %s library %s\n" % ("import" if dll else "static", path))
    if dll:
        from . import implib
        implib.convert_library(path, out, llvm_mc=cfg.tool("llvm-mc"), llvm_ar=cfg.tool("llvm-ar"),
                               clang=cfg.tool("clang++"))
    else:
        from . import coff2elf
        try:
            coff2elf.convert_library(path, out, llvm_ar=cfg.tool("llvm-ar"), llvm_mc=cfg.tool("llvm-mc"),
                                     clang=cfg.tool("clang++"))
        except coff2elf.CoffError as e:
            die("cannot use %s: %s" % (path, e))
    return out


def resolve_lib(cfg, o, name):
    """Map -lfoo, SDK paths and old PE libraries to an ELF archive (None = not needed)."""
    base = os.path.basename(name)
    stem = os.path.splitext(base)[0]
    if stem.lower() in IGNORED_LIBS or base.lower() in ("ngagesdk_entry.o",):
        return None
    cand = []
    if os.path.sep in name or "/" in name or os.path.exists(name):
        if _is_elf_archive(name):
            return name
        cand.append(os.path.join(cfg.implib_dir, stem.lower() + ".a"))
        cand.append(os.path.join(cfg.lib_dir, "coff2elf", stem.lower() + ".a"))
        for c in cand:
            if os.path.exists(c):
                return c
        if os.path.exists(name):
            return convert_foreign_lib(cfg, name, o)
        die("library not found: %s" % name)
    dirs = o.lib_dirs + [cfg.implib_dir, cfg.lib_dir, os.path.join(cfg.lib_dir, "coff2elf")]
    for d in dirs:
        for n in ("lib%s.a" % name, "%s.a" % name, "%s.a" % name.lower(), "%s.lib" % name, "lib%s.lib" % name,
                  "%s.lib" % name.lower()):
            c = os.path.join(d, n)
            if os.path.exists(c):
                return c if _is_elf_archive(c) else convert_foreign_lib(cfg, c, o)
    if cfg.sdk_lib:
        for n in ("%s.lib" % name, "%s.a" % name):
            c = os.path.join(cfg.sdk_lib, n)
            if os.path.exists(c):
                return convert_foreign_lib(cfg, c, o)
    die("cannot find library '%s' (looked in: %s)" % (name, ", ".join(dirs)))


def _is_elf_archive(p):
    """True for an ELF object or an archive whose first real member is ELF (not PE-COFF)."""
    try:
        with open(p, "rb") as f:
            head = f.read(8)
            if head != b"!<arch>\n":
                return head[:4] == b"\x7fELF"
            while True:   # skip symbol tables (they can be large: avkon.lib, euser.lib)
                hdr = f.read(60)
                if len(hdr) < 60:
                    return False
                name = hdr[:16].strip()
                size = int(hdr[48:58].strip() or 0)
                if name not in (b"/", b"//", b"/SYM64/", b"__.SYMDEF", b"__.SYMDEF SORTED"):
                    return f.read(4) == b"\x7fELF"
                f.seek(size + (size & 1), 1)
    except (OSError, ValueError):
        return False


def _find_defined(objects, names):
    from .elf import ElfFile
    from .coff import read_ar
    for p in objects:
        try:
            data = open(p, "rb").read()
        except OSError:
            continue
        blobs = [data] if data[:4] == b"\x7fELF" else [b for _n, b in read_ar(data)] if data[:8] == b"!<arch>\n" else []
        for b in blobs:
            try:
                e = ElfFile(b)
            except ValueError:
                continue
            for s in e.symbols:
                if s.name in names and s.shndx != 0:
                    return s.name
    return None


def _marked_exports(paths):
    """Functions marked EXPORT_C, like the previous toolchain's dlltool --output-def: GCC2 code
    carries "-export:NAME" in .drectve, clang code protected visibility (see sdkfix.py)."""
    from .elf import ElfFile
    from .coff import read_ar
    names = set()
    for p in paths:
        data = open(p, "rb").read()
        blobs = [data] if data[:4] == b"\x7fELF" else [b for _n, b in read_ar(data)] if data[:8] == b"!<arch>\n" else []
        for b in blobs:
            try:
                e = ElfFile(b)
            except ValueError:
                continue
            for sec in e.sections:
                if sec.name == ".drectve":
                    for tok in sec.data.decode("latin-1").replace("\0", " ").split():
                        if tok.lower().startswith("-export:"):
                            n = tok[8:].split(",")[0].strip('"')
                            if n:
                                names.add(n)
            for sym in e.symbols:
                if (sym.other & 3) == 3 and sym.bind in (1, 2) and sym.type == 2 and \
                        sym.shndx not in (0, 0xFFF1, 0xFFF2) and sym.name:
                    names.add(sym.name)
    return sorted(names)


def _global_functions(paths):
    """Defined global symbols of objects/archives, for --export-all (sorted, deterministic)."""
    from .elf import ElfFile
    from .coff import read_ar
    names = set()
    for p in paths:
        data = open(p, "rb").read()
        blobs = [data] if data[:4] == b"\x7fELF" else [b for _n, b in read_ar(data)] if data[:8] == b"!<arch>\n" else []
        for b in blobs:
            try:
                e = ElfFile(b)
            except ValueError:
                continue
            for sym in e.symbols:
                if sym.bind in (1, 2) and sym.shndx not in (0, 0xFFF1, 0xFFF2) and sym.type == 2 and sym.name \
                        and not sym.name.startswith("__ngimp$") and not sym.name.startswith("$"):
                    names.add(sym.name)
    return sorted(names)


def _read_def(path):
    """EXPORTS section of a .def file, in ordinal order."""
    out, active = [], False
    entries = []
    for line in open(path, encoding="latin-1"):
        line = line.split(";")[0].strip()
        if not line:
            continue
        if line.upper().startswith("EXPORTS"):
            active = True
            continue
        if not active:
            continue
        parts = line.split()
        name = parts[0]
        # "external=internal": the DLL exports the internal symbol at this ordinal; importers
        # (our import library) use the external name
        ext = name
        if "=" in name:
            ext, name = name.split("=", 1)
            name = name or ext
        ordinal = None
        for t in parts[1:]:
            if t.startswith("@") and t[1:].isdigit():
                ordinal = int(t[1:])
            elif t == "@" :
                continue
            elif t.isdigit() and ordinal is None:
                ordinal = int(t)
        entries.append((ordinal, len(entries), name, ext))
    if any(e[0] for e in entries):
        n = max(e[0] or 0 for e in entries)
        table = [("__ngage_missing_export", "__ngage_missing_export")] * n
        for ordn, _i, name, ext in entries:
            if ordn:
                table[ordn - 1] = (name, ext)
        return table
    return [(e[2], e[3]) for e in entries]


def link(cfg, o, items):
    out = o.output or ("a.dll" if o.dll else "a.exe")
    elf = out + ".elf"
    script = os.path.join(cfg.lib_dir, "ngage.ld")
    entry = "_E32Dll" if o.dll else "_E32Startup"
    cmd = [cfg.tool("ld.lld"), "-m", "armelf", "-o", elf, "-T", script, "--emit-relocs", "--gc-sections", "--pic-veneer",
           "-N", "-z", "norelro", "--no-dynamic-linker", "-static", "-e", entry, "--undefined=" + entry,
           "--no-undefined"]
    objects = [p for k, p in items if k == "obj"]
    whole, linkin = False, []
    for k, p in items:
        if k == "flag":
            whole = p == "--whole-archive"
            linkin.append(p)
        else:
            linkin.append(p)
            if whole and k == "lib":
                objects.append(p)
    exports = []
    import_names = {}   # position -> name importers use, where a .def gives "external=internal"
    if o.dll:
        if o.app:
            exports.append(_find_defined(objects, ["_Z14NewApplicationv", "NewApplication__Fv"]) or
                           die("--app: no NewApplication() function defined"))
        if o.exports:
            with open(o.exports) as f:
                exports += [ln.split("#")[0].strip() for ln in f if ln.split("#")[0].strip()]
        if o.def_file:
            for internal, external in _read_def(o.def_file):
                if external != internal:
                    import_names[len(exports)] = external
                exports.append(internal)
        if o.export_all:
            # as before: the EXPORT_C functions (ordinals in name order); libraries without any
            # EXPORT_C (plain C) export all their global functions
            found = _marked_exports(objects) or _global_functions(objects)
            # an application's ordinal 1 must be NewApplication(), which apparc calls
            for first in ("NewApplication__Fv", "_Z14NewApplicationv"):
                if first in found:
                    found.remove(first)
                    found.insert(0, first)
            exports += [n for n in found if n not in exports and n not in ("_E32Dll", "_E32Startup")]
    extra = []
    if exports:
        td = tempfile.mkdtemp(prefix="ngage-link-")
        s = os.path.join(td, "exports.s")
        with open(s, "w") as f:
            f.write('\t.section .ngage_exports,"a",%progbits\n\t.p2align 2\n')
            for e in exports:
                f.write('\t.long\t"%s"\n' % e)
            if "__ngage_missing_export" in exports:
                f.write('\t.text\n"__ngage_missing_export":\n\tbx lr\n')
        eo = os.path.join(td, "exports.o")
        run([cfg.tool("llvm-mc"), "-triple=armv4t-none-eabi", "-filetype=obj", s, "-o", eo], o.verbose)
        extra.append(eo)
        for e in exports:
            cmd += ["--undefined=" + e]
    crt = os.path.join(cfg.lib_dir, "crt0_dll.o" if o.dll else "crt0_exe.o")
    cmd += [crt] + extra + linkin
    if o.debug_stub and not o.dll and not o.nostdlib:
        # device/ngagelink/stub, built by ngage-setup; it reads the program's own image file
        stub = os.path.join(cfg.lib_dir, "ngagelink", "ngage_debugstub.lib")
        if os.path.exists(stub):
            cmd += ["--undefined=__ngage_debugstub_start", stub, os.path.join(cfg.implib_dir, "efsrv.a")]
        else:
            sys.stderr.write("ngage: warning: %s missing, so this Debug build cannot be debugged on the "
                             "phone; run ngage-setup --ngage-link-only once\n" % stub)
    for d in o.lib_dirs:
        cmd += ["-L", d]
    cmd += o.link_flags
    if not o.nostdlib:
        p = os.path.join(cfg.implib_dir, "euser.a")
        if p not in cmd:
            cmd.append(p)
        for l in ("libngage_fixmath.a", "libngage_m.a", "libngage_gcc2.a", "libngage_rt.a",
                  "libclang_rt.builtins-armv4t.a"):
            cmd.append(os.path.join(cfg.lib_dir, l))
    run(cmd, o.verbose)
    from . import elf2e32
    uid1 = o.uid[0] if o.uid[0] is not None else (0x10000079 if o.dll else 0x1000007A)
    uid2 = o.uid[1] if o.uid[1] is not None else (0x100039CE if (o.app or not o.dll) else 0)
    uid3 = o.uid[2] if o.uid[2] is not None else 0
    try:
        img = elf2e32.convert(open(elf, "rb").read(), uids=(uid1, uid2, uid3), dll=o.dll, heap=o.heap,
                              stack=o.stack, priority=o.priority, allow_dll_data=o.allow_dll_data)
    except elf2e32.Elf2E32Error as e:
        die("elf2e32: %s" % e)
    with open(out, "wb") as f:
        f.write(img)
    if o.verbose:
        sys.stderr.write("ngage-elf2e32 %s -> %s (%d bytes)\n" % (elf, out, len(img)))
    if o.implib_out and o.dll:
        write_dll_implib(cfg, o, [import_names.get(i, e) for i, e in enumerate(exports)], uid3)


def write_dll_implib(cfg, o, exports, uid3):
    """ELF import library for a DLL we just built (ordinal = position in exports)."""
    from . import implib
    name = o.dll_name or "%s[%08x]%s" % (os.path.splitext(os.path.basename(o.output))[0].upper(), uid3,
                                         os.path.splitext(o.output)[1].upper() or ".DLL")
    import re
    # Symbian form: NAME[10005998].DLL (8 hex digits, no 0x)
    name = re.sub(r"\[(?:0[xX])?([0-9A-Fa-f]{1,8})\]", lambda m: "[%08x]" % int(m.group(1), 16), name)
    imports, seen = [], set()
    for i, e in enumerate(exports):
        if e != "__ngage_missing_export" and e not in seen:   # same function at two ordinals: first wins
            seen.add(e)
            imports.append((e, i + 1, True))
    asm = implib.generate_asm(name, imports, {}, {}, [])
    with tempfile.TemporaryDirectory() as td:
        sp = os.path.join(td, "imp.s")
        op = os.path.join(td, os.path.splitext(os.path.basename(o.implib_out))[0] + "_imp.o")
        open(sp, "w").write(asm)
        run([cfg.tool("llvm-mc"), "-triple=armv4t-none-eabi", "-filetype=obj", sp, "-o", op], o.verbose)
        if os.path.exists(o.implib_out):
            os.remove(o.implib_out)
        run([cfg.tool("llvm-ar"), "rcs", o.implib_out, op], o.verbose)


def main(argv=None, cxx=False, gcc2=False, gcc2_c=False):
    argv = sys.argv[1:] if argv is None else argv
    if not argv or argv in (["--help"], ["-h"]):
        sys.stdout.write(__doc__)
        return 0
    if argv == ["--version"]:
        cfg = Config()
        r = subprocess.run([cfg.tool("clang"), "--version"], stdout=subprocess.PIPE)
        sys.stdout.write("ngage-llvm toolchain (EKA1/ARMv4T)\n" + r.stdout.decode())
        return 0
    cfg = Config()
    o = parse_args(argv, cxx, gcc2)
    o.gcc2_c = gcc2_c
    if not cfg.sdk:
        die("N-Gage SDK not configured: set NGAGE_SDK or run ngage-setup")
    sources, items = [], []
    for path, lang in o.inputs:
        if lang == "__flag__":
            items.append(("flag", path))
            continue
        if lang == "__lib__":
            r = resolve_lib(cfg, o, path)
            if r:
                items.append(("lib", r))
            continue
        lg = lang_of(path, lang, o)
        ext = os.path.splitext(path)[1]
        if lg is None and (ext in OBJ_EXT or ext in LIB_EXT or not ext):
            if ext.lower() in (".lib", ".a"):
                r = resolve_lib(cfg, o, path)
                if r:
                    items.append(("lib", r))
            elif os.path.basename(path).lower() == "ngagesdk_entry.o":
                continue
            else:
                items.append(("obj", path))
        elif lg is None:
            die("unknown input file type: %s" % path)
        else:
            sources.append((path, lg))
            items.append(("src", path))
    if not sources and not items:
        die("no input files")
    tmpdir = None
    if o.preprocess_only or o.asm_only or o.compile_only:
        if o.output and len(sources) > 1:
            die("-o with multiple sources")
        for src, lg in sources:
            out = o.output
            if not out and not o.preprocess_only:
                out = os.path.splitext(os.path.basename(src))[0] + (".s" if o.asm_only else ".o")
            if _use_gcc2(o, lg) and not o.preprocess_only:
                compile_gcc2(cfg, o, src, out, lg)
            else:
                compile_clang(cfg, o, src, lg, out)
        return 0
    tmpdir = tempfile.mkdtemp(prefix="ngage-")
    compiled = {}
    for n, (src, lg) in enumerate(sources):
        out = os.path.join(tmpdir, "%d_%s.o" % (n, os.path.splitext(os.path.basename(src))[0]))
        if _use_gcc2(o, lg):
            compile_gcc2(cfg, o, src, out, lg)
        else:
            compile_clang(cfg, o, src, lg, out)
        compiled[src] = out
    items = [("obj", compiled[p]) if k == "src" else (k, p) for k, p in items]
    link(cfg, o, items)
    return 0


def _use_gcc2(o, lang):
    return o.gcc2 and (lang == "c++" or (lang == "c" and o.gcc2_c))


def main_cc():
    sys.exit(main(cxx=False))


def main_cxx():
    sys.exit(main(cxx=True))


def main_gcc2():
    sys.exit(main(cxx=True, gcc2=True))


def main_gcc2c():
    sys.exit(main(cxx=False, gcc2=True, gcc2_c=True))
