#!/usr/bin/env python3
"""ngage-llvm test suite.  Requires a configured toolchain (ngage-setup).

    python3 tests/run_tests.py [-k pattern]
"""
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(ROOT, "python"))
BIN = os.path.join(ROOT, "bin")
EXE = ".exe" if os.name == "nt" else ""

from ngage import e32image, gcc2mangle, gcc2asm  # noqa: E402
from ngage.config import Config  # noqa: E402

RESULTS = []


def test(fn):
    RESULTS.append(fn)
    return fn


def run(cmd, **kw):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if r.returncode:
        raise AssertionError("command failed: %s\n%s" % (" ".join(cmd), r.stdout.decode(errors="replace")[-3000:]))
    return r.stdout.decode(errors="replace")


def tool(n):
    return os.path.join(BIN, n + EXE)


def disasm(elf, func):
    cfg = Config()
    out = run([cfg.tool("llvm-objdump"), "-d", "--triple=armv4t-none-eabi", elf])
    m = re.search(r"<%s>:\n(.*?)(?:\n\n|\Z)" % re.escape(func), out, re.S)
    return m.group(1) if m else ""


# --------------------------------------------------------------------------- unit tests

@test
def gcc2_demangler():
    cases = {
        "GetRegister__6RDebugG9TThreadIdiRUi": ("func", "RDebug", ["TThreadId", "int", "unsigned int &"]),
        "Start__20CUserActivityManagerG20TTimeIntervalSecondsG9TCallBackT2":
            ("func", "CUserActivityManager", ["TTimeIntervalSeconds", "TCallBack", "TCallBack"]),
        "__opP7HBufC16__CQ217CSharedDataString6TProxy": ("conv", "CSharedDataString::TProxy", []),
        "_._5CBase": ("dtor", "CBase", []),
        "Sqrt__4MathRdRCd": ("func", "Math", ["double &", "const double &"]),
        "Format__6TDes16Gt11TRefByValue1ZC7TDesC16e": ("func", "TDes16", ["TRefByValue<const TDesC16>"]),
        "__10TBufBase16PCUsi": ("ctor", "TBufBase16", ["const unsigned short *", "int"]),
    }
    for sym, (kind, scope, params) in cases.items():
        r = gcc2mangle.demangle(sym)
        assert r["kind"] == kind, (sym, r)
        assert gcc2mangle.qual_name(r["scope"]) == scope, (sym, r)
        assert [gcc2mangle.render_type(p) for p in r["params"]] == params, (sym, [gcc2mangle.render_type(p) for p in r["params"]])
    assert gcc2mangle.demangle("memcpy") is None


@test
def gcc2asm_translation():
    src = '\t.section .rdata$__vt_4CFoo,"w"\n\t.linkonce same_size\n\tldmeqea fp, {r4, fp, sp, pc}\n' \
          '\tldrneb r0, [r1]\n\taddeqs r0, r0, #1\n\tbl __adddf3\n\t.def X; .scl 2; .type 32; .endef\n'
    out = gcc2asm.translate(src)
    assert '.section .rodata.__vt_4CFoo,"aG",%progbits,__vt_4CFoo,comdat' in out, out
    assert "ldmeaeq fp" in out and "ldrbne r0" in out and "addseq r0" in out, out
    assert "bl __ngage_fpa_adddf3" in out and ".def" not in out, out


@test
def png2mbm_matches_bmconv():
    # kagekero's icons: bmconv /c24 + /c8 mask BMPs vs the same images as RGBA PNGs
    data = os.path.join(ROOT, "tests", "data", "png2mbm")
    ref = open(os.path.join(data, "icons-bmconv.mbm"), "rb").read()
    pngs = [os.path.join(data, "icon42x29.png"), os.path.join(data, "icon44x44.png")]
    with tempfile.TemporaryDirectory() as td:
        out = os.path.join(td, "icons.mbm")
        run([sys.executable, os.path.join(ROOT, "bin", "ngage-png2mbm"), "-o", out] + pngs)
        assert open(out, "rb").read() == ref, "output differs from bmconv"
        if os.path.exists(tool("ngage-png2mbm")) and EXE:
            out2 = os.path.join(td, "icons2.mbm")
            run([tool("ngage-png2mbm"), "-o", out2] + pngs)
            assert open(out2, "rb").read() == ref
        run([sys.executable, os.path.join(ROOT, "bin", "ngage-png2mbm"), "--fit", "42x29,44x44",
             "-o", out, pngs[1]])
        mbm = open(out, "rb").read()
        trailer = struct.unpack("<I", mbm[16:20])[0]
        n = struct.unpack("<I", mbm[trailer:trailer + 4])[0]
        offs = struct.unpack("<%dI" % n, mbm[trailer + 4:trailer + 4 + 4 * n])
        dims = [struct.unpack("<4x4x2i8x4i", mbm[o:o + 40]) for o in offs]
        assert [d[:3] for d in dims] == [(42, 29, 24), (42, 29, 8), (44, 44, 24), (44, 44, 8)], dims
    # RLE round trips, including runs and literals longer than 128
    from ngage import png2mbm
    for buf in (bytes(range(200)) + b"\0" * 2000, b"\1\1\2" * 50 + bytes(range(256))):
        c = png2mbm.compress_byte_data(buf)
        assert c is None or png2mbm.decompress(c, 1, len(buf)) == buf
    for buf in (b"".join(bytes((i, 0, 0)) for i in range(200)) + b"\1\1\1" * 2000, b"\7\\8\\9" * 300):
        c = png2mbm.compress_24bit_data(buf)
        assert c is None or png2mbm.decompress(c, 3, len(buf)) == buf


@test
def e32_uid_checksum():
    # value from a PETRAN-produced image (esidplay.exe: UIDs 1000007a 0 0)
    assert e32image.uid_checksum(0x1000007A, 0, 0) == 0x045AC39E
    img = e32image.E32Image()
    img.uids = (0x1000007A, 0x100039CE, 0x10005678)
    img.code = b"\0" * 64
    img.text_size = 60
    img.imports = [("EUSER[100039e5].DLL", [1])]
    img.code = b"\0" * 60 + b"\x01\0\0\0\0\0\0\0"
    buf = img.to_bytes()
    assert e32image.verify(buf) == [], e32image.verify(buf)


