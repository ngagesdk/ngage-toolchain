"""ngage-coff2elf: convert static libraries/objects compiled by the Symbian
GCC 2.9x toolchain (arm-epoc-pe, PE-COFF) into ELF objects for ld.lld.

This lets programs built with ngage-llvm link SDK static libraries such as
NRenderer.lib, 3dtypes.a or egcc.lib unchanged.  The code is GCC2-ABI code,
which is exactly what the import libraries and the GCC2 runtime shims expect.

ARM COFF details (verified against the original arm-epoc-pe assembler):
  * relocation entries are 14 bytes (r_vaddr, r_symndx, r_type, r_offset)
  * ARM_32 (2):  the field holds symbol-offset + addend for symbols defined in
                 the object, the plain addend for undefined symbols
  * ARM_26 (3):  branch; the field holds the usual "-8" encoding
  * long section names are "/<string table offset>"
  * .text$key / .rdata$key sections with IMAGE_SCN_LNK_COMDAT are linkonce
    sections; they become ELF COMDAT groups keyed by "key", the same key the
    gcc2asm translation uses, so duplicates from both sources fold together.
"""
import os
import struct
import sys

from .coff import read_ar

ARM_32, ARM_26, ARM_RVA32, ARM_THUMB23 = 2, 3, 11, 14
R_ARM_ABS32, R_ARM_CALL, R_ARM_JUMP24, R_ARM_THM_CALL = 2, 28, 29, 10
SCN_CNT_CODE, SCN_CNT_INIT, SCN_CNT_UNINIT = 0x20, 0x40, 0x80
SCN_LNK_REMOVE, SCN_LNK_COMDAT, SCN_DISCARD, SCN_WRITE = 0x800, 0x1000, 0x02000000, 0x80000000

DEBUG_PREFIXES = (".stab", ".debug", ".edata", ".reloc", ".drectve", ".comment")


class CoffError(Exception):
    pass


def parse_coff(data):
    mag, nsec, _td, symptr, nsym, opt, _fl = struct.unpack_from("<HHIIIHH", data, 0)
    if mag not in (0x0A00, 0x01C0, 0x01C2):
        raise CoffError("not an ARM COFF object (machine %#x)" % mag)
    strtab = symptr + 18 * nsym

    def sname(off):
        return data[strtab + off:data.index(b"\0", strtab + off)].decode("latin-1")

    secs = []
    for i in range(nsec):
        o = 20 + opt + 40 * i
        name, _vs, _va, size, ptr, relptr, _ln, nrel, _nln, ch = struct.unpack_from("<8sIIIIIIHHI", data, o)
        name = name.rstrip(b"\0").decode("latin-1")
        if name.startswith("/") and name[1:].isdigit():
            name = sname(int(name[1:]))
        relocs = [struct.unpack_from("<IIHI", data, relptr + 14 * j) for j in range(nrel)]
        body = b"" if ch & SCN_CNT_UNINIT else data[ptr:ptr + size]
        secs.append({"name": name, "size": size, "flags": ch, "data": body, "relocs": relocs})
    syms = {}
    i = 0
    while i < nsym:
        o = symptr + 18 * i
        raw = data[o:o + 8]
        name = sname(struct.unpack_from("<I", raw, 4)[0]) if raw[:4] == b"\0\0\0\0" else \
            raw.rstrip(b"\0").decode("latin-1")
        value, secno, typ, cls, naux = struct.unpack_from("<iHHBB", data, o + 8)
        aux = data[o + 18:o + 18 + 18 * naux]
        syms[i] = {"name": name, "value": value, "sec": secno, "cls": cls, "aux": aux}
        i += 1 + naux
    return secs, syms


