/* =============================================================================
 * decode.c — four questions, asked in an order the peer can see.
 *
 * WHAT THIS IS      One frame or one request body in, one decision out. Part 1
 *                   is the dispatch order and is the only part of this file
 *                   worth reading twice; parts 2 and 3 are the two transports
 *                   executing it.
 * WHAT THIS IS NOT  A validator of anything an environment declared. Every
 *                   refusal below is one the PROTOCOL owns — a missing `data`,
 *                   an undeclared envelope key, a seed below zero — and none of
 *                   them consults oe_field.
 * READ THIS AFTER   src/proto/decode.h. Then read PART 1's four numbered steps
 *                   against corpus cases 55, 56, 62 and 64, which is the set
 *                   that pins the order rather than the outcomes.
 * KEY FACT          Step 3 runs before step 4, and a frame that is both unknown
 *                   and malformed comes back as UNKNOWN_TYPE. That is not a
 *                   preference; it is where the reference's `try` block begins.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.2, 3.3, 3.10;
 *                   corpus cases 12-25 and 48-67.
 * ========================================================================== */

#include "proto/decode.h"

#include "openenv/openenv.h"
#include "proto/errors.h"
#include "proto/pyrepr.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "proto/validate.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/utf8.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The keys this file reads out of a request body, named once, so that
 * `grep -n OE_RK_ src/proto/decode.c` is the complete list of what the protocol
 * itself declares on an HTTP request. Everything else in a body belongs to the
 * environment or to nobody. */
/* clang-format off */
#define OE_RK_ACTION     "action"
#define OE_RK_SEED       "seed"
#define OE_RK_EPISODE_ID "episode_id"
#define OE_RK_TIMEOUT_S  "timeout_s"
#define OE_RK_REQUEST_ID "request_id"
/* clang-format on */

/* The bound `episode_id` and `request_id` share. It is a constant rather than a
 * literal at each of the three sites that need it because it appears in a `ctx`
 * object AND inside a sentence ("String should have at most 255 characters", in
 * validate.c's message table), and one fact spelled twice can disagree. */
#define OE_ID_MAX_CHARS 255

/* =============================================================================
 * PART 1 — THE FOUR STEPS, IN ORDER, BECAUSE THE ORDER IS ON THE WIRE
 *
 * A WebSocket frame meets four questions, and it meets them one at a time:
 *
 *   1. IS IT JSON?           Bytes to a tree. Failure is INVALID_JSON and the
 *                            message is CPython's own diagnostic, position
 *                            suffix and all (corpus 54).
 *
 *   2. IS IT AN OBJECT?      Failure here is FATAL — SESSION_ERROR, then the
 *                            socket closes (corpus 64). It is the only fatal
 *                            answer a well-formed document can get, and the
 *                            reason is structural rather than deliberate: the
 *                            reference reads `message_dict.get("type", "")`
 *                            one line ABOVE the try block that catches
 *                            everything else, so a payload with no `.get`
 *                            escapes to the connection handler.
 *
 *   3. WHICH TYPE IS IT?     `type` is read with a default of "" and compared
 *                            against five exact strings. Anything else is
 *                            UNKNOWN_TYPE, and the peer's own spelling comes
 *                            back inside the message — "" included, which is
 *                            why `{}` answers "Unknown message type: "
 *                            (corpus 55, 56).
 *
 *   4. IS THE ENVELOPE LEGAL FOR THAT TYPE?  Only now. `data` is required on
 *                            step and mcp, optional on reset, and FORBIDDEN on
 *                            state and close; any other key is forbidden on all
 *                            five (corpus 57, 60, 61, 62).
 *
 * THE CONSEQUENCE, AND IT IS TESTED: `{"type":"bogus","extra":1}` is
 * UNKNOWN_TYPE and not VALIDATION_ERROR, because step 3 answers before step 4
 * is asked — even though the frame is also unquestionably invalid. Swap the two
 * and every captured unknown-type case still passes while that one flips, which
 * is the shape of bug this ordering comment exists to prevent.
 *
 * A fifth question is missing from the list and belongs above this file: a text
 * frame must be valid UTF-8, and src/wire/ws.c has already closed the
 * connection with 1007 if it was not. What arrives here is bytes that were
 * legal to deliver.
 * ========================================================================== */

/* [WIRE] The five wire spellings. Declared in proto/types.h; defined here
 * because this is the file that turns a `type` into a decision.
 * OE_MSG_UNKNOWN has no spelling of its own — its spelling is whatever the peer
 * sent, which is why oe_msg keeps the raw slice. */
const char *oe_msg_kind_name(oe_msg_kind kind)
{
    switch (kind) {
    case OE_MSG_UNKNOWN: return "";
    case OE_MSG_RESET:   return "reset";
    case OE_MSG_STEP:    return "step";
    case OE_MSG_STATE:   return "state";
    case OE_MSG_CLOSE:   return "close";
    case OE_MSG_MCP:     return "mcp";
    }
    return ""; /* not reachable through the enum */
}

/* [WIRE] The reverse. An EXACT byte comparison: the reference compares Python
 * strings and folds nothing, so "Reset" and "STEP" are unknown types and come
 * back quoted in the error message rather than being helpfully understood.
 *
 * CONF-13: these five names are every client message WS /ws accepts. The
 * extras pass further down is the other half of the same MUST — an envelope key
 * that is not `type` or a declared `data` is VALIDATION_ERROR, never ignored. */
oe_msg_kind oe_msg_kind_of(oe_str type)
{
    if (oe_str_eq(type, OE_STR("reset"))) {
        return OE_MSG_RESET;
    }
    if (oe_str_eq(type, OE_STR("step"))) {
        return OE_MSG_STEP;
    }
    if (oe_str_eq(type, OE_STR("state"))) {
        return OE_MSG_STATE;
    }
    if (oe_str_eq(type, OE_STR("close"))) {
        return OE_MSG_CLOSE;
    }
    if (oe_str_eq(type, OE_STR("mcp"))) {
        return OE_MSG_MCP;
    }
    return OE_MSG_UNKNOWN;
}