@test
def petran_reference_images():
    """E32 writer reproduces PETRAN byte-for-byte (needs PETRAN's test data)."""
    d = os.environ.get("NGAGE_PETRAN_TESTDATA")
    if not d:
        return "skipped (set NGAGE_PETRAN_TESTDATA to petran-1.0.0/test)"
    for f in ("esidplay.exe.ref", "snus.exe.ref"):
        buf = open(os.path.join(d, f), "rb").read()
        img = e32image.parse(buf)
        h = img["header"]
        x = e32image.E32Image()
        x.uids = (h["uid1"], h["uid2"], h["uid3"])
        x.flags, x.code, x.text_size, x.data = h["flags"], img["code"], h["text_size"], img["data"]
        x.bss_size, x.entry, x.code_base, x.data_base = h["bss_size"], h["entry"], h["code_base"], h["data_base"]
        x.heap_min, x.heap_max, x.stack, x.priority = h["heap_min"], h["heap_max"], h["stack"], h["priority"]
        x.imports = img["imports"]
        x.code_relocs = [o for o, _ in img["code_relocs"]]
        x.data_relocs = [o for o, _ in img["data_relocs"]]
        x.version = (h["ver_major"], h["ver_minor"], h["ver_build"])
        x.timestamp = h["time"]
        assert x.to_bytes() == buf, f


@test
def fixmath_host():
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        return "skipped (no host C compiler)"
    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "t")
        run([cc, "-O1", "-I", os.path.join(ROOT, "include"), os.path.join(ROOT, "tests", "host", "test_fixmath.c"),
             os.path.join(ROOT, "runtime", "fixmath", "fixmath.c"), "-lm", "-o", exe])
        out = run([exe])
        assert "all fixmath tests passed" in out, out


# --------------------------------------------------------------------------- toolchain tests

@test
def import_library_names():
    cfg = Config()
    out = run([cfg.tool("llvm-nm"), "--defined-only", os.path.join(cfg.implib_dir, "euser.a")])
    names = set(l.split()[-1] for l in out.splitlines() if l.strip())
    for n in ("After__4UserG27TTimeIntervalMicroSeconds32", "_ZN4User5AfterE27TTimeIntervalMicroSeconds32", "_ZN10TBufBase16C1Ei", "_ZN10TBufBase16C2Ei",
              "_ZN5CBaseD0Ev", "_ZN5CBaseD1Ev", "_ZN5CBaseD2Ev", "_ZN4Math4SqrtERdRKd", "memset"):
        assert n in names, n


@test
def sdk_helpers_do_not_shadow_runtime():
    """EUSER exports GCC2's libgcc (FPA-order doubles); clang code must get compiler-rt."""
    cfg = Config()
    out = run([cfg.tool("llvm-nm"), "--defined-only", os.path.join(cfg.implib_dir, "euser.a")])
    names = set(l.split()[-1] for l in out.splitlines() if l.strip())
    for n in ("__adddf3", "__truncdfsf2", "__fixdfsi", "__divsi3", "__muldi3"):
        assert n not in names, n
        assert "__ngage_sdk" + n in names, n
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "d.c")
        open(src, "w").write("double g; int main(int c, char **v) { g = g * 1.5 + c; return (int)g; }\n")
        out = os.path.join(td, "d.exe")
        run([tool("ngage-cc"), "-O2", src, "-o", out])
        dis = run([cfg.tool("llvm-objdump"), "-d", "--triple=armv4t-none-eabi", out + ".elf"])
        m = re.search(r"<__muldf3>:\n(.*?)\n\n", dis, re.S)
        assert m and "ldr\tr12, [r12]" not in m.group(1).replace("ip,", "r12,"), "__muldf3 resolved to an SDK import stub"


@test
def fpa_thunk():
    cfg = Config()
    out = run([cfg.tool("llvm-objdump"), "-d", "--triple=armv4t-none-eabi", os.path.join(cfg.implib_dir, "euser.a")])
    m = re.search(r"<_ZN4Math4SqrtERdRKd>:\n(.*?)\n\n", out, re.S)
    assert m, "no thunk for Math::Sqrt"
    body = m.group(1)
    # saves registers, swaps both doubles before and after the call
    assert "push" in body or "stmdb" in body
    assert len(re.findall(r"ldr\s+(r12|ip), \[r4\]", body)) == 2, body
    assert len(re.findall(r"ldr\s+(r12|ip), \[r5\]", body)) == 2, body


@test
def build_c_exe():
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "m.c")
        open(src, "w").write('#include <string.h>\nstatic char b[8]; int g = 3;\n'
                             'int main(int c, char **v) { memset(b, 1, 8); return b[2] + g + c; }\n')
        out = os.path.join(td, "m.exe")
        run([tool("ngage-cc"), "-O2", src, "-o", out, "--uid3=0x10001234"])
        buf = open(out, "rb").read()
        assert e32image.verify(buf) == []
        img = e32image.parse(buf)
        assert img["header"]["uid3"] == 0x10001234
        assert img["imports"][0][0] == "EUSER[100039e5].DLL"
        assert img["header"]["data_size"] >= 4


@test
def build_cxx_exe_sdk_api():
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "a.cpp")
        open(src, "w").write(r'''
#include <e32base.h>
#include <e32math.h>
#include <f32file.h>
#include <ngage/symbian.h>
static TInt RunL() { RFs fs; User::LeaveIfError(fs.Connect()); TBuf<32> b; b.Copy(_L("x")); b.AppendNum(7);
  TReal r, x = 2.0; Math::Sqrt(r, x); fs.Close(); return b.Length() + (TInt)r; }
GLDEF_C TInt E32Main() { CTrapCleanup* c = CTrapCleanup::New(); TInt r = 0; TRAPD(e, r = RunL());
  ngage::Delete(c); return e ? e : r; }
''')
        out = os.path.join(td, "a.exe")
        log = run([tool("ngage-c++"), "-O2", "-Werror=deprecated-declarations", src, "-lefsrv", "-o", out])
        buf = open(out, "rb").read()
        assert e32image.verify(buf) == []
        dlls = [d for d, _ in e32image.parse(buf)["imports"]]
        assert "EFSRV[100039e4].DLL" in dlls and "EUSER[100039e5].DLL" in dlls, dlls


