#!/usr/bin/env python3
# =============================================================================
# tools/mutate.py -- the manual mutation harness.
#
# WHAT THIS IS      A mutation tester. For one source file at a time it makes
#                   small, single-point edits to the code -- a relational or
#                   logical operator swapped, a boundary moved by one, a boolean
#                   flipped, a statement deleted -- rebuilds, asks the test suite one
#                   question per edit: did any test NOTICE? A mutant no test
#                   notices is a SURVIVOR, and a survivor is the tool's whole
#                   product: it names a line the tests do not actually pin.
#
# WHAT THIS IS NOT  A gate, and never part of `make check`. It rebuilds and
#                   reruns the suite once per mutant -- dozens to hundreds of
#                   times for a file -- which is minutes per file and an hours
#                   sweep across the tree. A hermetic gate that every contributor
#                   runs on every commit cannot host that, so this is a MANUAL
#                   target (`make mutate`) and the survivor ledger is compared
#                   HERE, inside this program, against tools/mutate.accept --
#                   NOT as a rule in tools/check.sh. That split is deliberate and
#                   the plan states it by name.
#
# WHAT IT PROVES    Only this: that for each mutant it built and ran, SOME test
#                   in the SAN suite failed (the mutant was killed) or none did
#                   (it survived). Killed means the tests can tell that line's
#                   behaviour from a nearby wrong one. That is a property of the
#                   TESTS, measured through the code.
#
# WHAT IT DOES NOT  It does not prove the tests are correct -- a test can kill a
#   PROVE           mutant while asserting the wrong answer. It does not prove
#                   the code is correct -- mutation measures tests, not programs.
#                   It does not find every gap -- the operator set below is
#                   finite and hand-picked, so a bug outside those shapes is
#                   invisible to it. And a SURVIVOR is not automatically a bug in
#                   the tests: it may be an EQUIVALENT mutant, an edit that
#                   changes the source text without changing any observable
#                   behaviour (`x < n` vs `x != n` when x only ever climbs to n).
#                   Telling an equivalent mutant from a real gap is undecidable
#                   in general and is left to a human -- that is what the
#                   accept-list is: a signed-off verdict per survivor (equivalent,
#                   defensive, or a real gap with a reason), in tools/mutate.accept.
#
# WHY THE SAN LEG IS THE GRADER, AND IT IS NOT A DETAIL. Some mutations are only
# observable as undefined behaviour, which a plain build runs straight through.
# The standing example lives in src/proto/validate.c, in integral_real: its upper
# bound is written `d < -(double) INT64_MIN` (that is, d < 2^63) on the DOUBLE
# side, before any cast, precisely because casting an out-of-range double to
# int64_t is UB (C99 6.3.1.4). Widen that `<` to `<=` and the value exactly 2^63 --
# `{"amount":9223372036854775808}`, kept as a real because it overflows int64 --
# passes the guard and reaches the cast, which a release build silently
# mis-converts (the mutant SURVIVES, a false all-clear) while ASan/UBSan's
# float-cast-overflow aborts on it (the mutant is KILLED). Grade on the plain
# build and you would certify that guard as untested-but-fine. So the grader is
# `make SAN=1` + running each test binary under OE_ARENA_DEBUG_MALLOC=1, which is
# exactly the second leg of `make test`, and nothing here grades any other way.
#
# DEPENDENCY-FREE. Python 3 standard library only (like interop/drift.py and
# tools/site.py), driving the project's own Makefile for every compile and link
# so the mutant is built with the identical flags a real SAN build uses -- no
# second copy of the flag set to drift from the first.
#
# Usage:
#   python3 tools/mutate.py                 the two default files (encode, validate)
#   python3 tools/mutate.py validate        every selected file matching "validate"
#   python3 tools/mutate.py src/proto/encode.c src/wire/ws.c
#   python3 tools/mutate.py --max 20 encode   grade at most 20 mutants (a smoke run)
#   python3 tools/mutate.py --list validate   print the mutants; build/run nothing
#
# Exit status: 0 clean (no survivor that is not already accepted, no stale
# accept); 1 a survivor is not on the accept-list, or an accept-list entry no
# longer survives (the ledger has rotted -- prune it); 2 a harness error.
# =============================================================================

import os
import re
import signal
import subprocess
import sys

