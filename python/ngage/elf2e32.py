"""ngage-elf2e32: turn an ARM ELF executable linked by ld.lld (with the
``ngage.ld`` linker script and ``--emit-relocs``) into an EKA1 E32Image.

Because the linker script already lays the program out exactly like an
E32Image (text | IAT | const | exports, then data, bss), no address fix-up is
needed: we copy bytes, translate ABS32 relocations into E32 relocation
blocks and gather the IAT slot symbols into the import section.
"""
import re
import struct
import sys

from . import e32image as E
from .elf import ElfFile, ABSOLUTE32, PC_RELATIVE

IMP_RE = re.compile(r"^__ngimp\$(.+)\$(\d+)$")

CODE_SECTIONS_ORDER = (".text", ".ngage_iat", ".rodata", ".init_array", ".fini_array", ".ngage_exports")


class Elf2E32Error(Exception):
    pass


def convert(elf_bytes, uids=(0, 0, 0), dll=False, heap=(0x1000, 0x100000), stack=0x2000, priority="foreground",
            call_entry=False, allow_dll_data=False, fixed=False, export_count=None, warn=None):
    elf = ElfFile(elf_bytes)
    if elf.machine != 40:
        raise Elf2E32Error("not an ARM ELF file")
    secs = [s for s in elf.sections if s.alloc and s.size]
    code_secs = [s for s in secs if not (s.flags & 1) or s.name in (".init_array", ".fini_array")]
    data_secs = [s for s in secs if s not in code_secs]
    text = elf.section(".text")
    if text is None:
        raise Elf2E32Error("no .text section")
    code_base = text.addr
    # code region: contiguous from code_base
    code_secs.sort(key=lambda s: s.addr)
    code_end = code_base
    for s in code_secs:
        if s.addr < code_base:
            raise Elf2E32Error("section %s below .text" % s.name)
        code_end = max(code_end, s.addr + s.size)
    code = bytearray(E.align4(code_end - code_base))
    for s in code_secs:
        if s.type == 8:
            raise Elf2E32Error("NOBITS section %s in code region" % s.name)
        code[s.addr - code_base:s.addr - code_base + s.size] = s.data
    text_size = E.align4(text.addr + text.size - code_base)

    # data region
    data_base = 0
    data = b""
    bss_size = 0
    if data_secs:
        data_secs.sort(key=lambda s: s.addr)
        data_base = data_secs[0].addr
        if data_base < code_base + len(code):
            raise Elf2E32Error("data overlaps code (data at %#x, code ends %#x)" % (data_base, code_base + len(code)))
        init = [s for s in data_secs if s.type != 8]
        init_end = max((s.addr + s.size for s in init), default=data_base)
        buf = bytearray(E.align4(init_end - data_base))
        for s in init:
            buf[s.addr - data_base:s.addr - data_base + s.size] = s.data
        data = bytes(buf)
        end = max(s.addr + s.size for s in data_secs)
        bss_size = E.align4(end - data_base) - len(data)
        for s in data_secs:
            if s.type == 8 and s.addr < data_base + len(data):
                raise Elf2E32Error(".bss interleaved with initialised data")
    else:
        data_base = code_base + len(code)

    if dll and (data or bss_size) and not allow_dll_data:
        names = sorted({s.name for s in data_secs})
        raise Elf2E32Error("DLL has writable static data (%s); EKA1 does not support it" % ", ".join(names))

    # imports: IAT slots must directly follow .text and be grouped per DLL
    slots = []
    for sym in elf.symbols:
        m = IMP_RE.match(sym.name)
        if m and sym.shndx != 0:
            slots.append((sym.value, m.group(1), int(m.group(2))))
    slots.sort()
    imports = []
    if slots:
        iat_start = code_base + text_size
        for i, (addr, dllname, ordinal) in enumerate(slots):
            if addr != iat_start + 4 * i:
                raise Elf2E32Error("IAT slot for %s ordinal %d is misplaced (%#x, expected %#x)" % (
                    dllname, ordinal, addr, iat_start + 4 * i))
            if imports and imports[-1][0] == dllname:
                imports[-1][1].append(ordinal)
            elif any(d == dllname for d, _ in imports):
                raise Elf2E32Error("IAT entries for %s are not contiguous" % dllname)
            else:
                imports.append((dllname, [ordinal]))
        term = iat_start + 4 * len(slots) - code_base
        if code[term:term + 4] != b"\0\0\0\0":
            raise Elf2E32Error("IAT is not zero terminated")
    # relocations
    code_relocs, data_relocs = [], []
    unknown = set()
    for target, off, typ, sym in elf.relocations():
        if typ in PC_RELATIVE:
            continue
        if typ not in ABSOLUTE32:
            unknown.add(typ)
            continue
        if sym is not None and sym.shndx == 0 and sym.name:
            # reference to an undefined weak symbol: resolved to 0, must not be relocated
            if sym.bind != 2:
                raise Elf2E32Error("relocation against undefined symbol %s" % sym.name)
            continue
        addr = target.addr + off
        if code_base <= addr < code_base + len(code):
            code_relocs.append(addr - code_base)
        elif data_base <= addr < data_base + len(data):
            data_relocs.append(addr - data_base)
        else:
            raise Elf2E32Error("relocation at %#x outside of image" % addr)
    if unknown:
        raise Elf2E32Error("unsupported relocation types %s (compile with -fno-pic, no MOVW/MOVT)" % sorted(unknown))
    if not any(s.type in (4, 9) for s in elf.sections):
        raise Elf2E32Error("no relocation sections: link with --emit-relocs")

    img = E.E32Image()
    img.uids = uids
    img.flags = (E.KImageDll if dll else 0) | (0 if call_entry else E.KImageNoCallEntryPoint) | \
        (E.KImageFixedAddressExe if fixed else 0)
    img.code = bytes(code)
    img.text_size = text_size
    img.data = data
    img.bss_size = bss_size
    img.code_base = code_base
    img.data_base = data_base
    img.entry = elf.entry - code_base
    if not (0 <= img.entry < text_size):
        raise Elf2E32Error("entry point %#x not inside .text" % elf.entry)
    img.heap_min, img.heap_max = heap
    img.stack = stack
    img.priority = E.PRIORITIES.get(priority, priority) if isinstance(priority, str) else priority
    img.imports = imports
    img.code_relocs = code_relocs
    img.data_relocs = data_relocs
    exp = elf.section(".ngage_exports")
    if exp is not None and exp.size:
        img.export_dir_offset_in_code = exp.addr - code_base
        img.export_count = exp.size // 4
        for i in range(img.export_count):
            v = struct.unpack_from("<I", img.code, exp.addr - code_base + 4 * i)[0]
            if not code_base <= v < code_base + len(code):
                raise Elf2E32Error("export %d does not point into code" % (i + 1))
        # The export directory holds offsets, not addresses, and is not relocated.
        code_ba = bytearray(img.code)
        for i in range(img.export_count):
            o = exp.addr - code_base + 4 * i
            v = struct.unpack_from("<I", code_ba, o)[0]
            struct.pack_into("<I", code_ba, o, v - code_base)
        img.code = bytes(code_ba)
        lo, hi = exp.addr - code_base, exp.addr - code_base + exp.size
        img.code_relocs = [o for o in img.code_relocs if not lo <= o < hi]
    return img.to_bytes()


