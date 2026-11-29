"""ngage-rcomp: compile a Symbian resource script (.rss) to .rsc (+ .rsg header).

    ngage-rcomp app.rss -o app.rsc [-h app.rsg] [-I dir] [-D NAME] [--uid2 X --uid3 Y]

Preprocesses with clang (case-insensitive SDK includes via the overlay),
then runs the natively built Symbian rcomp (libexec/tools).
"""
import os
import subprocess
import sys
import tempfile

from .config import Config, die, EXE


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(description="Symbian resource compiler front end")
    ap.add_argument("source")
    ap.add_argument("-o", dest="rsc", required=True)
    ap.add_argument("-H", "--header", dest="rsg")
    ap.add_argument("-I", dest="inc", action="append", default=[])
    ap.add_argument("-D", dest="defs", action="append", default=[])
    ap.add_argument("--uid2", default=None)
    ap.add_argument("--uid3", default=None)
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args(argv)
    cfg = Config()
    tools = os.path.join(cfg.root, "libexec", "tools")
    rcomp = os.path.join(tools, "rcomp" + EXE)
    if not os.path.exists(rcomp) and os.name == "nt" and cfg.sdk:
        # the SDK's original Win32 rcomp.exe/uidcrc.exe (no Cygwin dependency)
        tools = os.path.join(cfg.sdk, "Shared", "EPOC32", "Tools")
        rcomp = os.path.join(tools, "rcomp.exe")
    if not os.path.exists(rcomp):
        die("rcomp not installed; run ngage-setup --legacy-sources <dir with rcomp/bmconv/makesis/petran tarballs>")
    with tempfile.TemporaryDirectory(prefix="ngage-rc-") as td:
        rpp = os.path.join(td, "res.rpp")
        cmd = [cfg.tool("clang"), "-E", "-P", "-x", "c", "-nostdinc", "-undef", "-D_UNICODE", "-DLANGUAGE_SC",
               "-Wno-nonportable-include-path", "-I", os.path.dirname(os.path.abspath(a.source))]
        if cfg.vfs:
            cmd += ["-ivfsoverlay", cfg.vfs]
        from .driver import Options, user_vfs
        o = Options()
        for d in a.inc:
            o.cpp_flags += ["-I", d]
        cmd += user_vfs(o, a.source)
        for d in a.inc:
            cmd += ["-I", d]
        for d in cfg.sdk_include:
            cmd += ["-I", d]
        cmd += ["-D" + d for d in a.defs] + [a.source, "-o", rpp]
        if a.v:
            print(" ".join(cmd))
        subprocess.check_call(cmd)
        rc = [rcomp, "-u", "-o" + os.path.abspath(a.rsc), "-s" + rpp]
        if a.rsg:
            rc.append("-h" + os.path.abspath(a.rsg))
        if a.uid2 or a.uid3:
            rc.append("-{%s,%s}" % (a.uid2 or "0", a.uid3 or "*"))
        env = dict(os.environ, PATH=tools + os.pathsep + os.environ.get("PATH", ""))
        if a.v:
            print(" ".join(rc))
        r = subprocess.run(rc, env=env, cwd=td)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