# Grade against the two files whose ad-hoc mutation already found real blind
# spots (the WS reward encoder; the pyrepr branches were the other). They are the
# default so `make mutate` with no argument is a bounded, reproducible run.
DEFAULT_FILES = ["src/proto/encode.c", "src/proto/validate.c"]

VARIANT = "san"
OBJDIR = os.path.join("build", VARIANT)
ACCEPT_FILE = "tools/mutate.accept"

# A SAN test binary is fast (well under a second); a generous ceiling turns an
# infinite loop -- which a deleted `i++` or a flipped loop test can create -- into
# a kill instead of a hang that stops the sweep.
RUN_TIMEOUT = 30
BUILD_TIMEOUT = 180

KILLED, SURVIVED, COMPILE_FAIL = "KILLED", "SURVIVED", "COMPILE-FAIL"


# --- the C region classifier -------------------------------------------------
# Mutation must touch CODE and nothing else: an operator inside a comment or a
# string literal is not a mutant, it is a typo in prose. This walks the source
# once and returns a bytearray flag per character -- 1 where a real token may be
# cut, 0 inside a line comment, a block comment, a "..." string, a '...' char
# literal, or a preprocessor directive line. It is a heuristic, not a C parser;
# it does not have to be exact, because every mutant is reverted from a byte
# backup (so a misread can never corrupt the tree) and a mutant that lands
# somewhere daft simply fails to compile and is discarded. It only has to be
# right often enough that the interesting operators are seen and the comments are
# not.
def classify(s):
    n = len(s)
    code = bytearray(n)  # 0 = skip by default
    i = 0
    line_start = True     # at the first non-blank character of a logical line?
    preproc = False       # inside a # directive line?
    while i < n:
        c = s[i]
        nxt = s[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":                 # line comment
            while i < n and s[i] != "\n":
                i += 1
            continue
        if c == "/" and nxt == "*":                 # block comment
            i += 2
            while i < n and not (s[i - 1] == "*" and s[i] == "/"):
                i += 1
            i += 1
            line_start = False
            continue
        if c == '"' or c == "'":                     # string / char literal
            q = c
            i += 1
            while i < n and s[i] != q:
                i += 2 if s[i] == "\\" else 1
            i += 1
            line_start = False
            continue
        if c == "\n":
            preproc = False
            line_start = True
            i += 1
            continue
        if c in " \t\r":
            i += 1
            continue
        # a real code character
        if line_start and c == "#":
            preproc = True
        line_start = False
        if not preproc:
            code[i] = 1
        i += 1
    return code


# --- the tokenizer -----------------------------------------------------------
# C tokens, longest operators first so `<=` is one token and never two, `->` is
# not a `-`, and `<<` is not a `<`. Run only over maximal runs of CODE, so a
# token can never straddle a comment or a string.
_TOKEN_RE = re.compile(
    r"""
      (?P<id>[A-Za-z_][A-Za-z0-9_]*)
    | (?P<num>0[xX][0-9A-Fa-f]+[uUlL]*
             |(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?[fFuUlL]*)
    | (?P<op><<=|>>=|\.\.\.|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||
             \+=|-=|\*=|/=|%=|&=|\|=|\^=|
             [-+*/%<>=&|^~!?:;,.()\[\]{}])
    | (?P<ws>\s+)
    | (?P<other>.)
    """,
    re.VERBOSE | re.DOTALL,
)


class Tok:
    __slots__ = ("kind", "text", "start", "end", "line")

    def __init__(self, kind, text, start, end, line):
        self.kind = kind
        self.text = text
        self.start = start
        self.end = end
        self.line = line


def tokenize(s, code):
    """Tokens over the CODE regions of s, with 1-based line numbers."""
    # line number for any offset, precomputed as a prefix count of newlines.
    line_of = [0] * (len(s) + 1)
    ln = 1
    for idx, ch in enumerate(s):
        line_of[idx] = ln
        if ch == "\n":
            ln += 1
    line_of[len(s)] = ln

    toks = []
    i, n = 0, len(s)
    while i < n:
        if not code[i]:
            i += 1
            continue
        j = i
        while j < n and code[j]:
            j += 1
        for m in _TOKEN_RE.finditer(s, i, j):
            kind = m.lastgroup
            if kind in ("ws",):
                continue
            toks.append(Tok(kind, m.group(), m.start(), m.end(), line_of[m.start()]))
        i = j
    return toks


# --- the mutation operators --------------------------------------------------
# Each key is an operator or literal as it appears; each value is the list of
# replacements to try. The two most valuable classes for THIS codebase, which is
# mostly validation branches, are the relational/boundary swaps and the boolean
# flip: an off-by-one or an inverted guard is exactly the bug a byte-exact
# protocol ships and a shallow test misses.
ROR = {
    "<": ["<=", ">"],
    "<=": ["<", ">="],
    ">": [">=", "<"],
    ">=": [">", "<="],
    "==": ["!="],
    "!=": ["=="],
}
LCR = {
    "&&": ["||"],
    "||": ["&&"],
}
BOOL = {
    "true": ["false"],
    "false": ["true"],
}

# Keywords a statement-deletion candidate line must not begin with: control flow
# (deleting half of it does not compile, or changes far more than one statement)
# and the common type/qualifier words that start a DECLARATION (deleting a
# declaration leaves its name undefined -- a compile error, not a behaviour
# change). This does not have to be exhaustive; whatever slips through and does
# not compile is counted COMPILE-FAIL and dropped.
_STMT_SKIP_FIRST = {
    "if", "else", "for", "while", "switch", "case", "default", "do",
    "return", "goto", "break", "continue", "typedef", "struct", "union",
    "enum", "static", "const", "extern", "register", "volatile", "inline",
    "void", "char", "short", "int", "long", "float", "double", "signed",
    "unsigned", "size_t", "ssize_t", "bool", "uint8_t", "uint16_t",
    "uint32_t", "uint64_t", "int8_t", "int16_t", "int32_t", "int64_t",
}


class Mutant:
    __slots__ = ("file", "start", "end", "before", "after", "op", "line", "src")

    def __init__(self, file, start, end, before, after, op, line, src):
        self.file = file
        self.start = start
        self.end = end
        self.before = before
        self.after = after
        self.op = op
        self.line = line
        self.src = src

    def sig(self):
        # Identity: file, line, operator, the exact edit, and the normalised
        # source line. The line number makes it PRECISE -- two `return false;` in
        # two functions are two survivors, not one, which a text-only key would
        # merge and then mis-judge. The source text makes it LEGIBLE and catches a
        # re-typed line. The cost is that inserting lines above a survivor shifts
        # its number, so the ledger shows the old entry as stale and the new one
        # as new (same text) -- a visible nudge to re-anchor, not a silent drift.
        norm = re.sub(r"\s+", " ", self.src.strip())
        return "%s::%d::%s::%s>%s::%s" % (
            self.file, self.line, self.op, self.before, self.after, norm)


def _count(toks, text):
    return sum(1 for t in toks if t.kind == "op" and t.text == text)


def _decl_before_assign(lts, assign_ops):
    """True if the tokens before the first assignment operator look like a
    declaration -- two identifiers (type then name), optionally split by `*` or
    `const` -- rather than an lvalue chain (`a`, `a->b`, `a[i]`, `a.b`)."""
    prev_id = False
    for t in lts:
        if t.kind == "op" and t.text in assign_ops:
            return False
        if t.kind == "id":
            if prev_id:
                return True  # two identifiers in a row before `=`
            prev_id = True
        elif t.kind == "op" and t.text in ("*", ):
            pass             # a pointer star does not break the type-name pair
        else:
            prev_id = False
    return False


def line_text(s, line_starts, line):
    a = line_starts[line - 1]
    b = line_starts[line] - 1 if line < len(line_starts) else len(s)
    return s[a:b]


def gen_mutants(path):
    with open(path, "r", encoding="utf-8", errors="surrogateescape") as f:
        s = f.read()
    _register_original(path, s)  # so a signal restores it, not just the finally
    code = classify(s)
    toks = tokenize(s, code)

    line_starts = [0]
    for idx, ch in enumerate(s):
        if ch == "\n":
            line_starts.append(idx + 1)
    line_starts.append(len(s) + 1)

    # brace depth at the start of each line, so statement deletion fires only
    # inside a function body (depth >= 1) and never at file scope.
    depth = 0
    line_depth = {}
    seen_line = 0
    for t in toks:
        if t.line != seen_line:
            line_depth[t.line] = depth
            seen_line = t.line
        if t.kind == "op":
            if t.text == "{":
                depth += 1
            elif t.text == "}":
                depth = max(0, depth - 1)

    out = []

    def emit(start, end, before, after, op, line):
        out.append(Mutant(path, start, end, before, after, op, line,
                          line_text(s, line_starts, line)))

    # 1) operator / boundary / boolean swaps, token-precise.
    for t in toks:
        if t.kind == "op" and t.text in ROR:
            for repl in ROR[t.text]:
                emit(t.start, t.end, t.text, repl, "ROR", t.line)
        elif t.kind == "op" and t.text in LCR:
            for repl in LCR[t.text]:
                emit(t.start, t.end, t.text, repl, "LCR", t.line)
        elif t.kind == "id" and t.text in BOOL:
            for repl in BOOL[t.text]:
                emit(t.start, t.end, t.text, repl, "BOOL", t.line)
        # NO integer-literal operator. It was tried and dropped: mutating every
        # `0`/`1`/`2` (loop inits, buffer offsets, size arguments, default
        # fallbacks) is overwhelmingly equivalent-mutant noise that duplicates
        # what ROR already covers -- the boundaries a comparison actually tests
        # are the comparison OPERATORS, and those ROR moves by one directly. On
        # these two files it added forty-odd mutants and not one gap ROR did not
        # already find, so it is left out to keep the survivor ledger meaningful.

    # 2) statement deletion, line-based. A candidate is one physical line, inside
    #    a function body, whose CODE ends in ';', carries no brace, does not begin
    #    with a control/declaration keyword, and is not a bare declaration
    #    (`type name;`, two identifiers and nothing else). Deleting it blanks the
    #    line and keeps the newline, so every downstream line number is stable.
    by_line = {}
    for t in toks:
        by_line.setdefault(t.line, []).append(t)
    for line, lts in by_line.items():
        if line_depth.get(line, 0) < 1:
            continue
        first, last = lts[0], lts[-1]
        if last.text != ";":
            continue
        joined = s[first.start:last.end]
        if "{" in joined or "}" in joined:
            continue
        # The line must be a whole statement, not one physical line of a
        # multi-line one: a continuation tail (`..., x);` on its own line) starts
        # with `)` or `,` and has unbalanced brackets. Require a starting token
        # that can begin a statement, and balanced () and [] across the line.
        if not (first.kind == "id" or first.text in ("*", "(")):
            continue
        if first.kind == "id" and first.text in _STMT_SKIP_FIRST:
            continue
        if _count(lts, "(") != _count(lts, ")") or _count(lts, "[") != _count(lts, "]"):
            continue
        assign_ops = ("=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=")
        has_call = any(t.kind == "op" and t.text == "(" for t in lts)
        has_assign = any(t.kind == "op" and t.text in assign_ops for t in lts)
        has_incdec = any(t.kind == "op" and t.text in ("++", "--") for t in lts)
        # A declaration-with-initialiser (`oe_json *n = f();`, `int k = 0;`) reads
        # like an assignment but deleting it undefines a name the rest of the
        # block uses -- a compile error, not a behaviour change. Its tell is two
        # identifiers (the type and the variable), optionally split by `*`, before
        # the first `=`; an assignment to an existing lvalue (`n->x = v`, `k = 0`)
        # has only one. Skip the declarations; keep the assignments and the calls.
        if has_assign and _decl_before_assign(lts, assign_ops):
            continue
        if not (has_call or has_assign or has_incdec):
            continue
        a = line_starts[line - 1]
        emit(a, last.end, re.sub(r"\s+", " ", s[a:last.end].strip()),
             "<deleted>", "SDL", line)

    # de-duplicate identical edits (same span, same replacement)
    seen = set()
    uniq = []
    for m in out:
        key = (m.start, m.end, m.after)
        if key in seen:
            continue
        seen.add(key)
        uniq.append(m)
    uniq.sort(key=lambda m: (m.line, m.start))
    return s, uniq


# --- the grader --------------------------------------------------------------
def test_binaries(selectors):
    """(binpath, name) for every tests/t_*.c, ordered so the tests most likely
    to kill a mutant in `selectors` run first -- pure speed, never correctness:
    a survivor is only declared after every one has run and passed."""
    names = sorted(
        os.path.splitext(os.path.basename(p))[0]
        for p in os.listdir("tests")
        if p.startswith("t_") and p.endswith(".c")
    )
    stems = set()
    for sel in selectors:
        base = os.path.splitext(os.path.basename(sel))[0]
        stems.add(base)
        stems.add(base.rstrip("s"))  # encode -> "encoder(s)" match by prefix below

    def rank(name):
        core = name[2:]  # drop "t_"
        for st in stems:
            if st and (st in core or core in st):
                return 0
        if name == "t_replay":
            return 1
        return 2

    ordered = sorted(names, key=lambda nm: (rank(nm), nm))
    return [(os.path.join(OBJDIR, "tests", nm), nm) for nm in ordered]


def make_build(targets):
    try:
        r = subprocess.run(
            ["make", "SAN=1"] + list(targets),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            timeout=BUILD_TIMEOUT,
        )
        return r.returncode == 0
    except subprocess.TimeoutExpired:
        return False  # a wedged compile is set aside like any other build failure


def run_binary(binpath):
    env = dict(os.environ)
    env["OE_ARENA_DEBUG_MALLOC"] = "1"  # the SAN leg's setting, verbatim
    try:
        r = subprocess.run(
            [binpath], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            timeout=RUN_TIMEOUT, env=env,
        )
        return r.returncode == 0  # True = passed (mutant not caught by this one)
    except subprocess.TimeoutExpired:
        return False  # a hang is a failing test


def grade(mutant, orig, tests):
    """Apply, build under SAN, run the tests lazily with early exit, revert.

    Lazily ONE test binary at a time, in the order test_binaries chose: the first
    make rebuilds the mutated object, the archive and that binary; each later one
    only relinks. A mutant killed by the first (or second) test costs one (or two)
    links, not a whole-suite relink -- which is why a per-file sweep is minutes.
    Only a true SURVIVOR pays to build and run every binary, and survivors are
    rare. Correctness is unaffected by the order: a kill by ANY test ends it, and
    a survivor is declared only after ALL of them have passed."""
    if mutant.after == "<deleted>":
        mutated = orig[:mutant.start] + orig[mutant.end:]
    else:
        mutated = orig[:mutant.start] + mutant.after + orig[mutant.end:]
    with open(mutant.file, "w", encoding="utf-8", errors="surrogateescape") as f:
        f.write(mutated)
    try:
        for bp, nm in tests:
            if not make_build([bp]):
                # The mutated object fails to compile (only reachable on the first
                # binary, which is the one that rebuilds it). The compiler killed
                # it; that is no evidence about the tests, so it is set aside.
                return COMPILE_FAIL, None
            if not run_binary(bp):
                return KILLED, nm
        return SURVIVED, None
    finally:
        with open(mutant.file, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(orig)


# --- the accept-list ---------------------------------------------------------
# A committed ledger of survivors a human has already judged. Each data line is a
# signature, optionally followed by `  |||  <tag: reason>`; lines beginning with
# '#' are comments. A survivor whose signature is here is EXPECTED (printed, not
# failed); a survivor whose signature is NOT here fails the run; and a signature
# here that did NOT survive this run is STALE -- the mutant is now killed, so the
# entry is guarding nothing and must be removed. That last rule is the same
# discipline the coverage ledger keeps: a ledger nobody prunes rots into a lie.
def load_accept():
    accepted = {}
    if not os.path.exists(ACCEPT_FILE):
        return accepted
    with open(ACCEPT_FILE, "r", encoding="utf-8", errors="surrogateescape") as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            if "|||" in line:
                sig, reason = line.split("|||", 1)
                accepted[sig.strip()] = reason.strip()
            else:
                accepted[line.strip()] = ""
    return accepted


# --- reporting ---------------------------------------------------------------
def hr():
    print("-" * 78)


# --- signal-safe restore ----------------------------------------------------
# The grade() finally reverts a mutant on any NORMAL exit, but a KILLED process
# (the workflow that launched `make mutate` ending mid-run, a SIGTERM, a Ctrl-C
# between the mutate write and the finally) leaves the source mutated on disk.
# That once shipped a deleted `i++` into src/proto/validate.c. So every original
# is registered the instant it is read, a signal handler restores them all, and
# main() refuses to start on a source tree that is already dirty (which is how a
# survivor from a previous crash would present).
_ORIGINALS = {}  # path -> original bytes-as-str


def _register_original(path, text):
    if path not in _ORIGINALS:
        _ORIGINALS[path] = text


def _restore_all():
    for path, text in _ORIGINALS.items():
        try:
            with open(path, "w", encoding="utf-8", errors="surrogateescape") as f:
                f.write(text)
        except OSError:
            pass


def _on_signal(signum, _frame):
    _restore_all()
    # Re-raise the default so the exit status is honest about being signalled.
    signal.signal(signum, signal.SIG_DFL)
    os.kill(os.getpid(), signum)


def main(argv):
    os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

    for _sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        try:
            signal.signal(_sig, _on_signal)
        except (ValueError, OSError):
            pass  # not on the main thread / not supported here

    do_list = False
    cap = None
    selectors = []
    it = iter(argv)
    for a in it:
        if a == "--list":
            do_list = True
        elif a == "--max":
            cap = int(next(it))
        elif a.startswith("--max="):
            cap = int(a.split("=", 1)[1])
        elif a.startswith("-"):
            print("mutate: unknown flag %r" % a, file=sys.stderr)
            return 2
        else:
            selectors.append(a)

    # resolve selectors to files. A selector may be a path or a substring.
    all_c = []
    for root, _dirs, files in os.walk("src"):
        for fn in files:
            if fn.endswith(".c"):
                all_c.append(os.path.join(root, fn))
    if not selectors:
        files = [f for f in DEFAULT_FILES if os.path.exists(f)]
    else:
        files = []
        for sel in selectors:
            if os.path.exists(sel):
                files.append(sel)
            else:
                hits = sorted(p for p in all_c if sel in p)
                if not hits:
                    print("mutate: no source file matches %r" % sel, file=sys.stderr)
                    return 2
                files.extend(hits)
    # de-dup, keep order
    seen = set()
    files = [f for f in files if not (f in seen or seen.add(f))]

    # Refuse to start on a target file that is already modified. A survivor left
    # by a crashed previous run presents exactly this way, and mutating on top of
    # it would both hide the leftover and corrupt the diff. `git` is advisory --
    # if it is absent we proceed rather than fail a checkout-less use.
    try:
        dirty = subprocess.run(
            ["git", "status", "--porcelain", "--"] + files,
            capture_output=True, text=True, timeout=20,
        ).stdout.strip()
        if dirty:
            print("mutate: a target file is already modified -- refusing to run.",
                  file=sys.stderr)
            print("        A survivor left by an interrupted run presents this way;"
                  " restore it first:", file=sys.stderr)
            for line in dirty.splitlines():
                print("          %s" % line, file=sys.stderr)
            print("        `git checkout --` the file(s), or commit intended edits,"
                  " then re-run.", file=sys.stderr)
            return 2
    except (OSError, subprocess.SubprocessError):
        pass  # no git / not a work tree: proceed, the signal handler still guards

    print("mutate -- %s" % os.getcwd())
    print("grader: make SAN=1 + each test under OE_ARENA_DEBUG_MALLOC=1 "
          "(the second leg of `make test`)")
    print("files : %s" % ", ".join(files))
    print()

    # --- list mode: show the mutants, build nothing -------------------------
    if do_list:
        total = 0
        for path in files:
            _s, muts = gen_mutants(path)
            if cap is not None:
                muts = muts[:cap]
            print("%s -- %d mutants" % (path, len(muts)))
            for m in muts:
                print("  %s:%d  [%-5s] %s -> %s   | %s"
                      % (m.file, m.line, m.op, m.before, m.after, m.src.strip()))
            total += len(muts)
            print()
        print("mutate --list: %d mutants across %d file(s); nothing built." % (total, len(files)))
        return 0

    # --- a green SAN baseline is a precondition -----------------------------
    print("baseline: building the SAN suite and confirming it is green before mutating...")
    tests_all = test_binaries(files)
    if not make_build([bp for bp, _ in tests_all]):
        print("mutate: the SAN suite does not BUILD clean; cannot grade against a broken baseline.")
        return 2
    red = [nm for bp, nm in tests_all if not run_binary(bp)]
    if red:
        print("mutate: the SAN baseline is NOT green (%s failed). A mutation score "
              "against a red suite is meaningless." % ", ".join(red))
        return 2
    print("baseline: SAN suite green (%d binaries)." % len(tests_all))
    print()

    accept = load_accept()
    used_accept = set()
    grand = {"killed": 0, "survived": 0, "compile": 0}
    all_survivors = []       # (mutant, accepted_reason_or_None)
    new_survivors = []       # survivors not on the accept-list

    for path in files:
        orig, muts = gen_mutants(path)
        if cap is not None:
            muts = muts[:cap]
        tests = test_binaries([path])
        print("=" * 78)
        print("%s -- %d mutants (SAN grader, lazy kill)" % (path, len(muts)))
        hr()
        k = sv = cf = 0
        survivors = []
        for idx, m in enumerate(muts, 1):
            verdict, killer = grade(m, orig, tests)
            if verdict == KILLED:
                k += 1
                mark = "."
            elif verdict == COMPILE_FAIL:
                cf += 1
                mark = "x"
            else:
                sv += 1
                mark = "S"
                survivors.append(m)
            sys.stdout.write(mark)
            sys.stdout.flush()
            if idx % 60 == 0:
                sys.stdout.write("\n")
        if len(muts) % 60 != 0:
            sys.stdout.write("\n")
        print()
        scored = k + sv
        score = (100.0 * k / scored) if scored else 100.0
        print("killed %d   survived %d   compile-fail %d   -> mutation score %.1f%% "
              "(killed / (killed+survived))" % (k, sv, cf, score))
        if survivors:
            hr()
            print("SURVIVORS (a mutation no test killed -- a real gap OR an equivalent mutant):")
            for m in survivors:
                sig = m.sig()
                reason = accept.get(sig)
                if reason is not None:
                    used_accept.add(sig)
                    tag = "  [accepted: %s]" % reason if reason else "  [accepted]"
                else:
                    new_survivors.append(m)
                    tag = "  <-- NEW, not on the accept-list"
                all_survivors.append((m, reason))
                print("  %s:%d  [%s]  %s -> %s%s"
                      % (m.file, m.line, m.op, m.before, m.after, tag))
                print("      | %s" % m.src.strip())
                if reason is None:
                    print("      accept-list signature (paste into %s with a reason):" % ACCEPT_FILE)
                    print("      %s  |||  equivalent: WHY  (or) gap: WHY-NOT-EQUIVALENT" % sig)
        grand["killed"] += k
        grand["survived"] += sv
        grand["compile"] += cf
        print()

    # --- the comparison, done here and not in check.sh ----------------------
    print("=" * 78)
    ktot, stot, ctot = grand["killed"], grand["survived"], grand["compile"]
    scored = ktot + stot
    score = (100.0 * ktot / scored) if scored else 100.0
    print("mutate: %d killed, %d survived, %d compile-fail across %d file(s); "
          "overall score %.1f%%." % (ktot, stot, ctot, len(files), score))

    # STALE detection is scoped to the files this run actually swept, and skipped
    # entirely under --max: an accept-list entry for a file we did not mutate, or
    # for a mutant a capped run never reached, is not evidence the mutant is now
    # killed. Without this scoping, `make mutate MUT=encode` would call every
    # validate.c entry stale, and `MUTMAX=20` would call everything past 20 stale.
    swept = set(files)
    if cap is not None:
        stale = []
    else:
        stale = sorted(sig for sig in accept
                       if sig not in used_accept and sig.split("::", 1)[0] in swept)
    rc = 0
    if new_survivors:
        rc = 1
        print()
        print("mutate: %d SURVIVOR(S) NOT ON THE ACCEPT-LIST. Each is a mutation the "
              "tests do not kill." % len(new_survivors))
        print("        Write a test that kills it, or -- if it is provably equivalent "
              "-- add its signature")
        print("        to %s with a reason. Do not add a real gap silently." % ACCEPT_FILE)
    if stale:
        rc = 1
        print()
        print("mutate: %d ACCEPT-LIST ENTRY(IES) NO LONGER SURVIVE -- the mutant is now "
              "killed, so the" % len(stale))
        print("        entry guards nothing. Remove it from %s:" % ACCEPT_FILE)
        for sig in stale:
            print("        %s" % sig)
    if rc == 0:
        if all_survivors:
            print("mutate: every survivor is on the accept-list; no new gap.")
        else:
            print("mutate: no survivors -- every mutant was killed by a test.")
    return rc


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        sys.exit(130)
