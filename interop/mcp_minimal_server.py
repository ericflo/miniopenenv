#!/usr/bin/env python3
"""THE MINIMALITY TWIN -- how small a tool surface can be and still be real.

WHAT THIS IS      An existence proof, and the tool-table sibling of the 109-line
                  Python server `tour/01_minimal.c` is measured against. A
                  dependency-free server -- socket, hashlib, base64, struct,
                  json, exactly what the C implementation already has -- that
                  the GENUINE `MCPToolClient` completes `list_tools` and
                  `call_tool` against in BOTH of its modes, with an identical
                  tool table on each door.
WHAT THIS IS NOT  An OpenEnv environment, a FastMCP server, or something to
                  copy into production. It imports no openenv, no fastapi, no
                  fastmcp, no uvicorn and no websockets, and it is not
                  `interop/probe_env.py`'s peer: that file is the reference
                  implementation answering, this one is the SMALLEST thing that
                  answers. Every byte it emits was chosen from captured
                  reference traffic rather than from the specification.
WHY IT SHIPS      It bounds the C scope precisely, which is the only way to know
                  whether `src/proto/tool.c` plus `src/server/mcp.c` are the
                  right size. `MCP-STORY.md` SS4 calls it oracle 8 and
                  `tools/interop.sh` runs it: a claim about minimality that
                  nobody executes is an estimate.

  cd reference/OpenEnv && PYTHONPATH=src .venv-oe/bin/python \
      ../../interop/mcp_minimal_server.py

It prints one line per door and ends with either
`IDENTICAL TOOL TABLE VIA BOTH DOORS` or `DIVERGED`, which is what
`tools/interop.sh` greps for.
"""

import asyncio
import base64
import hashlib
import json
import socket
import struct
import threading

PORT = 8981
GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

# The tool table, in the ONE shape the real client's `_tool_from_payload`
# prefers (`input_schema` is tried before `inputSchema`, mcp_client.py:76).
TOOLS = [
    {
        "name": "echo_message",
        "description": "Echo back the provided message.",
        "input_schema": {
            "additionalProperties": False,
            "properties": {"message": {"type": "string",
                                       "description": "The message to echo back"}},
            "required": ["message"],
            "type": "object",
        },
    }
]

SESSIONS = set()
_next_session = [0]


def call(name, args):
    """Return (result, error) exactly as the reference's CallToolObservation does."""
    if name != "echo_message":
        return None, {"error_type": "tool_not_found",
                      "message": f"Unknown tool: {name!r}"}
    return args.get("message"), None


# ------------------------------------------------------------------ HTTP /mcp

def rpc(req):
    """The four-method OpenEnv MCP dialect. Returns a response dict.

    NOTE: `result` and `error` are mutually exclusive BY KEY PRESENCE.
    Emitting `"error": null` alongside a result breaks the real client
    (see EXPERIMENT 1c) -- so this builds exactly one of the two keys.
    """
    rid = req.get("id")
    m = req.get("method")
    p = req.get("params") or {}

    def ok(result):
        return {"jsonrpc": "2.0", "id": rid, "result": result}

    def err(code, msg):
        return {"jsonrpc": "2.0", "id": rid,
                "error": {"code": code, "message": msg, "data": None}}

    if m == "openenv/session/create":
        _next_session[0] += 1
        sid = f"00000000-0000-4000-8000-{_next_session[0]:012d}"
        SESSIONS.add(sid)
        return ok({"session_id": sid})
    if m == "openenv/session/close":
        sid = p.get("session_id")
        if sid not in SESSIONS:
            return err(-32602, f"Unknown session_id: {sid}")
        SESSIONS.discard(sid)
        return ok({"session_id": sid, "closed": True})

    sid = p.get("session_id")
    if sid is not None and sid not in SESSIONS:
        return err(-32602, f"Unknown session_id: {sid}")

    if m == "tools/list":
        return ok({"tools": TOOLS})
    if m == "tools/call":
        name = p.get("name")
        if not name:
            return err(-32602, "Missing 'name' in params")
        result, error = call(name, p.get("arguments") or {})
        if error:
            # The reference's mcp_client branch funnels an unknown tool into
            # its blanket `except` -> -32603 (verified, EXPERIMENT 4 / B1).
            return err(-32603, error["message"])
        # `data` is the ONLY key `call_tool` reads (mcp_client.py:566-568).
        return ok({"content": [{"type": "text", "text": str(result)}],
                   "data": result, "is_error": False})
    return err(-32601, f"Method not found: {m}")


# -------------------------------------------------------------- WebSocket /ws

def ws_frame(payload):
    b = payload.encode()
    n = len(b)
    if n < 126:
        h = struct.pack("!BB", 0x81, n)
    elif n < 65536:
        h = struct.pack("!BBH", 0x81, 126, n)
    else:
        h = struct.pack("!BBQ", 0x81, 127, n)
    return h + b


def ws_read(sock, buf):
    """Read one text frame; returns (payload_or_None, opcode, buf)."""
    while True:
        while len(buf) < 2:
            d = sock.recv(65536)
            if not d:
                return None, None, buf
            buf += d
        b0, b1 = buf[0], buf[1]
        op, masked, ln = b0 & 0x0F, b1 >> 7, b1 & 0x7F
        off = 2
        if ln == 126:
            while len(buf) < 4:
                buf += sock.recv(65536)
            ln, off = struct.unpack("!H", buf[2:4])[0], 4
        elif ln == 127:
            while len(buf) < 10:
                buf += sock.recv(65536)
            ln, off = struct.unpack("!Q", buf[2:10])[0], 10
        need = off + (4 if masked else 0) + ln
        while len(buf) < need:
            d = sock.recv(65536)
            if not d:
                return None, None, buf
            buf += d
        mask = buf[off:off + 4] if masked else b""
        s = off + (4 if masked else 0)
        pay = buf[s:s + ln]
        if masked:
            pay = bytes(pay[i] ^ mask[i % 4] for i in range(ln))
        return pay, op, buf[need:]


