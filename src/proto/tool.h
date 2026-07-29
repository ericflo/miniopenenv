/* =============================================================================
 * tool.h — the envelope a tool handler fills in, prepared before it runs.
 *
 * WHAT THIS IS      Two things, and they are the two halves of a tool that no
 *                   door owns. The first is the tool-table twin of `obs_init`
 *                   in src/server/session.c: the host calls it, the author's
 *                   handler is then handed an `oe_tool_out` in which every
 *                   setter in section 9 of <openenv/openenv.h> is already safe
 *                   to call, and the host reads the three answer members back
 *                   out the instant the handler returns. The second is the
 *                   THREE-KEY ROW — `name`, `description`, and the argument
 *                   schema under one of its two spellings — which is the same
 *                   shape on both doors and is therefore written once, here,
 *                   below both of them.
 * WHAT THIS IS NOT  Dispatch, and not a table lookup. Nothing here knows which
 *                   tool is being called, which door it arrived on, or whether
 *                   the environment has a tool table at all; `stepwise` and
 *                   `spelling` are parameters because the caller is the only
 *                   thing that knows the answer, and the host decides
 *                   everything else. It is not the ENVELOPE either: what goes
 *                   around the array — a JSON-RPC `result` on the agent door,
 *                   an observation's `tools` member on the trainer door — is
 *                   written by the file that owns that door.
 * READ THIS AFTER   <openenv/openenv.h> section 9, which is the whole author
 *                   contract, and src/proto/value.c, which is the same idea one
 *                   type down: an ergonomic face over wire/json.h that an
 *                   environment can use without ever naming an arena.
 * KEY FACT          THE RESULT IS PRE-CREATED, AND THAT IS WHAT KEEPS THE ARENA
 *                   OUT OF THE STRUCT. `oe_tool_out` carries no `oe_arena *`;
 *                   the setters find one by asking the value that is already
 *                   there where it was born. So a handler that sets nothing
 *                   publishes JSON null — the default the reference publishes
 *                   too — and a handler that sets something replaces a node
 *                   with a node from the same arena. `oe_obs` does exactly this
 *                   with its two pre-created objects; a tool's answer is one
 *                   value rather than two containers, so there is one node.
 * EVIDENCE          Corpus case 74 frame 2 for the snake_case row, and the
 *                   live `mcp_server`-only branch on 8908 for the camelCase
 *                   one — the two captures quoted at oe__tool_write_table
 *                   below. What this file PREPARES rather than writes is
 *                   emitted by src/proto/encode.c on the trainer door and by
 *                   src/proto/jsonrpc.c on the agent door, and those bytes are
 *                   pinned there.
 * ========================================================================== */
#ifndef OE_PROTO_TOOL_H
#define OE_PROTO_TOOL_H

#include "openenv/openenv.h"
#include "proto/errors.h" /* OE_REFLECT_MARK, and the cap it goes with */
#include "proto/schema.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json_write.h"
#include "wire/limits.h" /* OE_REFLECT_MAX */
#include "wire/str.h"

#include <stdbool.h>

/* [SDK] Zero `out`, record which door this call arrived on, and pre-create the
 * result as JSON null in `a`.
 *
 * Returns false when the arena had nothing left, which is the same shape
 * `obs_init` uses and means the same thing: the reply for this message is going
 * to be an error frame, so do not run the handler. The setters stay safe either
 * way — every one of them writes nothing when the result node is missing — so
 * ignoring the return value is memory-safe rather than undefined.
 *
 * BUT ALL THREE HOSTS IN THIS TREE CHECK IT, and a fourth should too. Memory
 * safety is the floor and not the contract: a handler that runs with nowhere to
 * put its answer has had side effects nobody can see, and on the `{"type":"mcp"}`
 * route those land on the caller's LIVE session state. The writer would then
 * emit `"result":null` — a successful-looking answer to a call that was thrown
 * away. src/server/session.c, src/server/http_stateless.c and src/server/mcp.c
 * all `return OE_ENOMEM`, which turns into an error frame the peer can act on.
 *
 * `stepwise` is READ-ONLY to the handler and is the dual API boundary made
 * touchable: true on the trainer door, false on the agent door. Section 9 of
 * the installed header carries the eleven-frame measurement behind it. */
