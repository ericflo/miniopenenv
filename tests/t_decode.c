/* t_decode.c — the decoder, checked against every captured client message.
 *
 * WHAT PINS WHAT. Every frame in section 2 is a `request` string lifted out of
 * tests/fixtures/reference-corpus.json, and every expected error frame is the
 * `response` the reference sent back to it, byte for byte. The case names carry
 * the corpus number so a failure says which captured exchange stopped being
 * reproducible.
 *
 *   corpus 48-53  reset and step accepted, including the two the WebSocket does
 *                 NOT validate: seed=-1 and seed="abc" (WART-08)
 *   corpus 54     INVALID_JSON, with CPython's diagnostic and its position
 *   corpus 55/56  UNKNOWN_TYPE, and the empty name a `{}` gets
 *   corpus 57     missing `data` on step: loc ["data"], and it HAS url
 *   corpus 58/59  accepted here and refused by validate.c — the split
 *   corpus 60/61  `data` on state and on close, and close does NOT close
 *   corpus 62     an extra key on the envelope
 *   corpus 63     the HTTP wrapping sent over the WebSocket, arriving BARE
 *   corpus 64     a non-object payload: SESSION_ERROR, and the socket goes
 *   corpus 65     raw UTF-8 through the surrogate pair that encoded it
 *   corpus 12-25  the two HTTP request models and their five 422 flavours
 *
 * THE ORDERING TEST is section 1 and it is the one to read first: a frame that
 * is both an unknown type and a malformed envelope comes back as UNKNOWN_TYPE,
 * because the reference reads `type` before it validates anything. Swap the two
 * steps in decode.c and every other case in this file still passes.
 *
 * Corpus cases 68 and 69 are on WS /mcp, which carries bare JSON-RPC with no
 * envelope at all, so they never reach this decoder; they belong to
 * src/proto/jsonrpc.c.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/decode.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(512));

    T_TRUE(a != NULL);
    return a;
}

/* --- the three renderings a decode can have ------------------------------- */

/* The whole error frame, exactly as it would go out on WS /ws. This is what the
 * corpus recorded, so it is what the tests compare. */
static oe_str error_frame(oe_arena *a, const oe_ws_decoded *dec)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__error_write_frame(&w, &dec->err);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* `{"detail":[...]}` — the whole body of an HTTP 422. */
static oe_str http_detail(oe_arena *a, const oe_diag *d)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__diag_write_detail(&w, d);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* A decoded value, so that "what the environment will be handed" can be read
 * rather than inferred. */
static oe_str render(oe_arena *a, const oe_json *v)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe_jw_json(&w, v);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static bool decode_ws(oe_arena *a, oe_ws_decoded *dec, const char *frame)
{
    return oe__decode_ws(a, oe_str_cstr(frame), dec);
}

/* =============================================================================
 * 1. THE ORDER THE QUESTIONS ARE ASKED IN
 *
 * Four steps, and three of them can be observed from outside by sending one
 * frame that fails two of them at once.
 * ========================================================================== */

/* The headline. `{"type":"bogus","extra":1}` is an unknown type AND an envelope
 * with a forbidden key. The reference reads `type` first — the read is one line
 * above the try block that validates — so the peer is told about the type and
 * never hears about the key. */
static void an_unknown_type_is_answered_before_the_envelope_is_validated(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "{\"type\":\"bogus\",\"extra\":1}"));
    T_EQ_INT(dec.err.code, OE_WSERR_UNKNOWN_TYPE);
    T_EQ_INT(dec.errors.count, 0);
    T_SLICE_IS(error_frame(a, &dec),
               "{\"type\":\"error\",\"data\":{\"message\":\"Unknown message "
               "type: bogus\",\"code\":\"UNKNOWN_TYPE\"}}");
    oe_arena_free(a);
}

/* And the step before that one: a payload that is not an object never reaches
 * the `type` read at all, so it cannot be an unknown type. It is fatal. */
static void a_non_object_is_answered_before_the_type_is_read(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "5"));
    T_EQ_INT(dec.err.code, OE_WSERR_SESSION_ERROR);
    T_TRUE(oe_wserr_terminal(dec.err.code));
    oe_arena_free(a);
}

/* Corpus case 64, whole. The message is a Python AttributeError because the
 * reference's read of `.get` is outside its own try block, and the kind of the
 * payload chooses the type name. */
static void corpus_64_a_non_object_payload_names_its_python_type(void)
{
    /* clang-format off */
    static const struct { const char *frame; const char *message; } ROWS[] = {
        { "5",       "'int' object has no attribute 'get'"      },
        { "5.5",     "'float' object has no attribute 'get'"    },
        { "true",    "'bool' object has no attribute 'get'"     },
        { "null",    "'NoneType' object has no attribute 'get'" },
        { "\"x\"",   "'str' object has no attribute 'get'"      },
        { "[]",      "'list' object has no attribute 'get'"     }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena     *a = arena_new();
        oe_ws_decoded dec;

        T_TRUE(!decode_ws(a, &dec, ROWS[i].frame));
        T_EQ_INT(dec.err.code, OE_WSERR_SESSION_ERROR);
        T_EQ_MEM(dec.err.detail.p, dec.err.detail.n, ROWS[i].message,
                 strlen(ROWS[i].message));
        oe_arena_free(a);
    }
}

/* The whole frame for the one the corpus actually captured. */
static void corpus_64_the_captured_session_error_frame(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "5"));
    T_SLICE_IS(error_frame(a, &dec),
               "{\"type\":\"error\",\"data\":{\"message\":\"'int' object has "
               "no attribute 'get'\",\"code\":\"SESSION_ERROR\"}}");
    oe_arena_free(a);
}

/* Five exact strings, compared as bytes. The reference matches Python strings
 * and folds nothing. */