class _ElfWriter:
    def __init__(self):
        self.sections = [None]  # (name, type, flags, data, link, info, align, entsize)
        self.shstr = bytearray(b"\0")
        self.strtab = bytearray(b"\0")
        self.locals = [(0, 0, 0, 0, 0, 0)]
        self.globals = []

    def str_(self, s):
        o = len(self.strtab)
        self.strtab += s.encode("latin-1") + b"\0"
        return o

    def add_section(self, name, typ, flags, data, link=0, info=0, align=4, entsize=0, size=None):
        self.sections.append([name, typ, flags, data, link, info, align, entsize, size])
        return len(self.sections) - 1

    def add_symbol(self, name, value, size, bind, typ, shndx):
        ent = (self.str_(name) if name else 0, value, size, (bind << 4) | typ, 0, shndx)
        if bind == 0:
            self.locals.append(ent)
            return ("L", len(self.locals) - 1)
        self.globals.append(ent)
        return ("G", len(self.globals) - 1)

    def resolve(self, ref):
        kind, idx = ref
        return idx if kind == "L" else len(self.locals) + idx

    def finish(self, relocs, groups):
        # relocs: {target_section_index: [(offset, type, symref)]}
        symtab_idx = len(self.sections) + len(relocs) + 0
        for tgt, lst in relocs.items():
            data = b"".join(struct.pack("<II", off, (self.resolve(ref) << 8) | typ) for off, typ, ref in lst)
            self.add_section(".rel" + self.sections[tgt][0], 9, 0x40, data, link=-1, info=tgt, entsize=8)
        for gidx, members in groups:
            sec = self.sections[gidx]
            sec[3] = struct.pack("<I", 1) + b"".join(struct.pack("<I", m) for m in members)
            sec[4] = -1
        syms = b"".join(struct.pack("<IIIBBH", *e) for e in self.locals + self.globals)
        symtab = self.add_section(".symtab", 2, 0, syms, link=-2, info=len(self.locals), entsize=16)
        strtab = self.add_section(".strtab", 3, 0, bytes(self.strtab), align=1)
        for gidx, _m in groups:
            self.sections[gidx][5] = self.resolve(self.sections[gidx][5])
        shstrtab = self.add_section(".shstrtab", 3, 0, b"", align=1)
        names = []
        for s in self.sections[1:]:
            names.append(len(self.shstr))
            self.shstr += s[0].encode("latin-1") + b"\0"
        self.sections[shstrtab][3] = bytes(self.shstr)
        out = bytearray(52)
        offs = []
        for s in self.sections[1:]:
            while len(out) % max(s[6], 1):
                out += b"\0"
            offs.append(len(out))
            if s[1] != 8:
                out += s[3]
        while len(out) % 4:
            out += b"\0"
        shoff = len(out)
        out += b"\0" * 40
        for i, s in enumerate(self.sections[1:]):
            link = symtab if s[4] == -1 else strtab if s[4] == -2 else s[4]
            size = s[8] if s[8] is not None else len(s[3])
            out += struct.pack("<IIIIIIIIII", names[i], s[1], s[2], 0, offs[i], size, link, s[5], s[6], s[7])
        hdr = b"\x7fELF\x01\x01\x01" + b"\0" * 9 + struct.pack(
            "<HHIIIIIHHHHHH", 1, 40, 1, 0, 0, shoff, 0x05000000, 52, 0, 0, 40, len(self.sections),
            len(self.sections) - 1)
        out[0:52] = hdr
        return bytes(out)


def _elf_section_name(name, flags):
    base, _, key = name.partition("$")
    if flags & SCN_CNT_UNINIT or base == ".bss":
        elf, sflags, typ = ".bss", 3, 8
    elif flags & SCN_CNT_CODE or base == ".text":
        elf, sflags, typ = ".text", 6, 1
    elif base in (".rdata", ".rodata"):
        elf, sflags, typ = ".rodata", 2, 1
    elif base == ".ctors":
        elf, sflags, typ = ".init_array", 3, 14
    elif base == ".dtors":
        elf, sflags, typ = ".fini_array", 3, 15
    else:
        elf, sflags, typ = ".data", 3, 1
    return (elf + "." + key if key else elf), key, sflags, typ


