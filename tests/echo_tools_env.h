/* echo_tools_env.h — a literal port of the reference's `envs/echo_env`, which
 * is the environment corpus cases 40, 41, 42, 74, 79, 83 and 85 were captured
 * against. Not protocol; see docs/TOUR.md.
 *
 * ONE ENVIRONMENT, TWO FILES, and this is the same pair `tests/counter_env.h`
 * and `envs/counter.c` are. `envs/echo_tools.c` is this table plus an
 * `oe_main`; it is the copy a reader runs and the copy `tools/check.sh` rule 10
 * greps for arena tokens. This one exists because a file in `envs/` is a
 * PROGRAM, and the corpus replay must link no socket, no port and no `main` at
 * all. Change one and change the other, or the program and the oracle stop
 * describing the same environment.
 *
 * WHAT IT IS HALF OF. `tests/t_replay.c` replays corpus case 74 against it —
 * three of that case's four frames byte for byte, with no socket and no Python
 * — and `tests/t_encoders.c` pins two of those frames one layer down, against
 * the encoders directly. Both files see the SAME table, which is the whole
 * reason this header exists rather than a third copy of it.
 *
 * DO NOT "IMPROVE" IT. Both descriptions end in a full stop, because they are
 * the first lines of two Python docstrings. The reset metadata is
 * `{"status":"ready","message":"Echo environment ready!"}` in that key order,
 * because a pydantic dict keeps insertion order. The reset reward is `0.0` and
 * not `0`, a REAL, because the Python is `reward=0.0`. Both tools publish the
 * same argument schema as a LITERAL, for the reason spelled out at
 * OE_ECHO_TOOLS_SCHEMA below; and `GET /schema`'s action and observation are
 * two more literals (OE_ECHO_TOOLS_ACTION_SCHEMA below), the captured
 * `CallToolAction`/`CallToolObservation` of corpus case 88. Each of those is a
 * byte in the fixtures.
 */
#ifndef OE_TESTS_ECHO_TOOLS_ENV_H
#define OE_TESTS_ECHO_TOOLS_ENV_H

#include "openenv/openenv.h"

#include <stdint.h>

/* THE ONE PLACE THIS FILE SPELLS PROTOCOL, AND IT IS A QUOTATION.
 *
 * `args_schema_json` is the per-tool escape hatch and this is the case it
 * exists for. The captured schema orders a property's keys `type, description`
 * and carries no `title`, which is FastMCP's PRUNED schema; the generator in
 * src/proto/schema.c reproduces pydantic, which emits `description, title,
 * type` in ASCII order. No generator here can produce the captured bytes, so
 * the fixture that replays them hands the schema over whole and this comment
 * says whose bytes they are.
 *
 * It is a MACRO and not a `static const char[]` because tests/t_encoders.c
 * pastes it into a hand-written expectation with string concatenation, and a
 * second copy of thirty bytes of somebody else's JSON is exactly the kind of
 * thing that drifts by one space and costs an afternoon. */
#define OE_ECHO_TOOLS_SCHEMA                                                   \
    "{\"additionalProperties\":false,\"properties\":{\"message\":{"            \
    "\"type\":\"string\",\"description\":\"The message to echo back\"}},"      \
    "\"required\":[\"message\"],\"type\":\"object\"}"

/* AND TWO MORE QUOTATIONS, FOR THE SAME REASON, WHICH IS WHY `GET /schema`
 * REPLAYS. envs/echo_tools.c states the argument at length; the short version:
 * a tool-bearing environment with no action model of its own gets the
 * framework's `CallToolAction`/`CallToolObservation` in its /schema, a
 * `const`/`anyOf`/`$defs` shape src/proto/schema.c does not generate. So the
 * environment hands the captured bytes over through the `action_schema_json` /
 * `observation_schema_json` escape hatch, and GET /schema on 8902 reproduces
 * corpus case 88 (the 3061-byte document) byte for byte instead of the
 * generator's shorter EchoAction/EchoObservation. tests/t_replay.c diffs it and
 * it is a REPLAY, not a divergence. Macros, not `static const`, so t_encoders.c
 * — which includes this header and uses only the table — links no unused bytes.
 * Copied out of tests/fixtures/reference-corpus.json; never synthesised. */
#define OE_ECHO_TOOLS_ACTION_SCHEMA                                            \
    "{\"additionalProperties\":false,\"description\":\"Call a specific tool "  \
    "via MCP.\\n\\nThis action triggers MCP's tools/call operation with "      \
    "the\\nspecified tool name and arguments.\","                              \
    "\"properties\":{\"metadata\":{\"additionalProperties\":true,"             \
    "\"description\":\"Additional metadata for the action\","                  \
    "\"title\":\"Metadata\",\"type\":\"object\"},\"type\":{\"const\":"         \
    "\"call_tool\",\"default\":\"call_tool\",\"description\":\"Action type "    \
    "discriminator\",\"title\":\"Type\",\"type\":\"string\"},\"tool_name\":{"  \
    "\"description\":\"Name of the tool to call\",\"title\":\"Tool Name\","     \
    "\"type\":\"string\"},\"arguments\":{\"additionalProperties\":true,"       \
    "\"description\":\"Arguments to pass to the tool\",\"title\":\"Arguments\"" \
    ",\"type\":\"object\"}},\"required\":[\"tool_name\"],\"title\":"           \
    "\"CallToolAction\",\"type\":\"object\"}"
