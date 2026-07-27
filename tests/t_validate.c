/* t_validate.c — the validator, checked against captured rejections.
 *
 * WHAT PINS WHAT. Every expected byte string below was copied out of
 * tests/fixtures/reference-corpus.json or out of a probe of pydantic 2.13.4 —
 * the exact version the reference server ran — and the case names say which:
 *
 *   corpus 15  model_attributes_type, and `input` as the raw body TEXT
 *   corpus 17  greater_than_equal, and a ctx whose value is an INTEGER
 *   corpus 20  int_parsing over HTTP: the slug a strict validator cannot emit
 *   corpus 21  missing at loc ["body","action"], and NO url  <- the discriminator
 *   corpus 22  extra_forbidden, and `input` as the offending VALUE
 *   corpus 23  json_invalid, loc ["body",1], input {}, ctx.error
 *   corpus 24  greater_than, and a ctx whose value is a REAL
 *   corpus 25  "42" accepted for an int field, and the counter reaching 42
 *   corpus 57  missing at loc ["data"] over WS, and it HAS url  <- the same one
 *   corpus 58  int_parsing over WS
 *   corpus 59  extra_forbidden over WS
 *   corpus 63  HTTP-style action wrapping rejected on WS
 *
 * THE HEADLINE PAIR is corpus 21 against corpus 57. They are the same slug with
 * the same message, one carries `url` and the other does not, and the one that
 * does is the ENVELOPE-level error — which is the opposite of the rule four
 * separate analyses of this protocol wrote down. If a future reader deletes the
 * origin flag and derives the answer from the shape of `loc`, exactly one of
 * those two cases fails.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/types.h"
#include "proto/validate.h"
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

/* --- the two field tables the corpus was captured against ------------------
 * COUNTER is a literal transcription of probe_env.py's CounterAction —
 * `amount: int = 1` and `note: str = ""` — which is what makes the byte
 * comparisons below meaningful rather than self-referential. Both fields have
 * defaults, which is why corpus case 59 reports only the extra key and no
 * missing ones.
 *
 * REQUIRED_MESSAGE is the shape ARCHITECTURE section 6.4 cites for error
 * ORDER: a required field and an undeclared key in one message. */
/* clang-format off */
static const oe_field COUNTER_ACTION[] = {
    { "amount", OE_F_INT, "1",    NULL },
    { "note",   OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
static const oe_field REQUIRED_MESSAGE[] = {
    { "message", OE_F_STR, NULL, NULL },   /* no default => required */
    OE_FIELDS_END
};
static const oe_field EVERY_KIND[] = {
    { "s", OE_F_STR,  "\"\"",  NULL },
    { "i", OE_F_INT,  "0",     NULL },
    { "f", OE_F_REAL, "0.0",   NULL },
    { "b", OE_F_BOOL, "false", NULL },
    { "o", OE_F_OBJ,  "{}",    NULL },
    { "l", OE_F_ARR,  "[]",    NULL },
    OE_FIELDS_END
};
/* clang-format on */

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(512));

    T_TRUE(a != NULL);
    return a;
}

/* An action is just an object, and the clearest way to write one in a test is
 * to write the JSON — the same notation the expected bytes are in. */
static const oe_json *doc(oe_arena *a, const char *text)
{
    oe_err   st = OE_OK;
    oe_json *v  = oe_json_parse(a, text, strlen(text), &st);

    T_EQ_INT(st, OE_OK);
    T_TRUE(v != NULL);
    return v;
}

/* --- the three renderings a report can have ------------------------------- */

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

/* `[...]` — the value of `errors` inside a VALIDATION_ERROR frame. */
static oe_str ws_errors(oe_arena *a, const oe_diag *d)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__diag_write_items(&w, d);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* The validated action itself, so a coercion can be read rather than inferred. */
static oe_str render(oe_arena *a, const oe_json *v)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe_jw_json(&w, v);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* Validate `text` as an action and hand back the report. */
static oe_err run(oe_arena *a, const char *text, const oe_field *fields,
                  oe_errs_origin origin, oe_diag *d, const oe_json **out)
{
    oe__diag_init(d, origin);
    return oe__validate_action(a, doc(a, text), fields, d, out);
}

/* =============================================================================
 * 1. THE HEADLINE PAIR — the same slug, two origins, one key of difference
 * ========================================================================== */

/* Corpus case 21. POST /step with body `{}`: the `action` key is missing from
 * the REQUEST BODY, so FastAPI's own validator produced this item, and FastAPI's
 * own validator is the only caller in the stack that passes include_url=False.
 * loc is prefixed with "body" and there is no url. */