static void the_five_type_names_are_matched_exactly(void)
{
    T_EQ_INT(oe_msg_kind_of(OE_STR("reset")), OE_MSG_RESET);
    T_EQ_INT(oe_msg_kind_of(OE_STR("step")), OE_MSG_STEP);
    T_EQ_INT(oe_msg_kind_of(OE_STR("state")), OE_MSG_STATE);
    T_EQ_INT(oe_msg_kind_of(OE_STR("close")), OE_MSG_CLOSE);
    T_EQ_INT(oe_msg_kind_of(OE_STR("mcp")), OE_MSG_MCP);

    T_EQ_INT(oe_msg_kind_of(OE_STR("Reset")), OE_MSG_UNKNOWN);
    T_EQ_INT(oe_msg_kind_of(OE_STR("STEP")), OE_MSG_UNKNOWN);
    T_EQ_INT(oe_msg_kind_of(OE_STR("reset ")), OE_MSG_UNKNOWN);
    T_EQ_INT(oe_msg_kind_of(oe_str_empty()), OE_MSG_UNKNOWN);

    T_EQ_STR(oe_msg_kind_name(OE_MSG_RESET), "reset");
    T_EQ_STR(oe_msg_kind_name(OE_MSG_STEP), "step");
    T_EQ_STR(oe_msg_kind_name(OE_MSG_STATE), "state");
    T_EQ_STR(oe_msg_kind_name(OE_MSG_CLOSE), "close");
    T_EQ_STR(oe_msg_kind_name(OE_MSG_MCP), "mcp");
    /* An unknown type has no spelling of ours; its spelling is the peer's. */
    T_EQ_STR(oe_msg_kind_name(OE_MSG_UNKNOWN), "");
}

/* GAP-15. A `type` that is present and is not a string is an unknown type with
 * an empty name — the same frame `{}` gets. */
static void a_non_string_type_is_unknown_with_an_empty_name(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "{\"type\":5}"));
    T_EQ_INT(dec.err.code, OE_WSERR_UNKNOWN_TYPE);
    T_EQ_INT(dec.msg.raw_type.n, 0);
    oe_arena_free(a);
}

/* =============================================================================
 * 2. EVERY WEBSOCKET FRAME IN THE CORPUS
 * ========================================================================== */

/* The accepted ones. `data` is what the environment will be handed, and for
 * `step` it is the BARE action: no unwrapping happens on this transport,
 * because nothing wrapped it. */
static void every_accepted_corpus_frame(void)
{
    /* clang-format off */
    static const struct {
        const char *frame;
        oe_msg_kind kind;
        const char *data;   /* NULL means: the key was absent */
    } ROWS[] = {
        /* 48 */ { "{\"type\": \"reset\", \"data\": {}}", OE_MSG_RESET, "{}" },
        /* 49 */ { "{\"type\": \"reset\", \"data\": {\"seed\": 7, \"episode_id\": \"ep-1\"}}",
                   OE_MSG_RESET, "{\"seed\":7,\"episode_id\":\"ep-1\"}" },
        /* 50 */ { "{\"type\": \"reset\"}", OE_MSG_RESET, NULL },
        /* 51 */ { "{\"type\": \"step\", \"data\": {\"amount\": 1}}",
                   OE_MSG_STEP, "{\"amount\":1}" },
        /* 52   seed=-1 is accepted HERE and is a 422 over HTTP: WART-08 */
        /* 52 */ { "{\"type\": \"reset\", \"data\": {\"seed\": -1}}",
                   OE_MSG_RESET, "{\"seed\":-1}" },
        /* 53 */ { "{\"type\": \"reset\", \"data\": {\"seed\": \"abc\"}}",
                   OE_MSG_RESET, "{\"seed\":\"abc\"}" },
        /* 48 */ { "{\"type\": \"step\", \"data\": {\"amount\": 1, \"note\": \"a\"}}",
                   OE_MSG_STEP, "{\"amount\":1,\"note\":\"a\"}" },
        /* 58   the envelope is fine; the ACTION is not, and validate.c says so */
        /* 58 */ { "{\"type\": \"step\", \"data\": {\"amount\": \"nope\"}}",
                   OE_MSG_STEP, "{\"amount\":\"nope\"}" },
        /* 59 */ { "{\"type\": \"step\", \"data\": {\"nope\": 1}}",
                   OE_MSG_STEP, "{\"nope\":1}" },
        /* 63   the HTTP shape, arriving unwrapped: `action` is just a key */
        /* 63 */ { "{\"type\": \"step\", \"data\": {\"action\": {\"amount\": 1}}}",
                   OE_MSG_STEP, "{\"action\":{\"amount\":1}}" },
        /* 66 */ { "{\"type\": \"step\", \"data\": {\"type\": \"list_tools\"}}",
                   OE_MSG_STEP, "{\"type\":\"list_tools\"}" },
        /* 48 */ { "{\"type\": \"state\"}", OE_MSG_STATE, NULL },
        /* 48 */ { "{\"type\": \"close\"}", OE_MSG_CLOSE, NULL },
        /* 67 */ { "{\"type\": \"mcp\", \"data\": {\"jsonrpc\": \"2.0\", "
                   "\"method\": \"tools/list\", \"id\": 1}}",
                   OE_MSG_MCP,
                   "{\"jsonrpc\":\"2.0\",\"method\":\"tools/list\",\"id\":1}" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena     *a = arena_new();
        oe_ws_decoded dec;

        T_TRUE(decode_ws(a, &dec, ROWS[i].frame));
        T_EQ_INT(dec.err.code, OE_WSERR_NONE);
        T_EQ_INT(dec.msg.kind, ROWS[i].kind);
        if (ROWS[i].data == NULL) {
            T_TRUE(!dec.msg.has_data);
            T_TRUE(dec.msg.data == NULL);
        } else {
            T_TRUE(dec.msg.has_data);
            T_EQ_MEM(render(a, dec.msg.data).p, render(a, dec.msg.data).n,
                     ROWS[i].data, strlen(ROWS[i].data));
        }
        oe_arena_free(a);
    }
}

/* Corpus case 65. The frame arrives with a `\uXXXX` surrogate pair in it and
 * the decoded value is the raw UTF-8 the reference echoes back. */
static void corpus_65_a_surrogate_pair_decodes_to_raw_utf8(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(decode_ws(a, &dec,
                     "{\"type\": \"step\", \"data\": {\"amount\": 0, "
                     "\"note\": \"h\\u00e9llo\\ud83c\\udf89\"}}"));
    T_EQ_INT(dec.msg.kind, OE_MSG_STEP);
    T_SLICE_IS(render(a, dec.msg.data),
               "{\"amount\":0,\"note\":\"h\xc3\xa9llo\xf0\x9f\x8e\x89\"}");
    oe_arena_free(a);
}

/* The refused ones, compared against the exact frames the reference sent. */
static void every_refused_corpus_frame(void)
{
    /* clang-format off */
    static const struct { const char *frame; const char *response; } ROWS[] = {
        /* 54 — the message is CPython's diagnostic, position suffix and all */
        { "{not json",
          "{\"type\":\"error\",\"data\":{\"message\":\"Invalid JSON: Expecting "
          "property name enclosed in double quotes: line 1 column 2 (char 1)\","
          "\"code\":\"INVALID_JSON\"}}" },

        /* 55 — the peer's own spelling comes back */
        { "{\"type\": \"bogus\"}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Unknown message type: "
          "bogus\",\"code\":\"UNKNOWN_TYPE\"}}" },

        /* 56 — no `type` at all defaults to "", and the message ends in a
         * space with nothing after it */
        { "{}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Unknown message type: "
          "\",\"code\":\"UNKNOWN_TYPE\"}}" },

        /* 57 — `data` is required on step. loc is ["data"], `input` is the
         * WHOLE envelope, and the item HAS a url even though this is as
         * envelope-level as an error gets */
        { "{\"type\": \"step\"}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
          "\"code\":\"VALIDATION_ERROR\",\"errors\":[{\"type\":\"missing\","
          "\"loc\":[\"data\"],\"msg\":\"Field required\","
          "\"input\":{\"type\":\"step\"},"
          "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"}]}}" },

        /* 60 — `state` declares no `data` field, so `data` is an EXTRA key and
         * the slug is extra_forbidden rather than anything about dictionaries */
        { "{\"type\": \"state\", \"data\": {}}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
          "\"code\":\"VALIDATION_ERROR\",\"errors\":[{\"type\":"
          "\"extra_forbidden\",\"loc\":[\"data\"],\"msg\":\"Extra inputs are "
          "not permitted\",\"input\":{},"
          "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}" },

        /* 61 — the same for `close`, and see the terminality test below: a
         * refused close does not close */
        { "{\"type\": \"close\", \"data\": {}}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
          "\"code\":\"VALIDATION_ERROR\",\"errors\":[{\"type\":"
          "\"extra_forbidden\",\"loc\":[\"data\"],\"msg\":\"Extra inputs are "
          "not permitted\",\"input\":{},"
          "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}" },

        /* 62 — an extra key on the envelope, with a valid `data` beside it */
        { "{\"type\": \"step\", \"data\": {\"amount\": 1}, \"id\": 7}",
          "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
          "\"code\":\"VALIDATION_ERROR\",\"errors\":[{\"type\":"
          "\"extra_forbidden\",\"loc\":[\"id\"],\"msg\":\"Extra inputs are not "
          "permitted\",\"input\":7,"
          "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena     *a = arena_new();
        oe_ws_decoded dec;
        oe_str        got;

        T_TRUE(!decode_ws(a, &dec, ROWS[i].frame));
        got = error_frame(a, &dec);
        T_EQ_MEM(got.p, got.n, ROWS[i].response, strlen(ROWS[i].response));
        oe_arena_free(a);
    }
}

