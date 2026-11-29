"""GCC 2.9x ("gnu v2") C++ name demangler for the Symbian arm-epoc-pe ABI.

Produces a small type AST instead of a string, so names can be re-emitted as
C++ declarations (to obtain Itanium names from clang) and so that argument
types are known (needed for FPA double word-order thunks).

AST:
  ('builtin', 'int')                   fundamental types
  ('name', [(ident, targs|None), ...]) qualified class/enum name
       targ = ('type', T) | ('value', T, int)
  ('ptr', T) ('ref', T) ('const', T) ('volatile', T)
  ('array', n, T)                      n = element count
  ('func', ret, [params], variadic)
  ('memptr', classname_node, T)
"""

BUILTINS = {
    "v": "void", "b": "bool", "c": "char", "s": "short", "i": "int", "l": "long",
    "x": "long long", "f": "float", "d": "double", "r": "long double", "w": "wchar_t",
}

OPERATORS = {
    "nw": "new", "dl": "delete", "vn": "new[]", "vd": "delete[]",
    "as": "=", "ne": "!=", "eq": "==", "ge": ">=", "gt": ">", "le": "<=", "lt": "<",
    "pl": "+", "mi": "-", "ml": "*", "dv": "/", "md": "%", "er": "^", "ad": "&", "or": "|",
    "co": "~", "nt": "!", "ls": "<<", "rs": ">>", "aa": "&&", "oo": "||",
    "apl": "+=", "ami": "-=", "aml": "*=", "adv": "/=", "amd": "%=", "aer": "^=",
    "aad": "&=", "aor": "|=", "als": "<<=", "ars": ">>=", "pp": "++", "mm": "--",
    "vc": "[]", "cl": "()", "rf": "->", "rm": "->*", "cm": ",",
}


class DemangleError(Exception):
    pass


