"""EKA1 (Symbian OS 6.x / N-Gage) E32Image file format: writer and dumper.

Layout (identical to what Symbian's PETRAN produces):

    E32ImageHeader (124 bytes)
    code:  .text | IAT (n+1 words, ordinals) | const data | export directory
    data:  initialised data
    import section:  size, E32ImportBlock{name offset, count, ordinals...}..., names
    code relocations / data relocations: 4K page blocks of 16-bit (0x3000|offset) entries
"""
import struct
import time

KImageDll = 0x01
KImageNoCallEntryPoint = 0x02
KImageFixedAddressExe = 0x04
ECpuArm = 0x2000
HEADER_FMT = "<IIIIIIIIbbhQIiiiiiiIIIiIiiIIIIII"
HEADER_SIZE = struct.calcsize(HEADER_FMT)  # 124
assert HEADER_SIZE == 124

PRIORITIES = {"low": 150, "background": 250, "foreground": 350, "high": 450,
              "windowserver": 650, "fileserver": 750, "realtimeserver": 850, "supervisor": 950}

_CRC_TAB = []
for _i in range(256):
    _c = _i << 8
    for _ in range(8):
        _c = ((_c << 1) ^ 0x1021) if _c & 0x8000 else (_c << 1)
    _CRC_TAB.append(_c & 0xFFFF)


def crc16(data, crc=0):
    for b in data:
        crc = ((crc << 8) ^ _CRC_TAB[((crc >> 8) ^ b) & 0xFF]) & 0xFFFF
    return crc


def uid_checksum(u1, u2, u3):
    """TCheckedUid::Check() from E32UID.CPP."""
    hi = bytes([(u1 >> 8) & 0xFF, (u1 >> 24) & 0xFF, (u2 >> 8) & 0xFF, (u2 >> 24) & 0xFF,
                (u3 >> 8) & 0xFF, (u3 >> 24) & 0xFF])
    lo = bytes([u1 & 0xFF, (u1 >> 16) & 0xFF, u2 & 0xFF, (u2 >> 16) & 0xFF, u3 & 0xFF, (u3 >> 16) & 0xFF])
    return (crc16(hi) << 16) | crc16(lo)


def word_sum(data):
    n = len(data) // 4
    return sum(struct.unpack_from("<%dI" % n, data)) & 0xFFFFFFFF if n else 0


def align4(x):
    return (x + 3) & ~3


def symbian_time(t=None):
    """Microseconds since 0000-01-01 as used by PETRAN (TInt64)."""
    if t is None:
        t = int(time.time())
    t -= 30 * 365 * 24 * 60 * 60 + 7 * 24 * 60 * 60
    return ((730497 * 24 * 3600 + t) + 3600) * 1000000


def build_relocs(offsets):
    """offsets: iterable of byte offsets (within the section) of 32-bit words to relocate."""
    offs = sorted(set(offsets))
    if not offs:
        return b""
    blocks = []
    cur_page, entries = None, []

    def flush():
        if cur_page is None:
            return
        body = b"".join(struct.pack("<H", 0x3000 | (o & 0xFFF)) for o in entries)
        if len(body) % 4:
            body += b"\0\0"
        blocks.append(struct.pack("<II", cur_page, 8 + len(body)) + body)

    for o in offs:
        p = o & ~0xFFF
        if p != cur_page:
            flush()
            cur_page, entries = p, []
        entries.append(o)
    flush()
    body = b"".join(blocks)
    return struct.pack("<ii", len(body), len(offs)) + body


def build_import_section(blocks):
    """blocks: list of (dll_name, [ordinals])."""
    if not blocks:
        return b""
    count = 4 + sum(8 + 4 * len(o) for _, o in blocks)
    name_off = count
    hdrs = []
    names = b""
    for dll, ords in blocks:
        hdrs.append(struct.pack("<Ii", name_off + len(names), len(ords)) + struct.pack("<%dI" % len(ords), *ords))
        names += dll.encode("latin-1") + b"\0"
    body = b"".join(hdrs) + names
    total = align4(4 + len(body))
    body += b"\0" * (total - 4 - len(body))
    return struct.pack("<i", total) + body


class E32Image:
    def __init__(self):
        self.uids = (0, 0, 0)
        self.flags = 0
        self.code = b""
        self.text_size = 0
        self.data = b""
        self.bss_size = 0
        self.entry = 0
        self.code_base = 0x00400000
        self.data_base = 0
        self.heap_min = 0x1000
        self.heap_max = 0x100000
        self.stack = 0x2000
        self.priority = PRIORITIES["foreground"]
        self.imports = []  # (dll, [ordinals])
        self.export_dir_offset_in_code = None
        self.export_count = 0
        self.code_relocs = []  # offsets into code
        self.data_relocs = []  # offsets into data
        self.version = (1, 0, 175)
        self.timestamp = None

    def to_bytes(self):
        code = self.code + b"\0" * (align4(len(self.code)) - len(self.code))
        data = self.data + b"\0" * (align4(len(self.data)) - len(self.data))
        imp = build_import_section(self.imports)
        crel = build_relocs(self.code_relocs)
        drel = build_relocs(self.data_relocs)
        off = HEADER_SIZE
        code_off = off
        off += len(code)
        data_off = off if data else 0
        off += len(data)
        imp_off = off if imp else 0
        off += len(imp)
        crel_off = off if crel else 0
        off += len(crel)
        drel_off = off if drel else 0
        off += len(drel)
        u1, u2, u3 = self.uids
        exp_off = code_off + self.export_dir_offset_in_code if self.export_count else 0
        hdr = struct.pack(
            HEADER_FMT, u1, u2, u3, uid_checksum(u1, u2, u3), 0x434F5045,  # 'EPOC'
            ECpuArm, word_sum(code), word_sum(data), self.version[0], self.version[1], self.version[2],
            self.timestamp if self.timestamp is not None else symbian_time(),
            self.flags, len(code), len(data), self.heap_min, self.heap_max, self.stack, self.bss_size,
            self.entry, self.code_base, self.data_base, len(self.imports), exp_off, self.export_count,
            self.text_size, code_off, data_off, imp_off, crel_off, drel_off, self.priority)
        return hdr + code + data + imp + crel + drel


