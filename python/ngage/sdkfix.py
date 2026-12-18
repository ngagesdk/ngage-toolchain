"""ngage-sdkfix: make the Nokia N-Gage / Series 60 v1 SDK headers usable by a
modern clang on case-sensitive file systems, without modifying the SDK.

Produces, inside the toolchain's ``sdk-overlay`` directory:

* ``include/``   patched copies of the few headers that need changes
                 (all edits are guarded by ``__NGAGE_MODERN__`` so the GCC2
                 compiler still sees the original definitions);
* ``vfs.yaml``   a clang VFS overlay that maps every SDK header
                 case-insensitively and redirects patched headers.
"""
import json
import os
import sys

PATCHES = {
    # Objects created by SDK code carry GCC2 vtables; clang's `delete` would
    # dispatch through its own (Itanium) destructor slot.  Warn (in user code
    # only - SDK headers are system headers) and point at ngage::Delete(),
    # which detects the vtable flavour at run time.  The warning also fires
    # when clang code subclasses CBase (its deleting destructor uses this
    # operator), which is exactly the case that needs the GCC2 backend.
    "e32base.h": [
        ("\tIMPORT_C TAny* operator new(TUint aSize,TUint anExtraSize);\nprotected:\n\tIMPORT_C CBase();",
         "\tIMPORT_C TAny* operator new(TUint aSize,TUint anExtraSize);\n"
         "#if defined(__NGAGE_MODERN__) && !defined(NGAGE_NO_CBASE_WARNINGS)\n"
         "\t__attribute__((deprecated(\"SDK objects use the GCC2 C++ ABI: delete them with ngage::Delete() "
         "(ngage/symbian.h) or the cleanup stack; classes deriving from SDK classes must be compiled with "
         "--gcc2\")))\n"
         "\tinline void operator delete(TAny* aPtr) { ::operator delete(aPtr); }\n"
         "#endif\n"
         "protected:\n\tIMPORT_C CBase();"),
    ],
    # TTrap::Trap behaves like setjmp: tell clang so it keeps values in memory
    "e32std.h": [
        ("\tIMPORT_C TInt Trap(TInt& aResult);",
         "#if defined(__NGAGE_MODERN__)\n\t__attribute__((returns_twice))\n#endif\n\tIMPORT_C TInt Trap(TInt& aResult);"),
    ],
    "e32def.h": [
        ("#if defined(__GCC32__)\n#define __DESC_NO_BIT_FIELDS__",
         "#if defined(__GCC32__) && defined(__NGAGE_MODERN__)\n"
         "#define __DESC_NO_BIT_FIELDS__\n"
         "#define __NO_CLASS_CONSTS__\n"
         "#define IMPORT_C\n"
         "#define EXPORT_C __attribute__((visibility(\"protected\")))\n"
         "#define TEMPLATE_SPECIALIZATION template<>\n"
         "#elif defined(__GCC32__)\n#define __DESC_NO_BIT_FIELDS__"),
        # clang code keeps IEEE double word order; only the GCC2 ABI swaps words
        ("#ifdef __MARM__\n#define __DOUBLE_WORDS_SWAPPED__",
         "#if defined(__MARM__) && !defined(__NGAGE_MODERN__)\n#define __DOUBLE_WORDS_SWAPPED__"),
    ],
    # The SDK's va_start/va_arg walk the stack from the address of the last
    # named argument, which only matches the GCC2 calling sequence. clang
    # spills named arguments elsewhere, so use its builtins. Under APCS the
    # builtin va_list is a plain pointer into the argument area, so ESTLIB's
    # v*printf functions still receive what they expect.
    "libc/stdarg_e.h": [
        ("typedef char* __e32_va_list;\n#define va_start(ap,pn)",
         "#if defined(__NGAGE_MODERN__)\n"
         "typedef __builtin_va_list __e32_va_list;\n"
         "#define va_start(ap,pn) __builtin_va_start(ap,pn)\n"
         "#define va_arg(ap,type) __builtin_va_arg(ap,type)\n"
         "#define va_end(ap) __builtin_va_end(ap)\n"
         "#define va_copy(d,s) __builtin_va_copy(d,s)\n"
         "#define __va_copy(d,s) __builtin_va_copy(d,s)\n"
         "#else\n"
         "typedef char* __e32_va_list;\n#define va_start(ap,pn)"),
        ("#define va_end(ap) (ap=0,(void)0)\n",
         "#define va_end(ap) (ap=0,(void)0)\n#endif\n"),
    ],
    # wchar_t is a keyword in C++: the unguarded typedef breaks every clang C++
    # file that includes a libc header. With -fshort-wchar the built-in type has
    # the same size and signedness (16-bit unsigned), so C and C++ still agree.
    # C and the GCC2 backend keep the original typedef.
    "libc/stddef.h": [
        ("typedef unsigned short int wchar_t;",
         "#if !(defined(__cplusplus) && defined(__NGAGE_MODERN__))\n"
         "typedef unsigned short int wchar_t;\n"
         "#endif"),
    ],
}


