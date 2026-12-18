"""Single entry point used by the native Windows launchers (bin/*.exe):
    python launch.py <command> <args...>"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

COMMANDS = {
    "ngage-cc": ("ngage.driver", "main_cc"),
    "ngage-c++": ("ngage.driver", "main_cxx"),
    "ngage-g++2": ("ngage.driver", "main_gcc2"),
    "ngage-gcc2": ("ngage.driver", "main_gcc2c"),
    "ngage-rcomp": ("ngage.rcomp", "main"),
    "ngage-png2mbm": ("ngage.png2mbm", "main"),
    "ngage-elf2e32": ("ngage.elf2e32", "main"),
    "ngage-implib": ("ngage.implib", "main"),
    "ngage-coff2elf": ("ngage.coff2elf", "main"),
    "ngage-sdkfix": ("ngage.sdkfix", "main"),
    "ngage-setup": ("ngage.setup", "main"),
}


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in COMMANDS:
        sys.stderr.write("usage: launch.py <%s> [args]\n" % "|".join(sorted(COMMANDS)))
        return 2
    mod, fn = COMMANDS[sys.argv[1]]
    sys.argv = [sys.argv[1]] + sys.argv[2:]
    import importlib
    r = getattr(importlib.import_module(mod), fn)()
    return r if isinstance(r, int) else 0


if __name__ == "__main__":
    sys.exit(main())