def parse(buf):
    f = struct.unpack_from(HEADER_FMT, buf, 0)
    keys = ["uid1", "uid2", "uid3", "check", "signature", "cpu", "checksum_code", "checksum_data", "ver_major",
            "ver_minor", "ver_build", "time", "flags", "code_size", "data_size", "heap_min", "heap_max", "stack",
            "bss_size", "entry", "code_base", "data_base", "dll_ref_count", "export_dir_offset", "export_count",
            "text_size", "code_offset", "data_offset", "import_offset", "code_reloc_offset", "data_reloc_offset",
            "priority"]
    h = dict(zip(keys, f))
    img = {"header": h}
    imports = []
    if h["import_offset"]:
        base = h["import_offset"]
        p = base + 4
        for _ in range(h["dll_ref_count"]):
            name_off, n = struct.unpack_from("<Ii", buf, p)
            ords = list(struct.unpack_from("<%dI" % n, buf, p + 8))
            name = buf[base + name_off:buf.index(b"\0", base + name_off)].decode("latin-1")
            imports.append((name, ords))
            p += 8 + 4 * n
    img["imports"] = imports

    def relocs(off):
        if not off:
            return []
        size, n = struct.unpack_from("<ii", buf, off)
        p = off + 8
        end = p + size
        out = []
        while p < end:
            page, bsize = struct.unpack_from("<II", buf, p)
            for q in range(p + 8, p + bsize, 2):
                e = struct.unpack_from("<H", buf, q)[0]
                if e:
                    out.append((page + (e & 0xFFF), e >> 12))
            p += bsize
        assert len(out) == n, (len(out), n)
        return out

    img["code_relocs"] = relocs(h["code_reloc_offset"])
    img["data_relocs"] = relocs(h["data_reloc_offset"])
    img["code"] = buf[h["code_offset"]:h["code_offset"] + h["code_size"]]
    img["data"] = buf[h["data_offset"]:h["data_offset"] + h["data_size"]] if h["data_offset"] else b""
    return img


def verify(buf):
    """Structural checks mirroring what the EKA1 loader relies on. Returns list of problems."""
    img = parse(buf)
    h = img["header"]
    probs = []
    if h["signature"] != 0x434F5045:
        probs.append("bad signature")
    if h["check"] != uid_checksum(h["uid1"], h["uid2"], h["uid3"]):
        probs.append("bad UID checksum")
    if word_sum(img["code"]) != h["checksum_code"]:
        probs.append("bad code checksum")
    if word_sum(img["data"]) != h["checksum_data"]:
        probs.append("bad data checksum")
    nimp = sum(len(o) for _, o in img["imports"])
    if nimp:
        iat = struct.unpack_from("<%dI" % (nimp + 1), img["code"], h["text_size"])
        flat = [o for _, ords in img["imports"] for o in ords]
        if list(iat[:-1]) != flat or iat[-1] != 0:
            probs.append("IAT does not match import section")
    cs, ce = h["code_base"], h["code_base"] + h["code_size"]
    for off, typ in img["code_relocs"]:
        if typ != 3:
            probs.append("unexpected reloc type %d" % typ)
        v = struct.unpack_from("<I", img["code"], off)[0]
        if not (cs <= v < ce or h["data_base"] <= v <= h["data_base"] + h["data_size"] + h["bss_size"]):
            probs.append("code reloc at %#x points outside image (%#x)" % (off, v))
    for off, typ in img["data_relocs"]:
        v = struct.unpack_from("<I", img["data"], off)[0]
        if not (cs <= v < ce or h["data_base"] <= v <= h["data_base"] + h["data_size"] + h["bss_size"]):
            probs.append("data reloc at %#x points outside image (%#x)" % (off, v))
    if h["entry"] >= h["text_size"]:
        probs.append("entry point outside .text")
    return probs


def dump(buf, out):
    img = parse(buf)
    h = img["header"]
    kind = "Dll" if h["flags"] & KImageDll else "Exe"
    out.write("E32Image %s for ARM, V%d.%02d(%d)\n" % (kind, h["ver_major"], h["ver_minor"], h["ver_build"]))
    out.write("Uids:\t\t%08x %08x %08x (%08x)\n" % (h["uid1"], h["uid2"], h["uid3"], h["check"]))
    out.write("Entry points are %scalled\n" % ("not " if h["flags"] & KImageNoCallEntryPoint else ""))
    for k in ("code_size", "text_size", "data_size", "bss_size", "heap_min", "heap_max", "stack", "entry",
              "code_base", "data_base", "export_count", "priority"):
        out.write("%-16s%08x\n" % (k + ":", h[k]))
    out.write("Imports (%d DLLs):\n" % len(img["imports"]))
    for name, ords in img["imports"]:
        out.write("  %s: %d ordinals %s\n" % (name, len(ords), " ".join(str(o) for o in ords[:16]) +
                                              (" ..." if len(ords) > 16 else "")))
    out.write("Code relocations: %d, data relocations: %d\n" % (len(img["code_relocs"]), len(img["data_relocs"])))
    probs = verify(buf)
    out.write("Verification: %s\n" % ("OK" if not probs else "; ".join(probs[:10])))
    return probs
