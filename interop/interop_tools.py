#!/usr/bin/env python3
"""ORACLE 1 -- the genuine `MCPToolClient` drives a C environment, end to end.

WHAT THIS IS      The reference project's own agent-side tool client,
                  unmodified, from the reference's own tree, pointed at
                  `build/rel/bin/echo_tools`. It is the peer we did not write
                  grading the half of the dual API boundary this project only
                  learned to speak in `MCP-STORY.md` SS2 -- and it is the
                  tool-table twin of `interop_client.py`, which does the same
                  job for the trainer door.
WHAT THIS IS NOT  A test of our client, our encoders, or our idea of what MCP
                  is. Every assertion below is about a value that came back
                  through `openenv.core.mcp_client`, built by pydantic models
                  with `extra="forbid"`, from bytes a C program wrote.

TWO CONFUSIONS OF THE UPSTREAM API ARE REPRODUCED HERE ON PURPOSE, because
hiding them would make this script disagree with the code it is grading.

  1. `mode="production"` IS THE ONLY VALUE THE CONSTRUCTOR ACCEPTS
     (`mcp_client.py:141-142`) AND IT DOES NOT SELECT THE PRODUCTION DOOR.
     `__init__` then sets `self.use_production_mode = False` (`:157`) and no
     constructor parameter can change it, so the client's default door is the
     TRAINER's WebSocket -- `WS /ws`, step-framed, with rewards -- and not
     `POST /mcp`. That is the finding in `MCP-STORY.md` SS1.2 and it is why this
     script grades the step door by default.
  2. `MCPToolClient` IS ASYNCHRONOUS. `list_tools`, `call_tool` and `has_tool`
     are coroutines; `.sync()` is the shipped wrapper that makes them ordinary
     calls. `MCP-STORY.md` SS4 sketches the script without it and the live API
     answers `TypeError: 'coroutine' object is not iterable` -- the live
     reference wins, and this is the corrected form.

Usage:  interop_tools.py http://127.0.0.1:PORT
Prints one line per check and `INTEROP TOOLS OK` on success, nothing else.
"""

import sys

from openenv.core.mcp_client import MCPToolClient

# What envs/echo_tools.c declares, which is a literal port of the reference's
# own `envs/echo_env`. The schema keys are compared SORTED because the client
# hands back a dict and Python dicts compare by content, not by order -- the key
# ORDER is a wire fact and tests/t_replay.c owns it.
WANT_TOOLS = [
    ("echo_message", "Echo back the provided message."),
    ("echo_with_length", "Echo back the message with its length."),
]
WANT_SCHEMA_KEYS = ["additionalProperties", "properties", "required", "type"]

failures = []


def check(what, got, want):
    if got == want:
        print(f"  ok    {what}")
    else:
        print(f"  FAIL  {what}\n          got:  {got!r}\n          want: {want!r}")
        failures.append(what)


def main(base_url):
    client = MCPToolClient(base_url=base_url, mode="production").sync()
    with client:
        tools = client.list_tools()

        # THE TOOL TABLE, THROUGH THE CLIENT'S OWN TYPE. `openenv.core.
        # env_server.mcp_types.Tool` is `extra="forbid"` with exactly three
        # fields, so a fourth key on the wire would have raised before this
        # line -- which means the "three keys and no more" claim is enforced by
        # the peer rather than asserted by us.
        check("list_tools names and descriptions",
              [(t.name, t.description) for t in tools], WANT_TOOLS)
        for t in tools:
            check(f"{t.name}.input_schema keys", sorted(t.input_schema),
                  WANT_SCHEMA_KEYS)
            check(f"{t.name}.input_schema.required",
                  t.input_schema.get("required"), ["message"])

        # A CALL, AND ITS ANSWER IS THE BARE VALUE. `mcp_client.py:462-465`
        # unwraps a `data` key if it finds one and returns the whole result
        # otherwise; we send the value itself, so this is the second branch.
        check("call_tool echo_message", client.call_tool("echo_message",
                                                         message="Hello!"),
              "Hello!")

        # A DICT RESULT, and the character count that is not a byte count.
        # Python's len() counts characters; C's strlen counts bytes; "héllo" is
        # six bytes and five characters, and envs/echo_tools.c counts the way
        # Python does.
        check("call_tool echo_with_length",
              client.call_tool("echo_with_length", message="héllo"),
              {"message": "héllo", "length": 5})

        # THE FAILURE CHANNEL, WORD FOR WORD. `Unknown tool: 'nope'` is
        # FastMCP's `f"Unknown tool: {name!r}"`, reproduced in C because
        # src/proto/pyrepr.c owns Python's repr; `tool_not_found` is one of the
        # five spellings in `mcp_types.py:198-205`. The client composes the
        # sentence around both, so getting either wrong shows up here.
        try:
            client.call_tool("nope")
            check("call_tool nope raises", "returned normally", "RuntimeError")
        except RuntimeError as e:
            check("call_tool nope message", str(e),
                  "Tool 'nope' failed: Unknown tool: 'nope' (type: tool_not_found)")

    if failures:
        print(f"INTEROP TOOLS FAILED: {len(failures)}")
        return 1
    print("INTEROP TOOLS OK")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[-3])
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
