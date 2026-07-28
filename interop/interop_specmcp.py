#!/usr/bin/env python3
"""ORACLE 6 -- a real MCP client fails, on purpose, IDENTICALLY to the reference.

WHAT THIS IS      The official `mcp` SDK's `streamablehttp_client` pointed at
                  two servers in turn -- the reference implementation and this
                  project -- and an assertion that both die on the same message
                  with the same sentence. That single comparison is what turns
                  "we do not implement spec-MCP" from a shortfall into a
                  REPRODUCTION: a peer we did not write cannot tell the two
                  servers apart, including in how they refuse it.
WHAT THIS IS NOT  A demonstration that OpenEnv's `/mcp` is broken. It is a
                  demonstration that `/mcp` is not the Model Context Protocol
                  and never claimed to be. RFC 003:74-77 in the reference tree
                  calls it a deliberately non-conformant custom transport, and
                  `src/proto/types.h` carries that paragraph.

WHAT ACTUALLY BLOCKS, MEASURED. `initialize` is the whole of it. The client
sends it as its first message, both servers answer JSON-RPC `-32601 Method not
found: initialize`, and the SDK raises `McpError` inside two nested
`ExceptionGroup`s from its TaskGroup. `notes/PROTOCOL.md` SS7.6 says the blocker
is a top-level `_meta` against `extra="forbid"`; that is wrong and
`MCP-STORY.md` SS1.4 corrects it -- `mcp.types.JSONRPCRequest.model_fields` is
`['method','params','jsonrpc','id']` and `_meta` travels INSIDE `params`, which
OpenEnv accepts and ignores.

The unwrapping matters: the SDK's failure arrives as
`ExceptionGroup(ExceptionGroup(McpError))`, and a script that compared
`str(outermost)` would compare "unhandled errors in a TaskGroup" against itself
and pass no matter what either server said.

Usage:  interop_specmcp.py LABEL=URL [LABEL=URL ...]
Prints one line per server and `SPEC-MCP IDENTICAL: <message>` when every server
failed the same way.
"""

import asyncio
import sys


def terminal(exc):
    """The innermost exception in a tree of ExceptionGroups and __cause__s.

    Depth-first and last-wins, because the SDK nests the interesting failure
    below two group layers and the layers all say the same uninformative thing.
    """
    for sub in getattr(exc, "exceptions", None) or []:
        return terminal(sub)
    if exc.__cause__ is not None:
        return terminal(exc.__cause__)
    return exc


async def probe(url):
    """Return `Type: message` for the failure, or a string starting with OK."""
    from mcp import ClientSession
    from mcp.client.streamable_http import streamablehttp_client

    try:
        async with streamablehttp_client(url, timeout=8) as (r, w, _):
            async with ClientSession(r, w) as s:
                info = await s.initialize()
                return f"OK (handshake completed: {info})"
    except BaseException as e:  # noqa: BLE001 -- an ExceptionGroup is a BaseException
        t = terminal(e)
        return f"{type(t).__name__}: {t}"


async def main(pairs):
    seen = {}
    for label, url in pairs:
        answer = await probe(f"{url.rstrip('/')}/mcp")
        print(f"  {label:<12} {answer}")
        seen.setdefault(answer, []).append(label)

    if len(seen) != 1:
        print("SPEC-MCP DIVERGED: the two servers refuse a real MCP client "
              "differently")
        return 1
    answer = next(iter(seen))
    if answer.startswith("OK"):
        # Not a pass. If a handshake ever completes, either somebody
        # implemented spec-MCP without saying so or the SDK stopped sending
        # `initialize` first -- and both of those are news that this oracle
        # exists to deliver rather than to swallow.
        print("SPEC-MCP UNEXPECTED: a genuine MCP client completed a "
              "handshake; SS3.3's refusal no longer describes reality")
        return 1
    if "Method not found: initialize" not in answer:
        print("SPEC-MCP UNEXPECTED: both servers failed identically, but not "
              "on `initialize` -- the measured blocker has moved")
        return 1
    print(f"SPEC-MCP IDENTICAL: {answer}")
    return 0


if __name__ == "__main__":
    args = []
    for arg in sys.argv[1:]:
        if "=" not in arg:
            print("usage: interop_specmcp.py LABEL=URL [LABEL=URL ...]")
            sys.exit(2)
        args.append(tuple(arg.split("=", 1)))
    if len(args) < 2:
        print("usage: interop_specmcp.py LABEL=URL [LABEL=URL ...]")
        sys.exit(2)
    sys.exit(asyncio.run(main(args)))