@test
def cbase_delete_warning():
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "w.cpp")
        open(src, "w").write("#include <e32base.h>\nvoid f(CTrapCleanup* c) { delete c; }\n")
        r = subprocess.run([tool("ngage-c++"), "-c", src, "-o", os.path.join(td, "w.o")],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert b"ngage::Delete" in r.stdout, r.stdout


@test
def build_gcc2_app():
    cfg = Config()
    if not os.path.exists(cfg.gcc2_cc1plus):
        return "skipped (GCC2 backend not installed)"
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "app.cpp")
        open(src, "w").write(r'''
#include <e32base.h>
class CTicker : public CActive {
public:
  CTicker() : CActive(EPriorityStandard) { CActiveScheduler::Add(this); }
  ~CTicker() { Cancel(); }
  void RunL() { iCount++; }
  void DoCancel() {}
  TInt iCount;
};
GLDEF_C TInt E32Main() { CTicker* t = new CTicker; TInt c = t->iCount; delete t; return c; }
''')
        out = os.path.join(td, "app.exe")
        run([tool("ngage-g++2"), "-O2", src, "-o", out])
        buf = open(out, "rb").read()
        assert e32image.verify(buf) == []
        elf = out + ".elf"
        # GCC2 vtable: two header words then the single-slot destructor
        cfgo = run([cfg.tool("llvm-readelf"), "-s", elf])
        assert "__vt_7CTicker" in cfgo, "GCC2 vtable symbol missing"


@test
def gcc2_debug_info():
    """-g on GCC2 C++ (CMake Debug): DWARF 2 with line info, nothing loaded, image unchanged."""
    cfg = Config()
    if not os.path.exists(cfg.gcc2_cc1plus):
        return "skipped (GCC2 backend not installed)"
    # the SDK's Cygwin build imports cygwin1.dll (a stale copy of the DLL next to a native
    # cc1plus.exe is harmless, so look at the binary itself)
    with open(cfg.gcc2_cc1plus, "rb") as f:
        cygwin = b"cygwin1.dll" in f.read()
    if cygwin:
        raise AssertionError("GCC2 backend is the SDK's Cygwin cc1plus (no DWARF support); "
                             "the native build (gcc2/build-cc1plus.sh) failed or did not run")
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "dbg.cpp")
        code = r'''
#include <e32base.h>
class CCounter : public CBase {
public:
  TInt Step(TInt aBy)
    {
    iValue += aBy;
    return iValue;
    }
  TInt iValue;
};
GLDEF_C TInt E32Main()
  {
  CCounter* c = new CCounter;
  TInt r = c->Step(3);
  delete c;
  return r;
  }
'''
        open(src, "w").write(code)
        step_line = code.splitlines().index("    iValue += aBy;") + 1
        obj = os.path.join(td, "dbg.o")
        run([tool("ngage-g++2"), "-g", "-c", src, "-o", obj])
        sec = run([cfg.tool("llvm-readelf"), "-S", "-W", obj])
        for name in (".debug_info", ".debug_line", ".debug_abbrev"):
            m = re.search(r"\s%s\s+PROGBITS\s+\S+\s+\S+\s+\S+\s+\S+\s*(\S*)\s" % re.escape(name), sec)
            assert m, "%s missing" % name
            assert "A" not in m.group(1), "%s must not be allocated" % name
        dd = cfg.tool("llvm-dwarfdump")
        if not os.path.exists(dd) and not shutil.which(dd):
            return "partially skipped (no llvm-dwarfdump)"
        out = run([dd, "--verify", obj])
        assert "No errors." in out, out[-2000:]
        lines = run([dd, "--debug-line", obj])
        assert re.search(r"^0x[0-9a-f]+\s+%d\s+0\s+\d+\s" % step_line, lines, re.M), \
            "no line-table row for 'iValue += aBy' (line %d)" % step_line
        info = run([dd, "--debug-info", obj])
        assert '"CCounter"' in info and '"Step"' in info and '"aBy"' in info
        # -g must not change the E32 image apart from its header time stamp
        exe_g, exe = os.path.join(td, "g.exe"), os.path.join(td, "n.exe")
        run([tool("ngage-g++2"), "-g", "-O2", src, "-o", exe_g])
        run([tool("ngage-g++2"), "-O2", src, "-o", exe])
        assert os.path.getsize(exe_g) == os.path.getsize(exe), "debug info leaked into the E32 image"


@test
def export_all_means_export_c():
    """build_dll without a .def (--export-all) exports the EXPORT_C functions only, NewApplication
    first, like the previous toolchain's dlltool --output-def (apparc calls ordinal 1 of an .app)."""
    cfg = Config()
    src_text = r'''
#include <e32base.h>
class CApaApplication;
int helper_a(int x) { return x + 1; }
int zz_helper(int x) { return x * 3; }
EXPORT_C CApaApplication* NewApplication() { return (CApaApplication*)helper_a(0); }
EXPORT_C TInt ZExported(TInt a) { return zz_helper(a); }
GLDEF_C TInt E32Dll(TDllReason) { return KErrNone; }
'''
    compilers = [("ngage-c++", "clang")]
    if os.path.exists(cfg.gcc2_cc1plus):
        compilers.append(("ngage-g++2", "gcc2"))
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "app.cpp")
        open(src, "w").write(src_text)
        for drv, tag in compilers:
            obj = os.path.join(td, tag + ".o")
            lib = os.path.join(td, tag + ".a")
            out = os.path.join(td, tag + ".app")
            run([tool(drv), "-O2", "-c", src, "-o", obj])
            run([cfg.tool("llvm-ar"), "rcs", lib, obj])
            run([tool("ngage-cc"), "--dll", "--export-all", "--uid1=0x1000007a", "--uid2=0x100039ce",
                 "--uid3=0x10005999", "--whole-archive", lib, "--no-whole-archive", "-o", out])
            assert e32image.parse(open(out, "rb").read())["header"]["export_count"] == 2, tag
            exp = run([cfg.tool("llvm-objdump"), "-s", "-j", ".ngage_exports", out + ".elf"])
            nm = run([cfg.tool("llvm-nm"), out + ".elf"])
            addr = [ln.split()[0] for ln in nm.splitlines() if "NewApplication" in ln][0]
            word = exp.strip().splitlines()[-1].split()[1]
            assert int.from_bytes(bytes.fromhex(word), "little") == int(addr, 16), (tag, exp, addr)