def convert_object(data, objname="?"):
    secs, syms = parse_coff(data)
    w = _ElfWriter()
    sec_map = {}  # coff section number (1-based) -> elf section index
    groups = []
    for n, s in enumerate(secs, 1):
        name = s["name"]
        if name.startswith(DEBUG_PREFIXES) or s["flags"] & (SCN_LNK_REMOVE | SCN_DISCARD):
            continue
        if name.startswith(".idata"):
            raise CoffError("%s: contains import data (%s); use the import library instead" % (objname, name))
        elf_name, key, sflags, typ = _elf_section_name(name, s["flags"])
        align = 1 << (((s["flags"] >> 20) & 0xF) - 1) if (s["flags"] >> 20) & 0xF else 4
        comdat = bool(key) and bool(s["flags"] & SCN_LNK_COMDAT or key)
        gidx = None
        if comdat:
            gidx = w.add_section(".group", 17, 0, b"", info=None, align=4, entsize=4)
            sflags |= 0x200  # SHF_GROUP
        idx = w.add_section(elf_name, typ, sflags, s["data"], align=max(align, 1),
                            size=s["size"] if typ == 8 else None)
        sec_map[n] = idx
        if comdat:
            groups.append((gidx, [idx], key))
    # symbols
    symref = {}
    sec_syms = {}
    for n, idx in sec_map.items():
        sec_syms[n] = w.add_symbol("", 0, 0, 0, 3, idx)
    for i, s in syms.items():
        cls, secno = s["cls"], s["sec"]
        if s["name"] in (".file",) or cls == 103:
            continue
        if secno in (0xFFFF, 0xFFFE):  # absolute / debug
            if secno == 0xFFFF and cls == 2:
                symref[i] = w.add_symbol(s["name"], s["value"], 0, 1, 0, 0xFFF1)
            continue
        if secno == 0:
            if cls == 2:
                if s["value"]:  # COFF common symbol
                    symref[i] = w.add_symbol(s["name"], 4, s["value"], 1, 1, 0xFFF2)
                else:
                    symref[i] = w.add_symbol(s["name"], 0, 0, 1, 0, 0)
            continue
        if secno not in sec_map:
            continue
        elf_sec = sec_map[secno]
        is_code = bool(secs[secno - 1]["flags"] & SCN_CNT_CODE)
        if cls == 3 and s["value"] == 0 and s["name"] == secs[secno - 1]["name"]:
            symref[i] = sec_syms[secno]
            continue
        if cls == 2:
            symref[i] = w.add_symbol(s["name"], s["value"], 0, 1, 2 if is_code else 1, elf_sec)
        else:
            symref[i] = w.add_symbol(s["name"], s["value"], 0, 0, 0, elf_sec)
    # group signature symbols: use the section symbol (local), signature = key via name
    for gidx, members, key in groups:
        # ELF uses the *name* of the signature symbol; create a local symbol named key
        ref = w.add_symbol(key, 0, 0, 0, 0, members[0])
        w.sections[gidx][5] = ref
    groups_out = [(g, m) for g, m, _k in groups]
    # ARM mapping symbols ($a for code, $d for data) so disassembly and lld behave
    for n, idx in sec_map.items():
        if secs[n - 1]["flags"] & SCN_CNT_CODE:
            w.add_symbol("$a", 0, 0, 0, 0, idx)
        elif not secs[n - 1]["flags"] & SCN_CNT_UNINIT:
            w.add_symbol("$d", 0, 0, 0, 0, idx)
    # relocations
    relocs = {}
    for n, s in enumerate(secs, 1):
        if n not in sec_map or not s["relocs"]:
            continue
        idx = sec_map[n]
        body = bytearray(w.sections[idx][3])
        out = []
        for vaddr, symidx, rtype, _roff in s["relocs"]:
            sym = syms.get(symidx)
            if sym is None or symidx not in symref:
                raise CoffError("%s: relocation in %s against unknown symbol %d" % (objname, s["name"], symidx))
            ref = symref[symidx]
            if rtype == ARM_32:
                field = struct.unpack_from("<I", body, vaddr)[0]
                if sym["sec"] not in (0, 0xFFFF) and ref not in sec_syms.values():
                    field = (field - sym["value"]) & 0xFFFFFFFF
                struct.pack_into("<I", body, vaddr, field)
                out.append((vaddr, R_ARM_ABS32, ref))
            elif rtype == ARM_26:
                insn = struct.unpack_from("<I", body, vaddr)[0]
                is_bl = (insn >> 28) == 0xE and (insn >> 24) & 1
                # normalise the field to the standard REL "-8" encoding
                insn = (insn & 0xFF000000) | 0x00FFFFFE
                struct.pack_into("<I", body, vaddr, insn)
                out.append((vaddr, R_ARM_CALL if is_bl else R_ARM_JUMP24, ref))
            elif rtype == ARM_THUMB23:
                out.append((vaddr, R_ARM_THM_CALL, ref))
            elif rtype == ARM_RVA32:
                raise CoffError("%s: image-relative relocation in %s is not supported" % (objname, s["name"]))
            else:
                raise CoffError("%s: unsupported ARM COFF relocation type %d in %s" % (objname, rtype, s["name"]))
        w.sections[idx][3] = bytes(body)
        relocs[idx] = out
    return w.finish(relocs, groups_out)


