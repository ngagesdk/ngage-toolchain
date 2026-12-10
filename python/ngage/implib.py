"""ngage-implib: convert Symbian (arm-epoc-pe, dlltool) import libraries into
ELF import libraries for lld.

For every exported ordinal we emit:

* an IAT slot in section ``.ngage_iat.<DLL>.<ordinal>`` holding the ordinal,
  tagged with the global symbol ``__ngimp$<DLL>$<ordinal>`` so that
  ``ngage-elf2e32`` can build the E32 import section;
* an interworking jump stub under the original GCC2 name (for code built by
  the GCC2 compiler) and under the Itanium name(s) clang generates for the
  same declaration (C1/C2 for constructors, D0/D1/D2 for destructors);
* where the signature passes doubles (by value or by pointer/reference), an
  FPA word-order conversion thunk for the Itanium alias, because Symbian's
  GCC2 ABI stores doubles high-word-first while clang uses IEEE order.

Every stub/slot lives in its own section so ``--gc-sections`` keeps only
what a program uses.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

from .coff import read_import_library
from .gcc2mangle import demangle, DemangleError
from .itanium import itanium_names

# Compiler support routines (libgcc names).  EUSER exports GCC2's versions,
# whose double helpers use FPA word order.  They must never satisfy
# references from clang code, so they are only reachable as __ngage_sdk<name>.
HELPER_RE = re.compile(r"^__(?:fix|float|extend|trunc|add|sub|mul|div|mod|neg|cmp|ucmp|eq|ne|gt|ge|lt|le|unord|"
                       r"ashl|ashr|lshr|ffs|clz|ctz|popcount|bswap|udiv|umod|udivmod|divmod|pow)(?:[sdtx]f|[sdt]i|di)[a-z0-9]*$")

DTOR_FLAGS = {"D0": 3, "D1": 2, "D2": 0}  # GCC2 __in_chrg: bit0 = delete, bit1 = complete object


def _q(sym):
    return '"%s"' % sym


# ---------------------------------------------------------------------------
# Signature information from SDK headers (static-ness, return type, C protos)

def header_signatures(include_dirs, headers, clang="clang++", extra_flags=()):
    """Return {mangled_or_c_name: {'static': bool, 'ret': str, 'params': [str]}}."""
    src = "".join('#include <%s>\n' % h for h in headers)
    cmd = [clang, "--target=arm-none-eabi", "-x", "c++", "-std=gnu++11", "-fsyntax-only", "-ffreestanding",
           "-nostdinc", "-fshort-wchar", "-fms-extensions", "-fms-compatibility", "-fdelayed-template-parsing",
           "-ferror-limit=0", "-w", "-D__NGAGE_MODERN__", "-D__SYMBIAN32__", "-D__GCC32__", "-D__EPOC32__",
           "-D__MARM__", "-D__MARM_ARMI__", "-D_UNICODE", "-DNDEBUG"] + list(extra_flags)
    for d in include_dirs:
        cmd += ["-I", d]
    cmd += ["-Xclang", "-ast-dump=json", "-"]
    p = subprocess.run(cmd, input=src.encode(), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if not p.stdout:
        return {}
    ast = json.loads(p.stdout)
    out = {}

    def walk(n, in_c=False):
        k = n.get("kind", "")
        if k == "LinkageSpecDecl":
            in_c = n.get("language") == "C"
        if k in ("FunctionDecl", "CXXMethodDecl") and "mangledName" in n:
            qt = n.get("type", {}).get("qualType", "")
            ret = qt.split("(", 1)[0].strip()
            params = [c.get("type", {}).get("qualType", "") for c in n.get("inner", ()) if c.get("kind") == "ParmVarDecl"]
            out[n["mangledName"]] = {"static": n.get("storageClass") == "static" or k == "FunctionDecl",
                                     "ret": ret, "params": params, "variadic": "..." in qt}
        for c in n.get("inner", ()):
            walk(c, in_c)

    walk(ast)
    return out


# ---------------------------------------------------------------------------
# FPA thunk planning

_DOUBLE_TYPES = {"double", "long double", "TReal", "TReal64", "const double", "const TReal", "const TReal64"}


def _classify_cstr(t):
    """Classify a clang type string: returns (slots, fpa) where fpa in
    (None, 'val', 'ptr')."""
    t = t.strip()
    base = re.sub(r"\bconst\b|\bvolatile\b", "", t).strip()
    if base in ("double", "long double", "TReal", "TReal64"):
        return 2, "val"
    if re.match(r"^(const\s+)?(double|long double|TReal|TReal64)\s*(const\s*)?[*&]$", t):
        return 1, "ptr"
    if base in ("long long", "unsigned long long", "TInt64", "TUint64"):
        return 2, None
    if t.endswith("*") or t.endswith("&"):
        return 1, None
    if base in ("int", "unsigned int", "char", "signed char", "unsigned char", "short", "unsigned short", "long",
                "unsigned long", "bool", "float", "TInt", "TUint", "TInt8", "TUint8", "TInt16", "TUint16", "TInt32",
                "TUint32", "TBool", "TText", "TText8", "TText16", "TReal32", "TChar", "wchar_t", "time_t", "size_t",
                "clock_t", "off_t", "ssize_t", "pid_t", "mode_t", "uid_t", "gid_t", "wint_t"):
        return 1, None
    return None, None  # unknown (class/enum by value)


def _classify_ast(t):
    k = t[0]
    if t in (("builtin", "double"), ("builtin", "long double"), ("const", ("builtin", "double"))):
        return 2, "val"
    if k in ("ptr", "ref"):
        sub = t[1]
        if sub[0] == "const":
            sub = sub[1]
        if sub in (("builtin", "double"), ("builtin", "long double")):
            return 1, "ptr"
        return 1, None
    if k == "builtin":
        if t[1] in ("long long", "unsigned long long"):
            return 2, None
        return 1, None
    if k == "const":
        return _classify_ast(t[1])
    if k == "name" and len(t[1]) == 1 and t[1][0][0] in ("TInt64",):
        return 2, None
    if k == "name" and len(t[1]) == 1 and t[1][0][0] in ("TChar", "TUid", "TTimeIntervalMicroSeconds32"):
        return 1, None
    return None, None


def plan_fpa(params, has_this, ret_double, from_header=False):
    """Return a thunk plan or None when no conversion is needed.
    Raises ValueError when conversion is needed but cannot be done safely."""
    slot = 1 if has_this else 0
    vals, ptrs = [], []
    classify = _classify_cstr if from_header else _classify_ast
    last_fpa_end = 0
    slots_known = True
    for p in params:
        n, kind = classify(p)
        if n is None:
            slots_known = False
            # everything after an unknown-size argument is unaddressable
            break
        if kind == "val":
            vals.append(slot)
            last_fpa_end = slot + 2
        elif kind == "ptr":
            ptrs.append(slot)
            last_fpa_end = slot + 1
        slot += n
    rest_fpa = False
    if not slots_known:
        # if any remaining parameter is FPA-relevant we cannot place it
        idx = params.index(p)
        for q in params[idx:]:
            if classify(q)[1] is not None or (not from_header and _has_double(q)):
                rest_fpa = True
        if rest_fpa:
            raise ValueError("double argument after an argument of unknown size")
    if not vals and not ptrs and not ret_double:
        return None
    needs_post = bool(ptrs) or ret_double
    if needs_post:
        if not slots_known or slot > 4:
            raise ValueError("pointer-to-double or double return with stack arguments")
        if len(ptrs) > 4:
            raise ValueError("too many double pointers")
    return {"vals": vals, "ptrs": ptrs, "ret": ret_double, "post": needs_post}


def _has_double(t):
    if t in (("builtin", "double"), ("builtin", "long double")):
        return True
    if t[0] in ("const", "ptr", "ref", "volatile"):
        return _has_double(t[1])
    return False


def _swap_val_asm(k):
    """Swap the two words of the double occupying argument slots k, k+1."""
    if k + 1 <= 3:
        return ["\tmov\tip, r%d" % k, "\tmov\tr%d, r%d" % (k, k + 1), "\tmov\tr%d, ip" % (k + 1)]
    if k == 3:
        return ["\tldr\tip, [sp]", "\tstr\tr3, [sp]", "\tmov\tr3, ip"]
    o = (k - 4) * 4
    return ["\tstr\tr0, [sp, #-4]!", "\tldr\tr0, [sp, #%d]" % (o + 4), "\tldr\tip, [sp, #%d]" % (o + 8),
            "\tstr\tip, [sp, #%d]" % (o + 4), "\tstr\tr0, [sp, #%d]" % (o + 8), "\tldr\tr0, [sp], #4"]


def fpa_thunk_asm(name, slot_sym, plan, direct=False):
    """Conversion thunk.  slot_sym is an IAT slot (indirect call), or with
    direct=True the GCC2 function itself (static libraries)."""
    deref = [] if direct else ["\tldr\tip, [ip]"]
    a = ["\t.p2align 2", "\t.weak\t%s" % _q(name), "\t.type\t%s,%%function" % _q(name), "%s:" % _q(name)]
    if not plan["post"]:
        for k in plan["vals"]:
            a += _swap_val_asm(k)
        a += ["\tldr\tip, 1f"] + deref + ["\tbx\tip", "1:\t.long\t%s" % _q(slot_sym)]
        return a
    ptrs = plan["ptrs"]
    a += ["\tstmfd\tsp!, {r4, r5, r6, r7, lr}"]
    saved = []
    for i, k in enumerate(ptrs):
        a.append("\tmov\tr%d, r%d" % (4 + i, k))
        saved.append(4 + i)

    def swap_mem(regs):
        out = []
        for i, r in enumerate(regs):
            lbl = "%s_s%d" % (len(out), i)
            out += ["\tcmp\tr%d, #0" % r, "\tbeq\t9%df" % i]
            for j in range(i):
                out += ["\tcmp\tr%d, r%d" % (r, regs[j]), "\tbeq\t9%df" % i]
            # swap the words using r0..r3 is not allowed (args live there): use ip and lr
            out += ["\tldr\tip, [r%d]" % r, "\tldr\tlr, [r%d, #4]" % r, "\tstr\tlr, [r%d]" % r,
                    "\tstr\tip, [r%d, #4]" % r, "9%d:" % i]
        return out

    a += swap_mem(saved)
    for k in plan["vals"]:
        a += _swap_val_asm(k)
    a += ["\tldr\tip, 8f"] + deref + ["\tmov\tlr, pc", "\tbx\tip"]
    a += swap_mem(saved)
    if plan["ret"]:
        a += ["\tmov\tip, r0", "\tmov\tr0, r1", "\tmov\tr1, ip"]
    a += ["\tldmfd\tsp!, {r4, r5, r6, r7, lr}", "\tbx\tlr", "8:\t.long\t%s" % _q(slot_sym)]
    return a


# ---------------------------------------------------------------------------

def generate_asm(dll, imports, names_info, sigs, report, fpa_c=None):
    """Return assembly source defining all stubs for one DLL."""
    out = ["\t.syntax unified", "\t.cpu arm7tdmi", "\t.eabi_attribute 6, 2", "\t.arm"]
    for (sym, ordinal, is_code) in imports:
        if not is_code:
            report.append("data import skipped: %s" % sym)
            continue
        slot = "__ngimp$%s$%d" % (dll, ordinal)
        info = names_info.get(sym) or {}
        r = info.get("demangled")
        itn = list(info.get("itanium") or [])
        out += ['\t.section .ngage_iat.%s.%05d,"a",%%progbits' % (re.sub(r"[^A-Za-z0-9_]", "_", dll), ordinal), "\t.p2align 2",
                "\t.globl\t%s" % _q(slot), "%s:" % _q(slot), "\t.weak\t%s" % _q("__imp_" + sym),
                "%s:" % _q("__imp_" + sym), "\t.long\t%d" % ordinal]
        out += ['\t.section .text.ngimp.%s.%d,"ax",%%progbits' % (re.sub(r"[^A-Za-z0-9_]", "_", dll), ordinal),
                "\t.p2align 2"]
        # Itanium aliases that need special entry code
        plain_aliases = []
        fpa_plan = None
        ret_double = False
        has_this = False
        if r is not None and itn:
            hs = sigs.get(itn[0])
            if r["kind"] in ("ctor", "dtor"):
                has_this = True
            elif r["scope"] is not None:
                if hs is not None:
                    has_this = not hs["static"]
                else:
                    has_this = r["scope"][1][0][0] not in ("Math", "User", "Mem", "UserSvr", "UserHal", "RDebug")
            if hs is not None:
                ret_double = re.sub(r"\bconst\b", "", hs["ret"]).strip() in ("double", "TReal", "TReal64", "long double")
            if r["kind"] == "conv" and r["type"] in (("builtin", "double"), ("builtin", "long double")):
                ret_double = True
            try:
                fpa_plan = plan_fpa(r["params"], has_this, ret_double)
            except ValueError as e:
                report.append("FPA conversion impossible for %s (%s): only the GCC2 name is exported" % (sym, e))
                itn = []
        elif r is None:
            hs = sigs.get(sym)  # extern "C" function
            if hs is not None:
                ret_double = re.sub(r"\bconst\b", "", hs["ret"]).strip() in ("double", "TReal", "long double")
                if hs.get("variadic") and any("double" in p for p in hs["params"]):
                    report.append("variadic double function %s: arguments not converted" % sym)
                try:
                    fpa_plan = plan_fpa(hs["params"], False, ret_double, from_header=True)
                except ValueError as e:
                    report.append("FPA conversion impossible for C function %s (%s)" % (sym, e))
        if r is not None and r["kind"] == "dtor" and itn:
            d1 = itn[0]
            for var in ("D0", "D2", "D1"):
                nm = d1.replace("D1E", var + "E", 1)
                out += ["\t.weak\t%s" % _q(nm), "\t.type\t%s,%%function" % _q(nm), "%s:" % _q(nm),
                        "\tmov\tr1, #%d" % DTOR_FLAGS[var], "\tb\t%s" % _q(sym)]
            itn = []
        if fpa_plan is not None and r is not None:
            # GCC2 name: plain stub; Itanium names: converting thunk
            for nm in itn:
                out += fpa_thunk_asm(nm, slot, fpa_plan)
            itn = []
            report.append("FPA thunk: %s" % sym)
        elif fpa_plan is not None and r is None:
            # C function: the plain name is what both compilers reference.  The
            # converting thunk takes the plain name; GCC2 code reaches the raw
            # import through __ngage_gcc2_<name>.
            out += fpa_thunk_asm(sym, slot, fpa_plan)
            out += ["\t.weak\t%s" % _q("__ngage_gcc2_" + sym), "\t.type\t%s,%%function" % _q("__ngage_gcc2_" + sym),
                    "%s:" % _q("__ngage_gcc2_" + sym), "\tldr\tip, 1f", "\tldr\tip, [ip]", "\tbx\tip",
                    "1:\t.long\t%s" % _q(slot)]
            report.append("FPA thunk (C): %s" % sym)
            if fpa_c is not None:
                fpa_c.append(sym)
            continue
        if r is None and HELPER_RE.match(sym):
            plain_aliases = ["__ngage_sdk" + sym]
            report.append("compiler helper %s exported as __ngage_sdk%s (runtime provides the IEEE version)" % (sym, sym))
        else:
            plain_aliases = [sym] + [n for n in itn if n != sym]
        for nm in plain_aliases:
            out += ["\t.weak\t%s" % _q(nm), "\t.type\t%s,%%function" % _q(nm), "%s:" % _q(nm)]
        out += ["\tldr\tip, 1f", "\tldr\tip, [ip]", "\tbx\tip", "1:\t.long\t%s" % _q(slot)]
    return "\n".join(out) + "\n"


def convert_library(lib_path, out_path, llvm_mc="llvm-mc", llvm_ar="llvm-ar", clang="clang++", sigs=None,
                    report=None):
    data = open(lib_path, "rb").read()
    dll, imports = read_import_library(data)
    if not dll:
        return None
    names_info, _errs = itanium_names([s for s, _o, _c in imports], clang=clang)
    rep = [] if report is None else report
    fpa_c = []
    asm = generate_asm(dll, imports, names_info, sigs or {}, rep, fpa_c)
    with tempfile.TemporaryDirectory() as td:
        s = os.path.join(td, "stubs.s")
        o = os.path.join(td, os.path.splitext(os.path.basename(out_path))[0] + "_imp.o")
        open(s, "w").write(asm)
        subprocess.check_call([llvm_mc, "-triple=armv4t-none-eabi", "-filetype=obj", s, "-o", o])
        if os.path.exists(out_path):
            os.remove(out_path)
        subprocess.check_call([llvm_ar, "rcs", out_path, o])
    return dll, len(imports), fpa_c


DEFAULT_SIG_HEADERS = ["e32std.h", "e32base.h", "e32math.h", "s32strm.h", "d32dbms.h", "eikfpne.h",
                       "aknquerydialog.h", "aknquerycontrol.h", "baclipb.h", "libc/math.h", "libc/stdlib.h",
                       "libc/time.h", "libc/stdio.h"]


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Convert Symbian dlltool import libraries to ELF import libraries")
    ap.add_argument("--sdk-lib", required=True, help="directory with arm-epoc-pe import libraries (armi/urel)")
    ap.add_argument("--sdk-include", action="append", default=[], help="SDK include directory (for signatures)")
    ap.add_argument("--out", required=True, help="output directory for ELF import libraries")
    ap.add_argument("--llvm-bin", default="", help="directory containing clang++, llvm-mc, llvm-ar")
    ap.add_argument("--vfsoverlay", default=None)
    ap.add_argument("libs", nargs="*", help="only convert these (basename, e.g. euser.lib)")
    a = ap.parse_args(argv)

    from .config import Config
    cfg = Config()
    if a.llvm_bin:
        cfg.llvm_bin = a.llvm_bin

    def tool(n):
        p = cfg.tool(n)  # llvm_bin, then PATH, then versioned names (llvm-mc-18, ...)
        if not os.path.isabs(p) and not shutil.which(p):
            sys.exit("ngage-implib: %s not found; install LLVM (clang, lld, llvm tools) or pass --llvm-bin DIR" % n)
        return p

    os.makedirs(a.out, exist_ok=True)
    extra = ["-ivfsoverlay", a.vfsoverlay] if a.vfsoverlay else []
    sigs = header_signatures(a.sdk_include, DEFAULT_SIG_HEADERS, clang=tool("clang++"), extra_flags=extra) \
        if a.sdk_include else {}
    names = a.libs or sorted(n for n in os.listdir(a.sdk_lib) if n.lower().endswith(".lib"))
    report = []
    index = {}
    for n in names:
        src = os.path.join(a.sdk_lib, n)
        dst = os.path.join(a.out, n[:-4].lower() + ".a")
        try:
            r = convert_library(src, dst, llvm_mc=tool("llvm-mc"), llvm_ar=tool("llvm-ar"), clang=tool("clang++"),
                                sigs=sigs, report=report)
        except subprocess.CalledProcessError as e:
            print("ngage-implib: failed on %s: %s" % (n, e), file=sys.stderr)
            continue
        if r:
            index[n] = {"dll": r[0], "imports": r[1], "elf": os.path.basename(dst), "fpa_c": r[2]}
    with open(os.path.join(a.out, "implib-report.txt"), "w") as f:
        f.write("\n".join(report) + "\n")
    with open(os.path.join(a.out, "index.json"), "w") as f:
        json.dump(index, f, indent=1)
    print("ngage-implib: converted %d libraries (%d stubs); report in %s" % (
        len(index), sum(v["imports"] for v in index.values()), os.path.join(a.out, "implib-report.txt")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
