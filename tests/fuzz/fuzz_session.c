/* fuzz_session.c — the whole protocol, from one text frame. Not protocol; see
 * docs/FUZZING.md.
 *
 * This is the target that matters most, and it is the shortest, because
 * <openenv/embed.h> already made the protocol a pure function: bytes in, bytes
 * out, one arena, no socket. Everything a hostile peer can say to an OpenEnv
 * server over WebSocket goes through oe_session_frame, and everything that
 * comes back goes through this file's oracles.
 *
 * ONE INPUT IS A CONVERSATION, NOT A FRAME. The bytes are split on NUL and each
 * piece is one text frame delivered to the same session, in order. A corpus
 * entry containing no NUL is therefore exactly one frame — which is what every
 * seed derived from tests/fixtures/reference-corpus.json is — and the mutator
 * gets multi-frame sessions for free the moment it inserts a zero byte. That
 * matters because the interesting state in this protocol is BETWEEN frames: the
 * episode, the step count, and the three error codes that end a session.
 *
 * FOUR ORACLES.
 *   1. EVERY REPLY IS JSON. Whatever comes out of the protocol layer must parse
 *      as a document we would accept from a peer. An error frame assembled from
 *      an unescaped fragment of the peer's own bytes fails here, which is the
 *      injection this protocol's error path invites: the reference echoes the
 *      offending value into its message.
 *   2. EVERY REPLY IS AN OBJECT WITH A `type` AND A `data`. That is the
 *      envelope, and `type` is one of four spellings — observation, state,
 *      error, mcp — with an error carrying one of exactly seven codes.
 *   3. A CLOSED SESSION IS NOT AN UNDEFINED SESSION. The loop stops on
 *      should_close because that is what a server does; a caller that did not
 *      must still get a well-formed frame or a refusal, never half of one, and
 *      a session that has been freed must report OE_EUSAGE rather than run the
 *      environment again.
 *   4. NOTHING OF OURS IS ON THE WIRE. No reply may contain a raw NUL or a byte
 *      the JSON writer was supposed to escape.
 *
 * AND THE SECOND ROUTE. WS /mcp carries bare JSON-RPC with no envelope and its
 * own spacing, it holds no session, and it is fuzzed from the same bytes at the
 * end of each run — the same input, a different dialect.
 */

#include "fuzz.h"

#include "counter_env.h"
#include "openenv/embed.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "session";

/* The envelope, the seven error codes, the field names of the environment the
 * reference corpus was captured against, and the JSON shapes that reach the
 * interesting branches of the validator. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    OE_STR_INIT("{\"type\":\"reset\",\"data\":{}}"),
    OE_STR_INIT("{\"type\":\"step\",\"data\":{\"action\":{\"amount\":1,\"note\":\"\"}}}"),
    OE_STR_INIT("{\"type\":\"state\",\"data\":{}}"),
    OE_STR_INIT("{\"type\":\"close\"}"),
    OE_STR_INIT("{\"type\":\"mcp\",\"data\":{}}"),
    OE_STR_INIT("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}"),
    OE_STR_INIT("{\"type\":"), OE_STR_INIT("\"data\":"),
    OE_STR_INIT("\"reset\""), OE_STR_INIT("\"step\""), OE_STR_INIT("\"state\""),
    OE_STR_INIT("\"close\""), OE_STR_INIT("\"observation\""),
    OE_STR_INIT("\"error\""), OE_STR_INIT("\"action\""),
    OE_STR_INIT("\"amount\""), OE_STR_INIT("\"note\""), OE_STR_INIT("\"seed\""),
    OE_STR_INIT("\"episode_id\""), OE_STR_INIT("\"metadata\""),
    OE_STR_INIT("\"done\""), OE_STR_INIT("\"reward\""), OE_STR_INIT("\"total\""),
    OE_STR_INIT("\"last_note\""), OE_STR_INIT("\"step_count\""),
    OE_STR_INIT("\"timeout_s\""), OE_STR_INIT("\"code\""),
    OE_STR_INIT("\"message\""),
    OE_STR_INIT("INVALID_JSON"), OE_STR_INIT("VALIDATION_ERROR"),
    OE_STR_INIT("EXECUTION_ERROR"), OE_STR_INIT("SESSION_ERROR"),
    OE_STR_INIT("CAPACITY_REACHED"), OE_STR_INIT("FACTORY_ERROR"),
    OE_STR_INIT("UNKNOWN_TYPE"),
    OE_STR_INIT("null"), OE_STR_INIT("true"), OE_STR_INIT("false"),
    OE_STR_INIT("0"), OE_STR_INIT("-1"), OE_STR_INIT("3.0"),
    OE_STR_INIT("1e400"), OE_STR_INIT("[]"), OE_STR_INIT("{}"),
    OE_STR_INIT("\\u0000"), OE_STR_INIT("\\ud834"),
    OE_STR_INIT("\xf0\x9f\x92\xa9"), OE_STR_INIT("\xc0\x80"),
    /* The separator, so the mutator can split one frame into two. */
    { "\0", 1 },
    { NULL, 0 }
};
/* clang-format on */

