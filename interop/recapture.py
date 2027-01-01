"""Capture byte-exact OpenEnv reference traffic into a replayable corpus.

Task 0 of the implementation plan. Everything here is *observed bytes* from the
real Python reference implementation, captured at the socket level so that the
status line and headers are preserved, not just the JSON body.

The corpus this writes is the acceptance oracle for the C implementation:
`tests/t_replay.c` feeds each recorded request through the pure protocol
functions and diffs the output against the recorded response.

RE-CAPTURING IS NOT ONE COMMAND, AND THIS DOCSTRING IS WHERE THAT IS ADMITTED.
SIX servers have to be listening before this script is run, and this repository
ships launchers for five of them. That is why the corpus is CHECKED IN rather
than produced by the test suite, and it is the honest reading of "this script
regenerates it" wherever that sentence appears.

Every launcher below is the same command with a different module name, run from
`reference/OpenEnv`, and none of them exists unless `sh interop/setup.sh` has
built the venv:

  cd reference/OpenEnv && PYTHONPATH=src:../../interop \\
    .venv-oe/bin/python -m uvicorn <MODULE>:app --host 127.0.0.1 --port <PORT>

  8901  counter_env  probe_env         Ours, and the one the whole corpus is
                                       mostly about. The same command
                                       tools/interop.sh runs for oracle 3.
  8905  reward_env   reward_env        Ours. Its reward is bool/int/float/None
                                       by turn, and it exists only to capture
                                       the HTTP-vs-WS reward divergence as
                                       observed bytes: the counter env always
                                       returns float(total) and so can never
                                       exhibit it.
  8903  counter_env  prod_env          Ours. The SAME environment as 8901,
                                       registered in PRODUCTION mode — which
                                       create_app() cannot produce, so this is a
                                       bare FastAPI() plus
                                       HTTPEnvServer.register_routes(app,
                                       ServerMode.PRODUCTION).
  8906  srvonly_env  mcp_srvonly_env   Ours, and new with MCP-STORY §6 task 8.
                                       An environment declaring `mcp_server` and
                                       NOT `mcp_client`, with no FastMCP object
                                       anywhere in the process — the reference's
                                       own branch 3 (http_server.py:945-958),
                                       whose bytes contain nothing but OpenEnv's
                                       decisions. See the module docstring.
  8907  task_env     task_env          Ours, and new with NEXT item 24. A
                                       TaskProvider (interfaces.py:80-112): its
                                       five task routes carry real dataset rows
                                       instead of the 501 every shipped env
                                       gives. The only server whose SUCCESS
                                       bytes we decline to reproduce — a REFUSED
                                       divergence, not out-of-scope.
  8902  echo_env     envs.echo_env.server.app
                                       The reference's OWN shipped MCP
                                       environment, out of
                                       reference/OpenEnv/envs/echo_env/. NOT
                                       OURS and we ship no launcher for it; its
                                       command needs PYTHONPATH=src:envs
                                       instead. It is the only one of the five
                                       that a fresh clone cannot start from this
                                       repository alone.

WHY 8906 IS NOT 8908. `MCP-STORY.md §1.3` ran this experiment on an ad-hoc 8908.
The corpus needs a port with a checked-in launcher behind it, and 8906 sits
beside the four the corpus already uses. The bytes are identical; only the
socket moved, and the transcript in §1.3 was re-verified against 8906 before
this line was written.
"""

import importlib.metadata
import json
import os
import socket
import ssl  # noqa: F401  (documents that we deliberately never use TLS)
import subprocess
import sys

# The corpus lives with the test that replays it, not with this script.
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures")
SIM, MCP, PROD, RW = 8901, 8902, 8903, 8905
SRV = 8906    # the mcp_server-only environment; see the docstring and §1.3
TASK = 8907   # a task-provider environment; see interop/task_env.py and NEXT item 24

cases = []


def raw_http(port, request_bytes, label, note=""):
    """Send a literal HTTP/1.1 request and record the literal response."""
    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    s.sendall(request_bytes)
    chunks = []
    s.settimeout(5)
    try:
        while True:
            b = s.recv(65536)
            if not b:
                break
            chunks.append(b)
            # Stop once we have a complete body (these responses are all
            # Content-Length delimited and small).
            blob = b"".join(chunks)
            if b"\r\n\r\n" in blob:
                head, body = blob.split(b"\r\n\r\n", 1)
                cl = None
                for line in head.split(b"\r\n")[1:]:
                    if line.lower().startswith(b"content-length:"):
                        cl = int(line.split(b":", 1)[1])
                if cl is not None and len(body) >= cl:
                    break
    except socket.timeout:
        pass
    s.close()
    resp = b"".join(chunks)
    cases.append({
        "kind": "http",
        "label": label,
        "note": note,
        "port": port,
        "request": request_bytes.decode("utf-8", "replace"),
        "response": resp.decode("utf-8", "replace"),
    })


