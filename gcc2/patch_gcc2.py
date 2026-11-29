#!/usr/bin/env python3
"""Patch the Symbian GCC 2.9x (build 539) source tree so that cc1/cc1plus build
with a modern host compiler on 64-bit hosts.  Idempotent.

    python3 patch_gcc2.py <path to gcc-539 'src' directory>

The patches touch only host-side portability; generated ARM code is unchanged.
"""
import os
import re
import sys


def patch(path, edits):
    s = open(path, encoding="latin-1").read()
    orig = s
    for old, new in edits:
        if new in s:
            continue
        if old not in s:
            raise SystemExit("patch_gcc2: %s: pattern not found: %r" % (path, old[:60]))
        s = s.replace(old, new, 1)
    if s != orig:
        open(path, "w", encoding="latin-1").write(s)
        print("patched", path)


def main(src):
    gcc = os.path.join(src, "gcc")
    # 1. 64-bit hosts: HOST_WIDE_INT must be able to hold a pointer
    patch(os.path.join(gcc, "config", "i386", "xm-i386.h"), [
        ("#define HOST_BITS_PER_LONG 32",
         "#if defined(__x86_64__) || defined(__LP64__) || defined(_WIN64)\n#define HOST_BITS_PER_LONG 64\n"
         "#define HOST_BITS_PER_PTR 64\n#else\n#define HOST_BITS_PER_LONG 32\n#endif"),
    ])
    # 2. cast-as-lvalue (removed from GCC 4)
    patch(os.path.join(gcc, "config", "arm", "arm.c"), [
        ("  arm_prog_mode = TARGET_APCS_32 ? PROG_MODE_PROG32 : PROG_MODE_PROG26;",
         "  arm_prgmode = TARGET_APCS_32 ? PROG_MODE_PROG32 : PROG_MODE_PROG26;"),
    ])
    p = os.path.join(gcc, "obstack.h")
    s = open(p, encoding="latin-1").read()
    s2 = s.replace("*((void **)__o->next_free)++ = ((void *)datum);",
                   "*((void **)__o->next_free) = ((void *)datum); __o->next_free += sizeof(void *);")
    s2 = s2.replace("*((int *)__o->next_free)++ = ((int)datum);",
                    "*((int *)__o->next_free) = ((int)datum); __o->next_free += sizeof(int);")
    s2 = re.sub(r"\(\*\(\((void|char|int) \*\*?\) \(h\)->next_free\)\+\+ = \((void|char|int) \*?\) ?(aptr|aint)\)",
                lambda m: "(*((%s %s) (h)->next_free) = (%s %s) %s, (h)->next_free += sizeof(%s %s))" % (
                    m.group(1), "**" if m.group(3) == "aptr" else "*", m.group(2),
                    "*" if m.group(3) == "aptr" else "", m.group(3), m.group(2), "*" if m.group(3) == "aptr" else ""),
                s2)
    if s2 != s:
        open(p, "w", encoding="latin-1").write(s2)
        print("patched", p)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    main(sys.argv[1])