class _P:
    def __init__(self, s):
        self.s = s
        self.i = 0
        self.params = []  # for T/N back references

    def peek(self, k=0):
        j = self.i + k
        return self.s[j] if j < len(self.s) else ""

    def eat(self, c=None):
        ch = self.peek()
        if c is not None and ch != c:
            raise DemangleError("expected %r at %d in %s" % (c, self.i, self.s))
        self.i += 1
        return ch

    def at_end(self):
        return self.i >= len(self.s)

    def digit(self):
        """single digit, or _NN_ multi-digit form"""
        if self.peek() == "_":
            self.eat()
            n = self.number()
            if self.peek() == "_":
                self.eat()
            return n
        if not self.peek().isdigit():
            raise DemangleError("digit expected at %d in %s" % (self.i, self.s))
        return int(self.eat())

    def number(self):
        j = self.i
        while self.peek().isdigit():
            self.i += 1
        if j == self.i:
            raise DemangleError("number expected at %d in %s" % (self.i, self.s))
        return int(self.s[j:self.i])

    # ---- names ---------------------------------------------------------
    def ident(self):
        n = self.number()
        name = self.s[self.i:self.i + n]
        if len(name) != n:
            raise DemangleError("short identifier in %s" % self.s)
        self.i += n
        return name

    def template_name(self):
        self.eat("t")
        name = self.ident()
        nargs = self.number()
        args = []
        for _ in range(nargs):
            if self.peek() == "Z":
                self.eat()
                args.append(("type", self.type()))
            else:
                t = self.type()
                neg = False
                if self.peek() == "m":
                    self.eat()
                    neg = True
                if self.peek().isdigit():
                    v = self.number()
                    if self.peek() == "_":
                        self.eat()
                    args.append(("value", t, -v if neg else v))
                elif t == ("builtin", "bool") or True:
                    raise DemangleError("unsupported template value in %s" % self.s)
        return (name, args)

    def component(self):
        if self.peek() == "t":
            return self.template_name()
        return (self.ident(), None)

    def class_name(self):
        c = self.peek()
        if c == "Q":
            self.eat()
            n = self.digit()
            comps = [self.component() for _ in range(n)]
            return ("name", comps)
        if c == "t" or c.isdigit():
            return ("name", [self.component()])
        if c == "K":
            raise DemangleError("squangled name unsupported: %s" % self.s)
        raise DemangleError("class name expected at %d in %s" % (self.i, self.s))

    # ---- types ---------------------------------------------------------
    def type(self):
        c = self.peek()
        if c == "C":
            self.eat()
            return ("const", self.type())
        if c == "V":
            self.eat()
            return ("volatile", self.type())
        if c == "P":
            self.eat()
            return ("ptr", self.type())
        if c == "R":
            self.eat()
            return ("ref", self.type())
        if c == "A":
            self.eat()
            n = self.number()
            self.eat("_")
            return ("array", n + 1, self.type())
        if c == "F":
            self.eat()
            params, variadic = self.param_list(stop="_")
            self.eat("_")
            ret = self.type()
            return ("func", ret, params, variadic)
        if c == "M":
            self.eat()
            cls = self.class_name()
            quals = []
            while self.peek() in ("C", "V") and self.peek(1) == "F":
                quals.append(self.eat())
            t = self.type()
            if quals and t[0] == "func":
                t = ("func", t[1], t[2], t[3], "".join(quals))
            return ("memptr", cls, t)
        if c == "G":
            self.eat()
            return self.type()
        if c == "U":
            self.eat()
            b = self.eat()
            if b not in BUILTINS:
                raise DemangleError("bad unsigned type in %s" % self.s)
            return ("builtin", "unsigned " + BUILTINS[b])
        if c == "S":
            self.eat()
            b = self.eat()
            if b != "c":
                raise DemangleError("bad signed type in %s" % self.s)
            return ("builtin", "signed char")
        if c in BUILTINS:
            self.eat()
            return ("builtin", BUILTINS[c])
        if c == "Q" or c == "t" or c.isdigit():
            return self.class_name()
        raise DemangleError("unknown type code %r at %d in %s" % (c, self.i, self.s))

    def param_list(self, stop=None, scope=None):
        # In GCC2 manglings the qualifying class of a member function is
        # remembered as type #0 for T/N back-references.
        params = [scope] if scope is not None else []
        nskip = len(params)
        variadic = False
        saved = self.params
        self.params = params
        try:
            while not self.at_end() and (stop is None or self.peek() != stop):
                c = self.peek()
                if c == "e":
                    self.eat()
                    variadic = True
                    continue
                if c == "v" and len(params) == nskip:
                    self.eat()
                    continue
                if c == "T":
                    self.eat()
                    n = self.digit()
                    params.append(params[n])
                    continue
                if c == "N":
                    self.eat()
                    cnt = self.digit()
                    n = self.digit()
                    for _ in range(cnt):
                        params.append(params[n])
                    continue
                params.append(self.type())
        finally:
            self.params = saved
        return params[nskip:], variadic


def demangle(sym):
    """Return a dict describing ``sym`` or None if it is a plain C name."""
    s = sym
    if s.startswith("_._") or s.startswith("_$_"):
        p = _P(s[3:])
        cls = p.class_name()
        if not p.at_end():
            raise DemangleError("trailing data in dtor %s" % s)
        return {"kind": "dtor", "scope": cls, "name": None, "const": False, "params": [], "variadic": False}
    if s.startswith("__op"):
        # conversion operator: __op<type>__[C]<class>
        p = _P(s[4:])
        t = p.type()
        if p.s[p.i:p.i + 2] != "__":
            raise DemangleError("bad conversion op %s" % s)
        p.i += 2
        const = False
        if p.peek() == "C":
            p.eat()
            const = True
        cls = p.class_name()
        params, var = p.param_list(scope=cls)
        return {"kind": "conv", "scope": cls, "name": None, "type": t, "const": const,
                "params": params, "variadic": var}
    if s.startswith("__") and len(s) > 2 and (s[2].isdigit() or s[2] in "Qt"):
        p = _P(s[2:])
        cls = p.class_name()
        params, var = p.param_list(scope=cls)
        return {"kind": "ctor", "scope": cls, "name": None, "const": False, "params": params, "variadic": var}
    # operator: __xx__...
    if s.startswith("__"):
        end = s.find("__", 2)
        code = s[2:end] if end > 2 else None
        if code in OPERATORS:
            rest = s[end + 2:]
            return _member_or_free(sym, rest, "op", OPERATORS[code])
    # ordinary: name__...  (find the first "__" not at position 0 that is followed by a valid mangling)
    pos = 1
    while True:
        k = s.find("__", pos)
        if k < 0:
            return None  # C symbol
        rest = s[k + 2:]
        if rest and (rest[0] in "FCQt" or rest[0].isdigit()):
            try:
                return _member_or_free(sym, rest, "func", s[:k])
            except DemangleError:
                pass
        pos = k + 1