@test
def sdk_libs_with_large_symbol_tables():
    """SDK libraries passed by path (${EPOC_LIB}/avkon.lib) are recognised as PE, whatever their size."""
    cfg = Config()
    from ngage import driver
    for n in ("euser", "avkon"):
        p = os.path.join(cfg.sdk_lib, n + ".lib")
        if os.path.exists(p):
            assert not driver._is_elf_archive(p), p
    assert driver._is_elf_archive(os.path.join(cfg.implib_dir, "avkon.a"))


@test
def static_library_nrenderer():
    """SDK static library compiled by GCC2 (NRenderer.lib), used from GCC2 and from clang C++."""
    cfg = Config()
    if not os.path.exists(os.path.join(cfg.lib_dir, "coff2elf", "nrenderer.a")):
        return "skipped (NRenderer not converted)"
    src_text = r'''
#include <e32base.h>
#include <NRenderer.h>
#ifdef __NGAGE_MODERN__
#include <ngage/symbian.h>
#define DEL(p) ngage::Delete(p)
#else
#define DEL(p) delete p
#endif
static TInt Draw() { CNRenderer* r = CNRenderer::NewL(); r->BeginScene(); r->Clear(0x1234, 0);
  TInt w = r->Size().iWidth; DEL(r); return w; }
GLDEF_C TInt E32Main() { CTrapCleanup* c = CTrapCleanup::New(); TInt w = 0; TRAPD(e, w = Draw()); DEL(c);
  return e ? e : w; }
'''
    compilers = [("ngage-c++", "clang")]
    if os.path.exists(cfg.gcc2_cc1plus):
        compilers.append(("ngage-g++2", "gcc2"))
    imports = {}
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "nr.cpp")
        open(src, "w").write(src_text)
        for drv, tag in compilers:
            out = os.path.join(td, "nr_%s.exe" % tag)
            run([tool(drv), "-O2", src, "-lNRenderer", "-lfbscli", "-lbitgdi", "-lws32", "-o", out])
            buf = open(out, "rb").read()
            assert e32image.verify(buf) == [], tag
            imports[tag] = e32image.parse(buf)["imports"]
            dis = disasm(out + ".elf", "NewL__10CNRenderer")
            assert dis, "%s: NRenderer code not linked" % tag
    if len(imports) == 2:
        assert imports["clang"] == imports["gcc2"], imports


@test
def fixed_point_mode_avoids_softfloat():
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "f.c")
        open(src, "w").write('#include <ngage/real.h>\nngage_real v[16];\n'
                             'void step(ngage_real dt) { int i; for (i = 0; i < 16; ++i) '
                             'v[i] += ngage_real_mul(v[i], dt) + NGAGE_REAL(0.5); }\n'
                             'int main(int c, char **a) { step(NGAGE_REAL(0.25)); return ngage_real_to_int(v[1]); }\n')
        for flag, expect_calls in (("-ffixed-point", False), ("-fno-fixed-point", True)):
            out = os.path.join(td, "f%s.exe" % flag)
            run([tool("ngage-cc"), "-O2", flag, src, "-o", out])
            body = disasm(out + ".elf", "step")
            has = bool(re.search(r"bl\s.*<__(add|mul)sf3", body))
            assert has == expect_calls, (flag, body)