#define OE_ECHO_TOOLS_OBS_SCHEMA                                               \
    "{\"$defs\":{\"ToolError\":{\"additionalProperties\":false,"               \
    "\"description\":\"Structured error for tool execution failures.\\n\\nThis" \
    " is used for transport/framework errors, NOT for errors returned\\nby "   \
    "the tool itself (those go in the result field).\","                       \
    "\"properties\":{\"error_type\":{\"$ref\":\"#/$defs/ToolErrorType\","      \
    "\"description\":\"Category of the error\"},\"message\":{\"description\":"  \
    "\"Human-readable error message\",\"title\":\"Message\",\"type\":"         \
    "\"string\"}},\"required\":[\"error_type\",\"message\"],\"title\":"        \
    "\"ToolError\",\"type\":\"object\"},\"ToolErrorType\":{\"description\":"    \
    "\"Types of errors that can occur during tool execution.\",\"enum\":["     \
    "\"execution_error\",\"invalid_args\",\"transport_error\","               \
    "\"tool_not_found\",\"timeout\"],\"title\":\"ToolErrorType\",\"type\":"    \
    "\"string\"}},\"additionalProperties\":false,\"description\":\"Response "   \
    "from tool execution.\\n\\nContains the tool's result or an error if the "  \
    "call failed.\\nTool-specific errors (from the tool itself) are included " \
    "in the result.\\nTransport/framework errors use the error field.\","      \
    "\"properties\":{\"done\":{\"default\":false,\"description\":\"Whether "    \
    "the episode has terminated\",\"title\":\"Done\",\"type\":\"boolean\"},"   \
    "\"reward\":{\"anyOf\":[{\"type\":\"boolean\"},{\"type\":\"integer\"},{"   \
    "\"type\":\"number\"},{\"type\":\"null\"}],\"default\":null,"              \
    "\"description\":\"Reward signal from the last action\",\"title\":"        \
    "\"Reward\"},\"metadata\":{\"additionalProperties\":true,\"description\":" \
    "\"Additional metadata for the observation\",\"title\":\"Metadata\","      \
    "\"type\":\"object\"},\"tool_name\":{\"description\":\"Name of the tool "   \
    "that was called\",\"title\":\"Tool Name\",\"type\":\"string\"},"          \
    "\"result\":{\"default\":null,\"description\":\"Tool-specific result (may " \
    "include tool errors)\",\"title\":\"Result\"},\"error\":{\"anyOf\":[{"     \
    "\"$ref\":\"#/$defs/ToolError\"},{\"type\":\"null\"}],\"default\":null,"   \
    "\"description\":\"Transport/framework error if call failed\"}},"          \
    "\"required\":[\"tool_name\"],\"title\":\"CallToolObservation\",\"type\":" \
    "\"object\"}"

/* One session's state. `steps` is the whole of it, and it is here to be WATCHED
 * rather than used: oe_echo_tools_count below moves it on one door and not the
 * other, and `state` is where a reader — or tests/t_replay.c's two-door test —
 * sees which. */
typedef struct {
    int64_t steps;
} oe_echo_tools;

/* THE DUAL API BOUNDARY, AS THREE LINES OF ENVIRONMENT CODE.
 *
 * A tool call arriving on the TRAINER door (`{"type":"step"}` on /ws, POST
 * /step) is a step; the same tool arriving on the AGENT door (POST /mcp,
 * WS /mcp, `{"type":"mcp"}` on /ws) is not. MCP-STORY §2.6 measured that on ONE
 * WebSocket against the reference, and `tests/t_replay.c`'s
 * `the_two_doors_disagree_about_what_a_step_is` is that measurement as an
 * assertion.
 *
 * WHAT THIS COUNTER IS NOT. It is not the reference's `step_count`. There,
 * `step()` increments once per step MESSAGE (echo_environment.py:185) — a
 * discovery counts, and so does a call that named no tool. Here the framework
 * answers both of those without running any environment code at all, so only a
 * handler that RAN can count. That is divergence 7. */
static void oe_echo_tools_count(void *self, const oe_tool_out *out)
{
    if (out->stepwise) {
        ((oe_echo_tools *) self)->steps++;
    }
}

/* `def echo_message(message: str) -> str: return message`
 *
 * NOTHING VALIDATES `args` — we publish an `input_schema` and enforce none of
 * it, which is what the branch of the reference we emit does (GAP-21) — and the
 * fallback is why that costs this file nothing. */