static void the_http_request_body_is_the_only_place_url_is_stripped(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = oe__verr_add(&d, OE_VERR_MISSING);
    oe__diag_loc_key(it, OE_STR("action"));
    it->input.kind = OE_INPUT_JSON;
    it->input.json = doc(a, "{}");

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"body\",\"action\"],"
               "\"msg\":\"Field required\",\"input\":{}}]}");
    oe_arena_free(a);
}

/* Corpus case 57. `{"type":"step"}` over WS /ws: `data` is missing from the
 * ENVELOPE, which is as envelope-level as an error gets — and it CARRIES a url,
 * because the WebSocket handler calls model_validate directly and plain
 * .errors() keeps the key.
 *
 * Read this beside the case above. Same slug, same message, `loc` one element
 * long in both, and the one with the shallower, more envelope-shaped `loc` is
 * the one that has the url. There is no rule about `loc` that produces both. */
static void a_websocket_envelope_error_carries_url_anyway(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    it = oe__verr_add(&d, OE_VERR_MISSING);
    oe__diag_loc_key(it, OE_STR("data"));
    it->input.kind = OE_INPUT_JSON;
    it->input.json = doc(a, "{\"type\":\"step\"}");

    T_SLICE_IS(ws_errors(a, &d),
               "[{\"type\":\"missing\",\"loc\":[\"data\"],"
               "\"msg\":\"Field required\",\"input\":{\"type\":\"step\"},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"}]");
    oe_arena_free(a);
}

/* =============================================================================
 * 2. LAX COERCION — the slug a strict validator cannot produce
 * ========================================================================== */

/* Corpus case 20. The message is the tell: "unable to parse string as an
 * integer" is what a converter says after it has TRIED. */
static void a_string_that_is_not_a_number_is_int_parsing(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"amount\":\"x\"}", COUNTER_ACTION, OE_ERRS_PYDANTIC, &d,
                 &out),
             OE_EVALID);
    T_EQ_INT(d.count, 1);
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"int_parsing\",\"loc\":[\"amount\"],"
               "\"msg\":\"Input should be a valid integer, unable to parse "
               "string as an integer\",\"input\":\"x\","
               "\"url\":\"https://errors.pydantic.dev/2.13/v/int_parsing\"}]}");
    oe_arena_free(a);
}

/* Corpus case 58 — the same rejection over the other transport, which is the
 * same items through the same writer with the same origin. */
static void the_same_rejection_over_the_websocket(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"amount\":\"nope\"}", COUNTER_ACTION, OE_ERRS_PYDANTIC,
                 &d, &out),
             OE_EVALID);
    T_SLICE_IS(ws_errors(a, &d),
               "[{\"type\":\"int_parsing\",\"loc\":[\"amount\"],"
               "\"msg\":\"Input should be a valid integer, unable to parse "
               "string as an integer\",\"input\":\"nope\","
               "\"url\":\"https://errors.pydantic.dev/2.13/v/int_parsing\"}]");
    oe_arena_free(a);
}

/* Corpus case 25 — the conversion SUCCEEDING, which is the half that has a
 * consequence for the environment rather than for the peer. The captured
 * exchange returns 200 with total=42, so `"42"` had become the integer 42
 * before step() ran. The validated object is checked whole, because its key
 * order is a fact too: `metadata` comes from the base class and leads. */
static void a_string_of_digits_is_an_integer(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"amount\":\"42\"}", COUNTER_ACTION, OE_ERRS_PYDANTIC, &d,
                 &out),
             OE_OK);
    T_EQ_INT(d.count, 0);
    T_SLICE_IS(render(a, out), "{\"metadata\":{},\"amount\":42,\"note\":\"\"}");
    oe_arena_free(a);
}

/* The validated object is a copy and not a view: nothing in it points at a node
 * of the action that was handed in. A pydantic model does not alias the dict it
 * was built from, and an environment that keeps a pointer into the request
 * buffer is the one bug the memory rule exists to make visible. */
static void the_validated_object_shares_no_node_with_the_request(void)
{
    oe_arena      *a      = arena_new();
    const oe_json *action = doc(a, "{\"amount\":7,\"note\":\"hi\"}");
    const oe_json *out    = NULL;
    oe_diag        d;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    T_EQ_INT(oe__validate_action(a, action, COUNTER_ACTION, &d, &out), OE_OK);
    T_TRUE(out != action);
    T_TRUE(oe_json_get(out, OE_STR("amount"))
           != oe_json_get(action, OE_STR("amount")));
    T_TRUE(oe_json_get(out, OE_STR("note"))
           != oe_json_get(action, OE_STR("note")));
    T_EQ_INT(oe_json_int(oe_json_get(out, OE_STR("amount")), -1), 7);
    oe_arena_free(a);
}