def http(port, method, path, body=None, ctype="application/json", label=None, note=""):
    payload = b"" if body is None else (
        body.encode() if isinstance(body, str) else json.dumps(body).encode())
    lines = [f"{method} {path} HTTP/1.1".encode(),
             b"Host: 127.0.0.1:%d" % port,
             b"Connection: close"]
    if body is not None:
        if ctype is not None:
            lines.append(b"Content-Type: " + ctype.encode())
        lines.append(b"Content-Length: %d" % len(payload))
    raw = b"\r\n".join(lines) + b"\r\n\r\n" + payload
    raw_http(port, raw, label or f"{method} {path}", note)


# ---------------------------------------------------------------- WebSocket
import base64 as _b64
import hashlib as _hashlib
import struct as _struct

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


class WS:
    """A no-library RFC 6455 client, so the handshake bytes are recorded too."""

    def __init__(self, port, path="/ws"):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=10)
        key = _b64.b64encode(b"0123456789abcdef")
        req = (f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
               "Upgrade: websocket\r\nConnection: Upgrade\r\n"
               f"Sec-WebSocket-Key: {key.decode()}\r\n"
               "Sec-WebSocket-Version: 13\r\n\r\n").encode()
        self.s.sendall(req)
        buf = b""
        while b"\r\n\r\n" not in buf:
            buf += self.s.recv(4096)
        self.handshake_request = req.decode()
        self.handshake_response = buf.split(b"\r\n\r\n")[0].decode()
        self.expected_accept = _b64.b64encode(
            _hashlib.sha1(key + GUID, usedforsecurity=False).digest()).decode()

    def send(self, text):
        p = text.encode()
        mask = b"\x11\x22\x33\x44"          # fixed, so captures are reproducible
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(p))
        n = len(p)
        h = b"\x81"
        if n < 126:
            h += bytes([0x80 | n])
        elif n < 65536:
            h += bytes([0x80 | 126]) + _struct.pack("!H", n)
        else:
            h += bytes([0x80 | 127]) + _struct.pack("!Q", n)
        self.s.sendall(h + mask + masked)

    def recv(self):
        def rd(n):
            b = b""
            while len(b) < n:
                c = self.s.recv(n - len(b))
                if not c:
                    raise ConnectionError("closed")
                b += c
            return b
        b0, b1 = rd(2)
        op, n = b0 & 0x0F, b1 & 0x7F
        if n == 126:
            n = _struct.unpack("!H", rd(2))[0]
        elif n == 127:
            n = _struct.unpack("!Q", rd(8))[0]
        mask = rd(4) if (b1 >> 7) else None
        data = rd(n)
        if mask:
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        return op, data

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


def ws_session(port, msgs, label, path="/ws", note=""):
    w = WS(port, path)
    frames = []
    for m in msgs:
        text = m if isinstance(m, str) else json.dumps(m)
        w.send(text)
        try:
            op, data = w.recv()
            frames.append({"request": text, "opcode": op,
                           "response": data.decode("utf-8", "replace")})
        except ConnectionError:
            frames.append({"request": text, "opcode": None,
                           "response": "<<CLOSED>>"})
            break
    w.close()
    cases.append({
        "kind": "ws", "label": label, "note": note, "port": port, "path": path,
        "handshake_request": w.handshake_request,
        "handshake_response": w.handshake_response,
        "expected_sec_websocket_accept": w.expected_accept,
        "frames": frames,
    })


