/* echo_tools.c — an environment whose whole surface is its tool table. Not
 * protocol; see envs/README.md.
 *
 * It carries no `READ:` marker, for the same reason envs/rewards.c carries none:
 * the guided path in docs/TOUR.md is a numbered list and its steps 4 and 5 are
 * already the two environments a newcomer needs. Where this file belongs on that
 * path is a decision for the tour, not for a fixture.
 *
 * READ THIS AFTER envs/echo.c, which is the same environment WITHOUT tools.
 * Echo has an action and an observation; this one has neither worth the name and
 * two tools instead, which is what an environment looks like when an AGENT is
 * the thing on the other end rather than a trainer. It is still a table and
 * three callbacks, and it still writes no arena token — `tools/check.sh` rule 10
 * greps this file for the same four spellings it greps envs/echo.c for, so the
 * claim "declaring tools costs an author no memory management" is a build
 * failure rather than a sentence in a header.
 *
 * IT IS ALSO HALF OF THE TEST ORACLE, WHICH IS WHY IT MAY NOT BE IMPROVED. The
 * four frames of corpus case 74 in tests/fixtures/reference-corpus.json were
 * captured from the reference's `envs/echo_env` (port 8902), of which the code
 * below is a literal port. Change it and you have not changed an example, you
 * have changed what the corpus MEANS: a replay would then be diffing our bytes
 * against a recording of some other environment.
 *
 * So both descriptions end in a full stop, because they are the first lines of
 * two Python docstrings; the reset metadata is `{"status":"ready","message":
 * "Echo environment ready!"}` in that key order, because a pydantic dict keeps
 * insertion order; the reset reward is `0.0` and not `0`, a REAL, because the
 * Python is `reward=0.0`; and both tools publish the same argument schema as a
 * LITERAL, for the reason spelled out at ECHO_ARGS_SCHEMA below. Each of those
 * is a byte in the fixtures. tests/echo_tools_env.h is this table again without
 * the `main` — the same pair envs/counter.c and tests/counter_env.h are, for the
 * same reason: a file in envs/ is a PROGRAM, and the replay in tests/t_replay.c
 * must link no socket and no port at all. Change one and change the other, or
 * the program and the oracle stop describing the same environment.
 *
 *     ./build/rel/bin/echo_tools --port 8902   # the port the capture ran on
 *
 * WHAT THE REFERENCE DOES THAT THIS DOES NOT. `episode_id` there is
 * `str(uuid4())`; a random source is what this program does not have (`rand` is
 * banned outright — tools/check.sh rule 1), so `state` reports the same fixed id
 * envs/counter.c reports for the same reason. Nothing in the captured corpus
 * reads it.
 */

#include <openenv/openenv.h>

/* THE ONE PLACE THIS FILE SPELLS PROTOCOL, AND IT IS A QUOTATION.
 *
 * `args_schema_json` is the per-tool escape hatch, and this is the case it
 * exists for. The captured schema orders a property's keys `type, description`
 * and carries no `title`, which is FastMCP's PRUNED schema; the generator in
 * src/proto/schema.c reproduces pydantic, which emits `description, title,
 * type` in ASCII order. No generator here can produce the captured bytes, so
 * the fixture that replays them hands the schema over whole and the header
 * comment above says whose bytes they are.
 *
 * AN ORDINARY ENVIRONMENT DOES NOT DO THIS. It declares an `oe_field` table —
 * the same table an action uses — and lets the generator write the schema:
 *
 *     static const oe_field ECHO_ARGS[] = {
 *         { "message", OE_F_STR, NULL, "The message to echo back" },
 *         OE_FIELDS_END
 *     };
 *
 * Both tools in the capture publish the identical schema, so both rows point at
 * this one literal. */
static const char ECHO_ARGS_SCHEMA[] =
    "{\"additionalProperties\":false,\"properties\":{\"message\":{"
    "\"type\":\"string\",\"description\":\"The message to echo back\"}},"
    "\"required\":[\"message\"],\"type\":\"object\"}";

