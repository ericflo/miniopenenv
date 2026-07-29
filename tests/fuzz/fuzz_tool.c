/* fuzz_tool.c — the tool vocabulary, from one attacker-supplied document. Not
 * protocol; see docs/FUZZING.md.
 *
 * WHY A SIXTH TARGET, WHEN fuzz_session.c ALREADY DRIVES THE WHOLE PROTOCOL.
 * Because of one line in it: `oe_session_open(&OE_COUNTER_ENV, …)`. The counter
 * declares no tools, and `env->tools != NULL` gates every line of tool code
 * there is — the action sniff in src/proto/decode.c, the table lookup, the
 * argument schema writer, the two observation encoders, and the four JSON-RPC
 * tool paths. Against an environment with no tool table, a fuzzer can flip
 * every byte of `{"type":"call_tool","tool_name":"x"}` for a week and never
 * execute one of them. The gate is the point: it is also a wall, and this file
 * is on the other side of it.
 *
 * WHAT IS ATTACKER-CONTROLLED HERE, precisely. A tool NAME is a peer's string
 * that reaches a linear scan of a const table and, when it misses, a Python
 * `repr` and a length cap on the way into an error sentence this server then
 * publishes. An `arguments` OBJECT is a peer's arbitrary JSON handed to an
 * environment author's handler, which reads it with `oe_obj_get_str` and
 * friends and validates NOTHING — that is GAP-21, chosen deliberately, and a
 * refusal to validate is exactly the kind of decision a fuzzer should be
 * pointed at rather than trusted about.
 *
 * ONE INPUT IS ONE DOCUMENT, AND IT IS SPENT FIVE WAYS.
 *   1. `oe__decode_tool_action` directly, on the input parsed as a bare action.
 *      This is the decoder alone, with oracles on the struct it fills rather
 *      than on any bytes — including the one that says an environment with no
 *      tool table can never leave OE_TOOL_ACTION_NONE.
 *   2. The handler, when the decoder found a declared tool: the author's own
 *      code, with the peer's `arguments`.
 *   3. `oe_session_frame` — the trainer door, whole, so the same bytes reach
 *      the two observation encoders through the envelope they really arrive in.
 *   4. `oe_ws_mcp_frame` — the agent door, whole, where the same tool table is
 *      published under the other spelling.
 *   5. `oe_http_handle` — BOTH DOORS OVER HTTP, the input wrapped in a POST to
 *      `/step` or `/mcp`.
 *
 * WHY 5 ARRIVED LATER, AND WHY ITS ABSENCE WAS THE SAME BUG AS THIS FILE'S OWN
 * REASON FOR EXISTING. `fuzz_http.c` drives `oe_http_handle(&OE_COUNTER_ENV,…)`
 * and the counter declares no tools, so `env->tools != NULL` gated it out —
 * exactly the wall described above, one transport over. The union of the two
 * targets therefore reached none of: `do_list_tools` and `do_call_tool` in
 * src/server/http_stateless.c, `oe__encode_tools_http` and
 * `oe__encode_call_tool_http` in src/proto/encode.c, `oe__srv_mcp_route`, or
 * the HTTP envelope validator running ahead of the tool sniff. `POST /mcp` is
 * also the only tool path that BUILDS AND DESTROYS AN ENVIRONMENT INSTANCE PER
 * MESSAGE, which makes it the one place a handler runs against memory whose
 * lifetime the request controls. Six targets reporting "no crash" said nothing
 * about any of it.
 *
 * THE ORACLES ARE THE THREE fuzz_session.c HAS, plus the decoder's own: every
 * reply parses, every reply is the envelope it claims to be, nothing of ours is
 * on the wire unescaped, and the decoder is a pure function of the document and
 * the gate. Use 5 adds one more, the one that matters on an HTTP door: a 200
 * body must re-parse as JSON.
 */

#include "fuzz.h"

#include "echo_tools_env.h"
#include "openenv/embed.h"
#include "proto/decode.h"
#include "proto/tool.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "tool";