/* The whole lax table, one row per line, probed against pydantic 2.13.4.
 * `want` is the rendered validated object for a row that is accepted and the
 * slug text for a row that is not — one column, because the interesting thing
 * about a row is which of the two it is. */
static void the_lax_table_reproduced(void)
{
    /* clang-format off */
    static const struct { const char *field; const char *json; const char *want; }
    ROWS[] = {
        /* int: everything but a string is tried before a string is */
        { "i", "1",       "1" },
        { "i", "1.0",     "1" },
        { "i", "2.5",     "int_from_float" },
        { "i", "true",    "1" },
        { "i", "false",   "0" },
        { "i", "\"42\"",  "42" },
        { "i", "\" 42 \"","42" },
        { "i", "\"+42\"", "42" },
        { "i", "\"-42\"", "-42" },
        { "i", "\"042\"", "42" },
        { "i", "\"4_2\"", "42" },
        { "i", "\"_42\"", "int_parsing" },
        { "i", "\"42_\"", "int_parsing" },
        { "i", "\"42.00\"", "42" },
        { "i", "\"42.\"",   "int_parsing" },
        { "i", "\"42.5\"",  "int_parsing" },
        { "i", "\"1e2\"",   "int_parsing" },
        { "i", "\"x\"",     "int_parsing" },
        { "i", "\"\"",      "int_parsing" },
        { "i", "null",      "int_type" },
        { "i", "[]",        "int_type" },
        { "i", "{}",        "int_type" },

        /* real */
        { "f", "1",        "1.0" },
        { "f", "1.5",      "1.5" },
        { "f", "true",     "1.0" },
        { "f", "\"1.5\"",  "1.5" },
        { "f", "\"42\"",   "42.0" },
        { "f", "\"1e5\"",  "100000.0" },
        { "f", "\"x\"",    "float_parsing" },
        { "f", "\"\"",     "float_parsing" },
        { "f", "null",     "float_type" },
        { "f", "[]",       "float_type" },

        /* string: the column that coerces from NOTHING */
        { "s", "\"x\"",  "\"x\"" },
        { "s", "5",      "string_type" },
        { "s", "1.5",    "string_type" },
        { "s", "true",   "string_type" },
        { "s", "null",   "string_type" },

        /* bool: the column that disagrees with itself */
        { "b", "true",     "true" },
        { "b", "0",        "false" },
        { "b", "1",        "true" },
        { "b", "1.0",      "true" },
        { "b", "2",        "bool_parsing" },
        { "b", "2.0",      "bool_parsing" },
        { "b", "2.5",      "bool_type" },
        { "b", "\"true\"", "true" },
        { "b", "\"TRUE\"", "true" },
        { "b", "\"yes\"",  "true" },
        { "b", "\"off\"",  "false" },
        { "b", "\"n\"",    "false" },
        { "b", "\"2\"",    "bool_parsing" },
        { "b", "\" true\"","bool_parsing" },
        { "b", "null",     "bool_type" },
        { "b", "[]",       "bool_type" },

        /* object and array: no coercion in either direction */
        { "o", "{\"k\":1}", "{\"k\":1}" },
        { "o", "[]",        "dict_type" },
        { "o", "null",      "dict_type" },
        { "l", "[1,2]",     "[1,2]" },
        { "l", "{}",        "list_type" },
        { "l", "\"x\"",     "list_type" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_arena      *a   = arena_new();
        oe_buf        *b   = oe_buf_new(a);
        const oe_json *out = NULL;
        oe_json       *action;
        oe_str         text;
        oe_str         got;
        oe_diag        d;
        oe_err         st = OE_OK;

        /* {"<field>":<json>} — assembled in a buffer rather than by a
         * formatter, because sprintf is banned here and a test is not exempt. */
        oe_buf_put_cstr(b, "{\"");
        oe_buf_put_cstr(b, ROWS[i].field);
        oe_buf_put_cstr(b, "\":");
        oe_buf_put_cstr(b, ROWS[i].json);
        oe_buf_put_cstr(b, "}");
        T_TRUE(oe_buf_ok(b));
        text = oe_buf_str(b);

        action = oe_json_parse(a, text.p, text.n, &st);
        T_EQ_INT(st, OE_OK);

        oe__diag_init(&d, OE_ERRS_PYDANTIC);
        st = oe__validate_action(a, action, EVERY_KIND, &d, &out);

        if (st == OE_OK) {
            /* Accepted: the validated value is what `want` says it is. */
            got = render(a, oe_json_get(out, oe_str_cstr(ROWS[i].field)));
        } else {
            /* Refused: `want` is the slug. */
            T_EQ_INT(st, OE_EVALID);
            T_EQ_INT(d.count, 1);
            got = d.items[0].type;
        }
        oe_t_mem(__FILE__, __LINE__, ROWS[i].json, got.p, got.n, ROWS[i].want,
                 strlen(ROWS[i].want));
        oe_arena_free(a);
    }
}

/* =============================================================================
 * 3. SHAPE — missing, extra_forbidden, and the order they arrive in
 * ========================================================================== */

/* Corpus case 22: `input` is the offending VALUE, `true`. Compare with the
 * `missing` cases above, where `input` is the object that lacked the key —
 * two slugs, two scopes, and no way to get both from one rule. */
static void an_undeclared_key_echoes_its_own_value(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"amount\":1,\"bogus\":true}", COUNTER_ACTION,
                 OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_SLICE_IS(
        http_detail(a, &d),
        "{\"detail\":[{\"type\":\"extra_forbidden\",\"loc\":[\"bogus\"],"
        "\"msg\":\"Extra inputs are not permitted\",\"input\":true,"
        "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}");
    oe_arena_free(a);
}

/* Corpus case 63. Wrapping the action under an `action` key is correct on HTTP
 * and is an undeclared key on the WebSocket, where `data` IS the action. The
 * echoed `input` is the whole wrongly-nested object. */
static void http_style_action_wrapping_is_an_extra_key_on_the_websocket(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"action\":{\"amount\":1}}", COUNTER_ACTION,
                 OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_SLICE_IS(
        ws_errors(a, &d),
        "[{\"type\":\"extra_forbidden\",\"loc\":[\"action\"],"
        "\"msg\":\"Extra inputs are not permitted\",\"input\":{\"amount\":1},"
        "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]");
    oe_arena_free(a);
}

/* Corpus case 59: an action whose only key is undeclared reports the extra key
 * and NOTHING else, because both of the counter's fields have defaults. A
 * validator that treated "declared" as "required" would add two `missing` items
 * the reference does not send. */
static void a_field_with_a_default_is_never_missing(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"nope\":1}", COUNTER_ACTION, OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_EQ_INT(d.count, 1);
    T_SLICE_IS(ws_errors(a, &d),
               "[{\"type\":\"extra_forbidden\",\"loc\":[\"nope\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":1,"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]");
    oe_arena_free(a);
}

/* Declared fields first, in DECLARATION order; undeclared keys afterwards, in
 * the order the peer sent them. ARCHITECTURE section 6.4 records the same order
 * from the fixtures, and it is what a probe of pydantic 2.13.4 produces. */
static void errors_arrive_in_field_order_then_input_order(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"zzz\":1,\"aaa\":2}", REQUIRED_MESSAGE, OE_ERRS_PYDANTIC,
                 &d, &out),
             OE_EVALID);
    T_EQ_INT(d.count, 3);
    T_SLICE_IS(d.items[0].type, "missing");
    T_SLICE_IS(d.items[0].loc[0].key, "message");
    T_SLICE_IS(d.items[1].type, "extra_forbidden");
    T_SLICE_IS(d.items[1].loc[0].key, "zzz");
    T_SLICE_IS(d.items[2].type, "extra_forbidden");
    T_SLICE_IS(d.items[2].loc[0].key, "aaa");
    oe_arena_free(a);
}