/* Which of the five declare a `data` member at all. The two that do not are the
 * two that answer with something other than an observation, and it is not a
 * coincidence: `state` and `close` carry no arguments, so their models declare
 * no field to carry them, so `data` is not an empty object there — it is an
 * undeclared key, and extra="forbid" refuses it by the same rule that refuses
 * `"id"`. That is why corpus case 60 says `extra_forbidden` and not
 * `dict_type`, and why case 61 does NOT close the session: a rejected close is
 * a rejected message, not a close. */
static bool declares_data(oe_msg_kind kind)
{
    switch (kind) {
    case OE_MSG_RESET:
    case OE_MSG_STEP:
    case OE_MSG_MCP:
        return true;
    case OE_MSG_STATE:
    case OE_MSG_CLOSE:
    case OE_MSG_UNKNOWN:
        return false;
    }
    return false; /* not reachable through the enum */
}

/* =============================================================================
 * PART 2 — ONE WEBSOCKET FRAME
 * ========================================================================== */

/* Fill in the error half of the result and say so. Every refusal in this file
 * goes through here, which is what makes `err.errors` impossible to forget:
 * VALIDATION_ERROR is the one code that reads it, and it is always set. */
static bool refuse(oe_ws_decoded *out, oe_wserr code, oe_str detail)
{
    out->err.code   = code;
    out->err.detail = detail;
    out->err.errors = &out->errors;
    return false;
}

/* The sentence CPython produces when a payload has no `.get`, one per JSON kind
 * that is not an object.
 *
 * Reproducing a Python AttributeError is not fidelity for its own sake: corpus
 * case 64 has these bytes in it, so a byte-exact replay needs them, and GAP-10
 * in errors.c records that a client branches on `code` and no other
 * implementation would be entitled to depend on the prose. The mapping from a
 * JSON kind to a Python type name is the whole of what CPython's `json` module
 * does on the way in — `null` becomes None, an integer becomes int, a real
 * becomes float — so the table is short and total. */
static oe_str not_an_object_message(const oe_json *v)
{
    switch (oe_json_kind_of(v)) {
    case OE_NULL: return OE_STR("'NoneType' object has no attribute 'get'");
    case OE_BOOL: return OE_STR("'bool' object has no attribute 'get'");
    case OE_INT:  return OE_STR("'int' object has no attribute 'get'");
    case OE_REAL: return OE_STR("'float' object has no attribute 'get'");
    case OE_STR:  return OE_STR("'str' object has no attribute 'get'");
    case OE_ARR:  return OE_STR("'list' object has no attribute 'get'");
    case OE_OBJ:  break; /* not reachable: an object is the legal case */
    }
    return OE_STR("'object' object has no attribute 'get'");
}

/* Step 4a: the declared `data` member, per type. `input` is the whole envelope
 * for a missing key and the offending value for a wrong one — the same two
 * scopes validate.c uses for the same two slugs, and both are pinned: corpus 57
 * echoes `{"type":"step"}` and corpus 60 echoes `{}`. */
static void check_data(oe_msg_kind kind, const oe_json *doc, const oe_json *data,
                       bool has_data, oe_diag *d)
{
    oe_diag_item *item;

    switch (kind) {
    case OE_MSG_RESET:
        /* OPTIONAL IS NOT NULLABLE, and the difference is a whole episode.
         *
         * The field is `data: Dict[str, Any] = Field(default_factory=dict)`
         * (reference/OpenEnv/src/openenv/core/env_server/types.py:281) — a
         * non-optional dict that merely has a default. So an ABSENT `data` is
         * an empty object and runs the environment, while an EXPLICIT null is a
         * `dict_type` error at loc ["data"] and changes nothing. Probed against
         * pydantic 2.13.4:
         *
         *     {"type":"reset"}              OK,  data = {}
         *     {"type":"reset","data":{}}    OK
         *     {"type":"reset","data":null}  dict_type, input null
         *     {"type":"reset","data":5}     dict_type, input 5
         *
         * Accepting the null arm would be worse than a byte divergence: it
         * would START AN EPISODE — fresh state, step_count back to zero — where
         * the reference refuses and touches nothing. So the three arms of this
         * switch differ only in whether ABSENCE is legal, which is the actual
         * protocol fact; the shape test below is the same one `step` uses.
         *
         * WART-08: a reset over the WebSocket is not validated at all.
         * claim:       one protocol, one set of rules for its arguments.
         * reference:   the WebSocket handler forwards message.data as reset()
         *              kwargs; only FastAPI's ResetRequest declares `seed` with
         *              ge=0, and no ResetRequest exists on this path.
         * observed:    corpus 52 sends {"type":"reset","data":{"seed":-1}} and
         *              gets a 200-equivalent observation frame; corpus 53 sends
         *              {"seed":"abc"} and gets the same. The identical values
         *              over POST /reset are corpus 17's 422.
         * honoured-by: this arm, which checks the SHAPE of `data` and nothing
         *              inside it, beside oe__decode_reset_http, which checks
         *              both. */
        if (has_data && !oe_json_is_obj(data)) {
            item = oe__verr_add(d, OE_VERR_DICT_TYPE);
            oe__diag_loc_key(item, OE_STR(OE_K_DATA));
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = data;
            }
        }
        break;

    case OE_MSG_STEP:
    case OE_MSG_MCP:
        /* Required, and required is the model's word, not ours: the field has
         * no default, so pydantic derives it — exactly as oe_field does. */
        if (!has_data) {
            item = oe__verr_add(d, OE_VERR_MISSING);
            oe__diag_loc_key(item, OE_STR(OE_K_DATA));
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = doc;
            }
        } else if (!oe_json_is_obj(data)) {
            item = oe__verr_add(d, OE_VERR_DICT_TYPE);
            oe__diag_loc_key(item, OE_STR(OE_K_DATA));
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = data;
            }
        }
        break;

    case OE_MSG_STATE:
    case OE_MSG_CLOSE:
        break; /* `data` is undeclared here; the extras pass below refuses it */

    case OE_MSG_UNKNOWN:
        break; /* not reachable: step 3 returned before step 4 was asked */
    }
}