/* The tool vocabulary is eleven wire keys and two method names, and a blind
 * mutator will not type `"input_schema"` before the heat death of the universe.
 * Both doors' spellings are here on purpose: the whole claim of MCP-STORY §2.5
 * is that they are different, and a fuzzer that only knew one of them could not
 * find the day they stopped being. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    /* The two trainer-door actions, whole and correct — the shapes corpus case
     * 74 carries. */
    OE_STR_INIT("{\"type\":\"step\",\"data\":{\"type\":\"list_tools\"}}"),
    OE_STR_INIT("{\"type\":\"step\",\"data\":{\"type\":\"call_tool\","
                "\"tool_name\":\"echo_message\",\"arguments\":{\"message\":\"Hi!\"}}}"),
    /* The two agent-door methods, in both of that door's framings. */
    OE_STR_INIT("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}"),
    OE_STR_INIT("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\","
                "\"params\":{\"name\":\"echo_message\",\"arguments\":{}}}"),
    OE_STR_INIT("{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1,"
                "\"method\":\"tools/call\",\"params\":{}}}"),
    /* The keys, both spellings of the schema, and the five error words. */
    OE_STR_INIT("\"list_tools\""), OE_STR_INIT("\"call_tool\""),
    OE_STR_INIT("\"tool_name\""), OE_STR_INIT("\"arguments\""),
    OE_STR_INIT("\"tools\""), OE_STR_INIT("\"input_schema\""),
    OE_STR_INIT("\"inputSchema\""), OE_STR_INIT("\"description\""),
    OE_STR_INIT("\"error_type\""), OE_STR_INIT("\"result\""),
    OE_STR_INIT("\"tools/list\""), OE_STR_INIT("\"tools/call\""),
    OE_STR_INIT("\"params\""), OE_STR_INIT("\"name\""),
    OE_STR_INIT("\"echo_message\""), OE_STR_INIT("\"echo_with_length\""),
    OE_STR_INIT("\"message\""),
    OE_STR_INIT("execution_error"), OE_STR_INIT("invalid_args"),
    OE_STR_INIT("transport_error"), OE_STR_INIT("tool_not_found"),
    OE_STR_INIT("timeout"),
    /* The names that are NOT in the table, which is the branch that reflects a
     * peer's bytes back at it: an apostrophe is what makes CPython's repr
     * switch quoting, and a long name is what makes the cap fire. */
    OE_STR_INIT("\"no'pe\""), OE_STR_INIT("\"\""),
    OE_STR_INIT("\"\xf0\x9f\x92\xa9\""),
    OE_STR_INIT("null"), OE_STR_INIT("true"), OE_STR_INIT("[]"),
    OE_STR_INIT("{}"), OE_STR_INIT("1e400"),
    /* The separator, so the mutator can split one frame into two. */
    { "\0", 1 },
    { NULL, 0 }
};
/* clang-format on */

/* Oracles 1, 2 and 4 on one outbound `/ws` frame, the same three fuzz_session.c
 * applies. They are repeated rather than shared because a fuzz target is read
 * on the day it crashes and a reader chasing a crash should not have to open a
 * second file to find out what was being asserted. */
static void check_frame(oe_str out, oe_arena *scratch)
{
    const oe_json *v;
    const oe_json *type;
    oe_str         t = oe_str_empty();
    oe_err         e = OE_OK;
    size_t         i;

    for (i = 0; i < out.n; i++) {
        OE_FZ_CHECK(out.p[i] != '\0');
    }
    v = oe_json_parse(scratch, out.p, out.n, &e);
    if (v == NULL) {
        OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EDEPTH);
        return;
    }
    OE_FZ_CHECK(oe_json_is_obj(v));
    type = oe_json_get(v, OE_STR("type"));
    OE_FZ_CHECK(type != NULL && oe_json_is_str(type));
    OE_FZ_CHECK(oe_json_str(type, &t));
    OE_FZ_CHECK(oe_str_eq(t, OE_STR("observation"))
                || oe_str_eq(t, OE_STR("state"))
                || oe_str_eq(t, OE_STR("error"))
                || oe_str_eq(t, OE_STR("mcp")));
    OE_FZ_CHECK(oe_json_get(v, OE_STR("data")) != NULL);
}