bool oe__tool_out_init(oe_tool_out *out, oe_arena *a, bool stepwise);

/* =============================================================================
 * THE TOOL VOCABULARY'S WIRE KEYS
 *
 * `grep -n OE_TK_ src/proto/` is the complete list of the keys a tool puts on
 * any wire, and it is ELEVEN names long — three for a row, one for the array,
 * two for a call's request, three for its answer, two for its failure. Eleven
 * keys is the whole of MCP as OpenEnv has it, and a reader who has been told
 * for years that MCP is a large protocol should count them here.
 *
 * They live in a header rather than in one .c file because three files use
 * them: this one writes a row, src/proto/encode.c writes the observation the
 * trainer door wraps a row in, and src/proto/decode.c reads the two an action
 * carries. Two copies of `"input_schema"` is two places for one of them to lose
 * an underscore.
 *
 * `name` IS NOT AMONG THEM, and its absence is a fact about the protocol rather
 * than an oversight: the agent door names a tool with `params.name` and the
 * trainer door names the same tool with `tool_name`. Two spellings for one
 * thing, in one protocol, and the JSON-RPC one is spelled where JSON-RPC params
 * are spelled (OE_RK_NAME in src/proto/jsonrpc.c). OE_TK_NAME below is the
 * third occurrence of those four letters and the only one that is a tool ROW's
 * key. */
/* clang-format off */
#define OE_TK_NAME         "name"
#define OE_TK_DESCRIPTION  "description"
#define OE_TK_SCHEMA_SNAKE "input_schema"   /* the trainer door */
#define OE_TK_SCHEMA_CAMEL "inputSchema"    /* the agent door   */
#define OE_TK_TOOLS        "tools"
/* The trainer door ECHOES this one back uncapped, and it is the only peer
 * string in the program that errors.h section 4a does not bound. The reason,
 * and the measurement showing it cannot amplify, are at write_call_tool_member
 * in src/proto/encode.c, where the key is written. */
#define OE_TK_TOOL_NAME    "tool_name"
#define OE_TK_ARGUMENTS    "arguments"
#define OE_TK_RESULT       "result"
#define OE_TK_ERROR        "error"
#define OE_TK_ERROR_TYPE   "error_type"
#define OE_TK_MESSAGE      "message"
/* clang-format on */

/* =============================================================================
 * ONE SHAPE, TWO SPELLINGS, AND THE SPELLING IS NOT A STYLE CHOICE
 *
 * The trainer door publishes a tool's argument schema under `input_schema` and
 * the agent door publishes the same schema under `inputSchema`. Both spellings
 * are the reference's own, from code with no third-party library in it:
 * `mcp_types.py:179-195` is the model the step door serialises and
 * `http_server.py:945-958` hand-writes the camelCase one.
 *
 * What makes the distinction load-bearing is the reference's own agent-side
 * converter. `llm_client.py:462-463` reads `inputSchema` and has NO snake
 * fallback, so an agent handed the trainer door's payload is told that every
 * tool takes no arguments — and the model then calls them with none. Spell it
 * for the door you are answering, or the agent never learns the arguments.
 *
 * SO THIS IS THE ONLY PLACE THE VALUE IS A PARAMETER. Each door's writer passes
 * its own constant and takes no spelling argument of its own, which is how "one
 * spelling per door" is enforced rather than merely documented: there is no
 * caller that can ask for the wrong one.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_TOOL_SNAKE = 0,  /* `input_schema` — WS /ws, POST /step               */
    OE_TOOL_CAMEL       /* `inputSchema`  — POST /mcp, WS /mcp, {"type":"mcp"} */
} oe_tool_spelling;