static oe_err oe_echo_tools_echo(void *self, const oe_json *args,
                                 oe_tool_out *out)
{
    oe_echo_tools_count(self, out);
    oe_tool_str(out, oe_obj_get_str(args, "message", ""));
    return OE_OK;
}

/* Python's `len()` counts CHARACTERS and C's `strlen` counts bytes, and the two
 * disagree for every message a European types. Counting the bytes that are NOT
 * UTF-8 continuations is exactly `len(str)`. */
static int64_t oe_echo_tools_chars(const char *s)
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
 *      return {"message": message, "length": len(message)}` */
static oe_err oe_echo_tools_with_length(void *self, const oe_json *args,
                                        oe_tool_out *out)
{
    const char *message = oe_obj_get_str(args, "message", "");
    oe_json    *result;

    oe_echo_tools_count(self, out);
    result = oe_tool_obj(out);
    oe_obj_set_str(result, "message", message);
    oe_obj_set_int(result, "length", oe_echo_tools_chars(message));
    return OE_OK;
}

/* THE TABLE. Two tools, five members each, terminated by a sentinel. The `NULL`
 * in the middle of each row is the `args` field table this fixture does not
 * use; see OE_ECHO_TOOLS_SCHEMA. */
/* clang-format off */
static const oe_tool OE_ECHO_TOOLS[] = {
    { "echo_message", "Echo back the provided message.",
      NULL, OE_ECHO_TOOLS_SCHEMA, oe_echo_tools_echo },
    { "echo_with_length", "Echo back the message with its length.",
      NULL, OE_ECHO_TOOLS_SCHEMA, oe_echo_tools_with_length },
    OE_TOOLS_END
};
/* clang-format on */

/* `Observation(done=False, reward=0.0, metadata={"status":"ready",
 *              "message":"Echo environment ready!"})` — corpus case 74 frame 1,
 * and every byte of it is here: two metadata keys in that order, a reward that
 * is a REAL, and NO observation fields at all. */
static oe_err oe_echo_tools_reset(void *self, const oe_json *params,
                                  oe_obs *out)
{
    /* WART-08: a reset over the WebSocket carries no validation at all, so
     * `params` is whatever the peer sent. This environment reads none of it. */
    (void) params;
    ((oe_echo_tools *) self)->steps = 0;

    oe_obj_set_str(out->metadata, "status", "ready");
    oe_obj_set_str(out->metadata, "message", "Echo environment ready!");
    out->reward = OE_REWARD_REAL(0.0);
    return OE_OK;
}

/* AN ORDINARY ACTION, ON AN ENVIRONMENT THAT HAS NONE. The two tool actions
 * never reach here: the framework recognises `{"type":"list_tools"}` and
 * `{"type":"call_tool",…}` from the table above and answers them from it. The
 * reference's own `_step_impl` never reaches its equivalent either, because its
 * request model requires `tool_name` and the validator refuses first. No
 * capture pins this branch on either side; envs/echo_tools.c states why at
 * length. */
static oe_err oe_echo_tools_step(void *self, const oe_json *action,
                                 oe_obs *out)
{
    (void) self;
    (void) action;
    oe_obj_set_str(out->metadata, "error",
                   "Unknown action type. Use list_tools or call_tool for MCP "
                   "interactions.");
    out->reward = OE_REWARD_REAL(0.0);
    return OE_OK;
}

/* The two base `State` fields, and the second one is the point of this file.
 * `episode_id` is fixed because `rand` is banned (tools/check.sh rule 1) and
 * nothing in the captured corpus reads it. */
static oe_err oe_echo_tools_state(void *self, oe_json *out)
{
    oe_obj_set_str(out, "episode_id", "ep-fixed");
    oe_obj_set_int(out, "step_count", ((oe_echo_tools *) self)->steps);
    return OE_OK;
}

/* `name` is the Python CLASS name, which is what GET /metadata reports
 * (WART-07); `task_env_name` is the manifest name. Both were read off the live
 * 8902 rather than guessed. */
static const oe_env OE_ECHO_TOOLS_ENV = {
    .name          = "EchoEnvironment",
    .description   = "EchoEnvironment environment",
    .task_env_name = "echo_env",

    /* No action or observation FIELD TABLE: this environment's vocabulary is
     * its TOOLS. GET /schema still publishes the framework's tool action and
     * observation, handed over as the two literals above — see envs/echo_tools.c
     * and OE_ECHO_TOOLS_ACTION_SCHEMA. */
    .tools                   = OE_ECHO_TOOLS,
    .action_schema_json      = OE_ECHO_TOOLS_ACTION_SCHEMA,
    .observation_schema_json = OE_ECHO_TOOLS_OBS_SCHEMA,

    .state_size = sizeof(oe_echo_tools),
    .reset      = oe_echo_tools_reset,
    .step       = oe_echo_tools_step,
    .state      = oe_echo_tools_state
};

#endif /* OE_TESTS_ECHO_TOOLS_ENV_H */
