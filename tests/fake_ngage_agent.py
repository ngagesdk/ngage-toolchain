#!/usr/bin/env python3
"""A stand-in for the ngage-link agent (device/ngagelink) that speaks the same
protocol over TCP, so ngage-link can be tested without a phone.

    python3 tests/fake_ngage_agent.py --root DIR [--port N]

Phone drives map to DIR/C and DIR/E.  Started programs "exit" at once with
Kill 0, or with a USER 42 panic if their name contains "panic".  Opened SIS
files are listed in DIR/installed.txt.

Programs started for debugging get a pretend debug stub: their E32 image is
"loaded" (code at 0x00A00000, data at 0x00400000), stopped at the start, and
continuing "runs" to the lowest breakpoint planted, or exits when there is none.
"""
import argparse
import os
import socket
import struct
import sys
import threading
import zlib

HDR = struct.Struct("<2sBBHI")
KERR = dict(none=0, not_found=-1, not_supported=-5, in_use=-14, not_ready=-18, corrupt=-20, disk_full=-26,
            bad_name=-28, path_not_found=-12, bad_descriptor=-38, access_denied=-21)


class Debuggee:
    """A program as the debug stub presents it: relocated code, data, a stack and registers."""

    def __init__(self, image, pid):
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
        from ngage import e32image
        img = e32image.parse(image)
        h = img["header"]
        self.pid = pid
        self.code_link, self.data_link, self.entry = h["code_base"], h["data_base"], h["entry"]
        self.code_new, self.data_run = 0x00A00000, 0x00400000
        self.code = bytearray(img["code"])
        self.data = bytearray(img["data"]) + bytearray(h["bss_size"])
        cs = len(self.code)
        for sec, rel in ((self.code, img["code_relocs"]), (self.data, img["data_relocs"])):
            for off, _t in rel:
                v = struct.unpack_from("<I", sec, off)[0]
                if self.code_link <= v < self.code_link + cs:
                    v += self.code_new - self.code_link
                else:
                    v += self.data_run - self.data_link
                struct.pack_into("<I", sec, off, v & 0xFFFFFFFF)
        self.stack = bytearray(0x2000)
        self.regs = [0] * 17
        self.regs[13] = 0x00601F00
        self.regs[15] = self.code_new + self.entry
        self.regs[16] = 0x10

    def region(self, addr, n):
        for base, mem in ((self.code_new, self.code), (self.data_run, self.data), (0x00600000, self.stack)):
            if base <= addr and addr + n <= base + len(mem):
                return base, mem
        return None, None

    def read(self, addr, n):
        base, mem = self.region(addr, n)
        return None if mem is None else bytes(mem[addr - base:addr - base + n])

    def write(self, addr, data):
        base, mem = self.region(addr, len(data))
        if mem is None:
            return False
        mem[addr - base:addr - base + len(data)] = data
        return True