def observation(obs):
    """The reference's WS envelope: compact JSON, `type` before `data`."""
    return json.dumps({"type": "observation",
                       "data": {"observation": obs, "reward": None,
                                "done": False}},
                      separators=(",", ":"))


def handle_ws(sock, key):
    acc = base64.b64encode(hashlib.sha1(key.encode() + GUID, usedforsecurity=False).digest()).decode()
    sock.sendall(("HTTP/1.1 101 Switching Protocols\r\n"
                  "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Accept: {acc}\r\n\r\n").encode())
    buf = b""
    while True:
        pay, op, buf = ws_read(sock, buf)
        if pay is None or op == 0x8:
            return
        if op == 0x9:                                    # ping -> pong
            sock.sendall(struct.pack("!BB", 0x8A, len(pay)) + pay)
            continue
        msg = json.loads(pay)
        t, data = msg.get("type"), msg.get("data") or {}
        if t == "close":
            return
        if t == "reset":
            sock.sendall(ws_frame(observation({"metadata": {}})))
        elif t == "step" and data.get("type") == "list_tools":
            sock.sendall(ws_frame(observation({"metadata": {}, "tools": TOOLS})))
        elif t == "step" and data.get("type") == "call_tool":
            result, error = call(data.get("tool_name"), data.get("arguments") or {})
            sock.sendall(ws_frame(observation(
                {"metadata": {}, "tool_name": data.get("tool_name"),
                 "result": result, "error": error})))
        elif t == "state":
            sock.sendall(ws_frame(json.dumps(
                {"type": "state", "data": {"episode_id": None, "step_count": 0}},
                separators=(",", ":"))))
        else:
            sock.sendall(ws_frame(json.dumps(
                {"type": "error",
                 "data": {"message": f"Unknown message type: {t}",
                          "code": "UNKNOWN_TYPE"}}, separators=(",", ":"))))


# ------------------------------------------------------------------- dispatch

def handle(sock):
    head = b""
    while b"\r\n\r\n" not in head:
        d = sock.recv(65536)
        if not d:
            return
        head += d
    raw, rest = head.split(b"\r\n\r\n", 1)
    lines = raw.decode("latin1").split("\r\n")
    method, path, _ = lines[0].split(" ", 2)
    hdrs = {}
    for ln in lines[1:]:
        if ":" in ln:
            k, v = ln.split(":", 1)
            hdrs[k.strip().lower()] = v.strip()

    if path == "/ws" and hdrs.get("upgrade", "").lower() == "websocket":
        return handle_ws(sock, hdrs["sec-websocket-key"])

    body = rest
    n = int(hdrs.get("content-length", 0))
    while len(body) < n:
        body += sock.recv(65536)

    if path == "/health":
        out = b'{"status":"healthy"}'
    elif path == "/mcp" and method == "POST":
        try:
            req = json.loads(body)
        except Exception:
            resp = {"jsonrpc": "2.0", "id": None,
                    "error": {"code": -32700, "message": "Parse error", "data": None}}
        else:
            resp = rpc(req) if isinstance(req, dict) else {
                "jsonrpc": "2.0", "id": None,
                "error": {"code": -32700, "message": "Parse error", "data": None}}
        out = json.dumps(resp, separators=(",", ":")).encode()
    else:
        sock.sendall(b"HTTP/1.1 404 Not Found\r\ncontent-length: 0\r\n"
                     b"connection: close\r\n\r\n")
        return
    sock.sendall(b"HTTP/1.1 200 OK\r\ncontent-type: application/json\r\n"
                 + f"content-length: {len(out)}\r\n\r\n".encode() + out)
    handle(sock)                      # keep-alive: httpx reuses the connection


def serve():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", PORT))
    s.listen(16)
    while True:
        c, _ = s.accept()
        threading.Thread(target=lambda k=c: (handle(k), k.close()),
                         daemon=True).start()


# ------------------------------------------------------------------ the proof

async def prove(mode):
    from openenv.core.mcp_client import MCPToolClient
    c = MCPToolClient(base_url=f"http://127.0.0.1:{PORT}")
    if mode == "production":
        c.use_production_mode = True
    print(f"\n--- MCPToolClient, mode={mode} ---")
    tools = await c.list_tools(use_cache=False)
    print("  list_tools ->", [(t.name, t.description, sorted(t.input_schema))
                              for t in tools])
    print("  has_tool('echo_message') ->", await c.has_tool("echo_message"))
    print("  call_tool('echo_message', message='Hello!') ->",
          repr(await c.call_tool("echo_message", message="Hello!")))
    try:
        r = await c.call_tool("nope")
        print("  call_tool('nope') ->", repr(r), "  (NO EXCEPTION)")
    except Exception as e:
        print(f"  call_tool('nope') -> !! {type(e).__name__}: {e}")
    await c.close()
    return [t.name for t in tools]


async def main():
    a = await prove("default")
    b = await prove("production")
    print("\nRESULT:", "IDENTICAL TOOL TABLE VIA BOTH DOORS" if a == b else "DIVERGED")


if __name__ == "__main__":
    threading.Thread(target=serve, daemon=True).start()
    import time as _t
    _t.sleep(0.5)
    asyncio.run(main())
