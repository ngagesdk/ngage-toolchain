"""Translate assembly emitted by the Symbian GCC 2.9x (arm-epoc-pe) compiler
into GNU/LLVM ELF assembly that ``llvm-mc`` accepts.

The original compiler targets PE-COFF and uses pre-UAL ("divided") ARM syntax.
We keep the instruction stream byte-for-byte identical and only rewrite:

* COFF-only directives (``.def``/``.scl``/``.type n``/``.endef``) -> dropped
* stabs debug directives (``.stabs``/``.stabn``/``.stabd``) -> dropped; use
  ``-gdwarf-2`` (DWARF sections become non-allocated ELF ``.debug_*``)
* ``.section .text$foo,"x"`` + ``.linkonce`` -> ELF COMDAT groups
* pre-UAL condition/suffix order (``ldmeqea``) -> UAL order (``ldmeaeq``)
* calls to GCC2 soft-float *double* helpers -> FPA word-order shims
  (``__adddf3`` -> ``__ngage_fpa_adddf3``) so they never collide with the
  IEEE-order helpers used by clang-compiled code.
"""
import re

CONDS = "eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al"

# GCC2 libgcc double-precision helpers that take/return FPA-ordered doubles.
FPA_DOUBLE_HELPERS = {
    "__adddf3", "__subdf3", "__muldf3", "__divdf3", "__negdf2",
    "__eqdf2", "__nedf2", "__gtdf2", "__gedf2", "__ltdf2", "__ledf2", "__cmpdf2",
    "__floatsidf", "__floatunsidf", "__floatdidf", "__fixdfsi", "__fixunsdfsi",
    "__fixdfdi", "__fixunsdfdi", "__extendsfdf2", "__truncdfsf2",
}

_re_ldmstm = re.compile(r"^(\s*)(ldm|stm)(%s)(ia|ib|da|db|fd|fa|ed|ea)\b" % CONDS, re.I)
_re_ldrstr = re.compile(r"^(\s*)(ldr|str)(%s)(sb|sh|bt|b|h|t)\b" % CONDS, re.I)
_re_dps = re.compile(
    r"^(\s*)(and|eor|sub|rsb|add|adc|sbc|rsc|orr|mov|bic|mvn|mul|mla|umull|umlal|smull|smlal)(%s)s\b" % CONDS,
    re.I)
_re_swp = re.compile(r"^(\s*)(swp)(%s)(b)\b" % CONDS, re.I)
_re_section = re.compile(r'^\s*\.section\s+([^\s,]+)\s*(?:,\s*"([^"]*)")?')
_re_sym_ref = re.compile(r"\b(__[a-z]+df[23])\b")
# GNU as for ARM COFF: ".align 0" means 4-byte alignment, ".align n" means 2^n
_re_align = re.compile(r"^(\s*)\.align\s+(\d+)\s*(?:,.*)?$")


def _elf_section(name, flags, linkonce):
    base, _, key = name.partition("$")
    if base.startswith(".debug_"):
        return '\t.section %s,"",%%progbits' % base  # DWARF: never loaded
    if base in (".text",):
        elf, fl, typ = ".text", "ax", "%progbits"
    elif base in (".rdata", ".rodata"):
        elf, fl, typ = ".rodata", "a", "%progbits"
    elif base == ".bss":
        elf, fl, typ = ".bss", "aw", "%nobits"
    elif base in (".data",):
        elf, fl, typ = ".data", "aw", "%progbits"
    elif base == ".ctors" or base == ".init_array":
        # GCC2 records constructors in .ctors (one word per ctor); we use init_array.
        elf, fl, typ = ".init_array", "aw", "%init_array"
    elif base == ".drectve":
        # linker directives (-export:NAME for __declspec(dllexport)); keep, but not loaded
        return '\t.section .drectve,"",%progbits'
    elif base == ".dtors" or base == ".fini_array":
        elf, fl, typ = ".fini_array", "aw", "%fini_array"
    else:
        # Unknown COFF section: keep name, guess flags from the COFF flag string.
        elf = base
        fl = "a" + ("x" if "x" in (flags or "") else "") + ("w" if "w" in (flags or "") and "x" not in (flags or "") else "")
        typ = "%progbits"
    if key:
        elf = "%s.%s" % (elf, key)
        if linkonce:
            return '\t.section %s,"%sG",%s,%s,comdat' % (elf, fl, typ, key)
    return '\t.section %s,"%s",%s' % (elf, fl, typ)


def translate(text, fpa_shims=True):
    lines = text.splitlines()
    out = []
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        s = line.strip()
        # COFF debug/symbol directives
        if s.startswith((".def", ".endef", ".scl", ".stabs", ".stabn", ".stabd")) or re.match(r"\.type\s+\d", s):
            i += 1
            continue
        if s.startswith(".linkonce"):
            i += 1
            continue
        m = _re_section.match(line)
        if m:
            name, flags = m.group(1), m.group(2)
            linkonce = False
            j = i + 1
            while j < n and lines[j].strip().startswith((".def", ".scl", ".endef")):
                j += 1
            if j < n and lines[j].strip().startswith(".linkonce"):
                linkonce = True
            out.append(_elf_section(name, flags, linkonce))
            i += 1
            continue
        if s in (".text", ".data", ".bss"):
            out.append("\t" + s)
            i += 1
            continue
        m = _re_align.match(line)
        if m:
            n_ = int(m.group(2))
            out.append("%s.p2align %d" % (m.group(1), 2 if n_ == 0 else n_))
            i += 1
            continue
        line = _re_ldmstm.sub(lambda m: m.group(1) + m.group(2) + m.group(4) + m.group(3), line)
        line = _re_ldrstr.sub(lambda m: m.group(1) + m.group(2) + m.group(4) + m.group(3), line)
        line = _re_dps.sub(lambda m: m.group(1) + m.group(2) + "s" + m.group(3), line)
        line = _re_swp.sub(lambda m: m.group(1) + m.group(2) + m.group(4) + m.group(3), line)
        if fpa_shims and "df" in line and not s.startswith("@"):
            line = _re_sym_ref.sub(
                lambda m: ("__ngage_fpa" + m.group(1)[1:]) if m.group(1) in FPA_DOUBLE_HELPERS else m.group(1), line)
        out.append(line)
        i += 1
    return "\t.cpu arm7tdmi\n\t.eabi_attribute 6, 2\n\t.arm\n" + "\n".join(out) + "\n"


if __name__ == "__main__":
    import sys
    src = open(sys.argv[1]).read() if len(sys.argv) > 1 else sys.stdin.read()
    sys.stdout.write(translate(src))