class Agent:
    def __init__(self, root, free_kb):
        self.root = root
        self.free_kb = free_kb
        self.put = None
        self.pid = 100
        self.shutdown = False
        self.dbg = None
        for d in ("C", "E"):
            os.makedirs(os.path.join(root, d), exist_ok=True)

    # ------------------------------------------------------------------ helpers
    def local(self, path):
        if len(path) < 3 or path[1] != ":" or path[0].upper() not in "CE":
            raise KeyError("not_ready")
        rel = path[3:].replace("\\", "/")
        return os.path.join(self.root, path[0].upper(), rel)

    @staticmethod
    def string(data, pos):
        (n,) = struct.unpack_from("<H", data, pos)
        s = data[pos + 2:pos + 2 + 2 * n].decode("utf-16-le")
        return s, pos + 2 + 2 * n

    @staticmethod
    def pstr(s):
        return struct.pack("<H", len(s)) + s.encode("utf-16-le")

    def send(self, conn, ch, typ, seq, payload):
        conn.sendall(HDR.pack(b"NL", ch, typ, seq, len(payload)) + payload)

    def reply(self, conn, ch, typ, seq, status, data=b""):
        self.send(conn, ch, typ | 0x80, seq, struct.pack("<i", status) + (data if status == 0 else b""))

    # ------------------------------------------------------------------ requests
    def handle(self, conn, ch, typ, seq, p):
        try:
            data = self.dispatch(conn, ch, typ, seq, p)
            if data is not None:
                self.reply(conn, ch, typ, seq, 0, data)
        except KeyError as e:
            self.reply(conn, ch, typ, seq, KERR[e.args[0]])

    def dispatch(self, conn, ch, typ, seq, p):
        if (ch, typ) == (0, 1):  # HELLO
            out = struct.pack("<HHB", 1, 3, 2)
            for d in "CE":
                out += struct.pack("<BII", ord(d), self.free_kb, 65536)
            return out + self.pstr("E:\\system\\programs\\ngagelinksrv.exe") + self.pstr("ngage-link")
        if (ch, typ) == (0, 2):  # PING
            return b""
        if (ch, typ) == (0, 3):  # SHUTDOWN
            self.shutdown = True
            return b""
        if (ch, typ) == (1, 1):  # STAT
            path, _ = self.string(p, 0)
            f = self.local(path)
            if not os.path.exists(f):
                raise KeyError("not_found")
            body = open(f, "rb").read()
            return struct.pack("<III", len(body), zlib.crc32(body) & 0xFFFFFFFF, 0x20)
        if (ch, typ) == (1, 2):  # PUT_BEGIN
            path, pos = self.string(p, 0)
            size, crc = struct.unpack_from("<II", p, pos)
            reserve = 512 if path[0].upper() == "C" else 16
            if size // 1024 + reserve > self.free_kb:
                raise KeyError("disk_full")
            self.put = [self.local(path), size, crc, bytearray()]
            return b""
        if (ch, typ) == (1, 3):  # PUT_DATA
            if not self.put:
                raise KeyError("not_ready")
            self.put[3] += p
            return b""
        if (ch, typ) == (1, 4):  # PUT_END
            f, size, crc, body = self.put
            self.put = None
            if len(body) != size or zlib.crc32(bytes(body)) & 0xFFFFFFFF != crc:
                raise KeyError("corrupt")
            os.makedirs(os.path.dirname(f), exist_ok=True)
            open(f, "wb").write(body)
            return b""
        if (ch, typ) == (1, 5):  # DELETE
            path, _ = self.string(p, 0)
            f = self.local(path)
            if not os.path.exists(f):
                raise KeyError("not_found")
            os.rmdir(f) if os.path.isdir(f) else os.remove(f)
            return b""
        if (ch, typ) == (1, 6):  # MKDIR
            path, _ = self.string(p, 0)
            os.makedirs(self.local(path), exist_ok=True)
            return b""
        if (ch, typ) == (1, 7):  # LIST
            path, _ = self.string(p, 0)
            d = self.local(path)
            if not os.path.isdir(d):
                raise KeyError("path_not_found")
            names = sorted(os.listdir(d), key=lambda n: (not os.path.isdir(os.path.join(d, n)), n.lower()))
            out = struct.pack("<I", len(names))
            for n in names:
                full = os.path.join(d, n)
                out += struct.pack("<BI", os.path.isdir(full), 0 if os.path.isdir(full) else os.path.getsize(full))
                out += self.pstr(n)
            return out
        if (ch, typ) == (1, 8):  # GET
            path, pos = self.string(p, 0)
            off, n = struct.unpack_from("<II", p, pos)
            f = self.local(path)
            if not os.path.isfile(f):
                raise KeyError("not_found")
            body = open(f, "rb").read()
            return struct.pack("<I", len(body)) + body[off:off + n]
        if (ch, typ) == (2, 1):  # START
            path, pos = self.string(p, 0)
            args, _ = self.string(p, pos)
            if not os.path.isfile(self.local(path)):
                raise KeyError("not_found")
            self.pid += 1
            self.reply(conn, ch, typ, seq, 0, struct.pack("<I", self.pid))
            if "panic" in path.lower():
                ev = struct.pack("<IBi", self.pid, 2, 42) + self.pstr("USER")
            else:
                ev = struct.pack("<IBi", self.pid, 0, 0) + self.pstr("Kill")
            self.send(conn, 2, 0x81, 0, ev)
            with open(os.path.join(self.root, "started.txt"), "a") as log:
                log.write("%s|%s\n" % (path, args))
            return None
        if (ch, typ) == (2, 4):  # START_DEBUG
            path, pos = self.string(p, 0)
            if not os.path.isfile(self.local(path)):
                raise KeyError("not_found")
            self.pid += 1
            self.dbg = Debuggee(open(self.local(path), "rb").read(), self.pid)
            self.reply(conn, ch, typ, seq, 0, struct.pack("<I", self.pid))
            self.send(conn, 3, 0x81, 0, struct.pack("<III", 1, 100, self.dbg.regs[15]))
            return None
        if ch == 3:
            return self.debug(conn, typ, seq, p)
        if (ch, typ) == (2, 2):  # KILL
            if self.dbg:
                self.send(conn, 2, 0x81, 0, struct.pack("<IBi", self.dbg.pid, 0, -3) + self.pstr("Kill"))
                self.dbg = None
            return b""
        if (ch, typ) == (2, 3):  # INSTALL
            path, _ = self.string(p, 0)
            if not os.path.isfile(self.local(path)):
                raise KeyError("not_found")
            with open(os.path.join(self.root, "installed.txt"), "a") as log:
                log.write(path + "\n")
            return b""
        raise KeyError("not_supported")

    def debug(self, conn, typ, seq, p):
        d = self.dbg
        if d is None:
            raise KeyError("not_ready")
        if typ == 1:  # INFO
            return struct.pack("<8I", d.code_new, d.code_link, len(d.code), d.data_run, d.data_link, len(d.data), d.pid, 1)
        if typ == 2:  # READ
            addr, n = struct.unpack_from("<II", p)
            data = d.read(addr, n)
            if data is None:
                raise KeyError("bad_descriptor")
            return data
        if typ == 3:  # WRITE
            (addr,) = struct.unpack_from("<I", p)
            if not d.write(addr, p[4:]):
                raise KeyError("access_denied")
            return b""
        if typ == 4:  # REGS
            return struct.pack("<17I", *d.regs)
        if typ == 5:  # SET_REGS
            regs = list(struct.unpack_from("<17I", p, 4))
            regs[13] = d.regs[13]
            d.regs = regs
            return b""
        if typ == 6:  # RESUME
            self.reply(conn, 3, typ, seq, 0)
            bps = sorted(a for a in range(d.code_new, d.code_new + len(d.code), 4)
                         if d.read(a, 4) == b"\xf0\x01\xf0\xe7" and a != d.regs[15])
            if bps:
                d.regs[15] = bps[0]
                d.regs[14] = d.code_new + d.entry
                self.send(conn, 3, 0x81, 0, struct.pack("<III", 1, 6, bps[0]))
            else:
                self.send(conn, 2, 0x81, 0, struct.pack("<IBi", d.pid, 0, 0) + self.pstr("Kill"))
                self.dbg = None
            return None
        if typ == 7:  # SUSPEND
            self.reply(conn, 3, typ, seq, 0)
            self.send(conn, 3, 0x81, 0, struct.pack("<III", 1, 101, d.regs[15]))
            return None
        raise KeyError("not_supported")

    def serve(self, conn):
        buf = b""
        with conn:
            while True:
                while len(buf) < HDR.size:
                    d = conn.recv(65536)
                    if not d:
                        return
                    buf += d
                sync, ch, typ, seq, n = HDR.unpack_from(buf)
                if sync != b"NL":
                    return
                while len(buf) < HDR.size + n:
                    d = conn.recv(65536)
                    if not d:
                        return
                    buf += d
                payload, buf = buf[HDR.size:HDR.size + n], buf[HDR.size + n:]
                self.handle(conn, ch, typ, seq, payload)


def start(root, port=0, free_kb=4096):
    """Starts the fake agent in a thread; returns (port, agent)."""
    agent = Agent(root, free_kb)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(4)

    def loop():
        while True:
            conn, _ = srv.accept()
            threading.Thread(target=agent.serve, args=(conn,), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()
    return srv.getsockname()[1], agent


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", required=True)
    ap.add_argument("--port", type=int, default=9000)
    ap.add_argument("--free-kb", type=int, default=4096)
    a = ap.parse_args()
    port, _agent = start(a.root, a.port, a.free_kb)
    print("fake ngage-link agent on tcp:127.0.0.1:%d, drives in %s" % (port, a.root))
    sys.stdout.flush()
    threading.Event().wait()


if __name__ == "__main__":
    main()