def capture_task24():
    """NEXT item 24 — the Task API, from BOTH sides of the provider boundary.

    APPENDED at the end like the MCP-STORY §6 batch above: case indices are
    cited by number, so nothing here may move an existing case.

    Two servers, and the split between them IS the conformance question. 8901 is
    the counter env with NO task provider — every task route answers 501, which
    is a conforming answer and the one every environment this project ships
    gives. 8907 is interop/task_env.py, a TaskProvider (interfaces.py:80-112),
    and its five routes carry real dataset rows. Our servers answer 8907's
    routes with 501 too, so 8907's success bytes are a divergence we REFUSE on
    evidence — no upstream client consumes these routes (grep found none), a
    named re-open condition — while 8901's 501s REPLAY byte for byte. tests/
    t_replay.c buckets them exactly that way.

    The existing task cases (26-30) name `CounterEnvironment`, the CLASS name,
    and are answered by the env-name check FIRST (the second 404, WART-15), so
    the corpus had never held a genuine 501 — GAP-20 said so. These name the
    registered `counter_env`, reach the getattr, and close it.
    """
    # --- the genuine 501: an env WITHOUT a provider (8901), correct env name --
    http(SIM, "GET", "/counter_env/splits",
         label="task api: splits 501 (no provider)",
         note="The 501 GAP-20 said was uncaptured. `list_splits` names the "
              "Environment method the getattr looked for; our chosen spelling "
              "matches this byte for byte.")
    http(SIM, "POST", "/counter_env/tasks", {"split": "train"},
         label="task api: tasks 501 (no provider)")
    http(SIM, "POST", "/counter_env/num_tasks", {"split": "train"},
         label="task api: num_tasks 501 (no provider)")
    http(SIM, "POST", "/counter_env/task", {"split": "train", "index": 0},
         label="task api: task 501 (no provider)")
    http(SIM, "POST", "/counter_env/task_range", {"split": "train"},
         label="task api: task_range 501 (no provider)")
    # --- the provider env (8907): real dataset rows we DECLINE to implement ---
    http(TASK, "GET", "/list_environments",
         label="task api(provider): list_environments",
         note="REPLAYS: list_environments needs no provider, so our env answers "
              "[\"task_env\"] identically. The one task route that is not a 501 "
              "without a provider.")
    http(TASK, "GET", "/task_env/splits",
         label="task api(provider): splits - the _normalize_split wart",
         note="The SERVER wraps each bare split string as {name,type}; a name "
              "not in {train,validation,test} is silently typed validation, so "
              "`holdout` comes back type:validation. http_server.py:1070-1080.")
    http(TASK, "POST", "/task_env/tasks", {"split": "train"},
         label="task api(provider): tasks",
         note="{tasks:[...],env_name:...} — the only task route that echoes "
              "env_name back beside its payload.")
    http(TASK, "POST", "/task_env/num_tasks", {"split": "train"},
         label="task api(provider): num_tasks", note="{num_tasks:N}")
    http(TASK, "POST", "/task_env/task", {"split": "train", "index": 1},
         label="task api(provider): task", note="{task:{...}}")
    http(TASK, "POST", "/task_env/task_range",
         {"split": "train", "start": 1, "stop": 3},
         label="task api(provider): task_range",
         note="{tasks:[...]} — Python slice semantics, no env_name.")
    http(TASK, "POST", "/task_env/task", {"split": "train", "index": 99},
         label="task api(provider): task out-of-range -> 400",
         note="The undocumented 400. get_task raises IndexError, which "
              "_call_task_method turns into {\"detail\":\"Invalid task index\"}. "
              "Unreachable without a provider — the 501 wins first.")


