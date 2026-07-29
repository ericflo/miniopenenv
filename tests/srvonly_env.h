/* srvonly_env.h — a literal port of interop/mcp_srvonly_env.py, which is the
 * environment corpus cases 80, 81 and 82 were captured against. Not protocol;
 * see docs/TOUR.md.
 *
 * WHAT THIS IS. The other half of the only capture in this repository whose
 * `POST /mcp` bytes are OpenEnv's own decisions and nothing else. The Python
 * declares `mcp_server` and no `mcp_client`, which reaches
 * `http_server.py:945-958` — the reference's own FastMCP-free branch, three
 * keys, camelCase, with no third-party model anywhere in the answer. That is
 * the shape MCP-STORY.md §2.5 chose for the agent door, and this file is what
 * makes the choice REPLAYABLE rather than merely cited.
 *
 * WHY IT EXISTS AT ALL, given that nothing else here needs it. The bet this
 * project made on the agent door is a bet on a branch no SHIPPED environment
 * reaches, so the red team's sharpest objection was that the corpus contained
 * branch 2's bytes and none of branch 3's. Capturing them closed half of that;
 * this file closes the other half. Without it those three cases are a recording
 * nothing is graded against, which is a fixture in name only.
 *
 * WHY IT HAS NO `envs/` TWIN, unlike counter_env.h and echo_tools_env.h. Those
 * two are environments a reader is invited to copy. This one is not: its two
 * tools exist to demonstrate two `or`s in somebody else's dispatcher, and a
 * program in envs/ is an example. So it lives here alone, and its
 * un-copyability is the reason.
 *
 * DO NOT "IMPROVE" IT — three details are bytes in the fixtures:
 *
 *   - `bump`'s schema is a LITERAL whose keys are in the author's order and not
 *     ASCII order, and it carries `title` and `default` and no `required` at
 *     all. That is the point of the capture: `inputSchema` is `tool.parameters`
 *     VERBATIM, so whatever a generator emits is a legal value there.
 *   - `cat` declares neither a description nor a schema, and publishes
 *     `"description":""` and `"inputSchema":{}` rather than omitting either key.
 *     That is WART-28, and it is why this second tool is here.
 *   - `bump` DOUBLES rather than adds, because the Python is `amount * 2` and
 *     the capture's answer to `{"amount":21}` is `42`.
 *
 * AND THREE THINGS IT DELIBERATELY DOES NOT REPRODUCE — all three are ours, so
 * do not "restore" them in the name of fidelity:
 *
 *   - The Python's `amount * 2` answers `{"amount":"seven"}` with
 *     `"sevenseven"`, because nothing between the socket and the function
 *     checks the published `"type":"integer"`. That is GAP-21 measured, and it
 *     is a fact about Python's `*` rather than about OpenEnv: `oe_obj_get_int`
 *     here answers the fallback for a string, so this mirror returns 2. No
 *     capture pins it, and reproducing a language's operator overloading is not
 *     what the escape hatch is for.
 *   - `_bump(**arguments)` refuses four inputs with a -32603 whose MESSAGE is
 *     CPython's own — `arguments` that is null or an array, and any key `bump`
 *     or `cat` does not declare — measured live on 8906 and tabulated at GAP-21
 *     in `src/server/mcp.c`. Item 8(b) made our agent door refuse the same four
 *     with the same -32603 CODE, so the DECISION is reproduced now; the SENTENCE
 *     is not and cannot be (it names a Python function), which is why corpus case
 *     90 stays a divergence. The handlers below are unchanged — the host refuses
 *     before they run — so "both servers validate exactly nothing", which an
 *     earlier banner said, is wrong: the reference enforces its SIGNATURE and we
 *     enforce the published schema's KEY SET as the stand-in C has for it.
 *   - The multiply SATURATES here and grows a bignum there. `{"amount":
 *     9223372036854775807}` is `18446744073709551614` on 8906 and `INT64_MAX`
 *     here; unsaturated it was undefined behaviour, which is worse than either.
 *     That is the family of divergence 6 in docs/NOT-THE-PROTOCOL.md.
 */
#ifndef OE_TESTS_SRVONLY_ENV_H
#define OE_TESTS_SRVONLY_ENV_H

#include "openenv/openenv.h"

#include <stdint.h>

/* `{"additionalProperties": False, "properties": {"amount": {...}}, "type":
 * "object"}` — the dict written by hand in the Python, on the wire in exactly
 * that key order because the dispatcher copies it rather than regenerating it.
 * A pydantic model would have produced `description, title, type` inside the
 * property and a `required` list outside it; this has neither, and the
 * difference is the evidence. */