/* [WIRE] The whole table as a JSON ARRAY of three-key rows, appended to `w`:
 *
 *   trainer (corpus case 74 frame 2, and re-verified live on 8902):
 *     [{"name":"echo_message","description":"Echo back the provided message.",
 *       "input_schema":{"additionalProperties":false,"properties":{"message":
 *         {"type":"string","description":"The message to echo back"}},
 *        "required":["message"],"type":"object"}}, …]
 *
 *   agent (the `mcp_server`-only branch, live on 8908 — note the two rows the
 *   capture pins that no generator would have thought to produce):
 *     [{"name":"bump","description":"Double the amount.","inputSchema":{…}},
 *      {"name":"cat","description":"","inputSchema":{}}]
 *
 * THREE KEYS AND NO MORE, because the only consumer that exists forbids a
 * fourth: `mcp_types.py:179-195` declares `name`, `description`, `input_schema`
 * with `extra="forbid"`, and `mcp_client.py:75-81` reads the schema under the
 * snake spelling first and the camel one second. `title`, `outputSchema`,
 * `icons`, `annotations`, `meta`, `execution` and `x-fastmcp-wrap-result` are
 * FastMCP's dump of somebody else's model and are dropped on the floor by every
 * client in the corpus.
 *
 * Reports exactly what the schema writers report — a mistake in the author's
 * own const table, named, with `fault->tool_name` stamped — and appends nothing
 * more once it has. `env` is for the fault and nothing else: two environments
 * and one tool produce the same bytes. A NULL or empty table writes `[]`, which
 * is a tool surface with no tools in it and not the same statement as having no
 * tool surface at all — that one is `-32603` and never reaches this file.
 *
 * WART-28: an empty description is a key with an empty string, and a tool with
 * no arguments publishes `{}` rather than omitting its schema.
 * claim:       a serialiser omits a key it has nothing to put under.
 * reference:   http_server.py:951-952 writes `tool.description or ""` and
 *              `tool.parameters or {}` — two `or`s that turn None into a value
 *              rather than into an absence.
 * observed:    the `mcp_server`-only branch on 8908, whose second tool declares
 *              neither a docstring nor a parameter:
 *                {"name":"cat","description":"","inputSchema":{}}
 * honoured-by: the description line in oe__tool_write_table, which writes the
 *              empty slice `oe_str_cstr(NULL)` produces rather than skipping
 *              the key, and oe__schema_write_tool_args, which writes `{}` for a
 *              tool with no argument table. */
oe_err oe__tool_write_table(oe_jw *w, const oe_tool *tools,
                            oe_tool_spelling spelling, const oe_env *env,
                            oe_arena *a, oe_schema_fault *fault);

/* [WIRE] The row whose `name` is exactly `name`, or NULL. A linear walk of a
 * const array, because a tool table is a handful of rows in an author's own
 * binary and an index would be a second thing to keep in agreement with it.
 *
 * An EMPTY `name` finds nothing: the table ends at the first row whose name is
 * NULL, so no row can be named "" and a peer that sent a non-string `name` gets
 * the same answer as a peer that sent a name nobody declared. */
const oe_tool *oe__tool_find(const oe_tool *tools, oe_str name);