/* A field with no default is required, and the object that lacked it is echoed
 * whole. That is the same `input` scoping corpus case 21 shows on the body and
 * case 57 shows on the envelope, here on an action. */
static void a_required_field_echoes_the_object_that_lacked_it(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{}", REQUIRED_MESSAGE, OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_SLICE_IS(ws_errors(a, &d),
               "[{\"type\":\"missing\",\"loc\":[\"message\"],"
               "\"msg\":\"Field required\",\"input\":{},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"}]");
    oe_arena_free(a);
}

/* `metadata` is the protocol's, not the author's: it is accepted on any action
 * without being declared, it defaults to {}, and it leads the validated object
 * because the reference declares it on the base class. */
static void the_base_action_field_is_injected_not_declared(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"metadata\":{\"k\":1},\"amount\":2}", COUNTER_ACTION,
                 OE_ERRS_PYDANTIC, &d, &out),
             OE_OK);
    T_SLICE_IS(render(a, out),
               "{\"metadata\":{\"k\":1},\"amount\":2,\"note\":\"\"}");

    /* And it is a dict there too, so a scalar is dict_type. */
    T_EQ_INT(run(a, "{\"metadata\":5}", COUNTER_ACTION, OE_ERRS_PYDANTIC, &d,
                 &out),
             OE_EVALID);
    T_SLICE_IS(d.items[0].type, "dict_type");
    T_SLICE_IS(d.items[0].loc[0].key, "metadata");
    oe_arena_free(a);
}