/* THE TWO SCHEMA LITERALS THAT MAKE GET /schema REPRODUCE ITS OWN SOURCE, AND
 * THE REASON THEY ARE HERE RATHER THAN GENERATED — the same reason
 * ECHO_ARGS_SCHEMA is: the generator in src/proto/schema.c reproduces PYDANTIC,
 * and these two shapes are not pydantic models an author declared. They are the
 * reference's `CallToolAction` and `CallToolObservation`, the MCP action and
 * observation classes the framework installs on a tool-bearing environment
 * BEFORE any environment code runs (env_server/serialization.py:29-38 selects
 * `action_cls`; the observation is the paired `CallToolObservation`). No
 * `oe_field` table describes them: `type` is a `const`-and-`default`
 * discriminator, `error` is an `anyOf` over a `$ref`, and `CallToolObservation`
 * carries a `$defs` block — three keywords schema.c does not emit and will not
 * grow, because growing them would be inventing protocol to describe protocol
 * (the pruned lesson at GAP-22, decode.c).
 *
 * WHY THESE BYTES MAY LAND HERE THOUGH THIS FILE IS HALF AN ORACLE. The header
 * above says echo_tools.c may not be IMPROVED, because its bytes are diffed
 * against a recording of the reference's echo_env. This change does not improve
 * the environment; it makes GET /schema reproduce the recording. Corpus case 88
 * (GET /schema on 8902, tests/fixtures/reference-corpus.json) IS that document,
 * 3061 bytes, and every byte below was copied out of it — never synthesised. The
 * previous output was the generator's honest EchoAction/EchoObservation for an
 * environment with no field table, which happened to be 1234 bytes of a
 * different shape than the echo_env this file ports. Handing the captured schema
 * over whole turns a NOT-YET divergence (case 87 in tests/t_replay.c, held as
 * bytes only because we had not yet copied them) into a byte-for-byte REPLAY.
 * The oracle is not weakened: the round trip still proves our parser and writer
 * carry `$defs`, `$ref`, `const`, `enum` and every `\n` through unchanged, which
 * is a real property and the same one ECHO_ARGS_SCHEMA and case 74 already test.
 *
 * The keyword order inside each object is ASCII-sorted where it is pydantic's
 * (`additionalProperties` < `description` < `properties` < `required` < `title`
 * < `type`) and declaration order where it is a model's field list — the two
 * regimes WART-09 names in schema.c — but this file asserts neither: it copies
 * the bytes and our writer preserves whatever order it parsed. */
static const char CALL_TOOL_ACTION_SCHEMA[] =
    "{\"additionalProperties\":false,\"description\":\"Call a specific tool via MCP.\\n\\nThis action triggers MCP's tools/call operation with the\\nspecified tool name and arguments.\","
    "\"properties\":{\"metadata\":{\"additionalProperties\":true,"
    "\"description\":\"Additional metadata for the action\","
    "\"title\":\"Metadata\",\"type\":\"object\"},\"type\":{\"const\":\"call_tool\","
    "\"default\":\"call_tool\",\"description\":\"Action type discriminator\","
    "\"title\":\"Type\",\"type\":\"string\"},\"tool_name\":{\"description\":\"Name of the tool to call\","
    "\"title\":\"Tool Name\",\"type\":\"string\"},\"arguments\":{\"additionalProperties\":true,"
    "\"description\":\"Arguments to pass to the tool\",\"title\":\"Arguments\","
    "\"type\":\"object\"}},\"required\":[\"tool_name\"],\"title\":\"CallToolAction\","
    "\"type\":\"object\"}";
