#!/usr/bin/env python3
"""ORACLE 6 -- verifiers' shipped tool-discovery predicate, run against OUR /schema.

WHAT THIS IS      The one decision `verifiers` makes about an OpenEnv server
                  before it will look for tools, taken out of the reference tree
                  UNCHANGED and applied to `envs/echo_tools.c`. Its OpenEnv
                  taskset reads a single field of `GET /schema` --
                  `response.json()["action"]["title"]` -- and only if that title
                  is one of three names does it `step({"type": "list_tools"})` to
                  discover the tools an environment advertises
                  (v1/tasksets/openenv/taskset.py, the `if ... in { ... }` around
                  line 96). This oracle asserts the OUTCOME of that predicate on
                  our live server: does verifiers decide "this environment has
                  tools"?

WHAT THIS IS NOT  A test that reads a title WE hardcoded. The set of titles is
                  extracted from the verifiers source with `ast` at run time, so
                  the judge is upstream's literal and not our paraphrase of it: a
                  rename in that file (a fourth accepted title, a dropped one)
                  changes what this oracle grades against, which is the whole
                  point of grading against somebody else's code.

WHY IT EXISTS. The bug it guards is invisible to every byte-diff. `GET /schema`
answering 200 with a well-formed document is CONFORMANT -- the reference
validator (oracle 1) passes it, and t_replay can only diff bytes it was given.
But a title outside verifiers' set does not FAIL anything; it silently switches
tool discovery OFF, so a real trainer drives a tool environment as a toolless
one and never calls a tool. Before item 7 our generated title was `EchoAction`,
in no such set; our own schema-driven `examples/oe_agent` sent `{}` at
echo_tools for the same reason. This oracle is the assertion that closing it
actually flipped the predicate, measured the way verifiers measures it.

Usage:  interop_verifiers_schema.py http://127.0.0.1:PORT /path/to/taskset.py
Prints one line per check and `INTEROP VERIFIERS OK` on success, nothing else.
"""

import ast
import json
import sys
import urllib.request

# The title our OLD generator produced for an environment named
# "EchoEnvironment" with no action field table: "EchoEnvironment" - "Environment"
# + "Action". It is here as the NEGATIVE control -- the predicate must say NO to
# it -- so this script also demonstrates what the bug was, not only that it is
# gone. src/proto/schema.c's model_title is the derivation.
OLD_GENERATED_TITLE = "EchoAction"

failures = []


def check(what, got, want):
    if got == want:
        print(f"  ok    {what}")
    else:
        print(f"  FAIL  {what}\n          got:  {got!r}\n          want: {want!r}")
        failures.append(what)


def predicate_titles(taskset_path):
    """The set of action titles that make verifiers attempt tool discovery.

    Extracted from the taskset SOURCE, not imported: the taskset needs the whole
    vf framework and an async client to run, and all we want is the one literal
    it branches on. We find the `X.get("title") in {...}` comparison and read
    the set. Anchored, not hopeful -- if that exact shape is not found, we say so
    rather than guess, because a silently-empty set would pass every title.
    """
    tree = ast.parse(open(taskset_path, encoding="utf-8").read())
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Compare) and len(node.ops) == 1
                and isinstance(node.ops[0], ast.In)):
            continue
        left = node.left
        reads_title = (
            isinstance(left, ast.Call)
            and isinstance(left.func, ast.Attribute)
            and left.func.attr == "get"
            and len(left.args) >= 1
            and isinstance(left.args[0], ast.Constant)
            and left.args[0].value == "title"
        )
        comp = node.comparators[0]
        if reads_title and isinstance(comp, (ast.Set, ast.List, ast.Tuple)):
            titles = {e.value for e in comp.elts
                      if isinstance(e, ast.Constant) and isinstance(e.value, str)}
            if titles:
                return titles
    raise LookupError(
        "no `action_schema.get(\"title\") in {...}` predicate in " + taskset_path
    )


def main(base_url, taskset_path):
    titles = predicate_titles(taskset_path)
    print(f"  ..    verifiers accepts action.title in {sorted(titles)}")

    with urllib.request.urlopen(base_url + "/schema", timeout=10) as r:
        schema = json.load(r)
    our_title = schema["action"].get("title")
    print(f"  ..    our GET /schema action.title is {our_title!r}")

    # THE PREDICATE, VERBATIM: `action_schema.get("title") in {...}`. Its value is
    # verifiers' decision about whether to discover tools on this server.
    decides_has_tools = our_title in titles
    check("verifiers decides envs/echo_tools.c HAS tools", decides_has_tools, True)

    # THE NEGATIVE CONTROL. The title our generator used to emit is outside the
    # set, so the same predicate would have said NO -- which is the bug item 7
    # closed, stated as an assertion rather than a sentence.
    check("the old generated title would have said NO",
          OLD_GENERATED_TITLE in titles, False)

    if failures:
        print(f"INTEROP VERIFIERS FAILED: {len(failures)}")
        return 1
    print("INTEROP VERIFIERS OK")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print("usage: interop_verifiers_schema.py http://127.0.0.1:PORT taskset.py")
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2]))