/* A duplicate key is legal JSON, and the reference reads its document into a
 * dict, so only the last occurrence exists to be complained about. Reporting
 * both would be two items where the reference sends one. */
static void a_duplicate_undeclared_key_is_reported_once(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{\"nope\":1,\"nope\":2}", COUNTER_ACTION,
                 OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_EQ_INT(d.count, 1);
    T_SLICE_IS(d.items[0].type, "extra_forbidden");
    T_EQ_INT(oe_json_int(d.items[0].input.json, -1), 2);
    oe_arena_free(a);
}

/* Thirty-two slots, and the thirty-third is dropped with the fact recorded
 * rather than silently. A server that answers "you had 32 problems" when the
 * peer had 40 is lying about the input it refused. */
static void the_report_is_bounded_and_says_so(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a,
                 "{\"a\":1,\"b\":1,\"c\":1,\"d\":1,\"e\":1,\"f\":1,\"g\":1,"
                 "\"h\":1,\"i\":1,\"j\":1,\"k\":1,\"l\":1,\"m\":1,\"n\":1,"
                 "\"o\":1,\"p\":1,\"q\":1,\"r\":1,\"s\":1,\"t\":1,\"u\":1,"
                 "\"v\":1,\"w\":1,\"x\":1,\"y\":1,\"z\":1,\"A\":1,\"B\":1,"
                 "\"C\":1,\"D\":1,\"E\":1,\"F\":1,\"G\":1,\"H\":1,\"I\":1,"
                 "\"J\":1,\"K\":1,\"L\":1,\"M\":1,\"N\":1}",
                 COUNTER_ACTION, OE_ERRS_PYDANTIC, &d, &out),
             OE_EVALID);
    T_EQ_INT(d.count, 32);
    T_TRUE(d.overflowed);
    oe_arena_free(a);
}

/* =============================================================================
 * 4. THE ENVELOPE SLUGS
 *
 * Five slugs no environment can raise, because the fields they belong to are
 * the protocol's own. The validator does not decide WHEN they happen — the
 * envelope decoders do — so what is checked here is the thing this file owns:
 * the exact message, the exact ctx, and the exact `input` scoping.
 * ========================================================================== */

/* Corpus case 17: seed=-1. The ctx value is an INTEGER, because seed is one. */
static void greater_than_equal_carries_an_integer_bound(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = oe__verr_add(&d, OE_VERR_GREATER_THAN_EQUAL);
    oe__diag_loc_key(it, OE_STR("seed"));
    it->input.kind = OE_INPUT_JSON;
    it->input.json = doc(a, "-1");
    it->ctx.kind   = OE_CTX_INT;
    it->ctx.key    = OE_STR("ge");
    it->ctx.i      = 0;

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"greater_than_equal\","
               "\"loc\":[\"body\",\"seed\"],"
               "\"msg\":\"Input should be greater than or equal to 0\","
               "\"input\":-1,\"ctx\":{\"ge\":0}}]}");
    oe_arena_free(a);
}

/* Corpus case 24: timeout_s=0. Same bound, and the ctx value is a REAL because
 * timeout_s is a float field — while the MESSAGE still says "greater than 0".
 * One number, two renderings, on one item. */
static void greater_than_carries_a_real_bound_but_an_integer_message(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = oe__verr_add(&d, OE_VERR_GREATER_THAN);
    oe__diag_loc_key(it, OE_STR("timeout_s"));
    it->input.kind = OE_INPUT_JSON;
    it->input.json = doc(a, "0");
    it->ctx.kind   = OE_CTX_REAL;
    it->ctx.key    = OE_STR("gt");
    it->ctx.d      = 0.0;

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"greater_than\","
               "\"loc\":[\"body\",\"timeout_s\"],"
               "\"msg\":\"Input should be greater than 0\","
               "\"input\":0,\"ctx\":{\"gt\":0.0}}]}");
    oe_arena_free(a);
}

/* Corpus case 15: `{}` sent under a form Content-Type. FastAPI hands pydantic
 * the UNDECODED string, so `input` is the two-character JSON string "{}" and
 * not the empty object — and `loc` is the prefix alone. */
static void a_body_that_was_never_parsed_is_echoed_as_text(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it             = oe__verr_add(&d, OE_VERR_MODEL_ATTRIBUTES_TYPE);
    it->input.kind = OE_INPUT_STR;
    it->input.str  = OE_STR("{}");

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"model_attributes_type\","
               "\"loc\":[\"body\"],"
               "\"msg\":\"Input should be a valid dictionary or object to "
               "extract fields from\",\"input\":\"{}\"}]}");
    oe_arena_free(a);
}