# ============================================================= the corpus
def main():
    # --- constant endpoints -------------------------------------------------
    for p in ("/health", "/metadata", "/schema", "/state", "/openapi.json",
              "/list_environments"):
        http(SIM, "GET", p, label=f"GET {p}")

    # --- Starlette defaults that leak onto the wire -------------------------
    http(SIM, "GET", "/health/", label="GET /health/ (trailing slash -> 307)",
         note="307 with Location header")
    http(SIM, "GET", "/reset", label="GET /reset (wrong method -> 405)",
         note="405 with Allow: POST")
    http(SIM, "GET", "/nope", label="GET /nope (unknown -> 404)")
    http(SIM, "GET", "/", label="GET / (no web UI -> 404)")
    raw_http(SIM, b"HEAD /health HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n",
             "HEAD /health -> 405")
    raw_http(SIM, b"OPTIONS /health HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n",
             "OPTIONS /health -> 405")

    # --- POST /reset --------------------------------------------------------
    http(SIM, "POST", "/reset", {}, label="POST /reset {}")
    http(SIM, "POST", "/reset", {"seed": 7, "episode_id": "ep-1"},
         label="POST /reset {seed,episode_id}")
    http(SIM, "POST", "/reset", None, label="POST /reset (no body at all)",
         note="200 - body is optional entirely")
    http(SIM, "POST", "/reset", {}, ctype="application/x-www-form-urlencoded",
         label="POST /reset wrong Content-Type", note="422 model_attributes_type")
    http(SIM, "POST", "/reset", {}, ctype=None,
         label="POST /reset absent Content-Type", note="422")
    http(SIM, "POST", "/reset", {"seed": -1}, label="POST /reset seed=-1",
         note="422 greater_than_equal")

    # --- POST /step ---------------------------------------------------------
    http(SIM, "POST", "/step", {"action": {"amount": 2, "note": "hi"}},
         label="POST /step ok")
    http(SIM, "POST", "/step", {"action": {"amount": 2}, "foo": "bar"},
         label="POST /step extra envelope key (forwarded as kwarg)")
    http(SIM, "POST", "/step", {"action": {"amount": "x"}},
         label="POST /step bad type", note="422 int_parsing, loc action-relative, HAS url")
    http(SIM, "POST", "/step", {}, label="POST /step missing action",
         note="422 missing, loc=[body,action], NO url  <-- the url discriminator")
    http(SIM, "POST", "/step", {"action": {"amount": 1, "bogus": True}},
         label="POST /step extra_forbidden")
    http(SIM, "POST", "/step", "{not json", label="POST /step malformed JSON",
         note="422 json_invalid")
    http(SIM, "POST", "/step", {"action": {"amount": 1}, "timeout_s": 0},
         label="POST /step timeout_s=0", note="422 greater_than")
    http(SIM, "POST", "/step", {"action": {"amount": "42"}},
         label="POST /step lax coercion", note='"42" accepted for an int field')

    # --- Task API -----------------------------------------------------------
    http(SIM, "GET", "/CounterEnvironment/splits", label="task api: splits (501)")
    http(SIM, "GET", "/counterenvironment/splits",
         label="task api: splits case-insensitive")
    http(SIM, "GET", "/nope/splits", label="task api: unknown env (404)")
    http(SIM, "POST", "/CounterEnvironment/tasks", {"split": "train"},
         label="task api: tasks (501)")
    http(SIM, "POST", "/CounterEnvironment/tasks", {},
         label="task api: missing split (422)")

    # --- POST /mcp on a NON-MCP env (the canned replies we must reproduce) --
    for body, lbl in [
        ("notjson", "mcp: parse error (-32700)"),
        ({}, "mcp: invalid request (-32600)"),
        ({"jsonrpc": "2.0", "method": "tools/list", "id": 1},
         "mcp: tools/list on non-MCP env (-32603)"),
        ({"jsonrpc": "2.0", "method": "foo/bar", "id": 3},
         "mcp: method not found (-32601)"),
        ({"jsonrpc": "1.0", "method": "tools/list", "id": 1},
         "mcp: bad jsonrpc version (-32600, id null)"),
        ([{"jsonrpc": "2.0", "method": "tools/list", "id": 1}],
         "mcp: batch unsupported (-32700)"),
        ({"jsonrpc": "2.0", "method": "tools/list"},
         "mcp: notification still answered with id null"),
        ({"jsonrpc": "2.0", "method": "tools/list", "params": [1], "id": 1},
         "mcp: non-object params (-32600 not -32602)"),
    ]:
        http(SIM, "POST", "/mcp", body, label=lbl)
    http(SIM, "GET", "/mcp", label="mcp: GET -> 405")

    # --- POST /mcp on the REAL MCP env --------------------------------------
    http(MCP, "POST", "/mcp", {"jsonrpc": "2.0", "method": "tools/list", "id": 1},
         label="mcp(echo): tools/list", note="camelCase inputSchema")
    http(MCP, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 2,
          "params": {"name": "echo_message", "arguments": {"message": "Hello!"}}},
         label="mcp(echo): tools/call", note="snake_case structured_content / is_error")
    http(MCP, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "openenv/session/create", "id": 1},
         label="mcp(echo): session/create")

    # --- production mode ----------------------------------------------------
    for p in ("/reset", "/step"):
        http(PROD, "POST", p, {}, label=f"production: POST {p} -> 404")
    http(PROD, "GET", "/state", label="production: GET /state -> 404")
    http(PROD, "GET", "/health", label="production: GET /health -> 200")
    http(PROD, "GET", "/openapi.json", label="production: openapi (mode consistency)")

    # --- reward typing: the HTTP/WS divergence, as observed bytes -----------
    # HTTP coerces through StepResponse.reward: Optional[float] (types.py:162);
    # WS passes Observation.reward: bool|int|float|None (types.py:82) straight
    # through. Same environment, same step, different JSON.
    for kind in ("null", "bool_true", "bool_false", "int", "int_zero",
                 "float", "float_int"):
        http(RW, "POST", "/step", {"action": {"kind": kind}},
             label=f"reward({kind}): HTTP coerces to float",
             note="compare with the ws case of the same name")
    ws_session(RW, [{"type": "reset", "data": {}}] +
                   [{"type": "step", "data": {"kind": k}} for k in
                    ("null", "bool_true", "bool_false", "int", "int_zero",
                     "float", "float_int")],
               "reward: WS passes bool/int/float through raw",
               note="true stays true, 3 stays 3 - HTTP would say 1.0 and 3.0")

    # --- WebSocket ----------------------------------------------------------
    ws_session(SIM, [
        {"type": "reset", "data": {}},
        {"type": "step", "data": {"amount": 1, "note": "a"}},
        {"type": "step", "data": {"amount": 5, "note": "b"}},
        {"type": "state"},
        {"type": "close"},
    ], "ws: happy path + close", note="STATEFUL: total accumulates 1 then 6")

    ws_session(SIM, [{"type": "reset", "data": {"seed": 7, "episode_id": "ep-1"}}],
               "ws: reset with params")
    ws_session(SIM, [{"type": "reset"}], "ws: reset with data omitted (legal)")
    ws_session(SIM, [{"type": "step", "data": {"amount": 1}}],
               "ws: step before reset (LEGAL - no episode state machine)")
    ws_session(SIM, [{"type": "reset", "data": {"seed": -1}}],
               "ws: reset seed=-1 (accepted! HTTP 422s the same value)")
    ws_session(SIM, [{"type": "reset", "data": {"seed": "abc"}}],
               "ws: reset unvalidated params")

    # error frames
    ws_session(SIM, ["{not json"], "ws err: INVALID_JSON")
    ws_session(SIM, [{"type": "bogus"}], "ws err: UNKNOWN_TYPE")
    ws_session(SIM, [{}], "ws err: missing type -> UNKNOWN_TYPE ''")
    ws_session(SIM, [{"type": "step"}],
               "ws err: step without data (loc=[data], HAS url)")
    ws_session(SIM, [{"type": "step", "data": {"amount": "nope"}}],
               "ws err: VALIDATION_ERROR int_parsing")
    ws_session(SIM, [{"type": "step", "data": {"nope": 1}}],
               "ws err: extra_forbidden")
    ws_session(SIM, [{"type": "state", "data": {}}],
               "ws err: state with data is ILLEGAL")
    ws_session(SIM, [{"type": "close", "data": {}}],
               "ws err: close with data is ILLEGAL and does NOT close")
    ws_session(SIM, [{"type": "step", "data": {"amount": 1}, "id": 7}],
               "ws err: extra envelope key")
    ws_session(SIM, [{"type": "step", "data": {"action": {"amount": 1}}}],
               "ws err: HTTP-style action wrapping is wrong on WS")
    ws_session(SIM, ["5"], "ws FATAL: non-object payload -> SESSION_ERROR + disconnect")

    # reward / metadata divergence, same env, over WS
    ws_session(SIM, [
        {"type": "reset", "data": {}},
        {"type": "step", "data": {"amount": 0, "note": "héllo🎉"}},
    ], "ws: raw UTF-8 on the wire (no \\u escaping)")

    # MCP over both websocket doors
    ws_session(MCP, [
        {"type": "reset", "data": {}},
        {"type": "step", "data": {"type": "list_tools"}},
        {"type": "step", "data": {"type": "call_tool", "tool_name": "echo_message",
                                  "arguments": {"message": "Hi!"}}},
        {"type": "step", "data": {"type": "call_tool", "tool_name": "nope",
                                  "arguments": {}}},
    ], "ws(echo): MCP as ordinary actions", note="snake_case input_schema here")

    ws_session(SIM, [{"type": "mcp", "data": {"jsonrpc": "2.0",
                                              "method": "tools/list", "id": 1}}],
               "ws: mcp envelope on /ws")
    ws_session(SIM, [{"jsonrpc": "2.0", "method": "tools/list", "id": 1}],
               "ws /mcp: bare JSON-RPC, NOTE spaces after : and ,", path="/mcp")
    ws_session(SIM, ["notjson"], "ws /mcp: parse error", path="/mcp")

    # production mode still serves reset over /ws
    ws_session(PROD, [{"type": "reset", "data": {}}],
               "production: WS reset still works (HTTP /reset is 404)")

    # =========================================================================
    # MCP-STORY.md §6 task 8 - THE RE-CAPTURE, and it is APPENDED, not merged.
    #
    # Everything below this line was added after the first seventy-nine cases
    # existed. It goes at the END and nothing above it moves, because
    # tests/t_replay.c prints case INDICES and MCP-STORY.md §2.8 argues about
    # four of them by number ("case 40", "case 74"). Renumbering would silently
    # invalidate every one of those references, and the diff that did it would
    # look like a re-capture rather than like a rewrite of the argument.
    #
    # Three things are captured here, and each answers a question the corpus
    # could not previously be asked:
    # =========================================================================

    # --- 1. a SPACED NESTED document, which the corpus has never held --------
    #
    # `WS /mcp` is the one door where the reference emits `json.dumps` defaults
    # - a space after every ':' and every ',' - and the corpus already pins that
    # (case 76). But every `WS /mcp` case captured so far is a FLAT error
    # object, so the spacing has only ever been observed one level deep.
    #
    # That is not enough to grade a writer against. `oe__schema_write_action`
    # takes the CALLER's `oe_jw` (schema.c:644), so a tool's `inputSchema` is
    # written by whatever writer the door handed down - and a writer that got
    # spacing right at the top level and lost it inside a nested object would
    # pass every existing case. A `tools/list` is the smallest exchange with
    # objects inside arrays inside objects, four levels down to a property's
    # `"type": "string"`, and it fails loudly if the flag stops propagating.
    # MCP-STORY.md §2.3 names this case as the reason to re-capture at all.
    ws_session(MCP, [{"jsonrpc": "2.0", "method": "tools/list", "id": 1}],
               "ws /mcp(echo): tools/list - the first spaced NESTED document",
               path="/mcp",
               note="spaces after ':' and ',' at EVERY depth, four levels down "
                    "to a property's `\"type\": \"string\"`. Contrast the flat "
                    "error object captured from the same door on 8901. THE "
                    "SHAPE HERE IS NOT OURS - 8902 is branch 2, so this is the "
                    "nine-key FastMCP dump again, exactly as case 40. What "
                    "this case pins is the SPACING; case 80 pins the shape")

    # --- 2. branch 3: the tool table with no Python library in it ------------
    #
    # `http_server.py` has three `tools/list` branches (MCP-STORY.md §1.3) and
    # they are not peers. Branch 2 (`mcp_client` present, :925) is a
    # `mcp.types.Tool.model_dump()` - nine keys of a third-party model, which is
    # what 8902 emits and what case 40 records. Branch 3 (`mcp_server` only,
    # :945) is a dict OpenEnv's own code builds by hand, three keys, camelCase.
    #
    # Only branch 3's bytes are OpenEnv decisions end to end, and this project
    # emits branch 3's shape. Until now the corpus contained no example of it,
    # so the shape we chose was defended by reading the reference's source
    # rather than by holding its output. interop/mcp_srvonly_env.py closes that:
    # a duck-typed `mcp_server`, no `import fastmcp` in the process, served by
    # the reference's own `create_app`.
    #
    # `cat` is in the table for the two `or` operators at :951-952: a tool with
    # no description publishes `""` and a tool with no schema publishes `{}`,
    # rather than either key being omitted. That is WART-28, and this is the
    # capture it cites.
    http(SRV, "POST", "/mcp", {"jsonrpc": "2.0", "method": "tools/list", "id": 1},
         label="mcp(srvonly): tools/list - branch 3, camelCase, THREE keys",
         note="http_server.py:945-958. No FastMCP object in the process: "
              "inputSchema is tool.parameters verbatim, including the "
              "non-ASCII key order and the title key we wrote. 'cat' shows "
              "description->\"\" and inputSchema->{} (WART-28)")
    http(SRV, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 2,
          "params": {"name": "bump", "arguments": {"amount": 21}}},
         label="mcp(srvonly): tools/call - the BARE return value",
         note="http_server.py:1034-1039. `\"result\":42` is a whole JSON-RPC "
              "answer: no content array, no structuredContent, no isError. "
              "Compare case 41, where FastMCP's CallToolResult dataclass "
              "supplies five keys instead")
    http(SRV, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 3,
          "params": {"name": "nope", "arguments": {}}},
         label="mcp(srvonly): tools/call unknown tool -> -32602",
         note="http_server.py:1020-1025, `Tool not found: nope`, unquoted and "
              "-32602. Branch 2 answers -32603 `Unknown tool: 'nope'` for the "
              "same input - two branches of ONE dispatcher disagreeing on both "
              "the code and the message. We take this one, because we emit "
              "this branch's tool shape (MCP-STORY.md §2.5)")

    # --- 3. the two §0 rows, on a tool-bearing env AND on the plain counter ---
    #
    # THIS IS THE CAPTURE THAT RE-OPENED THE WHOLE QUESTION, and it was missing.
    # docs/NOT-THE-PROTOCOL.md claimed our canned -32603 was "byte-identical to
    # what the reference emits for envs/counter's Python twin". The corpus could
    # not contradict it, because the corpus had never been shown a `tools/call`
    # carrying params.
    #
    # `http_server.py:967-975` reads `params["name"]` and answers -32602 BEFORE
    # the `mcp_client is None and mcp_server is None` test at :977. So the first
    # row below is -32602 on an environment with NO tool surface whatsoever, and
    # the claim was false. That is WART-27, and this pair is its `observed:`.
    #
    # Both rows are captured on BOTH ports on purpose. The first row is
    # identical across them - which is the point: it is a fact about params, not
    # about the environment, and one capture on one port could always be read as
    # a coincidence of that environment. The second row is where they part.
    for port, who in ((MCP, "echo"), (SIM, "counter")):
        http(port, "POST", "/mcp",
             {"jsonrpc": "2.0", "method": "tools/call", "id": 2, "params": {}},
             label=f"mcp({who}): tools/call with EMPTY params -> -32602",
             note="`Missing 'name' in params`, decided by the dispatcher above "
                  "the has-tools test. Identical on both ports - a tool table "
                  "changes nothing here")
    http(MCP, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 3,
          "params": {"name": "x"}},
         label="mcp(echo): tools/call unknown tool -> -32603 (branch 2)",
         note="`Unknown tool: 'x'` - FastMCP's f\"...{name!r}\", so the name is "
              "Python-repr quoted. Contrast the srvonly case above: same "
              "question, different branch, different code AND different message")
    http(SIM, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 3,
          "params": {"name": "x"}},
         label="mcp(counter): tools/call named tool, no tool surface -> -32603",
         note="`Environment does not support MCP` - the canned answer, reached "
              "only once params.name is present. This is the ONE row the "
              "refusal cited, and it is the row that is right; the case above "
              "it is the row that was wrong")

    # --- 5. the two rows that pin what our own /schema does NOT say ----------
    #
    # THESE ARE APPENDED AT THE END RATHER THAN FILED BESIDE THE OTHER `/schema`
    # CASE, and the reason is worth one sentence: case indices are cited by
    # number in seven files, so a case inserted in the middle silently renames
    # every case after it. Position in this function is position in the corpus.
    #
    # WHAT THEY PIN. `GET /schema` is the document that tells a consumer what
    # `POST /step` takes, and ours describes none of the two tool actions it
    # accepts - the sniff in src/proto/decode.c runs before the field
    # validator, so a tool action bypasses the published model entirely,
    # `additionalProperties:false` and all. The reference is self-consistent on
    # BOTH branches and in two different ways, which is what makes these two
    # captures worth holding rather than one:
    #
    #   8902, branch 2: action_cls IS CallToolAction, so /schema publishes
    #     `type`, `tool_name` and `arguments` as properties AND the step door
    #     accepts them - and refuses `{"type":"list_tools","extra":1}` with
    #     `422 extra_forbidden` on `extra`, exactly as its own schema says.
    #   8906, branch 3: an ordinary SrvOnlyAction, so /schema publishes
    #     `amount` only AND the step door answers `{"type":"list_tools"}` with
    #     `422 extra_forbidden` on `type`. Tools on /mcp, no tool actions on
    #     /step, and the document says so.
    #
    # Ours now publishes 8902's schema exactly - item 7 hands echo_tools the
    # captured CallToolAction/CallToolObservation - and still accepts 8902's kind
    # of action without validating the extra keys that schema forbids. That
    # BEHAVIOUR half is divergence 8 in docs/NOT-THE-PROTOCOL.md and the cost
    # half of GAP-22; the SCHEMA half is held here as reference bytes that ours
    # now reproduces, so a regression in either direction is a byte diff.
    http(MCP, "GET", "/schema",
         label="GET /schema (echo, branch 2) - the action model HAS the tool fields",
         note="3061 bytes; action.title is CallToolAction and its properties are "
              "metadata/type/tool_name/arguments. Ours reproduces this document "
              "byte for byte - envs/echo_tools.c hands over the captured "
              "CallToolAction/CallToolObservation (item 7) - so GET /schema "
              "REPLAYS. Divergence 8's behaviour half, the step door accepting "
              "an extra key this schema forbids, remains")
    http(SRV, "GET", "/schema",
         label="GET /schema (srvonly, branch 3) - tools on /mcp, none on /step",
         note="1352 bytes; action.title is SrvOnlyAction, properties "
              "metadata/amount. This environment publishes two tools on /mcp "
              "and REFUSES {\"type\":\"list_tools\"} on /step with 422 "
              "extra_forbidden on `type`. Schema and behaviour agree here; on "
              "ours they do not")
    http(MCP, "POST", "/step",
         {"action": {"type": "list_tools", "extra": 1}},
         label="step(echo): list_tools with an EXTRA key -> 422",
         note="The other half of the case above. 8902 accepts "
              "{\"type\":\"list_tools\"} and refuses this, because its action "
              "model is a real pydantic class with extra='forbid'. We answer "
              "200 and the full tool table, because our tool sniff runs ahead "
              "of the validator - divergence 8")

    # --- 6. GAP-21: what `f(**arguments)` refuses and we do not --------------
    #
    # The branch whose tool SHAPE we emit does not check the published
    # inputSchema - `{"amount":"seven"}` reaches the handler and comes back
    # "sevenseven". An earlier revision of GAP-21 concluded from that that the
    # branch "validates nothing at all". It is not so, and this is the capture
    # that says why: the reference reaches the handler through `f(**arguments)`,
    # so CPython refuses any keyword the tool does not declare, before the body
    # runs. The schema is advertisement; the SIGNATURE is enforced.
    #
    # We have no signature to enforce, so we answer `{"result":2}` here. One
    # row rather than four, because all four are the same mechanism and this is
    # the one an author is most likely to hit by accident.
    http(SRV, "POST", "/mcp",
         {"jsonrpc": "2.0", "method": "tools/call", "id": 4,
          "params": {"name": "bump", "arguments": {"nope": 1}}},
         label="mcp(srvonly): an argument the tool does not declare -> -32603",
         note="`_bump() got an unexpected keyword argument 'nope'` - CPython's "
              "calling convention, not a validator, and not the schema. We "
              "answer {\"result\":2}: nothing here inspects `arguments` at all. "
              "GAP-21's evidence")

    # NEXT item 24 — the Task API, both sides of the provider boundary.
    capture_task24()

    # ------------------------------------------------------------------ write
    rev = subprocess.run(
        ["git", "-C", os.path.join(OUT, "..", "..", "reference", "OpenEnv"), "rev-parse", "HEAD"],
        capture_output=True, text=True).stdout.strip()

    # THE STAMP, AND WHY IT GREW. It used to name the reference revision and
    # the Python version, which was enough while every case came from OpenEnv's
    # own code. It is not enough any more: cases 40 and 41 are a
    # `mcp.types.Tool.model_dump()` and a `fastmcp.client.client.CallToolResult`
    # - the field lists of two THIRD-PARTY models, which change when those
    # packages change and not when the reference does. A corpus that records
    # bytes it cannot attribute is a corpus that will one day disagree with
    # itself and blame the C. So every library whose declaration order reaches
    # the wire is named here, by version, at capture time.
    versions = {}
    for pkg in ("fastmcp", "mcp", "pydantic", "fastapi", "starlette", "uvicorn"):
        try:
            versions[pkg] = importlib.metadata.version(pkg)
        except importlib.metadata.PackageNotFoundError:
            versions[pkg] = None

    doc = {
        "captured_with": {
            "reference_revision": rev,
            "python": sys.version.split()[0],
            "packages": versions,
            "servers": {
                str(SIM):  "interop/probe_env.py         counter_env, simulation",
                str(MCP):  "reference envs/echo_env      the reference's own MCP env",
                str(PROD): "interop/prod_env.py          counter_env, production",
                str(RW):   "interop/reward_env.py        reward typing",
                str(SRV):  "interop/mcp_srvonly_env.py   mcp_server only, branch 3",
                str(TASK): "interop/task_env.py          task provider, simulation",
            },
            "note": "Byte-exact capture. HTTP entries include the status line and "
                    "headers. WS entries include the RFC 6455 handshake.",
        },
        "cases": cases,
    }
    path = os.path.join(OUT, "reference-corpus.json")
    with open(path, "w") as f:
        json.dump(doc, f, indent=2, ensure_ascii=False)
    n_ws = sum(len(c["frames"]) for c in cases if c["kind"] == "ws")
    n_ex = sum(1 for c in cases if c["kind"] == "http") + n_ws
    print(f"wrote {len(cases)} cases ({n_ws} ws frames, {n_ex} exchanges) -> {path}")


if __name__ == "__main__":
    main()
