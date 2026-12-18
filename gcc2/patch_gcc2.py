#!/usr/bin/env python3
"""Patch the Symbian GCC 2.9x (build 539) source tree so that cc1/cc1plus build
with a modern host compiler on 64-bit hosts.  Idempotent.

    python3 patch_gcc2.py <path to gcc-539 'src' directory>

Patches 1-3 and 5 touch only host-side portability; generated ARM code is unchanged.
Patch 4 enables DWARF 2 debug output (-gdwarf-2) for source-level debugging
with a stock ARM gdb.  Code generation is unaffected; it only adds .debug_*
sections when -gdwarf-2 is given.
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
    # 4. DWARF 2 debug info (the PE/COFF configuration only offered stabs/SDB,
    #    which ELF assemblers such as llvm-mc reject)
    patch(os.path.join(gcc, "config", "arm", "epoc-pe.h"), [
        ('#define ARM_EPOC\t\t\t1\n',
         '#define ARM_EPOC\t\t\t1\n\n'
         '/* ngage: DWARF 2 for source-level debugging (cc1plus -gdwarf-2) */\n'
         '#define DWARF2_DEBUGGING_INFO 1\n'
         '#define UNALIGNED_SHORT_ASM_OP\t\t".2byte"\n'
         '#define UNALIGNED_INT_ASM_OP\t\t".4byte"\n'
         '#define UNALIGNED_DOUBLE_INT_ASM_OP\t".8byte"\n'),
    ])
    patch(os.path.join(gcc, "dwarf2out.c"), [
        # the abbreviation table must end with a 0 code (later GCCs emit it)
        ('      fprintf (asm_out_file, "\\t%s\\t0,0\\n", ASM_BYTE_OP);\n    }\n}\n',
         '      fprintf (asm_out_file, "\\t%s\\t0,0\\n", ASM_BYTE_OP);\n    }\n\n'
         '  /* ngage: terminate the table */\n'
         '  fprintf (asm_out_file, "\\t%s\\t0\\n", ASM_BYTE_OP);\n}\n'),
        # size_of_line_info() miscounts once functions live in their own
        # (linkonce) sections: let the assembler compute the unit length
        ('  ASM_OUTPUT_DWARF_DATA (asm_out_file, size_of_line_info ());\n'
         '  if (flag_debug_asm)\n'
         '    fprintf (asm_out_file, "\\t%s Length of Source Line Info.",\n'
         '\t     ASM_COMMENT_START);\n\n'
         "  fputc ('\\n', asm_out_file);\n",
         '  /* ngage: assembler-computed length */\n'
         '  fprintf (asm_out_file, "\\t%s\\t.LNGAGE_line_end-.LNGAGE_line_start\\n",\n'
         '\t   UNALIGNED_INT_ASM_OP);\n'
         '  fputs (".LNGAGE_line_start:\\n", asm_out_file);\n'),
        ("\t  ASM_OUTPUT_DWARF_DATA1 (asm_out_file, DW_LNE_end_sequence);\n"
         "\t  fputc ('\\n', asm_out_file);\n\t}\n    }\n}\n\f\n/* Given a pointer to a BLOCK node",
         "\t  ASM_OUTPUT_DWARF_DATA1 (asm_out_file, DW_LNE_end_sequence);\n"
         "\t  fputc ('\\n', asm_out_file);\n\t}\n    }\n"
         '  fputs (".LNGAGE_line_end:\\n", asm_out_file);  /* ngage */\n'
         "}\n\f\n/* Given a pointer to a BLOCK node"),
    ])
    # 5. native Windows (MinGW) host: the bundled bison hardcodes /tmp for its
    #    scratch files, which a native executable cannot resolve
    patch(os.path.join(src, "bison", "files.c"), [
        ("  tmp_len = strlen (tmp_base);\n",
         "#ifdef _WIN32\n"
         "  {  /* ngage: native Windows has no /tmp */\n"
         "    static char ngage_tmp[1024];\n"
         "    char *t = getenv (\"TEMP\");\n"
         "    if (t == 0) t = getenv (\"TMP\");\n"
         "    if (t == 0) t = \".\";\n"
         "    sprintf (ngage_tmp, \"%s\\\\b.\", t);\n"
         "    tmp_base = ngage_tmp;\n"
         "  }\n"
         "#endif\n"
         "  tmp_len = strlen (tmp_base);\n"),
    ])


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    main(sys.argv[1])