/* Corpus case 23: `{not json`. Three things at once — `loc` ends in a NUMBER,
 * `input` is the empty object the reference was about to fill in, and the
 * CPython diagnostic rides in `ctx.error` with no position suffix, which is the
 * one place that suffix is absent. */
static void a_body_that_would_not_parse_reports_a_character_offset(void)
{
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = oe__verr_add(&d, OE_VERR_JSON_INVALID);
    oe__diag_loc_idx(it, 1);
    it->input.kind = OE_INPUT_EMPTY_OBJ;
    it->ctx.kind   = OE_CTX_STR;
    it->ctx.key    = OE_STR("error");
    it->ctx.s = OE_STR("Expecting property name enclosed in double quotes");

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"json_invalid\",\"loc\":[\"body\",1],"
               "\"msg\":\"JSON decode error\",\"input\":{},"
               "\"ctx\":{\"error\":\"Expecting property name enclosed in "
               "double quotes\"}}]}");
    oe_arena_free(a);
}

/* string_too_long is the third parameterised message, and the only bound it can
 * ever be asked about is 255: it belongs to episode_id and request_id, both
 * declared max_length=255 on the protocol's own request models. */
static void string_too_long_names_the_only_bound_it_can_have(void)
{
    T_SLICE_IS(oe__verr_msg(OE_VERR_STRING_TOO_LONG),
               "String should have at most 255 characters");
    T_SLICE_IS(oe__verr_type(OE_VERR_STRING_TOO_LONG), "string_too_long");
}

/* =============================================================================
 * 5. THE FIELD TABLE'S OWN DEFAULTS
 * ========================================================================== */

/* A default is JSON TEXT, so it can be wrong in two ways, and both are a boot
 * failure naming the field rather than a broken 200 at GET /schema. The second
 * check is ours and not the reference's: pydantic does not validate defaults
 * unless asked, so an author there finds out at the first request instead. */
static void a_bad_default_is_caught_before_the_server_binds(void)
{
    /* clang-format off */
    static const oe_field GOOD[] = {
        { "n", OE_F_INT, "7", NULL }, OE_FIELDS_END
    };
    static const oe_field UNPARSEABLE[] = {
        { "n", OE_F_INT, "{oops", NULL }, OE_FIELDS_END
    };
    static const oe_field MISTYPED[] = {
        { "s", OE_F_STR, "0", NULL }, OE_FIELDS_END
    };
    /* clang-format on */
    oe_arena       *a   = arena_new();
    const oe_field *bad = NULL;

    T_EQ_INT(oe__validate_check_defaults(a, GOOD, &bad), OE_OK);
    T_EQ_INT(oe__validate_check_defaults(a, UNPARSEABLE, &bad), OE_EVALID);
    T_EQ_STR(bad->name, "n");
    T_EQ_INT(oe__validate_check_defaults(a, MISTYPED, &bad), OE_EVALID);
    T_EQ_STR(bad->name, "s");
    oe_arena_free(a);
}

/* A default goes through the same coercion a wire value does, so a table may
 * write "1" for a float field and get 1.0 — one path, and no way for a default
 * to be a shape the same field would have rejected. */
static void a_default_is_coerced_like_anything_else(void)
{
    /* clang-format off */
    static const oe_field WIDENED[] = {
        { "f", OE_F_REAL, "1", NULL }, OE_FIELDS_END
    };
    /* clang-format on */
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    T_EQ_INT(run(a, "{}", WIDENED, OE_ERRS_PYDANTIC, &d, &out), OE_OK);
    T_SLICE_IS(render(a, out), "{\"metadata\":{},\"f\":1.0}");
    oe_arena_free(a);
}

/* =============================================================================
 * 6. TOTALITY — the function answers every input, including the bad ones
 * ========================================================================== */

static void misuse_is_reported_and_never_crashes(void)
{
    oe_arena      *a   = arena_new();
    const oe_json *out = NULL;
    oe_diag        d;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    /* A non-object action: the envelope has already answered dict_type, so
     * reaching here is a bug in the caller and is reported as one. */
    T_EQ_INT(oe__validate_action(a, doc(a, "5"), COUNTER_ACTION, &d, &out),
             OE_EUSAGE);
    T_EQ_INT(oe__validate_action(a, NULL, COUNTER_ACTION, &d, &out), OE_EUSAGE);
    T_EQ_INT(oe__validate_action(a, doc(a, "{}"), COUNTER_ACTION, &d, NULL),
             OE_EUSAGE);
    T_EQ_INT(d.count, 0);

    /* An environment with no fields at all still gets the base field. */
    T_EQ_INT(run(a, "{}", NULL, OE_ERRS_PYDANTIC, &d, &out), OE_OK);
    T_SLICE_IS(render(a, out), "{\"metadata\":{}}");
    oe_arena_free(a);
}