/* Oracles 1, 2 and 4, applied to one outbound frame. */
static void check_frame(oe_str out, oe_arena *scratch)
{
    const oe_json *v;
    const oe_json *type;
    oe_str         t = oe_str_empty();
    oe_err         e = OE_OK;
    size_t         i;

    for (i = 0; i < out.n; i++) {
        /* Oracle 4. A NUL in a JSON document is a control byte the writer owes
         * an escape, and it is also the byte that makes a C consumer of our
         * output stop early — two different peers, one defect. */
        OE_FZ_CHECK(out.p[i] != '\0');
    }

    v = oe_json_parse(scratch, out.p, out.n, &e);
    if (v == NULL) {
        /* TWO REASONS, AND THE SECOND ONE IS A DESIGN DECISION THIS ORACLE
         * FOUND RATHER THAN A DEFECT.
         *
         * OE_ENOMEM is the scratch arena running out, which says nothing about
         * the frame.
         *
         * OE_EDEPTH is OE_JSON_ECHO_HEADROOM, working as its comment in
         * wire/limits.h says it must. A VALIDATION_ERROR echoes the offending
         * value back inside four levels of envelope, so the writer is given
         * eight levels the parser does not have — and a peer that sends an
         * action nested at the parser's own cap therefore gets an answer whose
         * depth is past it. The alternative is that the deepest legal document
         * costs the peer the answer and, on this transport, the session. Both
         * halves of that trade are stated at the #define; this is the fuzzer
         * finding the half that only shows up from the outside.
         *
         * tests/fuzz/corpus/session/deep-action.txt is the case, kept so the
         * boundary stays where the argument put it. */
        OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EDEPTH);
        return;
    }
    OE_FZ_CHECK(oe_json_is_obj(v));

    /* The envelope. Four spellings, and they are written out rather than asked
     * of oe_res_kind_name(): an oracle that consults the implementation for the
     * right answer agrees with it by construction and tests nothing. */
    type = oe_json_get(v, OE_STR("type"));
    OE_FZ_CHECK(type != NULL && oe_json_is_str(type));
    OE_FZ_CHECK(oe_json_str(type, &t));
    OE_FZ_CHECK(oe_str_eq(t, OE_STR("observation")) || oe_str_eq(t, OE_STR("state"))
                || oe_str_eq(t, OE_STR("error")) || oe_str_eq(t, OE_STR("mcp")));
    OE_FZ_CHECK(oe_json_get(v, OE_STR("data")) != NULL);

    if (oe_str_eq(t, OE_STR("error"))) {
        /* An error frame carries a code and a message, both strings, and the
         * code is one of the protocol's seven — never a number, never absent,
         * and never something derived from what the peer sent. */
        const oe_json *data = oe_json_get(v, OE_STR("data"));
        const oe_json *code = (data != NULL) ? oe_json_get(data, OE_STR("code")) : NULL;
        oe_str         c    = oe_str_empty();

        OE_FZ_CHECK(data != NULL && oe_json_is_obj(data));
        OE_FZ_CHECK(code != NULL && oe_json_is_str(code));
        OE_FZ_CHECK(oe_json_str(code, &c));
        OE_FZ_CHECK(oe_str_eq(c, OE_STR("INVALID_JSON"))
                    || oe_str_eq(c, OE_STR("VALIDATION_ERROR"))
                    || oe_str_eq(c, OE_STR("EXECUTION_ERROR"))
                    || oe_str_eq(c, OE_STR("SESSION_ERROR"))
                    || oe_str_eq(c, OE_STR("CAPACITY_REACHED"))
                    || oe_str_eq(c, OE_STR("FACTORY_ERROR"))
                    || oe_str_eq(c, OE_STR("UNKNOWN_TYPE")));
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_arena   *msg     = oe_arena_new(0, OE_CONN_MSG_MAX);
    oe_session *s       = NULL;
    bool        closing = false;
    oe_buf     *greeting;
    oe_err      e;
    size_t      at = 0;

    if (session == NULL || msg == NULL) {
        oe_arena_free(session);
        oe_arena_free(msg);
        return 0;
    }

    /* The greeting. An accepted session says nothing; a refused one hands back
     * one complete frame and asks to be closed, and those are the only two
     * shapes there are. */
    greeting = oe_buf_new(msg);
    e        = oe_session_open(&OE_COUNTER_ENV, 0, OE_MAX_SESSIONS, session, &s,
                               greeting, &closing);
    if (e != OE_OK || s == NULL) {
        oe_arena_free(session);
        oe_arena_free(msg);
        return 0;
    }
    OE_FZ_CHECK(!closing);
    OE_FZ_CHECK(greeting != NULL && oe_buf_len(greeting) == 0);

    /* One frame per NUL-separated piece, on one session, in order.
     *
     * The base pointer is formed only when there is at least one byte to point
     * at. `data + at` for a zero-length input would be NULL + 0, which C99 does
     * not define and UBSan's pointer-overflow check does report — a fuzz target
     * that itself relies on undefined behaviour is reporting on the wrong
     * program. */
    while (at <= size && !closing) {
        size_t  len = 0;
        oe_buf *out;

        while (at + len < size && ((const char *) data)[at + len] != '\0') {
            len++;
        }

        /* The message arena dies between frames, exactly as it does in a
         * server: anything the environment wanted to keep it copied into its
         * own state block, which lives in the session arena. A session that
         * held a slice of `msg` reads somebody else's bytes here, and the debug
         * build's generation guard aborts at the read. */
        oe_arena_reset(msg);
        out = oe_buf_new(msg);
        if (out == NULL) {
            break;
        }
        e = oe_session_frame(s, (len == 0) ? NULL : (const char *) data + at, len,
                             out, &closing);
        if (e == OE_OK) {
            if (oe_buf_len(out) > 0) {
                OE_FZ_CHECK(oe_buf_ok(out));
                check_frame(oe_buf_str(out), msg);
            } else {
                /* Silence happens exactly once, for `close`, and it always asks
                 * for the socket. */
                OE_FZ_CHECK(closing);
            }
        } else {
            /* A non-OK return means no frame could be composed at all; the
             * connection is over and `out` must be discarded unread. */
            OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EUSAGE);
            break;
        }
        at += len + 1; /* past this frame and its separator */
    }

    /* Oracle 3. The loop above stops on `closing`, because that is what a
     * server does. A caller that did not — one frame arriving in the same read
     * as the `close` before it, which is a real arrival pattern — must not
     * reach anything undefined: the session either answers with a well-formed
     * frame or refuses, and never half of one. */
    if (closing) {
        oe_str  probe = OE_STR("{\"type\":\"state\",\"data\":{}}");
        oe_buf *out;
        bool    again = false;

        oe_arena_reset(msg);
        out = oe_buf_new(msg);
        if (out != NULL) {
            e = oe_session_frame(s, probe.p, probe.n, out, &again);
            if (e == OE_OK && oe_buf_len(out) > 0) {
                check_frame(oe_buf_str(out), msg);
            }
        }
    }

    oe_session_free(s);

    /* And a spent session is spent: the handle reports our bug rather than
     * running the environment a second time after its `fini` has been called. */
    {
        oe_str  probe = OE_STR("{\"type\":\"reset\",\"data\":{}}");
        oe_buf *out;
        bool    again = false;

        oe_arena_reset(msg);
        out = oe_buf_new(msg);
        if (out != NULL) {
            OE_FZ_CHECK(oe_session_frame(s, probe.p, probe.n, out, &again)
                        == OE_EUSAGE);
            OE_FZ_CHECK(oe_buf_len(out) == 0);
        }
    }

    /* The second route, from the same bytes. /mcp holds no session and answers
     * exactly one frame to every input, including the ones that are not JSON at
     * all — which is why it is checked for a frame rather than for silence. */
    oe_arena_reset(msg);
    {
        oe_buf *out = oe_buf_new(msg);

        if (out != NULL) {
            e = oe_ws_mcp_frame(&OE_COUNTER_ENV, (size == 0) ? NULL : (const char *) data,
                                size, out);
            if (e == OE_OK) {
                OE_FZ_CHECK(oe_buf_ok(out));
                OE_FZ_CHECK(oe_buf_len(out) > 0);
            } else {
                OE_FZ_CHECK(e == OE_ENOMEM || e == OE_EUSAGE);
            }
        }
    }

    oe_arena_free(session);
    oe_arena_free(msg);
    return 0;
}
