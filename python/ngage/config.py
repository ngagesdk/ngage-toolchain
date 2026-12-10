"""Toolchain layout and configuration discovery."""
import json
import os
import shutil
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
EXE = ".exe" if os.name == "nt" else ""


class Config:
    def __init__(self):
        self.root = os.environ.get("NGAGE_TOOLCHAIN_ROOT", ROOT)
        cfg = {}
        p = os.path.join(self.root, "config.json")
        if os.path.exists(p):
            with open(p) as f:
                cfg = json.load(f)
        self.data = cfg
        # Drop-in layout ($NGAGESDK): sdk/sdk/6.1, sdk/extras, sdk/tools, llvm/bin
        self.sdk = os.environ.get("NGAGE_SDK") or self._rel(cfg.get("sdk")) or \
            self._existing(os.path.join(self.root, "sdk", "sdk", "6.1"))
        self.extras = self._existing(os.path.join(self.root, "sdk", "extras"))
        self.sdk_tools = self._existing(os.path.join(self.root, "sdk", "tools"))
        self.llvm_bin = os.environ.get("NGAGE_LLVM_BIN") or self._rel(cfg.get("llvm_bin")) or \
            self._existing(os.path.join(self.root, "llvm", "bin")) or ""
        self.gcc2_cc1plus = os.environ.get("NGAGE_GCC2_CC1PLUS") or cfg.get("gcc2_cc1plus") or \
            os.path.join(self.root, "libexec", "gcc2", "cc1plus" + EXE)

    def _rel(self, p):
        if not p:
            return None
        return p if os.path.isabs(p) else os.path.join(self.root, p)

    @staticmethod
    def _existing(p):
        return p if os.path.isdir(p) else None

    # --- paths -------------------------------------------------------------
    @property
    def sdk_include(self):
        if not self.sdk:
            return []
        inc = os.path.join(self.sdk, "Series60", "Epoc32", "Include")
        out = [inc, os.path.join(inc, "libc")]
        extra = os.path.join(self.sdk, "Shared", "EPOC32", "ngagesdk", "include")
        if os.path.isdir(extra):
            out.insert(0, extra)  # C99 headers (stdint.h, stdbool.h, wchar.h, ...) of the N-Gage SDK
        return out

    @property
    def sdk_lib(self):
        return os.path.join(self.sdk, "Series60", "Epoc32", "Release", "armi", "urel") if self.sdk else None

    @property
    def lib_dir(self):
        return os.path.join(self.root, "lib")

    @property
    def implib_dir(self):
        return os.path.join(self.root, "lib", "implib")

    @property
    def include_dir(self):
        return os.path.join(self.root, "include")

    @property
    def vfs(self):
        """Header overlay; (re)generated on demand so an unpacked package works
        from any directory (the overlay contains absolute paths)."""
        if not self.sdk:
            return None
        out = os.path.join(self.root, "sdk-overlay")
        p = os.path.join(out, "vfs.yaml")
        stamp = os.path.join(out, "stamp")
        inc = os.path.join(self.sdk, "Series60", "Epoc32", "Include")
        from .sdkfix import OVERLAY_VERSION
        want = os.path.abspath(inc) + "|" + os.path.abspath(out) + "|%d" % OVERLAY_VERSION
        try:
            ok = os.path.exists(p) and open(stamp).read() == want
        except OSError:
            ok = False
        if not ok:
            from . import sdkfix
            try:
                sdkfix.make_overlay([inc], out)
                with open(stamp, "w") as f:
                    f.write(want)
            except OSError:
                # read-only install: fall back to a per-user cache directory
                import hashlib
                cache = os.path.join(os.environ.get("LOCALAPPDATA") or os.environ.get("XDG_CACHE_HOME") or
                                     os.path.join(os.path.expanduser("~"), ".cache"), "ngage",
                                     "overlay-" + hashlib.sha1(want.encode()).hexdigest()[:12])
                p = os.path.join(cache, "vfs.yaml")
                if not os.path.exists(p):
                    sdkfix.make_overlay([inc], cache)
        return p

    def tool(self, name):
        if self.llvm_bin:
            p = os.path.join(self.llvm_bin, name + EXE)
            if os.path.exists(p):
                return p
        found = shutil.which(name)
        if found:
            return found
        # Debian/Ubuntu: unversioned clang -> /usr/lib/llvm-N/bin/clang; take the other tools from the
        # same LLVM so versions are not mixed (llvm-mc-22 with clang 21)
        cc = shutil.which("clang")
        if cc:
            p = os.path.join(os.path.dirname(os.path.realpath(cc)), name + EXE)
            if os.path.exists(p):
                return p
        # versioned names (Debian/Ubuntu: clang-18 ...)
        for v in range(30, 13, -1):
            f = shutil.which("%s-%d" % (name, v))
            if f:
                return f
        return name

    def fpa_c_functions(self):
        p = os.path.join(self.implib_dir, "index.json")
        if not os.path.exists(p):
            return set()
        with open(p) as f:
            idx = json.load(f)
        out = set()
        for v in idx.values():
            out.update(v.get("fpa_c", []))
        return out


def die(msg, code=1):
    sys.stderr.write("ngage: error: %s\n" % msg)
    sys.exit(code)