/* Step 4b: extra="forbid" on the envelope, in the order the peer sent its keys.
 * `type` is declared on every one of the five; `data` on three of them. */
static void check_envelope_extras(oe_msg_kind kind, const oe_json *doc,
                                  oe_diag *d)
{
    size_t n = oe_json_len(doc);
    size_t i;

    for (i = 0; i < n; i++) {
        oe_str        key;
        oe_diag_item *item;

        /* SAFETY: the dedup test below is a backwards scan of this same object,
         * so the loop is O(n^2) in the number of keys the peer sent — 128,000
         * of them measured at eighteen seconds of single-threaded CPU, from one
         * unauthenticated 1.8 MB frame, on a program that runs one process by
         * design (see OE_MAX_SESSIONS in wire/limits.h) — so that is the whole
         * server wedged. Once the report has overflowed no later key can change
         * a byte of the answer, so stopping here is byte-identical and bounds
         * the total work at 33 scans. */
        if (d->overflowed) {
            break;
        }
        if (!oe_json_key_at(doc, i, &key)) {
            continue;
        }
        if (oe_str_eq(key, OE_STR(OE_K_TYPE))) {
            continue;
        }
        if (declares_data(kind) && oe_str_eq(key, OE_STR(OE_K_DATA))) {
            continue;
        }
        /* A duplicate key is legal JSON and the reference reads the document
         * into a dict, so only the last occurrence survives to be complained
         * about. oe_json_get already implements "the last one wins". */
        if (oe_json_get(doc, key) != oe_json_at(doc, i)) {
            continue;
        }
        item = oe__verr_add(d, OE_VERR_EXTRA_FORBIDDEN);
        oe__diag_loc_key(item, key);
        if (item != NULL) {
            /* SAFETY: `loc` is the peer's own key and `input` is the peer's own
             * value. Neither is formatted into anything — both reach the wire
             * only as JSON nodes handed to the writer, which escapes them. */
            item->input.kind = OE_INPUT_JSON;
            item->input.json = oe_json_at(doc, i);
        }
    }
}

bool oe__decode_ws(oe_arena *a, oe_str frame, oe_ws_decoded *out)
{
    const oe_json *data;
    const oe_json *type_node;
    oe_json       *doc = NULL;
    oe_str         type;
    oe_err         st;
    oe_wserr       code;

    if (out == NULL) {
        return false; /* nowhere to put an answer; the caller has a bug */
    }
    memset(out, 0, sizeof *out);
    oe__diag_init(&out->errors, OE_ERRS_PYDANTIC);
    oe_json_diag_init(&out->json);
    out->err.errors = &out->errors;
    if (a == NULL) {
        /* An empty detail takes the code's fallback message from the table in
         * errors.c rather than spelling the same prose a second time here. */
        return refuse(out, OE_WSERR_SESSION_ERROR, oe_str_empty());
    }

    /* --- STEP 1: is it JSON? ------------------------------------------------
     * The diagnostic is kept in the caller's struct because it IS the message:
     * "Invalid JSON: Expecting property name enclosed in double quotes: line 1
     * column 2 (char 1)" is what corpus case 54 contains, and every byte after
     * the colon came from our own reproduction of CPython's decoder. */
    st = oe_json_parse_diag(a, frame.p, frame.n, &doc, &out->json);
    if (st != OE_OK) {
        code = oe__wserr_of(st);
        if (code == OE_WSERR_NONE) {
            /* The one arm the table answers with "there is no frame to send" is
             * OE_EUTF8, because RFC 6455 answers that with close 1007 and
             * src/wire/ws.c has already done so. Reaching it here means the
             * frame came from somewhere other than a WebSocket — a fuzz target,
             * a test — and the honest thing to tell a peer is what is true of
             * the document. */
            code = OE_WSERR_INVALID_JSON;
        }
        return refuse(out, code, oe_json_diag_text(&out->json));
    }

    /* --- STEP 2: is it an object? -------------------------------------------
     * The fatal one, and the only place in this file that ends a session. See
     * PART 1 for why the reference gets here at all, and GAP-10 in errors.c for
     * why we reproduce its message rather than inventing a better one. */
    if (!oe_json_is_obj(doc)) {
        return refuse(out, OE_WSERR_SESSION_ERROR, not_an_object_message(doc));
    }

    /* --- STEP 3: which type is it? ------------------------------------------
     * `type` is read with a default of "", so an ABSENT key names nothing and
     * `{}` answers "Unknown message type: " with a trailing space (corpus 56).
     *
     * A PRESENT key that is not a string is the interesting arm, and it is one
     * `if`: the reference's message is the f-string
     * `f"Unknown message type: {msg_type}"` (http_server.py:1639), and an
     * f-string calls `str()`. `str` of a string is that string BARE — which is
     * why corpus case 55 says `bogus` and not `'bogus'` — while every other
     * kind has no `__str__` of its own and falls back to `__repr__`. Probed:
     *
     *     {"type":123}      Unknown message type: 123
     *     {"type":null}     Unknown message type: None
     *     {"type":true}     Unknown message type: True
     *     {"type":[1]}      Unknown message type: [1]
     *     {"type":{"a":1}}  Unknown message type: {'a': 1}
     *
     * oe__pyrepr_str is that whole rule, including the string arm, so this line
     * does not need to know it. `type_repr` is a member of the caller's struct
     * and not a local because the bytes have to outlive this function. */
    type              = oe_str_empty();
    type_node         = oe_json_get(doc, OE_STR(OE_K_TYPE));
    (void) oe_json_str(type_node, &type);
    out->msg.raw_type = type;
    out->msg.kind     = oe_msg_kind_of(type);
    if (out->msg.kind == OE_MSG_UNKNOWN) {
        return refuse(out, OE_WSERR_UNKNOWN_TYPE,
                      (type_node != NULL)
                          ? oe__pyrepr_str(&out->type_repr, type_node, a)
                          : oe_str_empty());
    }

    /* --- STEP 4: is the envelope legal for that type? ----------------------- */
    /* WART-16: the action is BARE on this transport.
     * claim:       one action, one spelling.
     * reference:   the WebSocket handler passes message.data straight to
     *              deserialize_action, while http_server.py reads
     *              request.action out of a StepRequest first.
     * observed:    WS   {"type":"step","data":{"amount":1}}
     *              HTTP {"action":{"amount":1}}
     *              and corpus 63 sends the HTTP shape over the WebSocket:
     *              `data` becomes an action with an undeclared key `action`,
     *              answered with extra_forbidden at loc ["action"].
     * honoured-by: this line, which hands `data` on unwrapped, and the line
     *              marked WART-16 in oe__decode_step_http, which unwraps. */
    data              = oe_json_get(doc, OE_STR(OE_K_DATA));
    out->msg.has_data = (data != NULL);
    out->msg.data     = data;

    check_data(out->msg.kind, doc, data, out->msg.has_data, &out->errors);
    check_envelope_extras(out->msg.kind, doc, &out->errors);

    if (out->errors.count > 0 || out->errors.overflowed) {
        /* The message is the constant "Invalid message"; everything a client
         * could act on is in `errors`. */
        return refuse(out, OE_WSERR_VALIDATION_ERROR, oe_str_empty());
    }
    return true;
}

