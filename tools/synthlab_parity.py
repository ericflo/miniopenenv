#!/usr/bin/env python3
# =============================================================================
# tools/synthlab_parity.py — the synth lab, graded against the grammar of the
# datasets it was written from.
#
# WHAT THIS IS      One grammar per family — every keyword, separator,
#                   operation, gate and rule spelling, both vocabularies, both
#                   query forms — and both sides parsed under it. One side is
#                   the 100 saved rows pulled out of the published
#                   ericflo/{dyna,inducto,logic,filtro}-50M datasets, stripped
#                   to their generator's own evaluation form with their
#                   generator's own rsplit. The other side is a running
#                   arcade server, reset a thousand times over HTTP.
#
# WHAT IT CLAIMS    GRAMMAR PARITY, and only that: an `input_text` this env
#                   mints parses under the same grammar a published row does.
#                   NOT byte equality with any frozen row, and NOT that seed N
#                   reproduces row N — nothing in this repository replays
#                   Python's Mersenne Twister, and a seed is not a row id.
#
# THE KNOB LINE     The second thing it prints, and the wing's whole point in
#                   one measurement. The frozen files label every row 1, 2 or
#                   3 and then draw the knobs from ONE default range whatever
#                   the label says (generate_curriculum.py calls
#                   generate_sample() with no arguments), so `difficulty` there
#                   is a column you can read. Here it is a control that moves,
#                   and both sides of that sentence are measured below rather
#                   than asserted.
#
# --prove           The three deeper checks, which the recording does not need
#                   but a review does: (1) same seed and difficulty twice is
#                   byte-identical and 1000 fresh seeds are 1000 distinct
#                   tasks, at a measured rate over the wire; (2) an
#                   INDEPENDENT oracle — built out of reference/synthlm's own
#                   semantics, imported, not reimplemented — reads each
#                   `input_text`, computes the answer, and plays it back over
#                   a real WebSocket, where the env must pay 1; (3) the fifty
#                   tasks per family the commission asks for, spread across
#                   seeds and difficulties, parsed one at a time.
#
# NOT PART OF `make check`. It needs reference/synthlm, and reference/ is
# gitignored — it is the owner's own repository and none of it is vendored
# here. tools/arcade.sh calls this from the recorder and prints, in writing,
# why the section is empty on a clone that has no reference tree.
#
#   python3 tools/synthlab_parity.py dyna reference/.../dyna.json http://127.0.0.1:8821
#   python3 tools/synthlab_parity.py logic <rows.json> <url> --prove
#
# Exit status: 0 when every row and every minted task parsed (and, under
# --prove, when every oracle answer was paid). Non-zero otherwise.
# =============================================================================

import argparse
import base64
import json
import os
import socket
import struct
import sys
import time
import urllib.request

# --- the two transports -------------------------------------------------------
# HTTP for minting (POST /reset is all the grammar side needs, and WART-01 says
# that transport holds no episode anyway), a hand-rolled WebSocket for the
# oracle round trip, which needs reset and step to reach the same env instance.


def http_reset(url, params, timeout=10.0):
    body = json.dumps(params).encode()
    req = urllib.request.Request(url + "/reset", data=body,
                                 headers={"Content-Type": "application/json"},
                                 method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read())["observation"]