def _member_or_free(sym, rest, kind, name):
    p = _P(rest)
    const = False
    scope = None
    if p.peek() == "F":
        p.eat()
    else:
        if p.peek() == "C":
            p.eat()
            const = True
        scope = p.class_name()
    params, var = p.param_list(scope=scope)
    if not p.at_end():
        raise DemangleError("trailing data in %s" % sym)
    return {"kind": kind, "scope": scope, "name": name, "const": const, "params": params, "variadic": var}


# ---------------------------------------------------------------------------
# Rendering as C++ source (used to obtain Itanium names from clang)

def qual_name(node):
    parts = []
    for ident, targs in node[1]:
        if targs is None:
            parts.append(ident)
        else:
            parts.append("%s<%s>" % (ident, ", ".join(render_targ(a) for a in targs)))
    return "::".join(parts)


def render_targ(a):
    if a[0] == "type":
        return render_type(a[1])
    t, v = a[1], a[2]
    base = render_type(t)
    if base == "bool":
        return "true" if v else "false"
    if base.startswith("unsigned"):
        return "%du" % v
    return "(%s)%d" % (base, v) if base not in ("int",) else str(v)


def render_type(t, inner=""):
    """Render type ``t`` around declarator ``inner`` (C declarator syntax)."""
    k = t[0]
    if k == "builtin":
        return (t[1] + (" " + inner if inner else "")).strip()
    if k == "name":
        return (qual_name(t) + (" " + inner if inner else "")).strip()
    if k == "const":
        sub = t[1]
        if sub[0] in ("builtin", "name"):
            return render_type(sub, ("const " + inner).strip() if inner else "const").replace(" const", " const", 1) if False else \
                ("const " + render_type(sub, inner)).strip()
        return render_type(sub, ("const " + inner).strip())
    if k == "volatile":
        sub = t[1]
        if sub[0] in ("builtin", "name"):
            return ("volatile " + render_type(sub, inner)).strip()
        return render_type(sub, ("volatile " + inner).strip())
    if k == "ptr":
        sub = t[1]
        if sub[0] in ("func", "array"):
            return render_type(sub, "(*%s)" % inner)
        return render_type(sub, "*" + inner)
    if k == "ref":
        sub = t[1]
        if sub[0] in ("func", "array"):
            return render_type(sub, "(&%s)" % inner)
        return render_type(sub, "&" + inner)
    if k == "array":
        return render_type(t[2], "%s[%d]" % (inner, t[1]))
    if k == "func":
        params = ", ".join(render_type(p) for p in t[2])
        if t[3]:
            params = params + (", ..." if params else "...")
        if not params:
            params = "void"
        quals = (" " + {"C": "const", "V": "volatile", "CV": "const volatile"}[t[4]]) if len(t) > 4 else ""
        return render_type(t[1], "%s(%s)%s" % (inner, params, quals))
    if k == "memptr":
        return render_type(t[2], "%s::*%s" % (qual_name(t[1]), inner))
    raise ValueError(t)


def collect_names(t, acc):
    """Collect every ('name', ...) node used in type ``t``."""
    k = t[0]
    if k == "name":
        acc.append(t)
        for _i, targs in t[1]:
            for a in targs or ():
                collect_names(a[1], acc)
    elif k in ("const", "volatile", "ptr", "ref"):
        collect_names(t[1], acc)
    elif k == "array":
        collect_names(t[2], acc)
    elif k == "func":
        collect_names(t[1], acc)
        for p in t[2]:
            collect_names(p, acc)
    elif k == "memptr":
        collect_names(t[1], acc)
        collect_names(t[2], acc)


def is_fp_double(t):
    """True if the parameter type is passed as an FPA-ordered double by value."""
    return t == ("builtin", "double") or t == ("const", ("builtin", "double"))