/* Corpus case 61 again, for the half the bytes do not show: the connection
 * survives. Three of the seven codes close a socket and VALIDATION_ERROR is not
 * one of them, so a `close` that was refused is a message that was refused. */
static void corpus_61_a_refused_close_does_not_close(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "{\"type\": \"close\", \"data\": {}}"));
    T_EQ_INT(dec.err.code, OE_WSERR_VALIDATION_ERROR);
    T_TRUE(!oe_wserr_terminal(dec.err.code));
    oe_arena_free(a);
}

/* The three envelope rules stated as rules rather than as captured bytes: what
 * each of the five types does with a `data` key that is present, absent, or
 * present and not an object. */
static void the_data_rule_for_each_of_the_five_types(void)
{
    /* clang-format off */
    static const struct { const char *frame; bool ok; const char *slug; } ROWS[] = {
        /* reset: OPTIONAL, WHICH IS NOT NULLABLE. `data` has a default, so it
         * may be absent; it is typed Dict, so an explicit null is refused
         * exactly as 5 is. `an_explicit_null_data_is_not_an_absent_one` below
         * is the case that keeps those two rows from being merged again. */
        { "{\"type\":\"reset\"}",             true,  NULL },
        { "{\"type\":\"reset\",\"data\":{}}", true,  NULL },
        { "{\"type\":\"reset\",\"data\":null}", false, "dict_type" },
        { "{\"type\":\"reset\",\"data\":5}",  false, "dict_type" },

        /* step: required, and typed */
        { "{\"type\":\"step\"}",              false, "missing" },
        { "{\"type\":\"step\",\"data\":{}}",  true,  NULL },
        { "{\"type\":\"step\",\"data\":null}", false, "dict_type" },
        { "{\"type\":\"step\",\"data\":[]}",  false, "dict_type" },

        /* mcp: required, and typed, exactly like step */
        { "{\"type\":\"mcp\"}",               false, "missing" },
        { "{\"type\":\"mcp\",\"data\":{}}",   true,  NULL },

        /* state and close: `data` is not a field at all */
        { "{\"type\":\"state\"}",             true,  NULL },
        { "{\"type\":\"state\",\"data\":{}}", false, "extra_forbidden" },
        { "{\"type\":\"close\"}",             true,  NULL },
        { "{\"type\":\"close\",\"data\":{}}", false, "extra_forbidden" },

        /* and every type refuses a key it does not declare */
        { "{\"type\":\"reset\",\"id\":1}",    false, "extra_forbidden" },
        { "{\"type\":\"state\",\"id\":1}",    false, "extra_forbidden" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena     *a = arena_new();
        oe_ws_decoded dec;

        if (ROWS[i].ok) {
            T_TRUE(decode_ws(a, &dec, ROWS[i].frame));
        } else {
            T_TRUE(!decode_ws(a, &dec, ROWS[i].frame));
            T_EQ_INT(dec.err.code, OE_WSERR_VALIDATION_ERROR);
            T_EQ_INT(dec.errors.count, 1);
            T_EQ_MEM(dec.errors.items[0].type.p, dec.errors.items[0].type.n,
                     ROWS[i].slug, strlen(ROWS[i].slug));
        }
        oe_arena_free(a);
    }
}

/* THE ONE ROW OF THAT TABLE WORTH ITS OWN CASE, because getting it wrong does
 * more than change bytes: it starts an episode.
 *
 *     class WSResetMessage(BaseMessage):
 *         type: Literal["reset"] = Field(default="reset", ...)
 *         data: Dict[str, Any] = Field(default_factory=dict, ...)
 *
 * (reference/OpenEnv/src/openenv/core/env_server/types.py:281.) A
 * default_factory makes the field OPTIONAL; the annotation makes it
 * NON-NULLABLE. Reading the first and forgetting the second accepts
 * `{"type":"reset","data":null}` and resets the environment — fresh state,
 * step_count back to zero — where the reference answers VALIDATION_ERROR and
 * changes nothing. Probed against pydantic 2.13.4, which is the version the
 * reference ran. */
static void an_explicit_null_data_is_not_an_absent_one(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    /* Absent: legal, and `data` is simply not there for the caller to use. */
    T_TRUE(decode_ws(a, &dec, "{\"type\":\"reset\"}"));
    T_EQ_INT(dec.msg.kind, OE_MSG_RESET);
    T_TRUE(!dec.msg.has_data);

    /* Explicit null: refused, at the same loc and with the same slug a 5 gets,
     * because the two are the same mistake as far as the annotation is
     * concerned. */
    T_TRUE(!decode_ws(a, &dec, "{\"type\":\"reset\",\"data\":null}"));
    T_EQ_INT(dec.err.code, OE_WSERR_VALIDATION_ERROR);
    T_TRUE(!oe_wserr_terminal(dec.err.code));
    T_EQ_INT(dec.errors.count, 1);
    T_SLICE_IS(dec.errors.items[0].type, "dict_type");
    T_SLICE_IS(dec.errors.items[0].msg, "Input should be a valid dictionary");
    T_EQ_INT(dec.errors.items[0].loc_len, 1);
    T_SLICE_IS(dec.errors.items[0].loc[0].key, "data");
    T_TRUE(dec.errors.items[0].input.kind == OE_INPUT_JSON);
    T_EQ_INT(oe_json_kind_of(dec.errors.items[0].input.json), OE_NULL);

    oe_arena_free(a);
}

/* GAP-15 IS CLOSED: a `type` that is present and is not a string is named in
 * the message, because the reference's f-string calls `str()` on whatever it
 * found. A string reflects BARE and everything else reflects as its repr, and
 * the two agree for every JSON kind but one. */
static void a_non_string_type_is_named_the_way_python_names_it(void)
{
    /* clang-format off */
    static const struct { const char *frame; const char *detail; } ROWS[] = {
        { "{\"type\":\"bogus\"}",  "bogus"    },  /* corpus 55: bare        */
        { "{}",                     ""         },  /* corpus 56: absent      */
        { "{\"type\":123}",         "123"      },
        { "{\"type\":null}",        "None"     },
        { "{\"type\":true}",        "True"     },
        { "{\"type\":[1]}",         "[1]"      },
        { "{\"type\":{\"a\":1}}",   "{'a': 1}" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena     *a = arena_new();
        oe_ws_decoded dec;

        T_TRUE(!decode_ws(a, &dec, ROWS[i].frame));
        T_EQ_INT(dec.err.code, OE_WSERR_UNKNOWN_TYPE);
        T_TRUE(!oe_wserr_terminal(dec.err.code));
        T_EQ_MEM(dec.err.detail.p, dec.err.detail.n, ROWS[i].detail,
                 strlen(ROWS[i].detail));
        oe_arena_free(a);
    }
}

/* Declared fields are reported before undeclared ones, which is the order
 * pydantic validates in and therefore the order the array arrives in. */
static void a_missing_field_is_reported_before_an_extra_one(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(!decode_ws(a, &dec, "{\"type\":\"step\",\"id\":7}"));
    T_EQ_INT(dec.errors.count, 2);
    T_SLICE_IS(dec.errors.items[0].type, "missing");
    T_SLICE_IS(dec.errors.items[0].loc[0].key, "data");
    T_SLICE_IS(dec.errors.items[1].type, "extra_forbidden");
    T_SLICE_IS(dec.errors.items[1].loc[0].key, "id");
    oe_arena_free(a);
}

/* =============================================================================
 * 3. THE TWO HTTP REQUEST BODIES
 *
 * Every expected body below is a corpus 422, whole. Note what they all have in
 * common and what the WebSocket items above all have instead: a `"body"` in
 * front of every `loc`, and no `url` anywhere. One flag, decided by which
 * decoder produced the report.
 * ========================================================================== */

static const char *const JSON_CT = "application/json";

/* Corpus 12, 13, 14 — the three shapes of an accepted reset. */
static void corpus_12_14_the_reset_body_is_optional_entirely(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    /* 12 */
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{}"), oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.body), "{}");

    /* 13 — the two declared fields, both legal */
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": 7, \"episode_id\": "
                                             "\"ep-1\"}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.body), "{\"seed\":7,\"episode_id\":\"ep-1\"}");

    /* 14 — no body at all is a 200, because the parameter has a default
     * factory. It decodes to the empty ResetRequest that factory builds. */
    T_EQ_INT(oe__decode_reset_http(a, oe_str_empty(), oe_str_empty(), &dec),
             OE_OK);
    T_TRUE(dec.body != NULL);
    T_SLICE_IS(render(a, dec.body), "{}");

    /* An unknown key is forwarded, never refused: ResetRequest is
     * extra="allow". The WebSocket envelope is extra="forbid", and that is the
     * same server disagreeing with itself. */
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"zz\": 1}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.body), "{\"zz\":1}");
    oe_arena_free(a);
}

/* Corpus 15 and 16 — WART-18. The Content-Type decides whether the bytes in the
 * body are a document or a string, and `input` proves which: a two-character
 * string, not an empty object. */
static void corpus_15_16_the_content_type_decides_what_a_body_is(void)
{
    /* clang-format off */
    static const struct { const char *ct; bool ok; } ROWS[] = {
        { "application/json",                  true  },
        { "application/json; charset=utf-8",   true  },
        { "APPLICATION/JSON",                  true  },
        { "application/vnd.api+json",          true  },
        { "application/x-www-form-urlencoded", false },
        { "text/plain",                        false },
        { "text/json",                         false },
        { "",                                  false }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena       *a = arena_new();
        oe_http_decoded dec;
        oe_err          st;

        st = oe__decode_reset_http(a, OE_STR("{}"), oe_str_cstr(ROWS[i].ct),
                                   &dec);
        if (ROWS[i].ok) {
            T_EQ_INT(st, OE_OK);
        } else {
            T_EQ_INT(st, OE_EVALID);
            T_SLICE_IS(http_detail(a, &dec.errors),
                       "{\"detail\":[{\"type\":\"model_attributes_type\","
                       "\"loc\":[\"body\"],\"msg\":\"Input should be a valid "
                       "dictionary or object to extract fields from\","
                       "\"input\":\"{}\"}]}");
        }
        oe_arena_free(a);
    }
}

/* Corpus 17. `seed` is the field the WebSocket does not check, and its ctx is
 * an INTEGER — compare corpus 24 below, whose bound is spelled 0.0. */
static void corpus_17_a_negative_seed_is_refused_over_http(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": -1}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"greater_than_equal\","
               "\"loc\":[\"body\",\"seed\"],\"msg\":\"Input should be greater "
               "than or equal to 0\",\"input\":-1,\"ctx\":{\"ge\":0}}]}");
    oe_arena_free(a);
}

/* The same value over the other transport, for the pair to be readable in one
 * place: WART-08 is that these two lines disagree. */
static void corpus_52_the_same_seed_is_accepted_over_the_websocket(void)
{
    oe_arena     *a = arena_new();
    oe_ws_decoded dec;

    T_TRUE(decode_ws(a, &dec, "{\"type\":\"reset\",\"data\":{\"seed\":-1}}"));
    T_EQ_INT(dec.errors.count, 0);
    oe_arena_free(a);
}

/* Corpus 18, 19, 20, 25 — the accepted steps, and the unwrapping. */
static void corpus_18_25_the_action_is_wrapped_on_http(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    /* 18 */
    T_EQ_INT(oe__decode_step_http(a,
                                  OE_STR("{\"action\": {\"amount\": 2, "
                                         "\"note\": \"hi\"}}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.action), "{\"amount\":2,\"note\":\"hi\"}");

    /* 19 — an extra top-level key is forwarded, because StepRequest is
     * extra="allow" too. The reference filters it against step()'s signature;
     * we have no signature, so it goes no further than here. */
    T_EQ_INT(oe__decode_step_http(a,
                                  OE_STR("{\"action\": {\"amount\": 2}, "
                                         "\"foo\": \"bar\"}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.action), "{\"amount\":2}");

    /* 20 and 25 — a badly typed and a coercible action both pass THIS decoder.
     * Whether "x" is an integer is the environment's field table's question,
     * and validate.c answers it with an action-relative loc that carries a
     * url. Two models, validated one after the other. */
    T_EQ_INT(oe__decode_step_http(a, OE_STR("{\"action\": {\"amount\": \"x\"}}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.action), "{\"amount\":\"x\"}");
    T_EQ_INT(oe__decode_step_http(a,
                                  OE_STR("{\"action\": {\"amount\": \"42\"}}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.action), "{\"amount\":\"42\"}");

    /* A valid timeout_s is accepted and then has no effect at all: GAP-06. */
    T_EQ_INT(oe__decode_step_http(a,
                                  OE_STR("{\"action\": {}, \"timeout_s\": 2.5, "
                                         "\"request_id\": \"r1\"}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_SLICE_IS(render(a, dec.action), "{}");
    oe_arena_free(a);
}

/* Corpus 21 — the single most instructive item in the corpus. loc is
 * ["body","action"] and there is NO url, because this report came from the
 * request-body validator. Read it against corpus 57 in section 2, which is the
 * same slug at an equally shallow loc and DOES carry one. */
static void corpus_21_a_missing_action_has_no_url(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_step_http(a, OE_STR("{}"), oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_TRUE(dec.action == NULL);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"body\","
               "\"action\"],\"msg\":\"Field required\",\"input\":{}}]}");
    oe_arena_free(a);
}

/* Corpus 23. Three surprises in one item: `loc` mixes a key and an ARRAY INDEX,
 * the index is CPython's character offset, and `input` is an empty dict
 * whatever the unparseable bytes were. `ctx.error` is the diagnostic without
 * its position suffix — the WebSocket sends the same diagnostic WITH it. */
static void corpus_23_malformed_json_is_json_invalid(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_step_http(a, OE_STR("{not json"), oe_str_cstr(JSON_CT),
                                  &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"json_invalid\",\"loc\":[\"body\",1],"
               "\"msg\":\"JSON decode error\",\"input\":{},"
               "\"ctx\":{\"error\":\"Expecting property name enclosed in "
               "double quotes\"}}]}");
    oe_arena_free(a);
}

/* Corpus 24. The field that is checked and then ignored, and the ctx whose
 * bound is a REAL where seed's was an integer. */
static void corpus_24_timeout_s_is_validated_and_then_ignored(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_step_http(a,
                                  OE_STR("{\"action\": {\"amount\": 1}, "
                                         "\"timeout_s\": 0}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"greater_than\",\"loc\":[\"body\","
               "\"timeout_s\"],\"msg\":\"Input should be greater than 0\","
               "\"input\":0,\"ctx\":{\"gt\":0.0}}]}");
    oe_arena_free(a);
}

/* No body at all on /step. The model is a plain required parameter there, so
 * the missing field has no name and `loc` is just ["body"]. */
static void a_step_with_no_body_at_all(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_step_http(a, oe_str_empty(), oe_str_empty(), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"body\"],"
               "\"msg\":\"Field required\",\"input\":null}]}");
    oe_arena_free(a);
}

/* A body that parses and is not a mapping. Same slug as the wrong-Content-Type
 * case, and `input` is again the value that was actually validated — this time
 * the parsed node rather than the text. */
static void a_body_that_is_not_an_object(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_reset_http(a, OE_STR("5"), oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"model_attributes_type\","
               "\"loc\":[\"body\"],\"msg\":\"Input should be a valid "
               "dictionary or object to extract fields from\","
               "\"input\":5}]}");
    oe_arena_free(a);
}

/* An `action` that is present and is not an object is refused by the ENVELOPE,
 * so it never reaches the environment's field table — which is why
 * oe__validate_action treats a non-object action as a caller bug. */
static void an_action_that_is_not_an_object(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_step_http(a, OE_STR("{\"action\": 5}"),
                                  oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"dict_type\",\"loc\":[\"body\","
               "\"action\"],\"msg\":\"Input should be a valid dictionary\","
               "\"input\":5}]}");
    oe_arena_free(a);
}

/* The declared envelope fields go through the same lax coercion an
 * environment's own fields get, from the same function: `"7"` is a seed for
 * exactly the reason `"42"` is an amount. */
static void the_envelope_fields_are_coerced_laxly_too(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;

    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": \"7\"}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": \"-1\"}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(dec.errors.items[0].type, "greater_than_equal");

    /* And the slug a strict validator could not produce, at an envelope loc. */
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": \"x\"}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(http_detail(a, &dec.errors),
               "{\"detail\":[{\"type\":\"int_parsing\",\"loc\":[\"body\","
               "\"seed\"],\"msg\":\"Input should be a valid integer, unable to "
               "parse string as an integer\",\"input\":\"x\"}]}");

    /* null is not a value: every one of these fields is Optional with a
     * default of None, so an explicit null is the same as an absent key. */
    T_EQ_INT(oe__decode_reset_http(a, OE_STR("{\"seed\": null}"),
                                   oe_str_cstr(JSON_CT), &dec),
             OE_OK);
    oe_arena_free(a);
}

/* maxLength counts CHARACTERS. A validator that measures bytes rejects a
 * message a conforming server accepts, and the difference is one multi-byte
 * character away. */
static void an_id_is_bounded_in_characters_and_not_in_bytes(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;
    oe_buf         *b = oe_buf_new(a);
    oe_str          body;
    size_t          i;

    /* 255 three-byte characters: 765 bytes, and inside the bound. */
    oe_buf_put_cstr(b, "{\"episode_id\":\"");
    for (i = 0; i < 255; i++) {
        oe_buf_put_cstr(b, "\xe2\x82\xac"); /* U+20AC EURO SIGN */
    }
    oe_buf_put_cstr(b, "\"}");
    T_TRUE(oe_buf_ok(b));
    body = oe_buf_str(b);
    T_EQ_INT(oe__decode_reset_http(a, body, oe_str_cstr(JSON_CT), &dec), OE_OK);

    /* One more character, and it is over. */
    oe_buf_clear(b);
    oe_buf_put_cstr(b, "{\"episode_id\":\"");
    for (i = 0; i < 256; i++) {
        oe_buf_put_cstr(b, "\xe2\x82\xac");
    }
    oe_buf_put_cstr(b, "\"}");
    T_TRUE(oe_buf_ok(b));
    body = oe_buf_str(b);
    T_EQ_INT(oe__decode_reset_http(a, body, oe_str_cstr(JSON_CT), &dec),
             OE_EVALID);
    T_SLICE_IS(dec.errors.items[0].type, "string_too_long");
    T_SLICE_IS(dec.errors.items[0].loc[0].key, "episode_id");
    T_EQ_INT(dec.errors.items[0].ctx.i, 255);
    oe_arena_free(a);
}

/* A NULL argument is a bug in the caller and says so, rather than pretending
 * the peer did something wrong. */
static void a_null_argument_is_our_bug_and_not_the_peers(void)
{
    oe_arena       *a = arena_new();
    oe_http_decoded dec;
    oe_ws_decoded   ws;

    T_EQ_INT(oe__decode_reset_http(NULL, OE_STR("{}"), oe_str_cstr(JSON_CT),
                                   &dec),
             OE_EUSAGE);
    T_EQ_INT(oe__decode_step_http(a, OE_STR("{}"), oe_str_cstr(JSON_CT), NULL),
             OE_EUSAGE);
    T_TRUE(!oe__decode_ws(NULL, OE_STR("{}"), &ws));
    T_EQ_INT(ws.err.code, OE_WSERR_SESSION_ERROR);
    oe_arena_free(a);
}

/* =============================================================================
 * 4. THE TOOL SNIFF — one question, asked of the action, by both step doors
 *
 * ORACLE: corpus case 74 frames 2-4 for the shapes, and `serialization.py:29-38`
 * for the rule. The gate is ours and is GAP-22, whose evidence is a live
 * disagreement I ran on 127.0.0.1:8908: an environment the reference serves a
 * tool table for on `POST /mcp` answered `POST /step
 * {"action":{"type":"list_tools"}}` with an ordinary observation and no `tools`
 * key. Two doors, one environment, two answers to "do you have tools".
 * ========================================================================== */

static const oe_field SNIFF_ARGS[] = {
    { "message", OE_F_STR, NULL, "The message to echo back" },
    OE_FIELDS_END
};

static const oe_tool SNIFF_TOOLS[] = {
    { "echo_message", "Echo back the provided message.", SNIFF_ARGS, NULL,
      NULL },
    OE_TOOLS_END
};

static oe_env sniff_env(bool with_tools)
{
    oe_env env;

    memset(&env, 0, sizeof env);
    env.name  = "EchoEnvironment";
    env.tools = with_tools ? SNIFF_TOOLS : NULL;
    return env;
}

/* One action object, parsed, so the cases below read as the bytes a peer sent
 * rather than as a tree somebody built. */
static const oe_json *action_of(oe_arena *a, const char *doc)
{
    oe_err   st = OE_OK;
    oe_json *v  = oe_json_parse(a, doc, strlen(doc), &st);

    T_EQ_INT(st, OE_OK);
    return v;
}

/* THE GATE IS THE TABLE, AND NOTHING ELSE. The same two documents, sniffed
 * against two environments that differ in one member.
 *
 * The second half is the more important one: an environment with no tool table
 * does not merely refuse to run these — it does not RECOGNISE them, so
 * `{"type":"list_tools"}` reaches validate.c as an ordinary action and comes
 * back `extra_forbidden` on `type` if the environment declared no such field.
 * That is exactly what envs/echo.c and envs/counter.c did before tools existed
 * and exactly what they still do. */
static void the_tool_sniff_is_gated_on_the_table_alone(void)
{
    oe_arena      *a       = arena_new();
    oe_env         with    = sniff_env(true);
    oe_env         without = sniff_env(false);
    const oe_json *list    = action_of(a, "{\"type\": \"list_tools\"}");
    const oe_json *call    = action_of(a, "{\"type\": \"call_tool\","
                                          " \"tool_name\": \"echo_message\","
                                          " \"arguments\": {\"message\": "
                                          "\"Hello!\"}}");
    oe_tool_action act;

    T_EQ_INT(oe__decode_tool_action(&with, list, NULL, &act),
             OE_TOOL_ACTION_LIST);
    T_EQ_INT(act.kind, OE_TOOL_ACTION_LIST);
    T_EQ_INT(oe__decode_tool_action(&with, call, NULL, &act),
             OE_TOOL_ACTION_CALL);
    T_SLICE_IS(act.tool_name, "echo_message");
    T_TRUE(act.arguments != NULL);

    T_EQ_INT(oe__decode_tool_action(&without, list, NULL, &act),
             OE_TOOL_ACTION_NONE);
    T_EQ_INT(oe__decode_tool_action(&without, call, NULL, &act),
             OE_TOOL_ACTION_NONE);
    /* And the out-parameter is fully written on the NONE path too, so a caller
     * that switches on `kind` never reads a stale name. */
    T_EQ_INT(act.tool_name.n, 0);
    T_TRUE(act.arguments == NULL);

    oe_arena_free(a);
}

/* The discriminator is two exact strings and everything else is an ordinary
 * action. The reference compares Python strings, which fold nothing and trim
 * nothing, so an environment that declares its own `type` field keeps every
 * value of it except these two — which is the narrow collision GAP-22 costs. */
static void only_two_type_values_are_tool_actions(void)
{
    oe_arena *a   = arena_new();
    oe_env    env = sniff_env(true);
    size_t    i;

    static const char *const ordinary[] = {
        "{}",                          /* no `type` at all                  */
        "{\"type\": \"List_Tools\"}",  /* case folds nothing                */
        "{\"type\": \"list_tools \"}", /* and trims nothing                 */
        "{\"type\": \"listtools\"}",
        "{\"type\": 5}",               /* not a string: not a discriminator */
        "{\"type\": null}",
        "{\"type\": [\"list_tools\"]}",
        "{\"amount\": 1, \"note\": \"hi\"}" /* an ordinary counter action   */
    };

    for (i = 0; i < sizeof ordinary / sizeof ordinary[0]; i++) {
        T_EQ_INT(oe__decode_tool_action(&env, action_of(a, ordinary[i]), NULL,
                                        NULL),
                 OE_TOOL_ACTION_NONE);
    }

    /* Not an object, and not there at all: both are ordinary too, and neither
     * crashes. The two step doors reach this with whatever the peer sent. */
    T_EQ_INT(oe__decode_tool_action(&env, action_of(a, "5"), NULL, NULL),
             OE_TOOL_ACTION_NONE);
    T_EQ_INT(oe__decode_tool_action(&env, NULL, NULL, NULL),
             OE_TOOL_ACTION_NONE);
    T_EQ_INT(oe__decode_tool_action(NULL, action_of(a, "{\"type\": "
                                                      "\"list_tools\"}"),
                                    NULL, NULL),
             OE_TOOL_ACTION_NONE);

    oe_arena_free(a);
}

/* NOTHING VALIDATES A `call_tool`, and the two ways that shows are both here.
 * The reference would answer both of these 422 from a pydantic model; we take
 * what is there, and an absent or non-string name becomes the empty slice that
 * matches no row in any table. GAP-21 is the same choice for `arguments`, and
 * the branch of the reference whose tool shape we emit makes it too — a
 * declared `integer` accepted the string "seven" on 8908 and the tool ran. */
static void a_call_tool_is_not_validated(void)
{
    oe_arena      *a   = arena_new();
    oe_env         env = sniff_env(true);
    oe_tool_action act;

    T_EQ_INT(oe__decode_tool_action(&env, action_of(a, "{\"type\": "
                                                      "\"call_tool\"}"),
                                    NULL, &act),
             OE_TOOL_ACTION_CALL);
    T_EQ_INT(act.tool_name.n, 0);
    T_TRUE(act.arguments == NULL);

    T_EQ_INT(oe__decode_tool_action(&env, action_of(a, "{\"type\": "
                                                      "\"call_tool\","
                                                      " \"tool_name\": 5,"
                                                      " \"arguments\": 7}"),
                                    NULL, &act),
             OE_TOOL_ACTION_CALL);
    T_EQ_INT(act.tool_name.n, 0);
    T_TRUE(act.arguments != NULL); /* taken as sent; the handler reads it */

    /* A name that is not in any table is still a name: the sniff answers CALL
     * and the HOST answers `tool_not_found`. Corpus case 74 frame 4 is that
     * exchange, and its message is FastMCP's `f"Unknown tool: {name!r}"`. */
    T_EQ_INT(oe__decode_tool_action(&env, action_of(a, "{\"type\": "
                                                      "\"call_tool\","
                                                      " \"tool_name\": \"nope\","
                                                      " \"arguments\": {}}"),
                                    NULL, &act),
             OE_TOOL_ACTION_CALL);
    T_SLICE_IS(act.tool_name, "nope");

    oe_arena_free(a);
}

/* BOTH STEP DOORS ASK THE SAME QUESTION OF THE SAME OBJECT, and the two
 * decoders above hand it over in their own spellings. WART-16 is the reason
 * this is worth an assertion: the WebSocket's action is BARE inside `data` and
 * HTTP's is WRAPPED under `action`, so the two paths reach the sniff through
 * different members, and a reader should see them agree. */
static void both_step_doors_reach_the_same_sniff(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = sniff_env(true);
    oe_ws_decoded   ws;
    oe_http_decoded http;
    oe_tool_action  from_ws;
    oe_tool_action  from_http;

    T_TRUE(oe__decode_ws(a, OE_STR("{\"type\": \"step\", \"data\": "
                                   "{\"type\": \"call_tool\", "
                                   "\"tool_name\": \"echo_message\", "
                                   "\"arguments\": {\"message\": \"Hi!\"}}}"),
                         &ws));
    T_EQ_INT(ws.msg.kind, OE_MSG_STEP);
    T_EQ_INT(oe__decode_tool_action(&env, ws.msg.data, NULL, &from_ws),
             OE_TOOL_ACTION_CALL);

    T_EQ_INT(oe__decode_step_http(a, OE_STR("{\"action\": {\"type\": "
                                            "\"call_tool\", \"tool_name\": "
                                            "\"echo_message\", \"arguments\": "
                                            "{\"message\": \"Hi!\"}}}"),
                                  oe_str_cstr(JSON_CT), &http),
             OE_OK);
    T_EQ_INT(oe__decode_tool_action(&env, http.action, NULL, &from_http),
             OE_TOOL_ACTION_CALL);

    T_TRUE(oe_str_eq(from_ws.tool_name, from_http.tool_name));
    T_SLICE_IS(from_http.tool_name, "echo_message");

    /* And the HTTP wrapping sent over the WebSocket is still WART-16's error
     * and not a tool call: `data` is then an action whose only key is
     * `action`, which has no `type` at all. */
    T_TRUE(oe__decode_ws(a, OE_STR("{\"type\": \"step\", \"data\": "
                                   "{\"action\": {\"type\": \"list_tools\"}}}"),
                         &ws));
    T_EQ_INT(oe__decode_tool_action(&env, ws.msg.data, NULL, NULL),
             OE_TOOL_ACTION_NONE);

    oe_arena_free(a);
}

/* GAP-22(b): the sniff now validates a tool shape against a FIXED FIELD SET —
 * the reference's ListToolsAction/CallToolAction, `extra="forbid"` over the base
 * Action's `metadata`. A key outside the set is OE_TOOL_ACTION_INVALID carrying
 * an `extra_forbidden` item, which is the 422 the reference answers to corpus
 * case 89 (verified byte for byte in t_replay). `metadata` is the base Action's
 * own field and is NOT an extra on either shape, re-verified live on 8902. */
static void a_forbidden_key_on_a_tool_shape_is_invalid(void)
{
    oe_arena      *a   = arena_new();
    oe_env         env = sniff_env(true);
    oe_tool_action act;
    oe_diag        d;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    T_EQ_INT(oe__decode_tool_action(
                 &env, action_of(a, "{\"type\": \"list_tools\", \"extra\": 1}"),
                 &d, &act),
             OE_TOOL_ACTION_INVALID);
    T_EQ_INT(d.count, 1);
    T_SLICE_IS(d.items[0].type, "extra_forbidden");

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    T_EQ_INT(oe__decode_tool_action(
                 &env,
                 action_of(a, "{\"type\": \"call_tool\", \"tool_name\": "
                              "\"echo_message\", \"arguments\": {}, "
                              "\"bogus\": 9}"),
                 &d, &act),
             OE_TOOL_ACTION_INVALID);
    T_EQ_INT(d.count, 1);
    T_SLICE_IS(d.items[0].type, "extra_forbidden");

    /* `metadata` rides along on both shapes and is not refused. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    T_EQ_INT(oe__decode_tool_action(
                 &env,
                 action_of(a, "{\"type\": \"list_tools\", \"metadata\": {}}"),
                 &d, &act),
             OE_TOOL_ACTION_LIST);
    T_EQ_INT(d.count, 0);

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    T_EQ_INT(oe__decode_tool_action(
                 &env,
                 action_of(a, "{\"type\": \"call_tool\", \"tool_name\": "
                              "\"echo_message\", \"arguments\": {\"message\": "
                              "\"hi\"}, \"metadata\": {}}"),
                 &d, &act),
             OE_TOOL_ACTION_CALL);
    T_EQ_INT(d.count, 0);
    T_SLICE_IS(act.tool_name, "echo_message");

    /* A NULL `d` opts out: the same forbidden document is LIST, exactly as
     * before this check existed, which is what the shape-only callers rely on. */
    T_EQ_INT(oe__decode_tool_action(
                 &env, action_of(a, "{\"type\": \"list_tools\", \"extra\": 1}"),
                 NULL, &act),
             OE_TOOL_ACTION_LIST);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(an_unknown_type_is_answered_before_the_envelope_is_validated);
    T_RUN(a_non_object_is_answered_before_the_type_is_read);
    T_RUN(corpus_64_a_non_object_payload_names_its_python_type);
    T_RUN(corpus_64_the_captured_session_error_frame);
    T_RUN(the_five_type_names_are_matched_exactly);
    T_RUN(a_non_string_type_is_unknown_with_an_empty_name);

    T_RUN(every_accepted_corpus_frame);
    T_RUN(corpus_65_a_surrogate_pair_decodes_to_raw_utf8);
    T_RUN(every_refused_corpus_frame);
    T_RUN(corpus_61_a_refused_close_does_not_close);
    T_RUN(the_data_rule_for_each_of_the_five_types);
    T_RUN(an_explicit_null_data_is_not_an_absent_one);
    T_RUN(a_non_string_type_is_named_the_way_python_names_it);
    T_RUN(a_missing_field_is_reported_before_an_extra_one);

    T_RUN(corpus_12_14_the_reset_body_is_optional_entirely);
    T_RUN(corpus_15_16_the_content_type_decides_what_a_body_is);
    T_RUN(corpus_17_a_negative_seed_is_refused_over_http);
    T_RUN(corpus_52_the_same_seed_is_accepted_over_the_websocket);
    T_RUN(corpus_18_25_the_action_is_wrapped_on_http);
    T_RUN(corpus_21_a_missing_action_has_no_url);
    T_RUN(corpus_23_malformed_json_is_json_invalid);
    T_RUN(corpus_24_timeout_s_is_validated_and_then_ignored);
    T_RUN(a_step_with_no_body_at_all);
    T_RUN(a_body_that_is_not_an_object);
    T_RUN(an_action_that_is_not_an_object);
    T_RUN(the_envelope_fields_are_coerced_laxly_too);
    T_RUN(an_id_is_bounded_in_characters_and_not_in_bytes);
    T_RUN(a_null_argument_is_our_bug_and_not_the_peers);

    T_RUN(the_tool_sniff_is_gated_on_the_table_alone);
    T_RUN(only_two_type_values_are_tool_actions);
    T_RUN(a_call_tool_is_not_validated);
    T_RUN(both_step_doors_reach_the_same_sniff);
    T_RUN(a_forbidden_key_on_a_tool_shape_is_invalid);

    return T_SUMMARY("t_decode");
}