class WS(object):
    """RFC 6455 client, text frames only, one message in flight. Sixty lines
    beats a dependency: this file must run on a stranger's python3 with
    nothing installed."""

    def __init__(self, url, timeout=15.0):
        host, port, _ = _split(url)
        self.sock = socket.create_connection((host, port), timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall(
            ("GET /ws HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\n"
             "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
             "Sec-WebSocket-Version: 13\r\n\r\n" % (host, port, key)).encode())
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise IOError("websocket handshake closed early")
            self.buf += chunk
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        if b"101" not in head.split(b"\r\n")[0]:
            raise IOError("websocket upgrade refused: %r" % head.split(b"\r\n")[0])
        # No greeting is read here, and that is not an omission: src/server/
        # conn.c sends a frame on upgrade ONLY to refuse the session (WART-10 —
        # the handshake is already accepted by then, so the refusal is a frame
        # and not a status). An accepted socket says nothing until it is asked.

    def _need(self, n):
        while len(self.buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise IOError("websocket closed")
            self.buf += chunk

    def recv(self):
        self._need(2)
        b1, b2 = self.buf[0], self.buf[1]
        n = b2 & 0x7F
        off = 2
        if n == 126:
            self._need(4)
            n = struct.unpack("!H", self.buf[2:4])[0]
            off = 4
        elif n == 127:
            self._need(10)
            n = struct.unpack("!Q", self.buf[2:10])[0]
            off = 10
        self._need(off + n)
        payload = self.buf[off:off + n]
        self.buf = self.buf[off + n:]
        if (b1 & 0x0F) == 0x8:
            raise IOError("websocket close frame")
        return payload.decode("utf-8")

    def send(self, text):
        data = text.encode("utf-8")
        mask = os.urandom(4)
        n = len(data)
        if n < 126:
            head = struct.pack("!BB", 0x81, 0x80 | n)
        elif n < 65536:
            head = struct.pack("!BBH", 0x81, 0x80 | 126, n)
        else:
            head = struct.pack("!BBQ", 0x81, 0x80 | 127, n)
        masked = bytes(c ^ mask[i % 4] for i, c in enumerate(data))
        self.sock.sendall(head + mask + masked)

    def call(self, kind, data=None):
        msg = {"type": kind}
        if data is not None:
            msg["data"] = data
        self.send(json.dumps(msg))
        return json.loads(self.recv())

    def close(self):
        try:
            self.send(json.dumps({"type": "close"}))
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


def _split(url):
    rest = url.split("://", 1)[-1]
    path = "/"
    if "/" in rest:
        rest, tail = rest.split("/", 1)
        path = "/" + tail
    host, _, port = rest.partition(":")
    return host, int(port or "80"), path


# --- the four grammars --------------------------------------------------------
# Each parser takes one `input_text` in the generator's EVALUATION form and
# returns the knobs it read, or raises Bad with the first thing that was wrong.
# The rule is deliberately unforgiving: a separator with the wrong number of
# spaces, an op spelled REVERSE_SEGMENT instead of REVERSE, a gate whose
# operand is not yet defined, a stream-B name in stream A — all of them are a
# parse failure, because a grammar that accepts those is not the grammar the
# published rows are in.


class Bad(Exception):
    pass


def _need(cond, why):
    if not cond:
        raise Bad(why)


def _int(tok, why):
    _need(tok.isdigit() and (tok == "0" or tok[0] != "0"), why)
    return int(tok)


DYNA_OPS = ("SWAP", "ROTATE_LEFT", "ROTATE_RIGHT", "REVERSE")


def _names(n):
    """task_dyna.py's _generate_element_names, which grows past Z."""
    out = []
    for i in range(n):
        out.append(chr(ord("A") + i) if i < 26
                   else "%s%d" % (chr(ord("A") + (i // 26) - 1), i % 26))
    return out


def parse_dyna(text):
    parts = text.split(" || ")
    _need(len(parts) == 3, "expected three ` || ` sections, got %d" % len(parts))
    _need(parts[0].startswith("STATE ["), "section 1 is not `STATE [`")
    _need(parts[0].endswith("]"), "STATE section does not close its bracket")
    state = parts[0][len("STATE ["):-1].split(", ")
    size = len(state)
    _need(sorted(state) == sorted(_names(size)),
          "STATE is not a permutation of the first %d element names" % size)

    _need(parts[1].startswith("OPS "), "section 2 is not `OPS `")
    ops = parts[1][len("OPS "):].split(" | ")
    _need(len(ops) >= 1 and ops[0] != "", "OPS section is empty")
    for op in ops:
        _need(op.endswith(")"), "op %r does not close its paren" % op)
        head, _, args = op[:-1].partition("(")
        _need(head in DYNA_OPS, "unknown operation %r" % head)
        a = args.split(",")
        if head in ("ROTATE_LEFT", "ROTATE_RIGHT"):
            _need(len(a) == 1, "%s takes one argument, got %r" % (head, args))
            k = _int(a[0], "%s argument %r is not a bare integer" % (head, a[0]))
            _need(1 <= k <= size - 1, "%s(%d) out of 1..%d" % (head, k, size - 1))
        else:
            _need(len(a) == 2, "%s takes two arguments, got %r" % (head, args))
            i = _int(a[0], "%s first argument %r is not a bare integer" % (head, a[0]))
            j = _int(a[1], "%s second argument %r is not a bare integer" % (head, a[1]))
            _need(0 <= i < size and 0 <= j < size,
                  "%s(%d,%d) indexes outside 0..%d" % (head, i, j, size - 1))
            _need(i != j, "%s(%d,%d) repeats an index; the spec samples two" % (head, i, j))
            if head == "REVERSE":
                _need(i < j, "REVERSE(%d,%d) is unsorted; the spec sorts the pair" % (i, j))

    q = parts[2]
    _need(q.endswith(" ->"), "the text does not end `->` (this is the eval form)")
    q = q[:-3]
    _need(q.startswith("QUERY "), "section 3 is not `QUERY `")
    q = q[len("QUERY "):]
    kind, _, arg = q.partition(" ")
    _need(kind in ("position", "element"), "unknown query form %r" % kind)
    if kind == "position":
        p = _int(arg, "query position %r is not a bare integer" % arg)
        _need(0 <= p < size, "query position %d outside 0..%d" % (p, size - 1))
    else:
        _need(arg in state, "query element %r is not in the state" % arg)
    return {"state_size": size, "num_ops": len(ops), "query": kind}


IN_VOCAB = [chr(ord("A") + i) for i in range(10)]


def _seq(tok, what):
    _need(tok.startswith("[") and tok.endswith("]"), "%s is not bracketed: %r" % (what, tok))
    body = tok[1:-1]
    seq = body.split(" ") if body else []
    for c in seq:
        _need(c in IN_VOCAB, "%s holds %r, outside the ten-letter vocabulary" % (what, c))
    return seq


def parse_inducto(text):
    parts = text.split(" | ")
    _need(len(parts) >= 2, "expected at least one example and a query")
    shots = len(parts) - 1
    examples = []
    for i, p in enumerate(parts[:-1], 1):
        pre = "Ex%d: " % i
        _need(p.startswith(pre), "example %d is not headed %r: %r" % (i, pre, p[:12]))
        halves = p[len(pre):].split(" -> ")
        _need(len(halves) == 2, "example %d is not `[in] -> [out]`" % i)
        src = _seq(halves[0], "example %d input" % i)
        dst = _seq(halves[1], "example %d output" % i)
        _need(4 <= len(src) <= 12, "example %d input length %d outside 4..12" % (i, len(src)))
        examples.append((src, dst))
    q = parts[-1]
    _need(q.endswith(" ->"), "the text does not end `->` (this is the eval form)")
    _need(q.startswith("Query: "), "the last section is not `Query: `")
    query = _seq(q[len("Query: "):-3], "query")
    _need(4 <= len(query) <= 12, "query length %d outside 4..12" % len(query))
    return {"num_examples": shots, "examples": examples, "query": query}


LOGIC_GATES = ("AND", "OR", "XOR", "NAND", "NOR", "NOT")


def parse_logic(text):
    parts = text.split(" || ")
    _need(len(parts) == 3, "expected three ` || ` sections, got %d" % len(parts))
    _need(parts[0].startswith("INPUTS "), "section 1 is not `INPUTS `")
    vals = {}
    order = parts[0][len("INPUTS "):].split(" ")
    for i, a in enumerate(order):
        name, _, v = a.partition("=")
        _need(name == "x%d" % i, "input %d is named %r, not %r" % (i, name, "x%d" % i))
        _need(v in ("0", "1"), "input %s carries %r, not a bit" % (name, v))
        vals[name] = int(v)
    ni = len(order)

    _need(parts[1].startswith("GATES "), "section 2 is not `GATES `")
    gates = parts[1][len("GATES "):].split(" | ")
    _need(gates and gates[0] != "", "GATES section is empty")
    xor = 0
    parsed = []
    for k, g in enumerate(gates):
        name, _, rhs = g.partition("=")
        _need(name == "g%d" % k, "gate %d is named %r, not %r" % (k, name, "g%d" % k))
        _need(rhs.endswith(")"), "gate %s does not close its paren" % name)
        kind, _, args = rhs[:-1].partition("(")
        _need(kind in LOGIC_GATES, "gate %s has unknown type %r" % (name, kind))
        ops = args.split(",")
        _need(len(ops) == (1 if kind == "NOT" else 2),
              "gate %s=%s takes %d operand(s), got %r"
              % (name, kind, 1 if kind == "NOT" else 2, args))
        for o in ops:
            _need(o in vals, "gate %s reads %r, which is not defined above it" % (name, o))
        xor += 1 if kind == "XOR" else 0
        parsed.append((name, kind, ops))
        vals[name] = _gate(kind, [vals[o] for o in ops])

    q = parts[2]
    _need(q.endswith(" ->"), "the text does not end `->` (this is the eval form)")
    q = q[len("QUERY "):-3] if q.startswith("QUERY ") else None
    _need(q is not None, "section 3 is not `QUERY `")
    _need(q == "g%d" % (len(gates) - 1),
          "the query names %r, not the last gate %r" % (q, "g%d" % (len(gates) - 1)))
    return {"num_inputs": ni, "num_gates": len(gates), "xor_count": xor,
            "values": vals, "gates": parsed, "query": q}


def _gate(kind, xs):
    if kind == "AND":
        return 1 if all(xs) else 0
    if kind == "OR":
        return 1 if any(xs) else 0
    if kind == "XOR":
        return xs[0] ^ xs[1]
    if kind == "NAND":
        return 0 if all(xs) else 1
    if kind == "NOR":
        return 0 if any(xs) else 1
    return 1 - xs[0]


VOCAB_A = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta",
           "iota", "kappa", "lambda", "mu", "nu", "xi", "omicron", "pi", "rho",
           "sigma", "tau", "upsilon"]
VOCAB_B = ["red", "blue", "green", "yellow", "orange", "purple", "pink", "black",
           "white", "gray", "brown", "cyan", "magenta", "lime", "navy", "teal",
           "maroon", "olive", "silver", "gold"]


def parse_filtro(text):
    parts = text.split(" || ")
    _need(len(parts) == 2, "expected two ` || ` sections, got %d" % len(parts))
    _need(parts[0].startswith("EDGES "), "section 1 is not `EDGES `")
    edges = parts[0][len("EDGES "):].split(" | ")
    cyc = {"A": {}, "B": {}}
    order = []
    for e in edges:
        pre, _, body = e.partition(":")
        _need(pre in ("A", "B"), "edge %r carries no A:/B: stream prefix" % e)
        src, arrow, dst = body.partition("->")
        _need(arrow == "->", "edge %r is not `src->dst`" % e)
        vocab = VOCAB_A if pre == "A" else VOCAB_B
        _need(src in vocab, "%s-edge source %r is not in that stream's vocabulary" % (pre, src))
        _need(dst in vocab, "%s-edge target %r is not in that stream's vocabulary" % (pre, dst))
        _need(src not in cyc[pre], "%s:%s is given two successors" % (pre, src))
        cyc[pre][src] = dst
        order.append(pre)
    n = len(cyc["A"])
    _need(len(cyc["B"]) == n, "the streams carry %d and %d edges" % (n, len(cyc["B"])))
    for s in ("A", "B"):
        vocab = VOCAB_A if s == "A" else VOCAB_B
        _need(sorted(cyc[s]) == sorted(vocab[:n]),
              "stream %s does not use exactly the first %d names of its vocabulary" % (s, n))
        _need(sorted(cyc[s].values()) == sorted(vocab[:n]),
              "stream %s is not a permutation" % s)
        seen, cur = 1, cyc[s][vocab[0]]
        while cur != vocab[0]:
            cur = cyc[s][cur]
            seen += 1
        _need(seen == n, "stream %s is %d disjoint cycles, not one ring" % (s, n // max(seen, 1)))

    q = parts[1]
    _need(q.endswith(" ->"), "the text does not end `->` (this is the eval form)")
    _need(q.startswith("QUERY A:"), "section 2 is not `QUERY A:`")
    body = q[len("QUERY A:"):-3]
    start, _, hops = body.partition(" hops=")
    _need(start in cyc["A"], "query start %r is not a stream-A node" % start)
    k = _int(hops, "hops=%r is not a bare integer" % hops)
    _need(k >= 1, "hops=%d is not positive" % k)
    # THE PATTERN IS DESCRIBED, NOT GRADED, and the distinction is worth the
    # comment. `alternating` is exact — strict A B A B, and 447 of 447 declared
    # ones measured that way. The other two are not separable from the text:
    # a `blocked` deal whose stream runs out mid-run leaves a run of one, which
    # reads as `random`, and a uniform shuffle of 2n edges lands on all-runs-of-
    # two now and then, which reads as `blocked`. So this label is here for the
    # knob line's benefit and nothing in the verdict depends on it; what IS
    # graded above is the part that has one right answer — two disjoint
    # vocabularies, n edges each, one ring per stream.
    pattern = "alternating"
    if order != ["A", "B"] * n:
        runs = []
        for p in order:
            if runs and runs[-1][0] == p:
                runs[-1][1] += 1
            else:
                runs.append([p, 1])
        pattern = "blocked" if all(r[1] >= 2 for r in runs[:-1]) else "random"
    return {"num_nodes": n, "num_hops": k, "pattern": pattern,
            "cycle_a": cyc["A"], "query_start": start}


GRAMMAR = {"dyna": parse_dyna, "inducto": parse_inducto,
           "logic": parse_logic, "filtro": parse_filtro}


# --- the .py's own rsplit, so the rows arrive in the form the env mints -------
# Each generator has a generate_evaluation_sample that strips the answer out of
# a training row. These four lines are those four strips, and nothing else is
# done to a saved row: if the grammar has to be relaxed to admit one, the
# grammar is wrong.


def to_eval(family, text):
    if family == "dyna":                      # task_dyna.py:235-243
        parts = text.split(" || ")
        return "%s || %s || %s" % (parts[0], parts[1],
                                   parts[2].split(" | ")[0].rsplit(" ", 1)[0])
    if family == "inducto":                   # task_inducto.py:486
        return text.rsplit(" [", 1)[0]
    return text.rsplit(" ", 1)[0]             # task_logic.py:276, task_filtro.py:258


# --- the independent oracle ---------------------------------------------------
# reference/synthlm IMPORTED, not reimplemented: the answer this file computes
# comes out of the owner's own transformation classes and gate table, applied
# to a text our C server wrote. Then it is played back over a socket, where the
# env — which computed its own answer at reset, from no file — must pay 1.


def _synthlm():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, "reference")
    if root not in sys.path:
        sys.path.insert(0, os.path.abspath(root))
    from synthlm.task_dyna import DynaTask, DynaConfig
    from synthlm.task_filtro import FiltroTask, FiltroConfig
    from synthlm.task_inducto import InductoTask, InductoConfig
    from synthlm.task_logic import LogicTask, LogicConfig, GateType
    return {"dyna": DynaTask(DynaConfig()), "filtro": FiltroTask(FiltroConfig()),
            "inducto": InductoTask(InductoConfig(vocab_size=10)),
            "logic": LogicTask(LogicConfig()), "GateType": GateType}


def oracle_dyna(lab, text):
    """Replay the ops with task_dyna.py's own _apply_operation."""
    parts = text.split(" || ")
    state = parts[0][len("STATE ["):-1].split(", ")
    for op in parts[1][len("OPS "):].split(" | "):
        head, _, args = op[:-1].partition("(")
        a = [int(x) for x in args.split(",")]
        name = "REVERSE_SEGMENT" if head == "REVERSE" else head
        state = lab["dyna"]._apply_operation(state, name, a)
    q = parts[2][len("QUERY "):-3]
    kind, _, arg = q.partition(" ")
    return state[int(arg)] if kind == "position" else str(state.index(arg))


def oracle_logic(lab, text):
    """Evaluate with task_logic.py's own _evaluate_gate, gate by gate."""
    gt = lab["GateType"]
    parts = text.split(" || ")
    vals = {}
    for a in parts[0][len("INPUTS "):].split(" "):
        k, _, v = a.partition("=")
        vals[k] = int(v)
    for g in parts[1][len("GATES "):].split(" | "):
        name, _, rhs = g.partition("=")
        kind, _, args = rhs[:-1].partition("(")
        vals[name] = lab["logic"]._evaluate_gate(gt(kind),
                                                 [vals[o] for o in args.split(",")])
    return str(vals[parts[2][len("QUERY "):-3]])


def oracle_filtro(lab, text):
    """Follow stream A with task_filtro.py's own _follow_path. Stream B is read
    into nothing: suppressing it is the task, so the oracle suppresses it."""
    parts = text.split(" || ")
    cyc = {}
    for e in parts[0][len("EDGES "):].split(" | "):
        pre, _, body = e.partition(":")
        if pre == "A":
            src, _, dst = body.partition("->")
            cyc[src] = dst
    body = parts[1][len("QUERY A:"):-3]
    start, _, hops = body.partition(" hops=")
    return lab["filtro"]._follow_path(cyc, start, int(hops))


def inducto_pool(lab):
    """THE FIFTY-TWO, EVERY ONE OF THEM BUILT OUT OF reference/synthlm ITSELF.

    task_inducto.py's own 26 rule objects come first, by the name IT gives them.
    Then the 26 arcade/inducto.c adds — and this is the construction that file's
    header promises in writing: every addition is either one of synthlm's own
    classes with a different argument (RotateLeftRule(3), ReverseSegmentsRule(4))
    or synthlm's own CompositeRule over two of them. So the table below is a
    TABLE — pairs of the owner's classes — and not a second implementation of
    anything. Nothing here defines a transformation; if it did, the oracle would
    be checking this repository against itself.

    The review found this missing: the prover carried the 26 only, so the 26
    twins had no producer, every candidate died against the shots, and --prove
    printed `oracle '<no consistent rule>'` on half its inducto spots. A promise
    in a header that no code keeps is the defect, so the assert at the bottom is
    part of the fix: a rulebook edit that this table does not follow fails loudly
    instead of degrading into that string."""
    from synthlm.task_inducto import (CaesarShiftRule, CompositeRule, DropFirstRule,
                                      DropLastRule, DuplicateEachRule,
                                      InterleaveHalvesRule, MirrorRule,
                                      RemoveDuplicatesRule, ReverseRule,
                                      ReverseSegmentsRule, RotateLeftRule,
                                      RotateRightRule, SortRule, SwapPairsRule,
                                      TakeEveryNthRule)
    pool = {}
    for rules in lab["inducto"].rules_by_complexity.values():
        for r in rules:
            pool[r.get_name()] = r

    voc = lab["inducto"].vocab
    rev, sortr, swap, dedup = ReverseRule(), SortRule(), SwapPairsRule(), RemoveDuplicatesRule()
    dup, zipr, mirror = DuplicateEachRule(), InterleaveHalvesRule(), MirrorRule()
    rot1, caesar1 = RotateLeftRule(1), CaesarShiftRule(1, voc)
    for r in (
        # complexity 1 — the ten twins
        RotateLeftRule(3), RotateRightRule(3),
        CompositeRule(DropFirstRule(1), rot1), CompositeRule(DropLastRule(1), rot1),
        CompositeRule(DropFirstRule(1), DropLastRule(1)),
        CompositeRule(DropFirstRule(2), rot1), CompositeRule(DropLastRule(2), rot1),
        CompositeRule(dup, rev), CompositeRule(dup, rot1),
        CompositeRule(dup, RotateRightRule(1)),
        # complexity 2 — ten more
        CompositeRule(sortr, rev), CompositeRule(zipr, rev),
        CompositeRule(TakeEveryNthRule(2, 0), rev),
        CompositeRule(TakeEveryNthRule(2, 0), caesar1),
        CompositeRule(TakeEveryNthRule(2, 1), rev),
        CompositeRule(TakeEveryNthRule(2, 1), caesar1),
        CompositeRule(TakeEveryNthRule(3, 0), rev),
        CompositeRule(TakeEveryNthRule(3, 0), caesar1),
        CompositeRule(dedup, rev), CompositeRule(rev, mirror),
        # complexity 3 — six more
        ReverseSegmentsRule(4), CompositeRule(ReverseSegmentsRule(3), caesar1),
        CompositeRule(swap, caesar1), CompositeRule(sortr, rot1),
        CompositeRule(DropLastRule(1), rev), CompositeRule(DropFirstRule(1), swap),
    ):
        pool[r.get_name()] = r
    if len(pool) != 52:
        raise SystemExit("inducto_pool built %d rules, not the env's 52: %s"
                         % (len(pool), sorted(pool)))
    return pool


def oracle_inducto(pool, text):
    """INDUCE, then apply. Every one of synthlm's 26 rule objects is tried
    against the shown examples; the ones that reproduce every output are the
    candidates, and their answers for the query are collected."""
    got = parse_inducto(text)
    answers = []
    for name, r in pool.items():
        if all(r.apply(list(src)) == list(dst) for src, dst in got["examples"]):
            answers.append((name, " ".join(r.apply(list(got["query"])))))
    return got, answers


def inducto_named(pool, text, name):
    """The STRICT check, which is what a tie is graded by. The env names its
    hidden rule once the episode is over; take synthlm's rule of that name,
    demand it reproduce every example the env printed, and demand its answer
    for the query be the one the env is about to grade against. A tie in which
    the shots left two rules alive is a property of the TASK, not a
    disagreement about semantics — but it may not be a place where a bug can
    hide, so the named rule is checked all the way through."""
    got = parse_inducto(text)
    r = pool.get(name)
    if r is None:
        return None, "the env named %r, which is not one of synthlm's 26 rules" % name
    for i, (src, dst) in enumerate(got["examples"], 1):
        if r.apply(list(src)) != list(dst):
            return None, "synthlm's %s does not reproduce the env's own example %d" % (name, i)
    return " ".join(r.apply(list(got["query"]))), None


def prove_dyna(lab, ws, obs):
    """DYNA IS THE WING'S ONE MULTI-STEP ENVIRONMENT, and this is the walk the
    review found missing. An episode asks three queries of one arrangement, one
    graded step each, and `answer` and `final_state` stay empty until the third
    is paid — so reading the reveal after ONE step, which is what this file used
    to do, gets the empty string on every task and scores 0/20 while the env is
    quietly paying reward 1. So the episode is walked to `done`: every query is
    answered with synthlm's own _apply_operation replay of that step's own
    prompt, every step's reward is demanded, and the reveal is checked at the end
    — the third answer AND the whole final arrangement, which is the only object
    all three answers can be re-derived from.

    Returns the same four things the single-step families return, so the caller's
    verdict is one piece of code: the third query's answer both ways, the worst
    reward of the three, and a reason if the reveal disagreed with the replay."""
    played, reward, why = [], 1, None
    while True:
        mine = oracle_dyna(lab, obs["input_text"])
        played.append((obs["input_text"], mine))
        frame = ws.call("step", {"answer": mine})["data"]
        reward = min(reward, 1 if frame["reward"] == 1 else 0)
        obs = frame["observation"]
        if frame.get("done"):
            break
        if len(played) > 8:
            return played[-1][1], "", 0, "the episode did not end in eight steps"
    if len(played) != 3:
        why = "the episode graded %d queries, not three" % len(played)
    # The reveal, re-derived: every query this episode asked, answered off the
    # final arrangement the env printed, must be the answer the replay played.
    state = obs.get("final_state", "")
    if not why and state.startswith("[") and state.endswith("]"):
        st = [t.strip() for t in state[1:-1].split(",")]
        for text, mine in played:
            q = text.split(" || ")[2][len("QUERY "):-3]
            kind, _, arg = q.partition(" ")
            got = st[int(arg)] if kind == "position" else str(st.index(arg))
            if got != mine:
                why = ("`final_state` %s answers %r with %r where the replay played %r"
                       % (state, q, got, mine))
                break
    elif not why:
        why = "the episode ended with no `final_state` to check the replay against"
    return played[-1][1], obs.get("answer", ""), reward, why


ORACLE = {"dyna": oracle_dyna, "logic": oracle_logic, "filtro": oracle_filtro}


# --- knobs --------------------------------------------------------------------
# The four knob keys per family, and the presets each .py's generate_dataset
# spells, so the env side can be read against what it claims rather than
# against a number typed here twice.

KNOBS = {"dyna": ("state_size", "num_ops"),
         "inducto": ("num_examples",),
         "logic": ("num_inputs", "num_gates", "xor_count"),
         "filtro": ("num_nodes", "num_hops")}

PRESETS = {
    # THE OP COLUMN IS RAISED AND THE LABEL SAYS SO (CHARTER §2d). The .py's own
    # presets are 5-10 / 10-20 / 20-50; this env draws 20-30 / 25-40 / 40-60,
    # because a short run of permutations does not mix and a reader that sums the
    # rotations and ignores SWAP and REVERSE beat chance by 11.4 points at the
    # spec's difficulty 1 — and by 3.9 on the published rows, which draw shorter
    # runs still. The label quotes what this env ships, so the measured num_ops
    # span two lines above agrees with it.
    "dyna": ["state 5-7, ops 20-30", "state 8-12, ops 25-40", "state 13-20, ops 40-60"],
    "inducto": ["4-6 shots, complexity 1", "2-4 shots, complexity 1-2",
                "1-3 shots, complexity 2-3"],
    "logic": ["inputs 3-4, cone 4-6, depth 2-3, xor .10",
              "inputs 4-5, cone 7-10, depth 3-5, xor .30",
              "inputs 5-6, cone 12-16, depth 5-8, xor .50"],
    # THE HOP COLUMN IS RETIRED AND THE LABEL SAYS SO (CHARTER §2d). The .py's
    # presets draw hops from 1-2 / 2-4 / 4-8; this env draws them uniform on
    # 1..n-1 at every level, which is why the measured num_hops span two lines
    # above widens with the node count instead of tracking a preset. A label
    # that still quoted the old columns would be contradicted by the row over
    # it in the same block.
    "filtro": ["nodes 5-8, hops 1..n-1", "nodes 8-12, hops 1..n-1",
               "nodes 10-15, hops 1..n-1"],
}

DEFAULTS = {"dyna": "state 5-15, ops 5-30", "inducto": "2-8 shots, complexity 1-3",
            "logic": "inputs 3-6, depth 2-6, width 2-4, xor .30",
            "filtro": "nodes 5-15, hops 1-6, alternating"}


def span(seen, keys):
    return " · ".join("%s %d-%d" % (k, min(seen[k]), max(seen[k]))
                      for k in keys if seen.get(k))


def collect(rows, keys):
    out = {}
    for r in rows:
        for k in keys:
            if k in r:
                out.setdefault(k, []).append(r[k])
    return out


# --- the run ------------------------------------------------------------------


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("family", choices=sorted(GRAMMAR))
    ap.add_argument("rows")
    ap.add_argument("url")
    ap.add_argument("--env", type=int, default=1000, help="fresh resets to parse")
    ap.add_argument("--prove", action="store_true",
                    help="determinism, distinctness, and the synthlm oracle round trip")
    ap.add_argument("--spot", type=int, default=20, help="--prove: tasks fed to the oracle")
    ap.add_argument("--fifty", type=int, default=50, help="--prove: the commission's spread")
    args = ap.parse_args()
    fam = args.family
    parse = GRAMMAR[fam]
    url = args.url.rstrip("/")
    bad = 0

    # --- side one: the published rows -----------------------------------------
    saved = json.load(open(args.rows))
    rows = [r["row"] for r in saved["rows"]]
    row_knobs, row_ok = [], 0
    for r in rows:
        meta = json.loads(r["metadata"])
        try:
            parse(to_eval(fam, r["input_text"]))
            row_ok += 1
        except Bad as e:
            bad += 1
            if bad <= 3:
                print("  row %s: %s" % (r.get("sample_id", "?"), e))
        meta["difficulty"] = r["difficulty"]
        row_knobs.append(meta)

    # --- side two: a running server -------------------------------------------
    env_knobs, env_ok = [], 0
    t0 = time.time()
    for i in range(args.env):
        d = 1 + (i % 3)
        obs = http_reset(url, {"seed": 10000 + i, "difficulty": d})
        try:
            got = parse(obs["input_text"])
            env_ok += 1
            got["difficulty"] = d
            env_knobs.append(got)
        except Bad as e:
            bad += 1
            if bad <= 6:
                print("  env seed %d d%d: %s" % (10000 + i, d, e))
    mint = time.time() - t0

    print("%-8s grammar  rows %d/%d · env %d/%d   (%.0f resets/s over HTTP)"
          % (fam, row_ok, len(rows), env_ok, args.env,
             args.env / mint if mint else 0))
    keys = KNOBS[fam]
    for d in (1, 2, 3):
        rk = collect([m for m in row_knobs if m["difficulty"] == d], keys)
        ek = collect([m for m in env_knobs if m["difficulty"] == d], keys)
        print("         d%d       rows %-34s env %s" % (d, span(rk, keys) or "-",
                                                        span(ek, keys) or "-"))
    print("         label    rows draw the DEFAULT range at every label (%s);"
          % DEFAULTS[fam])
    print("                  env moves the knobs with the label (%s)"
          % " / ".join(PRESETS[fam]))

    if args.prove:
        bad += prove(fam, url, parse, args)
    return 1 if bad else 0


def prove(fam, url, parse, args):
    bad = 0
    print()
    print("  --- infinite + seeded ------------------------------------------")
    a = http_reset(url, {"seed": 7, "difficulty": 2})["input_text"]
    b = http_reset(url, {"seed": 7, "difficulty": 2})["input_text"]
    print("  seed 7 d2 twice          %s"
          % ("byte-identical (%d chars)" % len(a) if a == b else "DIVERGED"))
    bad += 0 if a == b else 1
    c = http_reset(url, {"seed": 7, "difficulty": 3})["input_text"]
    print("  seed 7 d2 vs d3          %s"
          % ("different task (the knob moves)" if a != c else "IDENTICAL — knob is dead"))
    bad += 0 if a != c else 1

    seen = set()
    t0 = time.time()
    for s in range(1000):
        seen.add(http_reset(url, {"seed": s, "difficulty": 3})["input_text"])
    dt = time.time() - t0
    print("  seeds 0..999 d3          %d distinct tasks of 1000 · %d repeats · %.0f tasks/s"
          % (len(seen), 1000 - len(seen), 1000 / dt if dt else 0))
    bad += 0 if len(seen) == 1000 else 1

    print()
    print("  --- the commission's fifty, across seeds and difficulties -------")
    ok = 0
    for i in range(args.fifty):
        d = 1 + (i % 3)
        try:
            parse(http_reset(url, {"seed": 900000 + i * 37, "difficulty": d})["input_text"])
            ok += 1
        except Bad as e:
            bad += 1
            print("  seed %d d%d: %s" % (900000 + i * 37, d, e))
    print("  %d/%d parsed under the same grammar the %d published rows satisfy"
          % (ok, args.fifty, 100))

    print()
    print("  --- self-verification, against reference/synthlm itself ---------")
    lab = _synthlm()
    pool = inducto_pool(lab) if fam == "inducto" else None
    ties = 0
    paid = 0
    for i in range(args.spot):
        d = 1 + (i % 3)
        seed = 500 + i * 13
        ws = WS(url)
        obs = ws.call("reset", {"seed": seed, "difficulty": d})["data"]["observation"]
        text = obs["input_text"]
        answers, why, rule = None, None, None
        if fam == "dyna":
            mine, theirs, reward, why = prove_dyna(lab, ws, obs)
        else:
            if fam == "inducto":
                _, cands = oracle_inducto(pool, text)
                answers = sorted(set(a for _, a in cands))
                ties += 1 if len(answers) > 1 else 0
                mine = answers[0] if answers else "<no consistent rule>"
            else:
                mine = ORACLE[fam](lab, text)
            frame = ws.call("step", {"answer": mine})["data"]
            reward = frame["reward"]
            theirs = frame["observation"]["answer"]
            rule = frame["observation"].get("rule")
        ws.close()
        if why is None and reward == 1 and theirs == mine:
            paid += 1
            continue
        if answers is not None and theirs in answers:
            # The shots left a tie and the blind oracle broke it the other way.
            # That is a property of the TASK, not a disagreement about
            # semantics — but it is graded all the way through anyway: the rule
            # the env names must be one of synthlm's own, must reproduce every
            # example the env printed, and must produce the env's answer.
            named, why = inducto_named(pool, text, rule)
            if why is None and named == theirs:
                paid += 1
                continue
            why = why or ("synthlm's %s answers %r where the env answered %r"
                          % (rule, named, theirs))
        bad += 1
        print("  MISMATCH seed %d d%d: oracle %r · env %r · reward %r · rule %r"
              % (seed, d, mine, theirs, reward, rule))
        if why:
            print("           %s" % why)
        print("           %s" % text[:220])
    extra = ""
    if fam == "inducto":
        extra = (" · %d of them ties the shots left open, each re-checked against the "
                 "rule the env named" % ties)
    elif fam == "dyna":
        extra = (" · three graded queries an episode, every one answered from its own "
                 "prompt and re-derived from the revealed final arrangement")
    print("  %d/%d tasks: synthlm's own semantics computed the answer, the env paid it%s"
          % (paid, args.spot, extra))
    return bad


if __name__ == "__main__":
    sys.exit(main())