static const char CALL_TOOL_OBSERVATION_SCHEMA[] =
    "{\"$defs\":{\"ToolError\":{\"additionalProperties\":false,"
    "\"description\":\"Structured error for tool execution failures.\\n\\nThis is used for transport/framework errors, NOT for errors returned\\nby the tool itself (those go in the result field).\","
    "\"properties\":{\"error_type\":{\"$ref\":\"#/$defs/ToolErrorType\","
    "\"description\":\"Category of the error\"},\"message\":{\"description\":\"Human-readable error message\","
    "\"title\":\"Message\",\"type\":\"string\"}},\"required\":[\"error_type\","
    "\"message\"],\"title\":\"ToolError\",\"type\":\"object\"},"
    "\"ToolErrorType\":{\"description\":\"Types of errors that can occur during tool execution.\","
    "\"enum\":[\"execution_error\",\"invalid_args\",\"transport_error\","
    "\"tool_not_found\",\"timeout\"],\"title\":\"ToolErrorType\","
    "\"type\":\"string\"}},\"additionalProperties\":false,\"description\":\"Response from tool execution.\\n\\nContains the tool's result or an error if the call failed.\\nTool-specific errors (from the tool itself) are included in the result.\\nTransport/framework errors use the error field.\","
    "\"properties\":{\"done\":{\"default\":false,\"description\":\"Whether the episode has terminated\","
    "\"title\":\"Done\",\"type\":\"boolean\"},\"reward\":{\"anyOf\":[{\"type\":\"boolean\"},{\"type\":\"integer\"},{\"type\":\"number\"},{\"type\":\"null\"}],"
    "\"default\":null,\"description\":\"Reward signal from the last action\","
    "\"title\":\"Reward\"},\"metadata\":{\"additionalProperties\":true,"
    "\"description\":\"Additional metadata for the observation\","
    "\"title\":\"Metadata\",\"type\":\"object\"},\"tool_name\":{\"description\":\"Name of the tool that was called\","
    "\"title\":\"Tool Name\",\"type\":\"string\"},\"result\":{\"default\":null,"
    "\"description\":\"Tool-specific result (may include tool errors)\","
    "\"title\":\"Result\"},\"error\":{\"anyOf\":[{\"$ref\":\"#/$defs/ToolError\"},{\"type\":\"null\"}],"
    "\"default\":null,\"description\":\"Transport/framework error if call failed\"}},"
    "\"required\":[\"tool_name\"],\"title\":\"CallToolObservation\","
    "\"type\":\"object\"}";

/* One session's state, zeroed by the server before anything sees it.
 *
 * `steps` is the whole of it, and it is here to be WATCHED rather than used:
 * count_step below moves it on one door and not the other, and `state` is where
 * a reader sees which. */
typedef struct {
    int64_t steps;
} echo_tools;

/* THE DUAL API BOUNDARY, AS THREE LINES OF ENVIRONMENT CODE — and the reason
 * `stepwise` is a member an author can read rather than framework magic.
 *
 * A tool call arriving on the TRAINER door (`{"type":"step"}` on /ws, POST
 * /step) is a step: the reference's `step_count` moves and the answer carries
 * `reward` and `done`. The same tool arriving on the AGENT door (POST /mcp,
 * WS /mcp, `{"type":"mcp"}` on /ws) is not: its answer is a bare JSON-RPC
 * result with nowhere to put either. MCP-STORY §2.6 measured that on ONE
 * WebSocket against the reference — `episode_id` constant across all eleven
 * frames, two trainer-door calls moving `step_count` 0->1->2, two agent-door
 * calls leaving it at 2 — and this `if` is the LOCAL HALF of that measurement.
 * The agent-door rows reproduce exactly; the trainer-door rows do not, for the
 * reason in the next paragraph, because the reference's first trainer-door call
 * was a `list_tools` that counts there and does not here. The four frames below
 * are the part that reproduces, and you can run them:
 *
 *     -> {"type":"step","data":{"type":"call_tool","tool_name":"echo_message",
 *                               "arguments":{"message":"Hi!"}}}
 *     -> {"type":"state"}                      step_count moved
 *     -> {"type":"mcp","data":{"jsonrpc":"2.0","id":1,"method":"tools/call",
 *          "params":{"name":"echo_message","arguments":{"message":"Hi!"}}}}
 *     -> {"type":"state"}                      step_count did not
 *
 * WHAT THIS COUNTER IS NOT. It is not the reference's `step_count`, and the
 * difference is a divergence rather than an accident. There, `step()` increments
 * once per step MESSAGE (echo_environment.py:185) — a discovery counts, and so
 * does a call that named no tool. Here the framework answers both of those
 * without running any environment code at all, so only a handler that RAN can
 * count. Measured, driving the genuine `MCPToolClient` through the identical
 * script against both servers: one `list_tools`, two good calls and one bad one
 * left the reference at `step_count=4` and this file at `step_count=2`. A
 * trainer that counts steps sees a different number; nothing else differs.
 *
 * Neither handler sets `reward` or `done`, on either door, because the
 * reference's echo environment answers `"reward":null,"done":false` for every
 * tool call it has ever been captured answering (corpus case 74, frames 2-4). */