/* =============================================================================
 * PART 3 — ONE HTTP REQUEST BODY
 *
 * Two request models, five declared fields between them, and one rule that
 * decides whether the bytes in the body count as a body at all.
 *
 * Everything below reports into a report whose origin is OE_ERRS_HTTP_ENVELOPE,
 * and this is the only file that constructs one. Two consequences, both
 * executed in errors.c and neither visible here: every `loc` comes back with
 * "body" in front of it, and no item carries a `url`. An item added by
 * validate.c for the SAME REQUEST — the action's own fields — travels in a
 * different report with the other origin and does carry one. Corpus cases 20
 * and 21 are one endpoint answering with both shapes.
 * ========================================================================== */

/* WART-18: the Content-Type header decides whether a body was sent.
 * claim:       a JSON API reads the bytes it was given.
 * reference:   FastAPI parses the body as JSON only when the media type's main
 *              type is `application` and its subtype is `json` or ends in
 *              `+json`; otherwise the raw bytes are handed to the model, which
 *              is not a mapping, and pydantic says so.
 * observed:    corpus 12 `application/json` -> 200; corpus 15
 *              `application/x-www-form-urlencoded` and corpus 16 with the header
 *              absent -> 422 {"type":"model_attributes_type","loc":["body"],
 *              "input":"{}"} — and note `input` is the two-character TEXT.
 *              `application/json; charset=utf-8` and `application/vnd.api+json`
 *              are both 200 [probed].
 * honoured-by: this function and the three-line rule at the top of read_body. */
static bool content_type_is_json(oe_str ct)
{
    oe_str type;
    oe_str subtype;
    oe_str params;
    size_t slash;

    /* The parameters are not part of the media type: `; charset=utf-8` changes
     * nothing about which parser runs. */
    (void) oe_str_split(ct, ';', &type, &params);
    type = oe_str_trim_ows(type);
    if (!oe_str_chr(type, '/', &slash)) {
        return false; /* absent, or not a media type at all */
    }
    subtype = oe_str_of(type.p + slash + 1, type.n - slash - 1);
    type    = oe_str_of(type.p, slash);

    if (!oe_str_ieq(type, OE_STR("application"))) {
        return false;
    }
    if (oe_str_ieq(subtype, OE_STR("json"))) {
        return true;
    }
    return subtype.n > 5
        && oe_str_ieq(oe_str_of(subtype.p + subtype.n - 5, 5), OE_STR("+json"));
}

/* Characters, not bytes. `max_length` on a pydantic str counts code points, so
 * a 300-byte name of 150 characters is inside the bound and a validator that
 * measures bytes rejects a message a conforming server accepts.
 *
 * Counting lead bytes is exact here and only here: every oe_str in a tree this
 * program parsed is guaranteed well-formed UTF-8 (src/wire/json.h), so the
 * count of bytes that are not continuation bytes is the count of characters. */
static size_t count_chars(oe_str s)
{
    size_t chars = 0;
    size_t i;

    for (i = 0; i < s.n; i++) {
        if (((unsigned char) s.p[i] & 0xC0u) != 0x80u) {
            chars++;
        }
    }
    return chars;
}

/* The body, as far as "is there an object here". Four answers and four
 * different items, in the order a request meets them. */