/* THE HTTP ORACLE. Weaker than check_frame on purpose: this door answers 422s
 * and 500s as well as 200s, and their bodies are pinned by t_replay rather than
 * guessed at here. What IS asserted is the one thing a tool answer must never
 * lose — a 200 that claims to be JSON must re-parse as JSON. Every tool result
 * on this door goes through the same escaper as everything else, and a peer's
 * `tool_name` reaching the wire unescaped would show up here as a body that no
 * longer parses. */
static void check_http(oe_str out, oe_arena *scratch)
{
    static const char ok200[] = "HTTP/1.1 200 ";
    const oe_json    *v;
    oe_str            body = oe_str_empty();
    oe_err            e    = OE_OK;
    size_t            i;

    OE_FZ_CHECK(out.n >= 12);
    OE_FZ_CHECK(memcmp(out.p, "HTTP/1.1 ", 9) == 0);
    if (out.n < sizeof ok200 - 1
        || memcmp(out.p, ok200, sizeof ok200 - 1) != 0) {
        return;
    }
    /* The FIRST blank line ends the headers, which is what HTTP says, so a body
     * containing the same four bytes cannot move it. Spelled as a scan rather
     * than a search because wire/str.h has no substring search — deliberately,
     * since every real caller of one in this tree turned out to want a line. */
    for (i = 3; i < out.n; i++) {
        if (out.p[i - 3] == '\r' && out.p[i - 2] == '\n' && out.p[i - 1] == '\r'
            && out.p[i] == '\n') {
            body = oe_str_of(out.p + i + 1, out.n - i - 1);
            break;
        }
    }
    if (body.n == 0) {
        return; /* no body, or none yet: check_response's business, not ours */
    }
    v = oe_json_parse(scratch, body.p, body.n, &e);
    OE_FZ_CHECK(v != NULL || e == OE_ENOMEM || e == OE_EDEPTH);
}

/* THE DECODER, ALONE. `action` is the input parsed as a BARE action — what
 * arrives as `data` on the WebSocket — and every claim below is about the
 * struct rather than about any bytes. */