def _cmake_build(src, build, extra=()):
    env = dict(os.environ, NGAGESDK=ROOT.replace(os.sep, "/"))
    run(["cmake", "-G", "Ninja", "-S", src, "-B", build,
         "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(ROOT, "cmake", "ngage-toolchain.cmake")] + list(extra), env=env)
    run(["cmake", "--build", build], env=env)


@test
def cmake_compat_helpers():
    """The previous toolchain's CMake helpers keep working (build_resource, build_dll, build_sis, ...)."""
    if not (shutil.which("cmake") and shutil.which("ninja")):
        return "skipped (cmake/ninja not found)"
    with tempfile.TemporaryDirectory() as td:
        _cmake_build(os.path.join(ROOT, "tests", "cmake-compat"), td)
        for f in ("compat.exe", "helloworld.rsc", "helloworld.rsg", "mylib.dll", "mylib.lib", "mylib_tmp.lib",
                  "mylib2.dll", "compat.sis"):
            assert os.path.exists(os.path.join(td, f)), f
        assert e32image.verify(open(os.path.join(td, "mylib.dll"), "rb").read()) == []
        assert e32image.parse(open(os.path.join(td, "mylib.dll"), "rb").read())["header"]["export_count"] == 2
        # .def aliases (external=internal): one function at two ordinals, importers see both names
        assert e32image.parse(open(os.path.join(td, "mylib2.dll"), "rb").read())["header"]["export_count"] == 3
        nm2 = run([Config().tool("llvm-nm"), os.path.join(td, "mylib2_tmp.lib")])
        assert " sum2" in nm2 and " sum3" in nm2, nm2
        # the DLL's own static library must survive (the import library is <file>_tmp.lib as before)
        nm = run([Config().tool("llvm-nm"), os.path.join(td, "mylib.lib")])
        assert "mylib_add" in nm and "__ngimp" not in nm, nm
        run(["cmake", "--build", td])   # a rebuild relinks from the same static library


@test
def example_projects():
    """Every project in projects/ builds unchanged through the CMake toolchain file."""
    if not (shutil.which("cmake") and shutil.which("ninja")):
        return "skipped (cmake/ninja not found)"
    cfg = Config()
    built, skipped = [], []
    for p in sorted(os.listdir(os.path.join(ROOT, "projects"))):
        src = os.path.join(ROOT, "projects", p)
        # skip editor folders and separate repositories checked out inside projects/
        if p.startswith(".") or not os.path.isfile(os.path.join(src, "CMakeLists.txt")) or \
                os.path.exists(os.path.join(src, ".git")):
            continue
        text = open(os.path.join(src, "CMakeLists.txt")).read()
        if "SDL3" in text and not cfg.extras:
            skipped.append(p)
            continue
        # every example opens in Visual Studio / VS Code through its CMakePresets.json
        assert os.path.isfile(os.path.join(src, "CMakePresets.json")), p
        # ... and has a Visual Studio launch entry that runs it on the phone through ngage-link
        vs = json.load(open(os.path.join(src, "launch.vs.json")))["configurations"]
        launch = [c for c in vs if c["type"] == "default"][0]
        assert launch["project"] == "ngage-link.exe" and launch["args"][:2] == ["run", "--build"], p
        target = launch["args"][2].split("\\")[-1]
        # ... and the same for VS Code: a launch configuration and run/deploy tasks
        vsc = json.load(open(os.path.join(src, ".vscode", "launch.json")))["configurations"]
        code = [c for c in vsc if "args" in c][0]
        assert code["args"][1].endswith("/" + target), (p, code)
        tasks = [t["label"] for t in json.load(open(os.path.join(src, ".vscode", "tasks.json")))["tasks"]]
        assert code["preLaunchTask"] in tasks, (p, tasks)
        # programs (.exe) are debugged with F5 too: gdb on the ELF, ngage-link debug as the gdb server
        if target.endswith(".exe"):
            dbgs = [c for c in vs + vsc if c["type"] == "cppdbg" and "Bluetooth" in c["name"] and
                    c.get("debugServerArgs", "").startswith("debug ")]
            assert len(dbgs) == 2, p   # phone, Visual Studio and VS Code
            for dbg in dbgs:
                assert dbg["program"].replace("\\", "/").endswith("/" + target + ".elf"), (p, dbg)
                assert dbg["debugServerArgs"].replace("\\", "/").endswith("/" + target), (p, dbg)
                assert dbg["miDebuggerServerAddress"] == "localhost:2345", (p, dbg)
                assert "ngage-gdb" in dbg["miDebuggerPath"], (p, dbg)
                # deploying over Bluetooth takes longer than the IDEs' 10 s default
                assert dbg["serverLaunchTimeout"] >= 120000, (p, dbg)
        with tempfile.TemporaryDirectory() as td:
            env = dict(os.environ, NGAGESDK=ROOT.replace(os.sep, "/"))
            run(["cmake", "-S", src, "--preset", "ngage-release", "-B", td, "-DBUILD_CI_WORKFLOW=ON"], env=env)
            run(["cmake", "--build", td], env=env)
            outs = [f for f in os.listdir(td) if f.endswith((".exe", ".app"))]
            assert outs, p
            assert target in outs, (p, target, outs)
            for f in outs:
                assert e32image.verify(open(os.path.join(td, f), "rb").read()) == [], (p, f)
            if p == "celeste":
                for name in ("frame.bmp", "gfx.bmp", "font.bmp", "snd0.wav"):
                    assert os.path.isfile(os.path.join(td, "emulator-card", "system", "programs", "data", name)), name
            if p == "gles":
                for name in ("libEGL.dll", "libGLES_CM_NoE.dll"):
                    with open(os.path.join(src, "rasteroid", name), "rb") as original, \
                         open(os.path.join(td, "emulator-card", "system", "libs", name), "rb") as staged:
                        assert original.read() == staged.read(), name
        built.append(p)
    return "built %s%s" % (", ".join(built), "; skipped (no SDL3): " + ", ".join(skipped) if skipped else "")


@test
def windows_llvm_update():
    """Upgrade only an older managed LLVM and preserve it if installation fails."""
    import io
    import tarfile
    from types import SimpleNamespace
    from unittest import mock
    from ngage import setup
    with tempfile.TemporaryDirectory() as root:
        dest = os.path.join(root, "llvm")
        bindir = os.path.join(dest, "bin")
        os.makedirs(bindir)
        with open(os.path.join(bindir, "clang.exe"), "wb") as f:
            f.write(b"old")
        cfg = SimpleNamespace(llvm_bin=bindir)
        with mock.patch.object(setup, "ROOT", root), mock.patch.dict(os.environ, {"NGAGE_LLVM_BIN": ""}), \
             mock.patch.object(setup.subprocess, "check_output", return_value="clang version 18.1.8") as version:
            assert setup.managed_windows_llvm_outdated(cfg, {}, False)
            assert not setup.managed_windows_llvm_outdated(cfg, {}, True)
            assert not setup.managed_windows_llvm_outdated(cfg, {"llvm_bin": bindir}, False)
            with mock.patch.dict(os.environ, {"NGAGE_LLVM_BIN": bindir}):
                assert not setup.managed_windows_llvm_outdated(cfg, {}, False)
            version.return_value = "clang version 24.0.0"
            assert not setup.managed_windows_llvm_outdated(cfg, {}, False)

        def download(url, archive):
            with tarfile.open(archive, "w:xz") as tf:
                for name in setup.WINDOWS_LLVM_KEEP:
                    info = tarfile.TarInfo("llvm/bin/" + name + ".exe")
                    info.size = 3
                    tf.addfile(info, io.BytesIO(b"new"))
                info = tarfile.TarInfo("llvm/lib/clang/23/include/stddef.h")
                info.size = 3
                tf.addfile(info, io.BytesIO(b"new"))

        with mock.patch.object(setup, "download", side_effect=download), \
             mock.patch.object(setup.subprocess, "check_output", return_value="clang version 23.1.7"):
            real_rename = os.rename
            def fail_install(src, dst):
                if dst == dest and os.path.basename(os.path.dirname(src)).startswith("ngage-llvm-"):
                    raise OSError("install failed")
                real_rename(src, dst)
            with mock.patch.object(setup.os, "rename", side_effect=fail_install):
                try:
                    setup.fetch_llvm_windows(dest)
                except OSError:
                    pass
                else:
                    raise AssertionError("failed install should raise")
            with open(os.path.join(bindir, "clang.exe"), "rb") as f:
                assert f.read() == b"old"
            setup.fetch_llvm_windows(dest)
            with open(os.path.join(bindir, "clang.exe"), "rb") as f:
                assert f.read() == b"new"
            backups = [p for p in os.listdir(root) if p.startswith("llvm-backup-") and
                       os.path.isfile(os.path.join(root, p, "llvm", "bin", "clang.exe"))]
            assert len(backups) == 1, backups


@test
def windows_host_compiler_fallback():
    from unittest import mock
    from ngage import setup
    cfg = mock.Mock()
    cfg.tool.return_value = "configured-clang"
    with mock.patch.object(setup, "_emulator_build_env", side_effect=OSError("missing C++ tools")), \
         mock.patch.object(setup.shutil, "which", side_effect=lambda name: "host-" + name), \
         mock.patch.object(setup.subprocess, "check_output", return_value="x86_64-w64-mingw32") as target, \
         mock.patch.dict(os.environ, {"CC": "custom-cc"}):
        compilers, errors = setup._windows_host_compilers(cfg)
        assert [c[0] for c in compilers] == ["configured-clang", "custom-cc", "host-clang", "host-gcc"]
        assert "missing C++ tools" in errors[0]
        target.return_value = "arm-epoc-pe"
        compilers, errors = setup._windows_host_compilers(cfg)
        assert [c[0] for c in compilers] == ["configured-clang", "custom-cc", "host-clang"]
        assert "arm-epoc-pe" in errors[-1]


@test
def windows_host_tools_setup():
    """A fresh setup builds host tools without a linker or development environment on PATH."""
    if os.name != "nt":
        return "skipped (Windows only)"
    from unittest import mock
    from ngage import setup
    cfg = Config()
    if not os.path.isfile(cfg.tool("clang")):
        return "skipped (configured clang not found)"
    try:
        setup._emulator_build_env()
    except (OSError, subprocess.SubprocessError):
        return "skipped (Visual Studio C++ Build Tools not found)"
    with tempfile.TemporaryDirectory() as root:
        os.makedirs(os.path.join(root, "bin"))
        for directory, names in (("launcher", ("ngage-launch.c",)),
                                 ("ngage-link", ("ngage-link.c", "bt_common.c", "bt_windows.c", "bt.h"))):
            dst = os.path.join(root, "tools", directory)
            os.makedirs(dst)
            for name in names:
                shutil.copy2(os.path.join(ROOT, "tools", directory, name), os.path.join(dst, name))
        script = os.path.join(root, "python", "ngage")
        os.makedirs(script)
        with open(os.path.join(script, "launch.py"), "w") as f:
            f.write("import sys\nprint(' '.join(sys.argv[1:]))\n")
        path = os.pathsep.join((os.path.dirname(sys.executable), os.path.join(os.environ["SystemRoot"], "System32")))
        with mock.patch.object(setup, "ROOT", root), \
             mock.patch.dict(os.environ, {"PATH": path, "VSCMD_VER": "", "CC": ""}):
            setup.build_windows_launchers(cfg)
            assert "ngage-setup --probe" in run([os.path.join(root, "bin", "ngage-setup.exe"), "--probe"])
            assert setup.build_ngage_link(cfg)
            assert "ngage-link" in run([os.path.join(root, "bin", "ngage-link.exe"), "--version"])
            assert os.path.isfile(os.path.join(root, "bin", "ngage-gdb.exe"))


@test
def emulator_setup_update():
    """Refresh managed emulator sources without overwriting local changes."""
    import io
    from unittest import mock
    from ngage import setup
    with tempfile.TemporaryDirectory() as root:
        source = os.path.join(root, "build", "ngage-emu-checkout")
        os.makedirs(os.path.join(source, ".git"))
        with open(os.path.join(source, "CMakeLists.txt"), "w") as f:
            f.write("project(ngage-emu)\n")
        with mock.patch.object(setup, "ROOT", root), \
             mock.patch.object(setup.shutil, "which", side_effect=lambda name, **kw: name), \
             mock.patch.object(setup, "_emulator_build_env", return_value={"PATH": ""}), \
             mock.patch.object(setup.os.path, "exists", side_effect=lambda path: path == source or
                               path.endswith("clang-cl.exe")), \
             mock.patch.object(setup.subprocess, "check_output", return_value=b"") as check, \
             mock.patch.object(setup.subprocess, "run") as probe, \
             mock.patch.object(setup.shutil, "copy2") as copy, \
             mock.patch.object(setup, "sh") as sh:
            probe.return_value.stdout = b"--app --gdb-wait --gdb-app"
            assert setup.build_ngage_emu()
            assert any(call.args[0][-2:] == ["pull", "--ff-only"] for call in sh.call_args_list)
            configure = next(call.args[0] for call in sh.call_args_list if "-G" in call.args[0])
            assert any(arg.lower().startswith("-dcmake_c_compiler=clang") for arg in configure)
            expected_cxx = "clang-cl" if os.name == "nt" else "clang++"
            assert any(arg.lower().startswith("-dcmake_cxx_compiler=" + expected_cxx) for arg in configure)
            hook = "-DCMAKE_PROJECT_SDL3_net_INCLUDE=" + os.path.join(root, "cmake", "ngage-emu-sdl3-net.cmake")
            assert (hook in configure) == sys.platform.startswith("linux")
            assert ("-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld" in configure) == sys.platform.startswith("linux")
            assert copy.call_count == 1
            copy.side_effect = PermissionError("locked")
            with mock.patch("sys.stderr", new_callable=io.StringIO) as errors:
                assert not setup.build_ngage_emu(source, offline=True)
                assert "close any running emulator" in errors.getvalue()
            copy.side_effect = None
            check.return_value = b" M src/frontend/main.c\n"
            sh.reset_mock()
            copy.reset_mock()
            assert not setup.build_ngage_emu()
            assert not sh.called and not copy.called
            check.reset_mock()
            sh.reset_mock()
            assert setup.build_ngage_emu(source, offline=True)
            assert not any("status" in call.args[0] for call in check.call_args_list)
            assert not any("pull" in call.args[0] for call in sh.call_args_list)
            assert "-DFETCHCONTENT_FULLY_DISCONNECTED=ON" in sh.call_args_list[0].args[0]


@test
def emulator_sdl_net_linux_features():
    """The SDL3_net hook exposes networking APIs without affecting its parent project."""
    if not sys.platform.startswith("linux") or not (shutil.which("cmake") and shutil.which("ninja")):
        return "skipped (Linux, cmake and ninja required)"
    with tempfile.TemporaryDirectory() as td:
        source = os.path.join(td, "source")
        child = os.path.join(source, "net")
        os.makedirs(child)
        with open(os.path.join(source, "CMakeLists.txt"), "w") as f:
            f.write("cmake_minimum_required(VERSION 3.19)\nproject(probe C)\n"
                    "set(CMAKE_C_STANDARD 99)\nset(CMAKE_C_EXTENSIONS OFF)\n"
                    "add_subdirectory(net)\nadd_library(parent OBJECT parent.c)\n")
        with open(os.path.join(source, "parent.c"), "w") as f:
            f.write("#ifdef _DEFAULT_SOURCE\n#error feature macro leaked\n#endif\nint parent;\n")
        with open(os.path.join(child, "CMakeLists.txt"), "w") as f:
            f.write("project(SDL3_net C)\nadd_library(net OBJECT net.c)\n")
        with open(os.path.join(child, "net.c"), "w") as f:
            f.write("#include <sys/types.h>\n#include <sys/socket.h>\n#include <netdb.h>\n"
                    "int probe(void) { struct addrinfo hints = {0}; struct addrinfo *res = 0; "
                    "int rc = getaddrinfo(\"localhost\", 0, &hints, &res); "
                    "if (res) freeaddrinfo(res); return rc == EAI_SYSTEM; }\n")
        build = os.path.join(td, "build")
        hook = os.path.join(ROOT, "cmake", "ngage-emu-sdl3-net.cmake")
        run(["cmake", "-G", "Ninja", "-S", source, "-B", build, "-DCMAKE_PROJECT_SDL3_net_INCLUDE=" + hook])
        run(["cmake", "--build", build])


@test
def emulator_launch_configs():
    """Examples launch the staged application through the SDK emulator."""
    targets = {"celeste": "celeste.exe", "fixed-console": "fixedconsole.exe", "gles": "gles.exe",
               "helloworld": "HelloWorld.app", "minimal": "minimal.exe", "template": "template.exe",
               "triangle": "triangle.exe"}
    for project, target in targets.items():
        src = os.path.join(ROOT, "projects", project)
        for file in ("launch.vs.json", os.path.join(".vscode", "launch.json")):
            configs = json.load(open(os.path.join(src, file)))["configurations"]
            runs = [c for c in configs if c["name"] == "Run %s on emulator" % target]
            assert len(runs) == 1, (project, file)
            assert "ngage-emu" in runs[0].get("program", runs[0].get("project", "")), (project, file)
            args = runs[0]["args"]
            assert args[0] == "run" and args[1] == "--app" and args[2].endswith(target), (project, file)
            assert "--recognizer" in args and args[args.index("--recognizer") + 1].endswith("ngagelink.mdl")
            if project in ("celeste", "gles"):
                assert args[-1].endswith("emulator-card"), (project, file)
            if target.endswith(".exe"):
                debugs = [c for c in configs if c["name"] == "Debug %s on emulator (whole phone)" % target]
                assert len(debugs) == 1, (project, file)
                dbg = debugs[0]
                assert dbg["miDebuggerServerAddress"] == "localhost:2345"
                assert "ngage-emu" in dbg["debugServerPath"]
                assert "--gdb-app" in dbg["debugServerArgs"] and "--app" in dbg["debugServerArgs"]
                assert dbg["serverStarted"] == "gdb: application ready"
                assert target in dbg["debugServerArgs"] and "--recognizer" in dbg["debugServerArgs"]
                if project in ("celeste", "gles"):
                    assert "emulator-card" in dbg["debugServerArgs"]
                assert dbg["launchCompleteCommand"] == "exec-continue"


@test
def ngage_link_agent():
    """The phone agent builds: a server EXE, a recognizer (boot starter) exporting one function, a SIS."""
    d = os.path.join(ROOT, "lib", "ngagelink")
    if not os.path.exists(os.path.join(d, "ngagelink.sis")):
        if not (shutil.which("cmake") and shutil.which("ninja")):
            return "skipped (cmake/ninja not found)"
        raise AssertionError("lib/ngagelink/ngagelink.sis missing: run ngage-setup --ngage-link-only")
    srv = e32image.parse(open(os.path.join(d, "ngagelinksrv.exe"), "rb").read())
    rec = e32image.parse(open(os.path.join(d, "ngagelink.mdl"), "rb").read())
    for f in ("ngagelinksrv.exe", "ngagelink.mdl"):
        assert e32image.verify(open(os.path.join(d, f), "rb").read()) == [], f
    assert srv["header"]["uid3"] == 0x0E4E4C00, srv["header"]
    assert rec["header"]["uid2"] == 0x10003A19 and rec["header"]["export_count"] == 1, rec["header"]


@test
def ngage_link_fake_agent():
    """ngage-link deploys, skips unchanged files, starts programs and reports panics (fake agent over TCP)."""
    exe = os.path.join(BIN, "ngage-link" + EXE)
    if not os.path.exists(exe):
        return "skipped (bin/ngage-link not built)"
    sys.path.insert(0, os.path.join(ROOT, "tests"))
    import fake_ngage_agent
    with tempfile.TemporaryDirectory() as td:
        phone = os.path.join(td, "phone")
        port, _agent = fake_ngage_agent.start(phone, free_kb=2048)
        env = dict(os.environ, NGAGE_LINK_TRANSPORT="tcp:127.0.0.1:%d" % port)
        app = os.path.join(td, "hello.app")
        with open(app, "wb") as f:
            f.write(os.urandom(100000))
        with open(os.path.join(td, "hello.rsc"), "wb") as f:
            f.write(b"rsc")
        out = run([exe, "run", app], env=env)
        assert "copied     E:\\system\\apps\\hello\\hello.app" in out and "hello.rsc" in out, out
        assert "exited (Kill 0)" in out, out
        assert open(os.path.join(phone, "E", "system", "apps", "hello", "hello.app"), "rb").read() == \
            open(app, "rb").read()
        out = run([exe, "deploy", app], env=env)
        assert "unchanged  E:\\system\\apps\\hello\\hello.app" in out, out
        # a panic is reported with category and reason, and the exit code says so
        crash = os.path.join(td, "panic.exe")
        with open(crash, "wb") as f:
            f.write(b"x" * 100)
        r = subprocess.run([exe, "run", crash], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert r.returncode == 3 and b"panicked: USER 42" in r.stdout, r.stdout
        # free space is checked before anything is written
        big = os.path.join(td, "big.exe")
        with open(big, "wb") as f:
            f.write(b"\0" * (3 * 1024 * 1024))
        r = subprocess.run([exe, "deploy", big], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert r.returncode == 1 and b"not enough space on E:" in r.stdout, r.stdout
        sis = os.path.join(td, "game.sis")
        with open(sis, "wb") as f:
            f.write(b"sis")
        run([exe, "install", sis], env=env)
        assert "E:\\ngage-link\\game.sis" in open(os.path.join(phone, "installed.txt")).read()
        out = run([exe, "ls", "E:/system/apps/hello"], env=env)
        assert "hello.app" in out and "100000" in out, out


def _rsp(sock, cmd, buf=bytearray()):
    """Send one gdb remote packet and return the reply (acks are skipped)."""
    sock.sendall(b"$%s#%02x" % (cmd, sum(cmd) & 0xFF))
    while True:
        while b"#" not in buf or len(buf) < buf.index(b"#") + 3:
            d = sock.recv(4096)
            assert d, "ngage-link closed the gdb connection"
            buf += d
        start = buf.find(b"$")
        if start < 0 or start > buf.index(b"#"):
            del buf[:buf.index(b"#") + 3]
            continue
        end = buf.index(b"#", start)
        pkt = bytes(buf[start + 1:end])
        del buf[:end + 3]
        if not pkt.startswith(b"O") or pkt == b"OK":
            return pkt


@test
def ngage_link_debug():
    """ngage-link debug serves gdb: offsets, a breakpoint, stop at it, registers, memory, kill (fake agent)."""
    exe = os.path.join(BIN, "ngage-link" + EXE)
    if not os.path.exists(exe):
        return "skipped (bin/ngage-link not built)"
    sys.path.insert(0, os.path.join(ROOT, "tests"))
    import fake_ngage_agent
    import socket
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "t.c")
        open(src, "w").write("int counter = 5;\n"
                             "int __attribute__((noinline)) work(int x) { return x * 3 + counter; }\n"
                             "int main(void) { return work(counter); }\n")
        prog = os.path.join(td, "t.exe")
        run([tool("ngage-cc"), "-g", "-O0", src, "-o", prog])
        syms = dict((l.split()[2], int(l.split()[0], 16)) for l in
                    run([Config().tool("llvm-nm"), prog + ".elf"]).splitlines() if len(l.split()) == 3)
        port, _agent = fake_ngage_agent.start(os.path.join(td, "phone"))
        with socket.socket() as probe:     # a free port for the gdb server
            probe.bind(("127.0.0.1", 0))
            gport = probe.getsockname()[1]
        env = dict(os.environ, NGAGE_LINK_TRANSPORT="tcp:127.0.0.1:%d" % port)
        srv = subprocess.Popen([exe, "debug", prog, "--port", str(gport)], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            out = b""
            while b"listening on port" not in out:
                line = srv.stdout.readline()
                assert line, out
                out += line
            sock = socket.create_connection(("127.0.0.1", gport), timeout=20)
            assert b"qXfer:features:read+" in _rsp(sock, b"qSupported:multiprocess+")
            assert _rsp(sock, b"?").startswith(b"T05")
            off = dict(kv.split(b"=") for kv in _rsp(sock, b"qOffsets").split(b";"))
            text = int(off[b"Text"], 16)
            work = (syms["work"] + text) & 0xFFFFFFFF
            assert _rsp(sock, b"Z0,%x,4" % work) == b"OK"
            assert b"vCont;c" in _rsp(sock, b"vCont?")
            stop = _rsp(sock, b"vCont;c")
            assert stop.startswith(b"T05"), stop
            regs = _rsp(sock, b"g")
            pc = struct.unpack("<I", bytes.fromhex(regs[15 * 8:16 * 8].decode()))[0]
            assert pc == work, (hex(pc), hex(work))
            # the global is read through its relocated address
            cnt = (syms["counter"] + int(off[b"Data"], 16)) & 0xFFFFFFFF
            assert _rsp(sock, b"m%x,4" % cnt) == b"05000000"
            assert _rsp(sock, b"z0,%x,4" % work) == b"OK"
            sock.sendall(b"$vKill;1#%02x" % (sum(b"vKill;1") & 0xFF))
            sock.close()
            rc = srv.wait(timeout=20)
            assert rc == 0, (rc, srv.stdout.read())
        finally:
            if srv.poll() is None:
                srv.kill()


def main():
    pat = sys.argv[sys.argv.index("-k") + 1] if "-k" in sys.argv else None
    failed = 0
    for fn in RESULTS:
        if pat and pat not in fn.__name__:
            continue
        try:
            note = fn()
            print("PASS  %s%s" % (fn.__name__, "  [%s]" % note if note else ""))
        except Exception as e:  # noqa: BLE001
            failed += 1
            print("FAIL  %s: %s" % (fn.__name__, str(e)[:2000]))
    print("%d failed" % failed if failed else "all tests passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