/* Every slug has a distinct name and a non-empty message. The eighteen are a
 * closed set and a hole in either table would be an empty `type` on a wire. */
static void every_slug_has_a_name_and_a_message(void)
{
    int i;
    int j;

    for (i = 0; i <= (int) OE_VERR_MODEL_ATTRIBUTES_TYPE; i++) {
        oe_str name = oe__verr_type((oe_verr_slug) i);
        oe_str msg  = oe__verr_msg((oe_verr_slug) i);

        T_TRUE(name.n > 0);
        T_TRUE(msg.n > 0);
        for (j = 0; j < i; j++) {
            T_TRUE(!oe_str_eq(name, oe__verr_type((oe_verr_slug) j)));
        }
    }
    /* Eighteen, counted, because the number is quoted in three documents. The
     * eighteenth is `int_parsing_size`, which is what the reference answers a
     * decimal literal of more than 4300 digits — CPython's own cap, which
     * pydantic quotes rather than raises. */
    T_EQ_INT((int) OE_VERR_MODEL_ATTRIBUTES_TYPE + 1, 18);
}

/* One `{"i":<json>}` action through the validator: the rendered value when it
 * was accepted, the slug when it was not. The same shape the lax table above
 * uses, as a function, because the two cases below need a value too long to
 * write as a literal. */
static oe_str int_field_verdict(oe_arena *a, oe_str json_value)
{
    oe_buf        *b   = oe_buf_new(a);
    const oe_json *out = NULL;
    oe_json       *action;
    oe_str         text;
    oe_diag        d;
    oe_err         st = OE_OK;

    oe_buf_put_cstr(b, "{\"i\":");
    oe_buf_put_str(b, json_value);
    oe_buf_put_cstr(b, "}");
    T_TRUE(oe_buf_ok(b));
    text = oe_buf_str(b);

    action = oe_json_parse(a, text.p, text.n, &st);
    T_EQ_INT(st, OE_OK);

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    if (oe__validate_action(a, action, EVERY_KIND, &d, &out) == OE_OK) {
        return render(a, oe_json_get(out, OE_STR("i")));
    }
    T_EQ_INT(d.count, 1);
    return d.items[0].type;
}

/* A run of `n` nines, as a JSON string. */
static oe_str nines(oe_arena *a, size_t n)
{
    oe_buf *b = oe_buf_new(a);
    size_t  i;

    oe_buf_put_char(b, '"');
    for (i = 0; i < n; i++) {
        oe_buf_put_char(b, '9');
    }
    oe_buf_put_char(b, '"');
    return oe_buf_str(b);
}

/* THE BIG-INTEGER BANDS. validate.c's comment used to describe one divergence
 * and there are three bands, only one of which diverges — and it diverges by
 * STATUS, not by slug, which is the part the old wording hid. Probed against
 * pydantic 2.13.4, the version the reference ran. */
static void a_literal_past_int64_has_two_different_refusals(void)
{
    oe_arena *a = arena_new();

    /* Band 1, inside int64: identical, and the value survives. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("\"9223372036854775807\"")),
               "9223372036854775807");

    /* Band 2, past int64 and under CPython's digit cap: THE DIVERGENCE. The
     * reference answers 200 carrying an arbitrary-precision integer; an int64
     * cannot hold it, so we answer 422 `int_parsing`. Asserted so the gap is a
     * fact of the suite rather than a sentence in a comment. */
    T_SLICE_IS(int_field_verdict(a, nines(a, 25)), "int_parsing");

    /* Band 3, over 4300 digits: the reference does not fail to VALIDATE the
     * number, it fails to PARSE it, and reports so. Same slug, same message,
     * same bytes. */
    T_SLICE_IS(int_field_verdict(a, nines(a, 5000)), "int_parsing_size");
    T_SLICE_IS(oe__verr_msg(OE_VERR_INT_PARSING_SIZE),
               "Unable to parse input string as an integer, exceeded maximum "
               "size");

    /* And the boundary itself, from both sides. */
    T_SLICE_IS(int_field_verdict(a, nines(a, 4300)), "int_parsing");
    T_SLICE_IS(int_field_verdict(a, nines(a, 4301)), "int_parsing_size");

    oe_arena_free(a);
}