static void count_step(void *self, const oe_tool_out *out)
{
    if (out->stepwise) {
        ((echo_tools *) self)->steps++;
    }
}

/* `def echo_message(message: str) -> str: return message`
 *
 * The whole author contract, in four lines: read an argument with a fallback,
 * put a value in the answer, return. NOTHING VALIDATED `args` — we publish an
 * `input_schema` and enforce none of it, which is what the branch of the
 * reference we emit does (GAP-21, stated at the argument path in
 * src/server/mcp.c) — and the fallback is why that costs this file nothing. */
static oe_err t_echo_message(void *self, const oe_json *args, oe_tool_out *out)
{
    count_step(self, out);
    oe_tool_str(out, oe_obj_get_str(args, "message", ""));
    return OE_OK;
}

/* Python's `len()` counts CHARACTERS and C's `strlen` counts bytes, and the two
 * disagree for every message a European types. A UTF-8 character is one lead
 * byte plus its continuation bytes, so counting the bytes that are NOT
 * continuations is exactly `len(str)` — four lines, no library, and the
 * difference between a mirror and an approximation. */
static int64_t char_count(const char *s)
{
    int64_t n = 0;
    size_t  i;

    for (i = 0; s != NULL && s[i] != '\0'; i++) {
        if (((unsigned char) s[i] & 0xC0u) != 0x80u) {
            n++;
        }
    }
    return n;
}

/* `def echo_with_length(message: str) -> dict:
 *      return {"message": message, "length": len(message)}`
 *
 * A tool's result is ANY JSON value — the reference's own `{"jsonrpc":"2.0",
 * "id":2,"result":42}` is a complete answer — so `oe_tool_obj` hands back an
 * empty object that remembers its arena, and section 3's setters fill it. That
 * is the same trick `oe_obs.fields` uses, one type down: an author never names
 * an arena and never takes an error branch. */
static oe_err t_echo_with_length(void *self, const oe_json *args,
                                 oe_tool_out *out)
{
    const char *message = oe_obj_get_str(args, "message", "");
    oe_json    *result;

    count_step(self, out);
    result = oe_tool_obj(out);
    oe_obj_set_str(result, "message", message);
    oe_obj_set_int(result, "length", char_count(message));
    return OE_OK;
}

/* THE TABLE. Two tools, five members each, terminated by a sentinel — the same
 * const-table trick as oe_field, with no registry, no decorator and no
 * reflection. The `NULL` in the middle of each row is the `args` field table
 * this fixture does not use; see ECHO_ARGS_SCHEMA. */
/* clang-format off */
static const oe_tool ECHO_TOOLS[] = {
    { "echo_message", "Echo back the provided message.",
      NULL, ECHO_ARGS_SCHEMA, t_echo_message },
    { "echo_with_length", "Echo back the message with its length.",
      NULL, ECHO_ARGS_SCHEMA, t_echo_with_length },
    OE_TOOLS_END
};
/* clang-format on */

/* `Observation(done=False, reward=0.0, metadata={"status":"ready",
 *              "message":"Echo environment ready!"})`
 *
 * Corpus case 74 frame 1, and every byte of it is here: two metadata keys in
 * that order, a reward that is a REAL, and NO observation fields at all — the
 * whole `observation` object is its metadata, which is what an environment with
 * nothing to report looks like. */
static oe_err echo_tools_reset(void *self, const oe_json *params, oe_obs *out)
{
    /* WART-08: a reset over the WebSocket carries no validation at all, so
     * `params` is whatever the peer sent. This environment reads none of it —
     * the reference's `seed` is unused there too. */
    (void) params;
    ((echo_tools *) self)->steps = 0;

    oe_obj_set_str(out->metadata, "status", "ready");
    oe_obj_set_str(out->metadata, "message", "Echo environment ready!");
    out->reward = OE_REWARD_REAL(0.0);
    return OE_OK;
}