#define OE_SRVONLY_BUMP_SCHEMA                                                 \
    "{\"additionalProperties\":false,\"properties\":{\"amount\":{"            \
    "\"type\":\"integer\",\"description\":\"How much\",\"default\":1,"        \
    "\"title\":\"Amount\"}},\"type\":\"object\"}"

typedef struct {
    int64_t n;
} oe_srvonly;

/* `def _bump(amount: int = 1) -> int: return amount * 2`
 *
 * The default is `1`, and it is spelled twice — once in the published schema
 * above and once in the fallback below — because the schema is advertisement
 * and the fallback is behaviour, and on this branch nothing connects them. That
 * is uncomfortable to look at, which is the correct reaction to GAP-21.
 *
 * THE SATURATION IS OURS AND NOT THE PYTHON'S — see the note at the bottom of
 * the banner. `amount` arrives from an unauthenticated peer and nothing on this
 * branch checks it against the `"type":"integer"` above, so the multiply is
 * `oe_obj_get_int(...) * 2` on a value the peer picks. That is undefined
 * behaviour past INT64_MAX/2, not a wrap: `{"amount":9223372036854775807}`
 * against build/san/libopenenv.a aborts with
 *   tests/srvonly_env.h:79: signed integer overflow: 9223372036854775807 * 2
 * which is one corpus row away from turning `make test` red. Saturated, exactly
 * as `envs/counter.c`'s `counter_add` and `tour/02_conformant.c` do, and for
 * the reason written there: undefined behaviour in a program a stranger is
 * invited to read is not a trade worth making. */
static oe_err oe_srvonly_bump(void *self, const oe_json *args,
                              oe_tool_out *out)
{
    int64_t n = oe_obj_get_int(args, "amount", 1);

    (void) self;
    oe_tool_int(out, n > INT64_MAX / 2   ? INT64_MAX
                     : n < INT64_MIN / 2 ? INT64_MIN
                                         : n * 2);
    return OE_OK;
}

/* `def _cat() -> str: return "meow"` — a tool with no arguments, no docstring
 * and no schema. No captured case calls it; it is in the table because
 * `tools/list` publishes it, and what it publishes is WART-28. */
static oe_err oe_srvonly_cat(void *self, const oe_json *args, oe_tool_out *out)
{
    (void) self;
    (void) args;
    oe_tool_str(out, "meow");
    return OE_OK;
}

/* clang-format off */
static const oe_tool OE_SRVONLY_TOOLS[] = {
    { "bump", "Double the amount.", NULL, OE_SRVONLY_BUMP_SCHEMA,
      oe_srvonly_bump },
    /* Both NULLs are load-bearing: description NULL is `""` on the wire and
     * schema NULL is `{}`, and neither key is omitted. */
    { "cat", NULL, NULL, NULL, oe_srvonly_cat },
    OE_TOOLS_END
};

static const oe_field OE_SRVONLY_ACTION_FIELDS[] = {
    { "amount", OE_F_INT, "1", NULL },
    OE_FIELDS_END
};

static const oe_field OE_SRVONLY_OBS_FIELDS[] = {
    { "total", OE_F_INT, "0", NULL },
    OE_FIELDS_END
};
/* clang-format on */

static oe_err oe_srvonly_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    ((oe_srvonly *) self)->n = 0;
    oe_obj_set_int(out->fields, "total", 0);
    return OE_OK;
}

static oe_err oe_srvonly_step(void *self, const oe_json *action, oe_obs *out)
{
    oe_srvonly *s = (oe_srvonly *) self;

    (void) action;
    s->n++;
    oe_obj_set_int(out->fields, "total", s->n);
    return OE_OK;
}

/* `State(episode_id="srvonly", step_count=self._n)`. A fixed id, like
 * probe_env.py's, so that a re-capture does not differ from itself. */
static oe_err oe_srvonly_state(void *self, oe_json *out)
{
    oe_obj_set_str(out, "episode_id", "srvonly");
    oe_obj_set_int(out, "step_count", ((oe_srvonly *) self)->n);
    return OE_OK;
}

static const oe_env OE_SRVONLY_ENV = {
    .name          = "SrvOnlyEnvironment",
    .description   = "SrvOnlyEnvironment environment",
    .task_env_name = "srvonly_env",

    .action_fields      = OE_SRVONLY_ACTION_FIELDS,
    .observation_fields = OE_SRVONLY_OBS_FIELDS,
    .tools              = OE_SRVONLY_TOOLS,

    .state_size = sizeof(oe_srvonly),
    .reset      = oe_srvonly_reset,
    .step       = oe_srvonly_step,
    .state      = oe_srvonly_state
};

#endif /* OE_TESTS_SRVONLY_ENV_H */