/* THE CONVERSION C DOES NOT DEFINE, AND ONE REQUEST THAT REACHES IT.
 *
 * A JSON number too large for int64_t arrives as OE_REAL — that is what an
 * arbitrary-precision integer degrades to here — and `1e400` arrives as OE_REAL
 * holding +inf. Both then met `d != (double)(int64_t) d` in coerce_int and
 * coerce_bool, and C99 6.3.1.4 makes that conversion UNDEFINED rather than
 * lossy when the integral part is out of range. On a build with
 * -fsanitize=float-cast-overflow it aborted; `{"action":{"amount":1e400}}` is
 * one unauthenticated POST.
 *
 * The answers below are what the peer always saw — the refusal was already
 * right, it just travelled through undefined behaviour to get there — so this
 * case is about the values, not about a change of verdict. It exists because
 * the boundary is exactly where a `<=` against (double) INT64_MAX would be
 * wrong: that constant rounds UP to 2^63 as a double.
 *
 * Found by tests/fuzz/fuzz_http.c; corpus/http/regress-step-amount-inf.raw. */
static void a_real_outside_int64_is_refused_and_never_converted(void)
{
    oe_arena *a = arena_new();

    /* Integral and in range: coerced, and the value survives. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("2.0")), "2");
    T_SLICE_IS(int_field_verdict(a, OE_STR("-0.0")), "0");

    /* Integral and out of range, from both ends and by every spelling. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("1e400")), "int_from_float");
    T_SLICE_IS(int_field_verdict(a, OE_STR("-1e400")), "int_from_float");
    T_SLICE_IS(int_field_verdict(a, OE_STR("1e19")), "int_from_float");
    T_SLICE_IS(int_field_verdict(a, OE_STR("9223372036854775808")),
               "int_from_float");

    /* THE ROUNDING HAPPENS FIRST, AND IT IS VISIBLE HERE. -2^63 - 1 is outside
     * int64_t as an exact integer, and it is not what arrives: a literal too
     * large for int64_t is kept as a REAL, and the nearest double to
     * -9223372036854775809 is exactly -2^63 — which IS a legal int64_t. So this
     * is accepted, and the value it is accepted AS is one greater than the one
     * written. That is a property of the degradation, not of this check, and it
     * is pinned so nobody later "fixes" the range test to chase it. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("-9223372036854775809")),
               "-9223372036854775808");

    /* THE BOUNDARY. -2^63 is exactly representable and is a legal int64_t;
     * +2^63 is exactly representable and is not. A range test written against
     * (double) INT64_MAX would accept the second, because INT64_MAX has no
     * double and rounds up to precisely that value. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("-9223372036854775808.0")),
               "-9223372036854775808");
    T_SLICE_IS(int_field_verdict(a, OE_STR("9223372036854775808.0")),
               "int_from_float");

    /* And a fraction is still a fraction, which is the refusal this slug was
     * named for. */
    T_SLICE_IS(int_field_verdict(a, OE_STR("2.5")), "int_from_float");

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_http_request_body_is_the_only_place_url_is_stripped);
    T_RUN(a_websocket_envelope_error_carries_url_anyway);

    T_RUN(a_string_that_is_not_a_number_is_int_parsing);
    T_RUN(the_same_rejection_over_the_websocket);
    T_RUN(a_string_of_digits_is_an_integer);
    T_RUN(the_validated_object_shares_no_node_with_the_request);
    T_RUN(the_lax_table_reproduced);

    T_RUN(an_undeclared_key_echoes_its_own_value);
    T_RUN(http_style_action_wrapping_is_an_extra_key_on_the_websocket);
    T_RUN(a_field_with_a_default_is_never_missing);
    T_RUN(errors_arrive_in_field_order_then_input_order);
    T_RUN(a_required_field_echoes_the_object_that_lacked_it);
    T_RUN(the_base_action_field_is_injected_not_declared);
    T_RUN(a_duplicate_undeclared_key_is_reported_once);
    T_RUN(the_report_is_bounded_and_says_so);

    T_RUN(greater_than_equal_carries_an_integer_bound);
    T_RUN(greater_than_carries_a_real_bound_but_an_integer_message);
    T_RUN(a_body_that_was_never_parsed_is_echoed_as_text);
    T_RUN(a_body_that_would_not_parse_reports_a_character_offset);
    T_RUN(string_too_long_names_the_only_bound_it_can_have);

    T_RUN(a_bad_default_is_caught_before_the_server_binds);
    T_RUN(a_default_is_coerced_like_anything_else);

    T_RUN(misuse_is_reported_and_never_crashes);
    T_RUN(a_literal_past_int64_has_two_different_refusals);
    T_RUN(a_real_outside_int64_is_refused_and_never_converted);
    T_RUN(every_slug_has_a_name_and_a_message);

    return T_SUMMARY("t_validate");
}
