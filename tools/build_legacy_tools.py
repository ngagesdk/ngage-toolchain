#!/usr/bin/env python3
"""Build the classic Symbian SDK host tools natively (64-bit Linux, macOS,
MSYS2/MinGW) from the community source tarballs:

    rcomp_7.0.1-2.tar.gz   resource compiler (.rss -> .rsc/.rsg)
    bmconv_1.1.0-2.tar.gz  bitmap converter (.bmp -> .mbm)
    makesis_2.0.0-1.tar.gz SIS installer builder
    petran_1.0.0-2.tar.gz  (only its uidcrc helper, which rcomp invokes)

    python3 build_legacy_tools.py <dir with the tarballs> <install dir>

Unpacked source directories (rcomp-7.0.1, bmconv-1.1.0-2, makesis-2.0.0,
petran-1.1.0, as in github.com/ngagesdk/gnupoc-package/tools) work too.

Host-portability patches applied (generated files are unchanged):
  * <iostream.h>-style headers -> shims for the ISO headers
  * rcomp: friend operator<< made visible to qualified lookup;
           pointers stored in 'unsigned int' widened to 'unsigned long' (64-bit crash)
  * bmconv: pointer compared with '> 0'
  * makesis: '/'-prefixed arguments are paths, not switches
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

CXXFLAGS = ["-w", "-fpermissive", "-std=gnu++98", "-include", "cstdlib", "-include", "cstring",
            "-include", "iostream", "-include", "algorithm", "-include", "string"]


def extract_tarball(tarball, dest):
    with tarfile.open(tarball) as t:
        t.extractall(dest)
    dirs = [d for d in glob.glob(os.path.join(dest, "*")) if os.path.isdir(d)]
    return dirs[0]


def shims(d):
    os.makedirs(d, exist_ok=True)
    for h in ("fstream", "iostream", "iomanip", "strstream"):
        with open(os.path.join(d, h + ".h"), "w") as f:
            f.write("#include <%s>\nusing namespace std;\n" % h)


def wrappers(d, shim):
    os.makedirs(d, exist_ok=True)
    cxx = os.environ.get("CXX", "g++")
    cc = os.environ.get("CC", "gcc")
    for name, real, flags in (("g++", cxx, CXXFLAGS + ["-I" + shim]), ("gcc", cc, ["-w", "-std=gnu89"])):
        p = os.path.join(d, name)
        with open(p, "w") as f:
            f.write("#!/bin/sh\nexec %s %s \"$@\"\n" % (shutil.which(real) or real, " ".join(flags)))
        os.chmod(p, 0o755)


def patch_rcomp(src):
    for h in glob.glob(os.path.join(src, "inc", "*.h")):
        s = open(h, encoding="latin-1").read()
        if "ngage-llvm:" in s:
            continue
        decls = re.findall(r"^\s*friend\s+((?:ostream|RCBinaryStream)\s*&\s*operator\s*<<[^;]*);", s, re.M)
        if decls:
            add = "\n// ngage-llvm: friend operators visible to qualified lookup\n" + "".join(d + ";\n" for d in decls)
            i = s.rfind("#endif")
            s = s[:i] + add + s[i:] if i > 0 else s + add
            open(h, "w", encoding="latin-1").write(s)
    for p in (os.path.join(src, "inc", "rcbinstr.h"), os.path.join(src, "src", "rcbinstr.cpp")):
        s = open(p, encoding="latin-1").read()
        s = re.sub(r"unsigned int(\s+)(iOtherData|aOtherData)", r"unsigned long\1\2", s)
        s = s.replace("unsigned int* addressToWriteSizeOfCompressedIntegerTo",
                      "unsigned long* addressToWriteSizeOfCompressedIntegerTo")
        s = s.replace("const unsigned int* lengthOfLastRun", "const unsigned long* lengthOfLastRun")
        s = s.replace("const unsigned int* const lengthOfOtherStuffRun", "const unsigned long* const lengthOfOtherStuffRun")
        if p.endswith(".cpp"):
            s = s.replace("(unsigned int)", "(unsigned long)")
        open(p, "w", encoding="latin-1").write(s)


def patch_bmconv(src):
    p = os.path.join(src, "src", "pbmcomp.cpp")
    s = open(p, encoding="latin-1").read()
    open(p, "w", encoding="latin-1").write(s.replace("(foundPath > 0)", "(foundPath != 0)"))


def patch_makesis(src):
    # '/x' switches are a Windows convention; on POSIX they swallow absolute paths
    p = os.path.join(src, "src", "parsecmd.cpp")
    s = open(p, encoding="latin-1").read()
    s = s.replace("if(argv[wCount][0] != '-' && argv[wCount][0] != '/')",
                  "if(argv[wCount][0] != '-')")
    open(p, "w", encoding="latin-1").write(s)


def make(src, env):
    r = subprocess.run(["make"], cwd=src, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.stdout.write(r.stdout.decode(errors="replace")[-3000:])
        raise SystemExit("build failed in %s" % src)


def main(arc, out):
    os.makedirs(out, exist_ok=True)
    work = tempfile.mkdtemp(prefix="ngage-tools-")
    shim = os.path.join(work, "shim")
    wrap = os.path.join(work, "wrap")
    shims(shim)
    wrappers(wrap, shim)
    env = dict(os.environ, PATH=wrap + os.pathsep + os.environ["PATH"])

    def find(name):
        """<name>_<ver>.tar.gz, or an unpacked <name>-<ver> / <name>_<ver> directory
        (e.g. gnupoc-package/tools/rcomp-7.0.1)."""
        c = sorted(glob.glob(os.path.join(arc, name + "_*.tar.gz")) +
                   [d for d in glob.glob(os.path.join(arc, name + "[-_]*")) if os.path.isdir(d)])
        if not c:
            raise SystemExit("missing %s_<version>.tar.gz (or a %s-<version> directory) in %s" % (name, name, arc))
        return c[-1]

    def extract(src, dest):
        if os.path.isdir(src):  # copy: the patches below must not modify the caller's tree
            shutil.copytree(src, os.path.join(dest, os.path.basename(src)))
            return os.path.join(dest, os.path.basename(src))
        return extract_tarball(src, dest)

    built = []
    src = extract(find("rcomp"), os.path.join(work, "rcomp"))
    patch_rcomp(src)
    make(src, env)
    built.append(os.path.join(src, "src", "rcomp"))
    src = extract(find("bmconv"), os.path.join(work, "bmconv"))
    patch_bmconv(src)
    make(src, env)
    built.append(os.path.join(src, "src", "bmconv"))
    src = extract(find("makesis"), os.path.join(work, "makesis"))
    patch_makesis(src)
    make(src, env)
    built.append(os.path.join(src, "src", "makesis"))
    src = extract(find("petran"), os.path.join(work, "petran"))
    e = os.path.join(src, "e32uid")
    subprocess.check_call([os.path.join(wrap, "g++"), "-I" + os.path.join(src, "inc"),
                           os.path.join(e, "uidcrc.cpp"), os.path.join(e, "e32uid.cpp"), "-o",
                           os.path.join(e, "uidcrc")])
    built.append(os.path.join(e, "uidcrc"))
    for b in built:
        shutil.copy(b, out)
        print("installed", os.path.join(out, os.path.basename(b)))
    shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
