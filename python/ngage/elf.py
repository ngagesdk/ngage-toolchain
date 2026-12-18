"""Minimal ELF32 little-endian reader (enough for ARM executables linked by lld)."""
import struct

SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_RELA, SHT_NOBITS, SHT_REL = 1, 2, 3, 4, 8, 9
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 1, 2, 4

R_ARM_NONE = 0
R_ARM_PC24 = 1
R_ARM_ABS32 = 2
R_ARM_REL32 = 3
R_ARM_CALL = 28
R_ARM_JUMP24 = 29
R_ARM_THM_CALL = 10
R_ARM_THM_JUMP24 = 30
R_ARM_TARGET1 = 38
R_ARM_V4BX = 40
R_ARM_PREL31 = 42
R_ARM_THM_JUMP11 = 102
R_ARM_THM_JUMP8 = 103
R_ARM_THM_PC8 = 11
R_ARM_THM_PC12 = 54
R_ARM_LDR_PC_G0 = 4

PC_RELATIVE = {R_ARM_PC24, R_ARM_REL32, R_ARM_CALL, R_ARM_JUMP24, R_ARM_THM_CALL, R_ARM_THM_JUMP24, R_ARM_PREL31,
               R_ARM_THM_JUMP11, R_ARM_THM_JUMP8, R_ARM_THM_PC8, R_ARM_THM_PC12, R_ARM_V4BX, R_ARM_NONE,
               R_ARM_LDR_PC_G0, 13, 14, 15, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 55, 56, 57, 58, 59}
ABSOLUTE32 = {R_ARM_ABS32, R_ARM_TARGET1}


class Section:
    def __init__(self, idx, name, typ, flags, addr, offset, size, link, info, align, entsize, data):
        self.idx, self.name, self.type, self.flags = idx, name, typ, flags
        self.addr, self.offset, self.size = addr, offset, size
        self.link, self.info, self.align, self.entsize = link, info, align, entsize
        self.data = data

    @property
    def alloc(self):
        return bool(self.flags & SHF_ALLOC)

    def __repr__(self):
        return "<Section %s @%08x size %x>" % (self.name, self.addr, self.size)


class Symbol:
    def __init__(self, name, value, size, info, other, shndx):
        self.name, self.value, self.size = name, value, size
        self.bind, self.type = info >> 4, info & 15
        self.other, self.shndx = other, shndx


class ElfFile:
    def __init__(self, data):
        if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
            raise ValueError("not a little-endian ELF32 file")
        self.data = data
        (self.type, self.machine, _ver, self.entry, phoff, shoff, self.flags, _ehs, phes, phn, shes, shn,
         shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
        raw = []
        for i in range(shn):
            raw.append(struct.unpack_from("<IIIIIIIIII", data, shoff + i * shes))
        strtab = raw[shstrndx]
        names = data[strtab[4]:strtab[4] + strtab[5]]

        def nm(off):
            return names[off:names.index(b"\0", off)].decode("latin-1")

        self.sections = []
        for i, (n, t, fl, addr, off, size, link, info, align, ent) in enumerate(raw):
            d = b"" if t == SHT_NOBITS else data[off:off + size]
            self.sections.append(Section(i, nm(n), t, fl, addr, off, size, link, info, align, ent, d))
        self.symbols = []
        for s in self.sections:
            if s.type == SHT_SYMTAB:
                st = self.sections[s.link].data
                for j in range(len(s.data) // 16):
                    n, v, sz, info, other, shndx = struct.unpack_from("<IIIBBH", s.data, j * 16)
                    name = st[n:st.index(b"\0", n)].decode("latin-1")
                    self.symbols.append(Symbol(name, v, sz, info, other, shndx))

    def section(self, name):
        for s in self.sections:
            if s.name == name:
                return s
        return None

    def symbol(self, name):
        for s in self.symbols:
            if s.name == name:
                return s
        return None

    def relocations(self):
        """Yield (target_section, offset_in_target, type, symbol) for REL/RELA sections
        applying to allocated sections."""
        for s in self.sections:
            if s.type not in (SHT_REL, SHT_RELA):
                continue
            target = self.sections[s.info]
            if not target.alloc:
                continue
            ent = 8 if s.type == SHT_REL else 12
            symtab = self.sections[s.link]
            for j in range(len(s.data) // ent):
                r_off, r_info = struct.unpack_from("<II", s.data, j * ent)
                symidx = r_info >> 8
                typ = r_info & 0xFF
                sym = self.symbols[symidx] if symtab.type == SHT_SYMTAB and symidx < len(self.symbols) else None
                # In executables r_offset is a virtual address
                yield target, r_off - target.addr if self.type != 1 else r_off, typ, sym