static void check_decoder(const oe_json *action, oe_arena *msg)
{
    oe_tool_action a;
    oe_tool_action again;
    oe_env         no_tools = OE_ECHO_TOOLS_ENV;
    oe_diag        d;

    memset(&a, 0xAA, sizeof a); /* the callee must write every member */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    OE_FZ_CHECK(oe__decode_tool_action(&OE_ECHO_TOOLS_ENV, action, &d, &a)
                == a.kind);

    switch (a.kind) {
    case OE_TOOL_ACTION_NONE:
    case OE_TOOL_ACTION_LIST:
        /* Neither shape carries a name or arguments, and a decoder that left
         * yesterday's slice in place would hand a host a dangling one. */
        OE_FZ_CHECK(a.tool_name.n == 0 && a.arguments == NULL);
        break;
    case OE_TOOL_ACTION_CALL:
    case OE_TOOL_ACTION_INVALID:
        /* The name is BORROWED from the parse tree, so it is a slice and never
         * a NUL-terminated copy — an empty one for a name that was absent or
         * was not a string, which then matches no row. INVALID keeps whichever
         * name its shape carried, because it is a call or list refused for a
         * forbidden key, not a third shape. */
        OE_FZ_CHECK(a.tool_name.n == 0 || a.tool_name.p != NULL);
        break;
    }

    /* GAP-22(b), AS AN INVARIANT. INVALID iff the field-set check put an item in
     * the report — never otherwise, so an ordinary tool action leaves it empty
     * and a NONE never reaches the check at all. */
    OE_FZ_CHECK((a.kind == OE_TOOL_ACTION_INVALID)
                == (d.count > 0 || d.overflowed));

    /* PURE. Same document, same gate, same report, same answer. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    OE_FZ_CHECK(oe__decode_tool_action(&OE_ECHO_TOOLS_ENV, action, &d, &again)
                == a.kind);
    OE_FZ_CHECK(again.kind == a.kind && again.tool_name.n == a.tool_name.n);

    /* A NULL `d` OPTS OUT of the field-set check, so a shape refused for an extra
     * key falls back to its bare LIST or CALL — pure in every other case, and a
     * NULL `out` is a question rather than a write. */
    {
        oe_tool_action_kind bare =
            oe__decode_tool_action(&OE_ECHO_TOOLS_ENV, action, NULL, NULL);

        OE_FZ_CHECK(bare == a.kind
                    || (a.kind == OE_TOOL_ACTION_INVALID
                        && (bare == OE_TOOL_ACTION_LIST
                            || bare == OE_TOOL_ACTION_CALL)));
    }

    /* GAP-22'S GATE, AS AN INVARIANT. One declaration gates both doors, and it
     * is `env->tools != NULL` and nothing else. No document, however shaped,
     * may make an environment without a tool table recognise a tool action —
     * that is what keeps `envs/echo.c` and `envs/counter.c` byte-unchanged. */
    no_tools.tools = NULL;
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    OE_FZ_CHECK(oe__decode_tool_action(&no_tools, action, &d, &again)
                == OE_TOOL_ACTION_NONE);
    OE_FZ_CHECK(again.tool_name.n == 0 && again.arguments == NULL);

    /* THE HANDLER, WITH THE PEER'S OWN ARGUMENTS. `oe__tool_find` is a linear
     * walk of a const table and the name came off the wire; the handler then
     * reads `arguments` with no validation of any kind, which is the decision
     * GAP-21 records. The state block is zeroed exactly as a server zeroes it,
     * so the author's code sees what it would see in production. */
    if (a.kind == OE_TOOL_ACTION_CALL) {
        const oe_tool *row = oe__tool_find(OE_ECHO_TOOLS_ENV.tools,
                                           a.tool_name);

        if (row != NULL && row->call != NULL) {
            void       *self = oe_arena_alloc(msg,
                                              OE_ECHO_TOOLS_ENV.state_size);
            oe_tool_out out;

            if (self != NULL && oe__tool_out_init(&out, msg, true)) {
                memset(self, 0, OE_ECHO_TOOLS_ENV.state_size);
                (void) row->call(self, a.arguments, &out);
                /* NEITHER ECHO HANDLER CAN FAIL, ON ANY INPUT, EVER. That is
                 * the author-facing claim section 9 of the installed header
                 * makes — read an argument with a fallback, put a value in the
                 * answer, return — and it is exactly the kind of claim a fuzzer
                 * is for. An `error` or a `message` here would mean a peer's
                 * bytes had reached `oe_tool_fail` through a table that never
                 * calls it. */
                OE_FZ_CHECK(out.error == OE_TOOLERR_NONE);
                OE_FZ_CHECK(out.message == NULL);
                /* And the result is always a NODE: the setters REPLACE it, so
                 * there is no input that leaves a handler's answer missing. */
                OE_FZ_CHECK(out.result != NULL);
            }
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_arena   *msg     = oe_arena_new(0, OE_CONN_MSG_MAX);
    oe_session *s       = NULL;
    const char *text    = (size == 0) ? NULL : (const char *) data;
    bool        closing = false;
    oe_err      e;

    if (session == NULL || msg == NULL) {
        oe_arena_free(session);
        oe_arena_free(msg);
        return 0;
    }

    /* 1 and 2 — the decoder and the handler, on the document alone. A document
     * that is not JSON at all parses to NULL, which the decoder must answer
     * NONE for, so it is fed in rather than filtered out. */
    {
        oe_err         st  = OE_OK;
        const oe_json *doc = oe_json_parse(msg, text, size, &st);

        check_decoder(doc, msg);
    }

    /* 3 — the trainer door, whole. One session, one frame, which is the shape
     * every tool action arrives in; the multi-frame conversation is
     * fuzz_session.c's job and repeating it here would spend the budget on the
     * envelope rather than on the tool table. */
    oe_arena_reset(msg);
    {
        oe_buf *greeting = oe_buf_new(msg);

        e = oe_session_open(&OE_ECHO_TOOLS_ENV, 0, OE_MAX_SESSIONS, session, &s,
                            greeting, &closing);
        if (e == OE_OK && s != NULL) {
            oe_buf *out;

            OE_FZ_CHECK(!closing);
            OE_FZ_CHECK(greeting != NULL && oe_buf_len(greeting) == 0);

            out = oe_buf_new(msg);
            if (out != NULL) {
                e = oe_session_frame(s, text, size, out, &closing);
                if (e == OE_OK) {
                    if (oe_buf_len(out) > 0) {
                        OE_FZ_CHECK(oe_buf_ok(out));
                        check_frame(oe_buf_str(out), msg);
                    } else {
                        OE_FZ_CHECK(closing);
                    }
                } else {
                    OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EUSAGE);
                }
            }
            oe_session_free(s);
        }
    }

    /* 4 — the agent door, from the same bytes. It holds no session and answers
     * exactly one frame to every input, including the ones that are not JSON,
     * and it publishes the tool table under the OTHER spelling. */
    oe_arena_reset(msg);
    {
        oe_buf *out = oe_buf_new(msg);

        if (out != NULL) {
            e = oe_ws_mcp_frame(&OE_ECHO_TOOLS_ENV, text, size, out);
            if (e == OE_OK) {
                OE_FZ_CHECK(oe_buf_ok(out));
                OE_FZ_CHECK(oe_buf_len(out) > 0);
            } else {
                OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EUSAGE);
            }
        }
    }

    /* 5 — the HTTP step and agent doors. The input becomes the BODY of a
     * well-formed POST, because a mutator that had to discover `Content-Length`
     * as well as the tool grammar would spend its whole budget on the envelope;
     * fuzz_http.c already attacks the envelope, against an environment that
     * gates the tools out. Alternating on the low bit of `size` splits the
     * budget between the two doors over a corpus rather than per input.
     *
     * `/mcp` is the interesting half: `oe__srv_mcp_route` builds a fresh
     * environment instance out of THIS arena for THIS message, runs the
     * author's handler against it, and destroys it before the answer is
     * written — so a handler that kept a pointer, or a writer that read one
     * after `env->fini`, is a use-after-free that only this path can show. */
    oe_arena_reset(msg);
    {
        oe_buf *req = oe_buf_new(msg);
        oe_buf *out = oe_buf_new(msg);

        if (req != NULL && out != NULL) {
            oe_buf_put_cstr(req, ((size & 1u) != 0) ? "POST /mcp HTTP/1.1\r\n"
                                                    : "POST /step HTTP/1.1\r\n");
            oe_buf_put_cstr(req, "Host: x\r\nContent-Type: application/json\r\n"
                                 "Content-Length: ");
            oe_buf_put_u64(req, (uint64_t) size);
            oe_buf_put_cstr(req, "\r\n\r\n");
            oe_buf_put(req, text, size);

            if (oe_buf_ok(req)) {
                oe_str r = oe_buf_str(req);

                e = oe_http_handle(&OE_ECHO_TOOLS_ENV, r.p, r.n, false, msg,
                                   out);
                if (e == OE_OK) {
                    OE_FZ_CHECK(oe_buf_ok(out));
                    check_http(oe_buf_str(out), msg);
                } else {
                    /* EAGAIN cannot happen — the length header is ours and it
                     * is correct — but it is accepted rather than asserted
                     * against, because an oracle that encodes what the CALLER
                     * did is an oracle that fails when the caller changes. */
                    OE_FZ_CHECK(e == OE_EAGAIN || e == OE_ENOMEM
                                || e == OE_EUSAGE);
                }
            }
        }
    }

    oe_arena_free(session);
    oe_arena_free(msg);
    return 0;
}