static oe_err read_body(oe_arena *a, oe_str body, oe_str content_type,
                        bool body_required, oe_http_decoded *out)
{
    oe_diag_item *item;
    oe_json      *doc = NULL;
    oe_err        st;

    if (body.n == 0) {
        if (body_required) {
            /* POST /step declares its model as a plain parameter, so an absent
             * body is a missing field with no name: `{"type":"missing",
             * "loc":["body"],"msg":"Field required","input":null}`. The empty
             * `loc` here IS ["body"] on the wire — the prefix is written by
             * errors.c from the report's origin, never stored. */
            item = oe__verr_add(&out->errors, OE_VERR_MISSING);
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = NULL; /* renders as null */
            }
            return OE_EVALID;
        }
        /* POST /reset declares Body(default_factory=ResetRequest), so no body
         * at all constructs an empty one and succeeds (corpus case 14). */
        out->body = oe__json_new(a, OE_OBJ);
        return (out->body != NULL) ? OE_OK : OE_ENOMEM;
    }

    if (!content_type_is_json(content_type)) {
        /* WART-18 again: the model was handed the raw bytes, so `input` is the
         * body TEXT and not a parsed value. Corpus 15 echoes `"{}"` — a
         * two-character string, and the clearest possible evidence that nothing
         * parsed it. */
        item = oe__verr_add(&out->errors, OE_VERR_MODEL_ATTRIBUTES_TYPE);
        if (item != NULL) {
            /* SAFETY: the peer's bytes, reflected. They reach the wire only as
             * a JSON string node handed to the writer, which escapes them and
             * refuses to emit them if they are not UTF-8 — in which case the
             * caller's one error check turns the 422 into the 400 of
             * H_BAD_BODY (src/proto/errors.c, the OE_EUTF8 row), because on
             * this path OE_EUTF8 means exactly what it says: the REQUEST BODY
             * was not UTF-8. Observed: `POST /step` with `content-type:
             * text/plain` and a body of `\xff\xfe\xff` answers
             * `400 {"detail":"There was an error parsing the body"}`. This is
             * the one place that mapping is right; server-composed strings take
             * the other route, through oe__srv_our_fault in
             * src/server/handlers.h, and land on WART-19's 500.
             *
             * POLICY, and the largest reflection in the program by four orders
             * of magnitude: the reference echoes the WHOLE body and we cap it
             * at OE_REFLECT_ECHO_MAX. The cap is on the INPUT rather than on
             * the output because escaping is an amplifier — a body of 0x01
             * bytes becomes six characters per byte, so a 900 KB request
             * measured a 5.4 MB response, in the message arena, on a route that
             * needs no authentication and not even a valid Content-Type. Every
             * captured case is far below it: corpus 15 echoes two characters.
             * A different implementer might echo it whole and be exactly as
             * faithful and exactly as amplifiable. */
            item->input.kind = OE_INPUT_STR;
            item->input.str  = (body.n > OE_REFLECT_ECHO_MAX)
                                   ? oe_str_of(body.p,
                                               oe_utf8_truncate(
                                                   body.p, OE_REFLECT_ECHO_MAX))
                                   : body;
        }
        return OE_EVALID;
    }

    st = oe_json_parse_diag(a, body.p, body.n, &doc, &out->json);
    if (st == OE_ENOMEM) {
        return OE_ENOMEM;
    }
    if (st != OE_OK) {
        /* Corpus case 23, whose three surprises are all in one item: `loc` is
         * ["body", 1] — a key path and an ARRAY INDEX in one list, which is why
         * oe_loc has two kinds — the index is the character offset CPython
         * reports, `input` is the empty dict regardless of what the bytes were,
         * and `ctx.error` is the diagnostic WITHOUT its position suffix. The
         * same diagnostic goes out over the WebSocket WITH the suffix. */
        item = oe__verr_add(&out->errors, OE_VERR_JSON_INVALID);
        oe__diag_loc_idx(item, (int64_t) out->json.cpos);
        if (item != NULL) {
            item->input.kind = OE_INPUT_EMPTY_OBJ;
            item->ctx.kind   = OE_CTX_STR;
            item->ctx.key    = OE_STR("error");
            item->ctx.s      = oe_json_diag_msg(&out->json);
        }
        return OE_EVALID;
    }

    if (!oe_json_is_obj(doc)) {
        /* A document that parsed but is not a mapping: `5`, `[]`, `"x"`. The
         * same slug as the wrong-Content-Type case above and, again, `input` is
         * the value that was actually validated — which this time is the parsed
         * node rather than the text. */
        item = oe__verr_add(&out->errors, OE_VERR_MODEL_ATTRIBUTES_TYPE);
        if (item != NULL) {
            item->input.kind = OE_INPUT_JSON;
            item->input.json = doc;
        }
        return OE_EVALID;
    }

    out->body = doc;
    return OE_OK;
}