def itanium_alias_asm(defined, report=None, clang="clang++"):
    """Assembly defining Itanium-ABI entry points for the GCC2-mangled
    functions of a converted static library, so clang C++ can call them:
    plain jumps, GCC2 destructor-flag thunks (D0/D1/D2) and FPA double
    conversion thunks, each in its own section for --gc-sections."""
    from .itanium import itanium_names
    from .implib import plan_fpa, fpa_thunk_asm, DTOR_FLAGS, _q
    import re as _re
    info, _errs = itanium_names(sorted(defined), clang=clang)
    out = ["\t.syntax unified", "\t.cpu arm7tdmi", "\t.eabi_attribute 6, 2", "\t.arm"]
    n = 0
    for sym in sorted(defined):
        r = info[sym]["demangled"]
        names = [x for x in info[sym]["itanium"] if x not in defined]
        if r is None or not names:
            continue
        sect = "\t.section .text.ngalias.%s,\"ax\",%%progbits" % _re.sub(r"[^A-Za-z0-9_]", "_", sym)
        if r["kind"] == "dtor":
            d1 = names[0]
            out += [sect, "\t.p2align 2"]
            for var in ("D0", "D1", "D2"):
                nm = d1.replace("D1E", var + "E", 1)
                out += ["\t.weak\t%s" % _q(nm), "\t.type\t%s,%%function" % _q(nm), "%s:" % _q(nm),
                        "\tmov\tr1, #%d" % DTOR_FLAGS[var], "\tb\t%s" % _q(sym)]
            n += 1
            continue
        has_this = r["kind"] in ("ctor", "conv") or (r["scope"] is not None and r["scope"][1][0][0] not in (
            "Math", "User", "Mem"))
        ret_double = r["kind"] == "conv" and r.get("type") in (("builtin", "double"), ("builtin", "long double"))
        try:
            plan = plan_fpa(r["params"], has_this, ret_double)
        except ValueError as e:
            if report is not None:
                report.append("no Itanium alias for %s: %s" % (sym, e))
            continue
        out += [sect, "\t.p2align 2"]
        if plan is not None:
            for nm in names:
                out += fpa_thunk_asm(nm, sym, plan, direct=True)
        else:
            for nm in names:
                out += ["\t.weak\t%s" % _q(nm), "\t.type\t%s,%%function" % _q(nm), "%s:" % _q(nm)]
            out += ["\tb\t%s" % _q(sym)]
        n += 1
    return "\n".join(out) + "\n", n


def _defined_functions(data):
    secs, syms = parse_coff(data)
    out = set()
    for s in syms.values():
        if s["cls"] == 2 and 0 < s["sec"] <= len(secs) and secs[s["sec"] - 1]["flags"] & SCN_CNT_CODE:
            out.add(s["name"])
    return out


def convert_library(src, dst, llvm_ar="llvm-ar", llvm_mc=None, aliases=True, report=None, clang="clang++"):
    import subprocess
    import tempfile
    data = open(src, "rb").read()
    with tempfile.TemporaryDirectory(prefix="ngage-coff2elf-") as td:
        objs = []
        if data.startswith(b"!<arch>\n"):
            members = list(read_ar(data))
        else:
            members = [(os.path.basename(src), data)]
        seen = {}
        defined = set()
        for name, body in members:
            if len(body) < 20:
                continue
            base = os.path.splitext(os.path.basename(name))[0] or "obj"
            seen[base] = seen.get(base, 0) + 1
            out = os.path.join(td, "%s_%d.o" % (base, seen[base]))
            open(out, "wb").write(convert_object(body, "%s(%s)" % (os.path.basename(src), name)))
            objs.append(out)
            if aliases:
                defined.update(_defined_functions(body))
        if aliases and defined:
            asm, n = itanium_alias_asm(defined, report, clang=clang)
            if n:
                sp = os.path.join(td, "itanium_aliases.s")
                op = os.path.join(td, "%s_itanium.o" % os.path.splitext(os.path.basename(dst))[0])
                open(sp, "w").write(asm)
                subprocess.check_call([llvm_mc or llvm_ar.replace("llvm-ar", "llvm-mc"),
                                       "-triple=armv4t-none-eabi", "-filetype=obj", sp, "-o", op])
                objs.append(op)
        if os.path.exists(dst):
            os.remove(dst)
        subprocess.check_call([llvm_ar, "rcs", dst] + objs)
    return len(objs)


def main(argv=None):
    import argparse
    from .config import Config
    ap = argparse.ArgumentParser(description="Convert arm-epoc-pe COFF static libraries/objects to ELF")
    ap.add_argument("input")
    ap.add_argument("output")
    a = ap.parse_args(argv)
    try:
        c = Config()
        n = convert_library(a.input, a.output, llvm_ar=c.tool("llvm-ar"), llvm_mc=c.tool("llvm-mc"),
                            clang=c.tool("clang++"))
    except CoffError as e:
        print("ngage-coff2elf: error: %s" % e, file=sys.stderr)
        return 1
    print("ngage-coff2elf: %s -> %s (%d objects)" % (a.input, a.output, n))
    return 0


if __name__ == "__main__":
    sys.exit(main())
