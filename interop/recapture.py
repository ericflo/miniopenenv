"""Capture byte-exact OpenEnv reference traffic into a replayable corpus.

Task 0 of the implementation plan. Everything here is *observed bytes* from the
real Python reference implementation, captured at the socket level so that the
status line and headers are preserved, not just the JSON body.

The corpus this writes is the acceptance oracle for the C implementation:
`tests/t_replay.c` feeds each recorded request through the pure protocol
functions and diffs the output against the recorded response.

RE-CAPTURING IS NOT ONE COMMAND, AND THIS DOCSTRING IS WHERE THAT IS ADMITTED.
Four servers have to be listening before this script is run, and this repository
ships launchers for only two of them. That is why the corpus is CHECKED IN
rather than produced by the test suite, and it is the honest reading of "this
script regenerates it" wherever that sentence appears.

  8901  counter_env  - interop/probe_env.py. Ours, and the one the whole corpus
                       is mostly about:
                         cd reference/OpenEnv && PYTHONPATH=src:../../interop \\
                           .venv-oe/bin/python -m uvicorn probe_env:app \\
                           --host 127.0.0.1 --port 8901
                       (the same command tools/interop.sh runs for oracle 3.)
  8905  reward_env   - interop/reward_env.py, whose reward is bool/int/float/None
                       by turn. It exists only to capture the HTTP-vs-WS reward
                       divergence as observed bytes: the counter env always
                       returns float(total) and so can never exhibit it. Same
                       command, `reward_env:app`, port 8905.
  8902  echo_env     - the reference's OWN shipped MCP environment, out of
                       reference/OpenEnv/envs/echo_env/. Not ours; we ship no
                       launcher for it.
  8903  counter_env  - the same environment registered in PRODUCTION mode, which
                       the reference exposes only through
                       HTTPEnvServer.register_routes(app, ServerMode.PRODUCTION)
                       and not through create_app(). Not ours; we ship no
                       launcher for it either.

Between them the two we do not launch hold ten of the seventy-nine cases —
indices 40-47, 74 and 78 — and eight of those ten are already among the nine
tests/t_replay.c prints as OUT-OF-SCOPE or EXPECTED-DIVERGENT. The two that do
replay are case 46 (production `GET /health`) and case 78 (production `WS reset`
still works), and they are the point of capturing production mode at all. The
ninth non-replayed case, index 4, is `GET /openapi.json` on 8901 and is a
divergence of ours rather than a server we cannot start.
"""

import json
import os
import socket
import ssl  # noqa: F401  (documents that we deliberately never use TLS)
import subprocess
import sys

# The corpus lives with the test that replays it, not with this script.
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures")
SIM, MCP, PROD, RW = 8901, 8902, 8903, 8905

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
            _hashlib.sha1(key + GUID).digest()).decode()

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

    # ------------------------------------------------------------------ write
    rev = subprocess.run(
        ["git", "-C", os.path.join(OUT, "..", "..", "reference", "OpenEnv"), "rev-parse", "HEAD"],
        capture_output=True, text=True).stdout.strip()
    doc = {
        "captured_with": {
            "reference_revision": rev,
            "python": sys.version.split()[0],
            "note": "Byte-exact capture. HTTP entries include the status line and "
                    "headers. WS entries include the RFC 6455 handshake.",
        },
        "cases": cases,
    }
    path = os.path.join(OUT, "reference-corpus.json")
    with open(path, "w") as f:
        json.dump(doc, f, indent=2, ensure_ascii=False)
    n_ws = sum(len(c["frames"]) for c in cases if c["kind"] == "ws")
    print(f"wrote {len(cases)} cases ({n_ws} ws frames) -> {path}")


if __name__ == "__main__":
    main()