oe_err oe__decode_body(oe_arena *a, oe_str body, oe_str content_type,
                       bool body_required, oe_http_decoded *out)
{
    if (a == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    memset(out, 0, sizeof *out);
    oe__diag_init(&out->errors, OE_ERRS_HTTP_ENVELOPE);
    oe_json_diag_init(&out->json);
    return read_body(a, body, content_type, body_required, out);
}

/* One declared envelope field, coerced by pydantic's lax rules — the same
 * conversion an environment's own fields get, from the same function, because
 * `{"seed":"7"}` is a valid seed for the same reason `{"amount":"42"}` is a
 * valid amount (validate.c PART 3).
 *
 * Returns the coerced value, or NULL when the field was absent, was null, or
 * was refused. All three mean "there is nothing more to check", which is what
 * makes the bound tests below one `if` each: every one of these fields is
 * Optional with a default of None, so absent and null are the same fact. */
static oe_json *envelope_field(oe_arena *a, const oe_json *body, oe_str name,
                               oe_fkind kind, oe_diag *d)
{
    const oe_json *raw = oe_json_get(body, name);
    oe_json       *made = NULL;
    oe_verr_slug   slug = OE_VERR_MISSING;
    oe_diag_item  *item;

    if (raw == NULL || oe_json_is_null(raw)) {
        return NULL;
    }
    if (!oe__validate_coerce(a, kind, raw, &made, &slug)) {
        item = oe__verr_add(d, slug);
        oe__diag_loc_key(item, name);
        if (item != NULL) {
            item->input.kind = OE_INPUT_JSON;
            item->input.json = raw;
        }
        return NULL;
    }
    return made;
}

/* A bound failure names the field, echoes the value THE PEER SENT — not the
 * coerced one, because pydantic reports the input it was given — and carries a
 * one-member `ctx` holding the bound. The int/real distinction in that ctx is
 * on the wire: corpus 17 has `{"ge":0}` and corpus 24 has `{"gt":0.0}`. */
static void bound_failed(oe_diag *d, oe_verr_slug slug, const oe_json *body,
                         oe_str name, oe_ctx_kind ctx_kind, oe_str ctx_key,
                         int64_t ctx_i, double ctx_d)
{
    oe_diag_item *item = oe__verr_add(d, slug);

    oe__diag_loc_key(item, name);
    if (item == NULL) {
        return;
    }
    item->input.kind = OE_INPUT_JSON;
    item->input.json = oe_json_get(body, name);
    item->ctx.kind   = ctx_kind;
    item->ctx.key    = ctx_key;
    item->ctx.i      = ctx_i;
    item->ctx.d      = ctx_d;
}

/* `episode_id` and `request_id` are the same declaration twice: an optional
 * string of at most 255 characters, on two different models. */
static void check_id_field(oe_arena *a, const oe_json *body, oe_str name,
                           oe_diag *d)
{
    oe_json *v = envelope_field(a, body, name, OE_F_STR, d);
    oe_str   text;

    if (v == NULL || !oe_json_str(v, &text)) {
        return;
    }
    if (count_chars(text) > OE_ID_MAX_CHARS) {
        bound_failed(d, OE_VERR_STRING_TOO_LONG, body, name, OE_CTX_INT,
                     OE_STR("max_length"), (int64_t) OE_ID_MAX_CHARS, 0.0);
    }
}

/* POLICY: what the environment is handed as `params`.
 *
 * The reference calls `request.model_dump(exclude_unset=True)` and filters the
 * result against `inspect.signature(env.reset)`, so an environment there sees
 * the VALIDATED values of exactly the keyword arguments it declared. C has no
 * signature to inspect and oe_env.reset takes one object, so this program hands
 * the body through whole and unrewritten: an environment that reads `seed` out
 * of `{"seed":"7"}` sees the string, where the reference's would see 7.
 *
 * The wire is unaffected — `params` never leaves the process — and a different
 * implementer might rebuild the object with the coerced values in place, at the
 * cost of a second copier. What is NOT optional is the validation above it:
 * `seed:-1` is a 422 either way, and that IS on the wire. */
oe_err oe__decode_reset_http(oe_arena *a, oe_str body, oe_str content_type,
                             oe_http_decoded *out)
{
    oe_json *seed;
    oe_err   st;

    st = oe__decode_body(a, body, content_type, false, out);
    if (st != OE_OK) {
        return st;
    }

    /* In declaration order, which is the order the items come back in. */
    seed = envelope_field(a, out->body, OE_STR(OE_RK_SEED), OE_F_INT,
                          &out->errors);
    if (seed != NULL && oe_json_int(seed, 0) < 0) {
        bound_failed(&out->errors, OE_VERR_GREATER_THAN_EQUAL, out->body,
                     OE_STR(OE_RK_SEED), OE_CTX_INT, OE_STR("ge"), 0, 0.0);
    }
    check_id_field(a, out->body, OE_STR(OE_RK_EPISODE_ID), &out->errors);

    if (out->errors.count > 0 || out->errors.overflowed) {
        return OE_EVALID;
    }
    /* Every key the peer sent survives: ResetRequest is extra="allow", so an
     * unknown key here is forwarded rather than refused. Compare the WebSocket
     * envelope, which is extra="forbid" — the same server, two policies, and
     * the reason corpus case 19 succeeds while corpus case 62 does not. */
    return oe_arena_ok(a) ? OE_OK : OE_ENOMEM;
}

oe_err oe__decode_step_http(oe_arena *a, oe_str body, oe_str content_type,
                            oe_http_decoded *out)
{
    const oe_json *action;
    oe_diag_item  *item;
    oe_json       *timeout;
    oe_err         st;

    st = oe__decode_body(a, body, content_type, true, out);
    if (st != OE_OK) {
        return st;
    }

    /* WART-16: the action is WRAPPED on this transport. See the twin marker in
     * oe__decode_ws, where the same object arrives bare. This one line is the
     * whole of the difference, and corpus case 63 is what happens when a client
     * sends this shape to the other transport. */
    action = oe_json_get(out->body, OE_STR(OE_RK_ACTION));
    if (action == NULL) {
        /* Corpus case 21, and the single most instructive item in the corpus:
         * loc ["body","action"] and NO url, because THIS report came from
         * FastAPI's request-body validator and the one below — for a field
         * INSIDE the action — did not. types.h section 6. */
        item = oe__verr_add(&out->errors, OE_VERR_MISSING);
        oe__diag_loc_key(item, OE_STR(OE_RK_ACTION));
        if (item != NULL) {
            item->input.kind = OE_INPUT_JSON;
            item->input.json = out->body;
        }
    } else if (!oe_json_is_obj(action)) {
        /* The field is typed Dict on this model, so a non-object is refused
         * here, by the envelope, and never reaches the environment's own field
         * table. That is why oe__validate_action treats a non-object action as
         * a caller bug rather than as something a peer can cause. */
        item = oe__verr_add(&out->errors, OE_VERR_DICT_TYPE);
        oe__diag_loc_key(item, OE_STR(OE_RK_ACTION));
        if (item != NULL) {
            item->input.kind = OE_INPUT_JSON;
            item->input.json = action;
        }
    } else {
        out->action = action;
    }

    /* GAP-06: timeout_s is validated and then has no effect.
     * unspecified: nothing says what a server does when a step exceeds it,
     *              because no server has ever measured one — the field is read
     *              into the model, filtered into step()'s kwargs if the
     *              signature happens to declare it, and never consulted.
     * we chose:    reproduce both halves. `timeout_s:0` is a 422 (corpus 24)
     *              and a valid one changes nothing.
     * a different implementer might: enforce it, and be the only OpenEnv server
     *              that does — which would make a client's timeout behaviour
     *              depend on which server it reached. */
    timeout = envelope_field(a, out->body, OE_STR(OE_RK_TIMEOUT_S), OE_F_REAL,
                             &out->errors);
    if (timeout != NULL && oe_json_real(timeout, 0.0) <= 0.0) {
        bound_failed(&out->errors, OE_VERR_GREATER_THAN, out->body,
                     OE_STR(OE_RK_TIMEOUT_S), OE_CTX_REAL, OE_STR("gt"), 0,
                     0.0);
    }

    /* GAP-07: request_id is accepted and never echoed.
     * unspecified: the field exists on the request model and appears in no
     *              response, no log line and no error item.
     * we chose:    validate its length, forward nothing, echo nothing.
     * a different implementer might: return it in the response, which would be
     *              a correlation id — a thing OpenEnv does not have, and one no
     *              client would read. */
    check_id_field(a, out->body, OE_STR(OE_RK_REQUEST_ID), &out->errors);

    if (out->errors.count > 0 || out->errors.overflowed) {
        return OE_EVALID;
    }
    return oe_arena_ok(a) ? OE_OK : OE_ENOMEM;
}

/* =============================================================================
 * PART 4 — ONE MORE QUESTION, ASKED OF THE ACTION
 *
 * Both step doors ask it, after they have unwrapped the action their own way
 * (WART-16) and before validate.c asks whether the environment declared it.
 * decode.h section 3 is the contract; this is the gate and the two shapes.
 * ========================================================================== */

/* The two VALUES `type` can take to make an action an MCP-style action. They
 * are read and never written — the answer to one of these is an observation,
 * and its keys are the tool vocabulary's (OE_TK_ in src/proto/tool.h) rather
 * than these. The key itself is OE_K_TYPE, the same four letters the /ws frame
 * envelope uses one level up, which is the collision GAP-22 costs. */
/* clang-format off */
#define OE_AK_LIST_TOOLS "list_tools"
#define OE_AK_CALL_TOOL  "call_tool"
/* clang-format on */

/* GAP-22(b): the fixed field set each tool shape declares, and nothing else.
 * The reference's ListToolsAction and CallToolAction are pydantic classes with
 * `extra="forbid"`, so their only legal keys are their own plus the base
 * Action's injected `metadata` — {metadata,type} for a list, and
 * {metadata,type,tool_name,arguments} for a call (mcp_types.py:225-253 over
 * types.py:50-65). Re-verified live on 8902: `metadata` is accepted on both and
 * any other key is a 422. `type` is the discriminator that got us here; the rest
 * are these. */
static bool tool_action_declares(oe_tool_action_kind kind, oe_str key)
{
    if (oe_str_eq(key, OE_STR(OE_K_TYPE))
        || oe_str_eq(key, OE_STR(OE_K_METADATA))) {
        return true;
    }
    return kind == OE_TOOL_ACTION_CALL
           && (oe_str_eq(key, OE_STR(OE_TK_TOOL_NAME))
               || oe_str_eq(key, OE_STR(OE_TK_ARGUMENTS)));
}

/* Every key on `action` its shape does not declare, added to `d` as an
 * `extra_forbidden` item in object order — the tool-action twin of
 * check_envelope_extras above, and it shares that function's two subtleties: it
 * stops once the report has overflowed (no later key can change a byte of the
 * answer), and a duplicate key is judged only at its surviving occurrence,
 * because the reference reads the object into a dict and the last one wins. */
static void check_tool_action_extras(oe_tool_action_kind kind,
                                     const oe_json *action, oe_diag *d)
{
    size_t n = oe_json_len(action);
    size_t i;

    for (i = 0; i < n; i++) {
        oe_str        key;
        oe_diag_item *item;

        if (d->overflowed) {
            break;
        }
        if (!oe_json_key_at(action, i, &key)) {
            continue;
        }
        if (tool_action_declares(kind, key)) {
            continue;
        }
        if (oe_json_get(action, key) != oe_json_at(action, i)) {
            continue;
        }
        item = oe__verr_add(d, OE_VERR_EXTRA_FORBIDDEN);
        oe__diag_loc_key(item, key);
        if (item != NULL) {
            /* SAFETY: the peer's own key and value, reaching the wire only as
             * JSON nodes handed to the writer, exactly as check_envelope_extras
             * reflects the envelope's own extras one level up. */
            item->input.kind = OE_INPUT_JSON;
            item->input.json = oe_json_at(action, i);
        }
    }
}

oe_tool_action_kind oe__decode_tool_action(const oe_env *env,
                                           const oe_json *action, oe_diag *d,
                                           oe_tool_action *out)
{
    oe_tool_action scratch;
    oe_str         type = oe_str_empty();

    if (out == NULL) {
        out = &scratch; /* still answers; a caller may want only the verdict */
    }
    out->kind      = OE_TOOL_ACTION_NONE;
    out->tool_name = oe_str_empty();
    out->arguments = NULL;

    /* GAP-22: one declaration gates both doors.
     * unspecified: nothing states what makes an environment tool-capable. The
     *              reference uses TWO tests that are not the same test and can
     *              disagree — `POST /mcp` asks whether the environment has an
     *              `mcp_client` or an `mcp_server` attribute
     *              (http_server.py:897, :945), while the step door asks whether
     *              `action_cls` is the base `Action` or one of the two MCP
     *              action classes (serialization.py:29-38) and then relies on
     *              the environment's own `step` to recognise what it is handed.
     *              I ran an environment that satisfies the first and not the
     *              second, on 127.0.0.1:8908: `POST /mcp` `tools/list` returned
     *              two tools, and `POST /step {"action":{"type":"list_tools"}}`
     *              on the same process returned its ordinary observation with no
     *              `tools` key in it. Two doors, one environment, two answers to
     *              "do you have tools".
     * we chose:    `env->tools != NULL`, for both doors, and nothing else. One
     *              declaration, so the two doors cannot disagree, and the C API
     *              has one thing to teach instead of two.
     * a different implementer might: gate the step door on the action shape
     *              alone and let any environment answer `list_tools`. Cost of
     *              OUR choice, and it has two halves:
     *
     *              (a) An environment that declares a tool table AND its own
     *              `type`-keyed action loses two values of `type` on the step
     *              door — `PROTOCOL.md` says `type` is not globally reserved,
     *              so that is a real, if narrow, collision, and it is why the
     *              gate is the table rather than the two strings.
     *
     *              (b) THE STEP DOOR ACCEPTS TOOL ACTIONS THAT A GENERATED
     *              `GET /schema` DOES NOT DESCRIBE. This sniff runs BEFORE
     *              validate.c, so for any environment with `tools != NULL` the
     *              two tool shapes bypass the published action model entirely —
     *              extra keys and all. The SAME BINARY answers
     *              `{"type":"list_tools"}` for envs/counter.c, which has no tool
     *              table, with `422 extra_forbidden on 'type'`: the document is
     *              contradicted only for tool-bearing environments, the
     *              surprising direction, since those are the ones whose schema a
     *              consumer most needs.
     *
     *              WHAT THE REFERENCE PUBLISHES, AND WHY WE NOW PUBLISH IT TOO.
     *              8902's `GET /schema` is 3061 bytes and its action model is the
     *              framework's `CallToolAction`, carrying `type`, `tool_name`
     *              and `arguments` — a `const`/`anyOf`/`$defs` shape no field
     *              table generates. Corpus case 88 CAPTURED it, so closing the
     *              gap did not mean inventing protocol (which is what an earlier
     *              version of this comment claimed): the bytes were in the corpus
     *              the whole time. envs/echo_tools.c hands the captured
     *              `CallToolAction`/`CallToolObservation` over through the
     *              `action_schema_json` escape hatch (item 7), so its document
     *              now reproduces 8902's byte for byte and REPLAYS in
     *              tests/t_replay.c. Live, from build/rel/bin/echo_tools:
     *                GET /schema -> 3061 bytes, action.title "CallToolAction",
     *                  properties type/tool_name/arguments (corpus case 88)
     *                POST /step {"action":{"type":"list_tools"}}
     *                  -> 200, the full tool table
     *                POST /step {"action":{"type":"list_tools","extra":1}}
     *                  -> 422 {"detail":[{"type":"extra_forbidden","loc":
     *                     ["extra"],"msg":"Extra inputs are not permitted",
     *                     "input":1,"url":"https://errors.pydantic.dev/2.13/v/
     *                     extra_forbidden"}]}  (corpus case 89, byte for byte)
     *              Item 8(a) closed the extra-key half: the sniff now validates
     *              the shape against a FIXED FIELD SET — {metadata,type} for a
     *              list, {metadata,type,tool_name,arguments} for a call — and a
     *              key the shape does not declare is `extra_forbidden` exactly as
     *              the `extra="forbid"` model would refuse it — see
     *              check_tool_action_extras below, and decode.h section 3. Case
     *              89 REPLAYS. So the residual
     *              cost is narrower still: what the step door STILL accepts is a
     *              `call_tool` with a MISSING `tool_name`, which the published
     *              model marks required — item 8 scoped the sniff to the field
     *              set, not to required fields. And the document is escaped only
     *              by QUOTING — a tool environment that leans on the generator
     *              (its own action fields, or none) still publishes one that does
     *              not name the tool actions.
     *
     *              THE EVIDENCE THAT THE TITLE ALONE DECIDES THIS. verifiers'
     *              shipped OpenEnv taskset (v1/tasksets/openenv/taskset.py:96-100)
     *              reads ONE field to decide whether an environment has tools —
     *              `action_schema["title"] in {"Action","CallToolAction",
     *              "ListToolsAction"}` — and only then does it
     *              `step({"type":"list_tools"})` to discover them. Our old
     *              generated title was `EchoAction`, in no such set, so against us
     *              that branch never fired: a real trainer saw a tool environment
     *              as a toolless one, and our own examples/oe_agent — schema-
     *              driven, reading the same title — sent `{}` at echo_tools for
     *              the same reason. `CallToolAction` is in the set, so discovery
     *              fires now, exactly as against the reference. The interop oracle
     *              in tools/interop.sh asserts that outcome on our live server;
     *              docs/NOT-THE-PROTOCOL.md divergence 8 is the write-up. */
    if (env == NULL || env->tools == NULL || !oe_json_is_obj(action)) {
        return out->kind;
    }

    /* The discriminator, read exactly as the reference reads it:
     * `action_data.get("type")` compared against two literal strings. Anything
     * else — a missing key, a number, "List_Tools" — is an ordinary action, and
     * the environment's own field table then has its say. */
    (void) oe_json_str(oe_json_get(action, OE_STR(OE_K_TYPE)), &type);

    if (oe_str_eq(type, OE_STR(OE_AK_LIST_TOOLS))) {
        out->kind = OE_TOOL_ACTION_LIST;
    } else if (oe_str_eq(type, OE_STR(OE_AK_CALL_TOOL))) {
        out->kind = OE_TOOL_ACTION_CALL;
        /* The name and arguments are taken as the peer sent them, and neither is
         * checked for CONTENT here — decode.h section 3 says why. An absent or
         * non-string name arrives as the empty slice and is answered
         * `tool_not_found`; an absent `arguments` is a NULL that every
         * author-facing getter already tolerates, which is what
         * `params.get("arguments", {})` means one door over. The AGENT door DOES
         * refuse a non-mapping or undeclared `arguments` (GAP-21,
         * src/server/mcp.c); this step door does not. */
        (void) oe_json_str(oe_json_get(action, OE_STR(OE_TK_TOOL_NAME)),
                           &out->tool_name);
        out->arguments = oe_json_get(action, OE_STR(OE_TK_ARGUMENTS));
    } else {
        return out->kind; /* not a tool action: the field table has its say */
    }

    /* GAP-22(b): now that the shape is known, its FIELD SET. A key the shape does
     * not declare is `extra_forbidden`, exactly as the reference's model raises,
     * and `d` is where that item lands — the caller renders it as the 422 (HTTP)
     * or VALIDATION_ERROR frame (WS) it owes. A NULL `d` means the caller wanted
     * only the shape, so the check is skipped and INVALID never arises. */
    if (d != NULL) {
        check_tool_action_extras(out->kind, action, d);
        if (d->count > 0 || d->overflowed) {
            out->kind = OE_TOOL_ACTION_INVALID;
        }
    }
    return out->kind;
}
