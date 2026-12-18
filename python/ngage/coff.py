"""Readers for the legacy Symbian/EPOC (arm-epoc-pe) binary formats:
GNU ``ar`` archives and PE-COFF objects as produced by ``dlltool``.

Only what is needed to recover import information (DLL name, symbol, ordinal)
from SDK import libraries is implemented.
"""
import struct


def read_ar(data):
    """Yield (member_name, member_bytes) from a GNU/BSD ar archive."""
    if not data.startswith(b"!<arch>\n"):
        raise ValueError("not an ar archive")
    pos = 8
    longnames = b""
    while pos + 60 <= len(data):
        hdr = data[pos:pos + 60]
        name = hdr[0:16].decode("latin-1").rstrip()
        size = int(hdr[48:58].decode("latin-1").strip() or 0)
        body = data[pos + 60:pos + 60 + size]
        pos += 60 + size + (size & 1)
        if name in ("/", "/SYM64/", "__.SYMDEF", "__.SYMDEF SORTED"):
            continue
        if name == "//":
            longnames = body
            continue
        if name.startswith("/") and name[1:].isdigit():
            off = int(name[1:])
            end = longnames.find(b"/\n", off)
            if end < 0:
                end = longnames.find(b"\n", off)
            name = longnames[off:end].decode("latin-1")
        elif name.startswith("#1/"):
            ln = int(name[3:])
            name = body[:ln].decode("latin-1").rstrip("\0")
            body = body[ln:]
        else:
            name = name.rstrip("/")
        yield name, body


class CoffObject:
    def __init__(self, data):
        (self.machine, nsec, _, symptr, nsym, opt, _) = struct.unpack_from("<HHIIIHH", data, 0)
        self.sections = []
        for i in range(nsec):
            o = 20 + opt + 40 * i
            (name, _vs, _va, size, ptr, relptr, _ln, nrel, _nln, ch) = struct.unpack_from("<8sIIIIIIHHI", data, o)
            name = name.rstrip(b"\0").decode("latin-1")
            relocs = [struct.unpack_from("<IIH", data, relptr + 10 * j) for j in range(nrel)]
            self.sections.append({"name": name, "data": data[ptr:ptr + size] if ptr else b"\0" * size,
                                  "flags": ch, "relocs": relocs})
        strtab = symptr + 18 * nsym
        self.symbols = []  # (index, name, value, section_number(1-based), storage_class)
        i = 0
        while i < nsym:
            o = symptr + 18 * i
            raw = data[o:o + 8]
            if raw[:4] == b"\0\0\0\0":
                off = struct.unpack_from("<I", raw, 4)[0]
                end = data.index(b"\0", strtab + off)
                name = data[strtab + off:end].decode("latin-1")
            else:
                name = raw.rstrip(b"\0").decode("latin-1")
            value, secno, _typ, cls, naux = struct.unpack_from("<iHHBB", data, o + 8)
            self.symbols.append((i, name, value, secno, cls))
            i += 1 + naux

    def section(self, name):
        for s in self.sections:
            if s["name"] == name:
                return s
        return None


def read_import_library(data):
    """Parse a dlltool import library.

    Returns (dll_name, [(symbol, ordinal, is_code), ...]).  The DLL name keeps
    the Symbian ``NAME[uid3].DLL`` form used by the EKA1 loader.
    """
    dll_name = None
    imports = []
    for _name, body in read_ar(data):
        if len(body) < 20:
            continue
        try:
            obj = CoffObject(body)
        except (struct.error, ValueError):
            continue
        s7 = obj.section(".idata$7")
        s5 = obj.section(".idata$5")
        if s7 is not None and len(s7["data"]) > 4:
            # tail object carries the DLL name
            dll_name = s7["data"].split(b"\0", 1)[0].decode("latin-1")
            continue
        if s5 is None or len(s5["data"]) != 4:
            continue
        val = struct.unpack("<I", s5["data"])[0]
        if not val & 0x80000000:
            continue  # import by name: unsupported on EKA1, skip
        ordinal = val & 0x7FFFFFFF
        text = obj.section(".text")
        is_code = bool(text and len(text["data"]) > 0)
        sym = None
        for (_i, name, _v, secno, cls) in obj.symbols:
            if cls != 2 or name.startswith("_head_") or name.startswith("__imp_") or name.startswith("_imp__"):
                continue
            sym = name
            break
        if sym is None:
            for (_i, name, _v, secno, cls) in obj.symbols:
                if name.startswith("__imp_"):
                    sym = name[6:]
                    break
        if sym:
            imports.append((sym, ordinal, is_code))
    return dll_name, imports