# bump when PATCHES change: existing overlays are regenerated
OVERLAY_VERSION = 4


def _read(p):
    with open(p, "rb") as f:
        return f.read().decode("latin-1")


def _write(p, s):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(s.replace("\r\n", "\n").encode("latin-1"))


def _find_ci(root, relpath):
    """Resolve 'dir/file.h' under root, matching each component case-insensitively."""
    cur = root
    for part in relpath.split("/"):
        if not os.path.isdir(cur):
            return None
        match = [n for n in os.listdir(cur) if n.lower() == part.lower()]
        if not match:
            return None
        cur = os.path.join(cur, match[0])
    return cur if os.path.isfile(cur) else None


def patch_headers(include_dir, overlay_include):
    patched = {}
    for name, edits in PATCHES.items():
        src = _find_ci(include_dir, name)
        if not src:
            continue
        s = _read(src).replace("\r\n", "\n")
        for old, new in edits:
            if old not in s:
                raise RuntimeError("sdkfix: patch for %s does not apply (%r)" % (name, old[:40]))
            s = s.replace(old, new, 1)
        dst = os.path.join(overlay_include, *name.split("/"))
        _write(dst, s)
        patched[src] = dst
    return patched


def _walk(d, redirect):
    out = []
    for n in sorted(os.listdir(d)):
        p = os.path.join(d, n)
        if os.path.isdir(p):
            out.append({"type": "directory", "name": n, "contents": _walk(p, redirect)})
        else:
            out.append({"type": "file", "name": n, "external-contents": redirect.get(p, p)})
    return out


def _backslash_aliases(root, redirect):
    """Entries named 'Dir\\Sub\\file.h' at the top level, so Windows-style
    #include <Dir\\file.h> works on POSIX hosts (clang splits paths on '/' only)."""
    out = []
    if os.sep == "\\":
        return out
    for dirpath, _dirs, files in os.walk(root):
        rel = os.path.relpath(dirpath, root)
        if rel == ".":
            continue
        for f in files:
            p = os.path.join(dirpath, f)
            out.append({"type": "file", "name": rel.replace(os.sep, "\\") + "\\" + f,
                        "external-contents": redirect.get(p, p)})
    return out


def make_overlay(include_dirs, out_dir):
    out_dir = os.path.abspath(out_dir)
    overlay_include = os.path.join(out_dir, "include")
    redirect = {}
    for d in include_dirs:
        redirect.update(patch_headers(d, overlay_include))
    roots = []
    for d in include_dirs:
        roots.append({"type": "directory", "name": os.path.abspath(d),
                      "contents": _walk(d, redirect) + _backslash_aliases(d, redirect)})
    vfs = {"version": 0, "case-sensitive": "false", "overlay-relative": False, "roots": roots}
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, "vfs.yaml")
    with open(path, "w") as f:
        json.dump(vfs, f)
    return path


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("include_dirs", nargs="+")
    a = ap.parse_args(argv)
    p = make_overlay(a.include_dirs, a.out)
    print("ngage-sdkfix: wrote", p)
    return 0


if __name__ == "__main__":
    sys.exit(main())