/* AN ORDINARY ACTION, ON AN ENVIRONMENT THAT HAS NONE.
 *
 * The two tool actions never reach here: the framework recognises
 * `{"type":"list_tools"}` and `{"type":"call_tool",…}` from the table above and
 * answers them from it, which is the whole reason the table exists (GAP-22 is
 * at that sniff, in src/proto/decode.c). What is left for `step` is everything
 * else — and on the reference, "everything else" never reaches `step()` at all.
 *
 * THAT IS MEASURED, AND IT CORRECTS THE OBVIOUS READING OF THE PYTHON. The
 * reference's `_step_impl` does answer an unknown action with an observation
 * carrying `{"error": f"Unknown action type: {type(action).__name__}. …"}` —
 * but its request model is `CallToolAction`, whose `tool_name` is REQUIRED, so
 * the validator refuses first and the method is dead on the wire. Both servers,
 * `POST /step {"action":{}}`, side by side:
 *
 *   reference 8902  422 {"detail":[{"type":"missing","loc":["tool_name"],…}]}
 *   this file       200 {"observation":{"metadata":{"error":"Unknown action
 *                       type. …"}},"reward":0.0,"done":false,…}
 *
 * The divergence is the const table above this one: an environment whose tools
 * are its whole surface declares no action fields, so an empty action is legal
 * here and a 422 there. `{"action":{"amount":1}}` diverges by one item for the
 * same reason — the reference reports the missing `tool_name` beside the extra
 * `amount`, and we report only the extra. No capture pins either, and the
 * alternative is a field table that claims to be a pydantic model this
 * generator cannot reproduce (no `const`, no `$defs`) — which would be a
 * costlier lie than an honest paragraph.
 *
 * So the sentence below is OURS, and it names the two `type` values that DO
 * work here rather than two Python classes that do not exist. */
static oe_err echo_tools_step(void *self, const oe_json *action, oe_obs *out)
{
    (void) self;
    (void) action;
    oe_obj_set_str(out->metadata, "error",
                   "Unknown action type. Use list_tools or call_tool for MCP "
                   "interactions.");
    out->reward = OE_REWARD_REAL(0.0);
    return OE_OK;
}

/* The two base `State` fields, and the second one is the point of this file:
 * run the four frames quoted at count_step and watch `step_count` move once. */
static oe_err echo_tools_state(void *self, oe_json *out)
{
    oe_obj_set_str(out, "episode_id", "ep-fixed");
    oe_obj_set_int(out, "step_count", ((echo_tools *) self)->steps);
    return OE_OK;
}

/* `name` is the Python CLASS name, which is what GET /metadata reports
 * (WART-07); `task_env_name` is the manifest name. Both were read off the live
 * 8902 rather than guessed: `{"name":"EchoEnvironment","description":
 * "EchoEnvironment environment",…}` and `["echo_env"]`. */
static const oe_env ECHO_TOOLS_ENV = {
    .name          = "EchoEnvironment",
    .description   = "EchoEnvironment environment",
    .task_env_name = "echo_env",

    /* No action or observation FIELD TABLE — this environment's vocabulary is
     * its TOOLS. But GET /schema is not silent about that: the framework the
     * reference ports installs `CallToolAction`/`CallToolObservation` as the
     * action and observation classes of any tool-bearing environment, so its
     * /schema publishes THOSE, not two empty base shapes. We hand the captured
     * pair over as literals for the reason at CALL_TOOL_ACTION_SCHEMA above:
     * they are not pydantic models schema.c can generate. The alternative — the
     * generator's derived `EchoAction` with `metadata` alone — is honest about
     * having no field table and WRONG about what this environment is, because
     * verifiers' shipped taskset (v1/tasksets/openenv/taskset.py:96-100) reads
     * `action.title` to decide whether to discover tools, and a title that is
     * not `Action`, `CallToolAction` or `ListToolsAction` silently turns tool
     * discovery off. `CallToolAction` turns it on, which is what the reference's
     * own /schema does. */
    .tools                   = ECHO_TOOLS,
    .action_schema_json      = CALL_TOOL_ACTION_SCHEMA,
    .observation_schema_json = CALL_TOOL_OBSERVATION_SCHEMA,

    .state_size = sizeof(echo_tools),
    .reset      = echo_tools_reset,
    .step       = echo_tools_step,
    .state      = echo_tools_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &ECHO_TOOLS_ENV);
}