def parse_int(s):
    return int(s, 0)


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Convert an lld-linked ARM ELF executable to an EKA1 E32Image")
    ap.add_argument("input")
    ap.add_argument("output", nargs="?")
    ap.add_argument("--uid1", type=parse_int, default=None)
    ap.add_argument("--uid2", type=parse_int, default=0)
    ap.add_argument("--uid3", type=parse_int, default=0)
    ap.add_argument("--dll", action="store_true")
    ap.add_argument("--heap", nargs=2, type=parse_int, default=[0x1000, 0x100000], metavar=("MIN", "MAX"))
    ap.add_argument("--stack", type=parse_int, default=0x2000)
    ap.add_argument("--priority", default="foreground")
    ap.add_argument("--call-entry", action="store_true", help="clear the 'entry points not called' flag")
    ap.add_argument("--allow-dll-data", action="store_true")
    ap.add_argument("--dump", action="store_true", help="dump an existing E32Image instead")
    a = ap.parse_args(argv)
    if a.dump:
        probs = E.dump(open(a.input, "rb").read(), sys.stdout)
        return 1 if probs else 0
    if not a.output:
        ap.error("output file required")
    uid1 = a.uid1 if a.uid1 is not None else (0x10000079 if a.dll else 0x1000007A)
    try:
        out = convert(open(a.input, "rb").read(), uids=(uid1, a.uid2, a.uid3), dll=a.dll, heap=tuple(a.heap),
                      stack=a.stack, priority=a.priority, call_entry=a.call_entry, allow_dll_data=a.allow_dll_data)
    except Elf2E32Error as e:
        print("ngage-elf2e32: error: %s" % e, file=sys.stderr)
        return 1
    with open(a.output, "wb") as f:
        f.write(out)
    probs = E.verify(out)
    if probs:
        print("ngage-elf2e32: verification failed: %s" % "; ".join(probs), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