/* [WIRE] Does `args` carry a key this tool does not declare? The GAP-21 gate on
 * the AGENT door, KEY SET ONLY: true when any member of `args` is outside the
 * tool's declared argument names. It reproduces the reference's `f(**arguments)`
 * refusing an unexpected keyword as a DECISION — the caller answers -32603 — and
 * not as a MESSAGE, because the reference's message is a leaked CPython TypeError
 * (`_bump() got an unexpected keyword argument 'nope'`, corpus case 90) that no
 * server which is not the interpreter can forge.
 *
 * THE DECLARED SET IS THE PUBLISHED SCHEMA'S KEY SET, and nothing about a key's
 * type: the `properties` names of `args_schema_json` when a tool leans on the
 * escape hatch, or the `args` field-table names when it does not — whichever of
 * the two `oe__schema_write_tool_args` would turn into the `inputSchema` a client
 * reads. A tool with neither declares no arguments (`{}` on the wire), so any key
 * is undeclared, exactly as `**{}` refuses one. `a` parses `args_schema_json`;
 * that literal was already parsed once at boot, so a parse failure here cannot
 * happen on a server that bound, and one that somehow did answers "no
 * properties" — every key undeclared — rather than crashing.
 *
 * IT IS AN APPROXIMATION, AND GAP-21 IN src/server/mcp.c SAYS SO: the reference
 * gates on the Python SIGNATURE and this gates on the published SCHEMA. They
 * agree for every environment whose schema was generated from its arguments —
 * which is every one in this tree — and could disagree for a hand-written
 * `args_schema_json` naming keys the handler ignores, or a handler that reads
 * keys the schema does not name. `args` must be an object; a NULL or non-object
 * one answers false, since the caller refuses a non-mapping `arguments` first. */
bool oe__tool_arg_undeclared(const oe_tool *tool, const oe_json *args,
                             oe_arena *a);

/* =============================================================================
 * THE SENTENCE A MISSING ROW OWES — and why it is here rather than in the host
 *
 * `src/proto/jsonrpc.h` says a server never spells a JSON-RPC sentence of its
 * own. This is the same argument one door over: the trainer door answers a name
 * it cannot find with a `ToolError` whose `message` is a CAPTURED BYTE, so the
 * two hosts that can produce it — src/server/session.c on `WS /ws` and
 * src/server/http_stateless.c on `POST /step` — call this instead of composing
 * a string each.
 *
 * The two doors do NOT share the sentence, and that is the reference's split
 * rather than an inconsistency of ours. The agent door says
 * `-32602 "Tool not found: nope"` (the dispatcher's, http_server.py:1020-1025,
 * spelled in jsonrpc.c); this door says `Unknown tool: 'nope'`, because there
 * the sentence comes from the environment's own ToolError and FastMCP raises
 * `NotFoundError(f"Unknown tool: {name!r}")`. Different code, different verb,
 * different Python formatting — and the `!r` is why this needs a repr at all.
 * ========================================================================== */

/* The longest message this composes: the prefix, a reflected name, the marker
 * and a terminator. It is a fixed bound because the NAME is the peer's and its
 * repr is as long as the peer likes — oe__reflect is what stops a mirror from
 * becoming an amplifier, and OE_REFLECT_MARK is what stops a truncation from
 * looking like a short name. `sizeof` a string literal already counts the NUL,
 * so the two of them cover the terminator between them. */
#define OE_TOOL_UNKNOWN_PREFIX "Unknown tool: "
#define OE_TOOL_MSG_MAX                                                        \
    (sizeof OE_TOOL_UNKNOWN_PREFIX + OE_REFLECT_MAX + sizeof OE_REFLECT_MARK)

/* [SDK] The storage, on the caller's stack, exactly like `oe_pyrepr`: the
 * result is a C string inside it and dies with it. It is passed to
 * `oe_tool_fail`, which COPIES, so it needs to outlive nothing. */
typedef struct {                /* [SDK] */
    char b[OE_TOOL_MSG_MAX];
} oe_tool_msg;

/* [WIRE] `Unknown tool: 'nope'`, NUL-terminated, pointing into `*out`.
 *
 * Corpus case 74 frame 4 is the oracle, and `oe__pyrepr_of_str` is the half of
 * it that a C server would otherwise get wrong: a name containing an apostrophe
 * comes back in double quotes, because that is what CPython does rather than
 * escaping. A NULL `out` answers the empty string, which is a message that says
 * nothing rather than a crash in the code that reports a failure. */
const char *oe__tool_unknown_message(oe_tool_msg *out, oe_str name);

#endif /* OE_PROTO_TOOL_H */
