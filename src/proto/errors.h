/* =============================================================================
 * errors.h — what a failure looks like to a peer, on each of the two transports.
 *
 * WHAT THIS IS      Two mapping tables and one carrier. The tables turn our
 *                   fourteen-value `oe_err` into the two vocabularies a peer
 *                   actually sees — an HTTP status with a body, and one of the
 *                   seven WSErrorCode strings — and the carrier, `oe_diag`,
 *                   holds the per-field detail that a validation failure owes
 *                   the peer. The exact message formats live here too, byte for
 *                   byte, and so does the ONE site in the program that decides
 *                   whether an error item carries a `url`.
 * WHAT THIS IS NOT  A logger, an exception, or a second error type. Nothing
 *                   here formats for a human, nothing here has a severity, and
 *                   `oe_err` is not wrapped or extended: it arrives as itself
 *                   and leaves as the peer's word for it. Nor is this the
 *                   validator — nothing here decides that a field is wrong;
 *                   src/proto/validate.c does that and fills in an `oe_diag`.
 * READ THIS AFTER   src/proto/types.h, whose section 5 is the seven codes and
 *                   whose section 6 is the `url` rule this file executes.
 * KEY FACT          `oe_diag` NEVER ALLOCATES. It is caller-owned, lives on the
 *                   stack, holds borrowed slices and fixed-size arrays, and has
 *                   no arena, no buffer and no pointer into anything it owns.
 *                   That is not frugality: OE_ENOMEM is one of the failures it
 *                   has to report, and a diagnostic that needs memory to say
 *                   "there is no memory" is a diagnostic that works on every
 *                   input except the one that matters.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.6 and 4;
 *                   docs/evidence/OBSERVED-WIRE.md, whose corrections appendix
 *                   is where the `url` rule was found to be the opposite of
 *                   what it looks like; corpus cases 15, 17, 20-24, 30 (HTTP)
 *                   and 54-64 (WebSocket) in tests/fixtures/reference-corpus.json.
 *
 * THE SHAPE OF THE WHOLE FILE, IN FIVE LINES.
 *
 *     oe_err  ---- table 1 ---->  { HTTP status, content-type, body }
 *     oe_err  ---- table 2 ---->  one of seven WSErrorCode strings
 *     oe_diag ---- one renderer -> the `errors` array on WS
 *                              \-> the `detail` array on HTTP  (same items!)
 *
 * The last line is the interesting one: an HTTP 422 body and a WebSocket
 * VALIDATION_ERROR frame carry THE SAME error items, produced by the same
 * validator and written by the same function. They differ in exactly two bytes
 * of behaviour — a `"body"` in front of every `loc`, and the presence of `url`
 * — and both of those are decided by one flag, at one place. See section 4.
 * ========================================================================== */
#ifndef OE_PROTO_ERRORS_H
#define OE_PROTO_ERRORS_H

#include "openenv/openenv.h"
#include "proto/types.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =============================================================================
 * 1. THE SEVEN CODES
 *
 * `oe_wserr` is declared in the installed header because a client branches on
 * it. These two functions are its bytes and its consequence, and they are
 * defined in errors.c beside the table that holds both — one row per code, so
 * "what does this code carry, and does the socket survive it" is answered in
 * one place rather than in three.
 *
 *   code                extra keys in `data`               socket after
 *   ------------------  ---------------------------------  ------------
 *   "INVALID_JSON"      -                                  stays open
 *   "UNKNOWN_TYPE"      -                                  stays open
 *   "VALIDATION_ERROR"  "errors": [ ...items... ]          stays open
 *   "EXECUTION_ERROR"   -                                  stays open
 *   "CAPACITY_REACHED"  "active_sessions", "max_sessions"  CLOSES
 *   "FACTORY_ERROR"     "factory_name"                     CLOSES
 *   "SESSION_ERROR"     -                                  CLOSES
 * ========================================================================== */

/* [WIRE] "VALIDATION_ERROR", "CAPACITY_REACHED", ... — the bytes themselves.
 * Never NULL, including for a value from outside the enum: a client that logs
 * an unrecognised code must not be crashed by its own logging. */
const char *oe_wserr_name(oe_wserr code);

/* [WIRE] True when the reference sends this frame and then closes. Three of the
 * seven. A client that retries on a terminal code is a client that spins. */
bool oe_wserr_terminal(oe_wserr code);

/* [WIRE] Our failure, in the peer's vocabulary. Fourteen internal values
 * collapse onto four codes and OE_WSERR_NONE, and the collapse is the point:
 * a peer cannot tell OE_EJSON from OE_EDEPTH, because "your document was not
 * acceptable JSON" is the whole of what it is owed.
 *
 * OE_WSERR_NONE means THERE IS NO FRAME TO SEND — either nothing went wrong, or
 * what went wrong is a framing violation that RFC 6455 answers with a close
 * code instead (src/wire/ws.c owns those) or a dead socket that could not carry
 * a frame anyway.
 *
 * Three of the seven codes are unreachable from here and that is correct:
 * UNKNOWN_TYPE, CAPACITY_REACHED and FACTORY_ERROR are not failures propagating
 * up from anywhere. They are decisions — a `type` the dispatcher did not
 * recognise, a session budget, a factory that returned nothing — and the code
 * that makes each decision names the code directly. */
oe_wserr oe__wserr_of(oe_err e);

/* =============================================================================
 * 2. THE HTTP TABLE
 *
 * The other half of the same idea: what a failure DURING HANDLING becomes on
 * the HTTP transport.
 *
 * "During handling" is the boundary, and it is worth stating because it is
 * where half the statuses are missing from this table. A request that is
 * malformed as HTTP never reaches an OpenEnv concept at all: `oe_http_parse`
 * answers 400, 413, 414, 431, 501 or 505 itself, because only the parser knows
 * which cap was hit or which byte was wrong. By the time a value reaches this
 * table the request is a well-formed HTTP request whose CONTENT this program
 * could not accept.
 *
 * WHERE THE BODIES COME FROM. Two of them are captured bytes (corpus cases 8
 * and 7): `{"detail":"Not Found"}` and `{"detail":"Method Not Allowed"}`, which
 * live in wire/http.h because Starlette answers those two before any
 * application code runs. Read together they pin a RULE — the body of a plain
 * HTTP error is `{"detail":"<the reason phrase>"}` — and the rows below apply
 * that rule to the statuses the corpus does not happen to contain. The one
 * exception is the 500, which is not JSON at all; see WART-19 in errors.c.
 * ========================================================================== */

/* [WIRE] One row. `body` is the WHOLE body, ready to send, and `composed` is
 * the one bit of nuance: two rows describe an answer whose body cannot be a
 * constant, because it is the validator's error array. For those, `body` is
 * empty and the caller must supply the bytes — see oe__diag_write_detail. */
typedef struct {                /* [WIRE] */
    int    status;       /* the status line. 0 means: send nothing at all. */
    oe_str content_type; /* empty emits no content-type header            */
    oe_str body;         /* empty when `composed` is true                 */
    bool   composed;     /* the caller owes the body                      */
} oe_http_error;

/* [WIRE] The row for a failure. Never NULL, for any input, including a value
 * from outside the enum — a server that cannot look up how to say "something
 * went wrong" has nothing left to say. */
const oe_http_error *oe__http_error(oe_err e);

/* =============================================================================
 * 3. oe_diag — the carrier
 *
 * A validation failure owes the peer a LIST of per-field complaints, and each
 * one is four to six keys of structured JSON:
 *
 *     {"type":"missing","loc":["body","action"],"msg":"Field required",
 *      "input":{}[,"ctx":{...}][,"url":"https://errors.pydantic.dev/2.13/v/missing"]}
 *
 * `oe_diag` is where those live between the validator that finds them and the
 * writer that emits them. Everything about it is chosen so that it can be
 * declared on the stack of the function that is already failing:
 *
 *   - fixed capacity (32 items, from OE_DIAG_MAX_ITEMS), never grown;
 *   - every string is an `oe_str`, borrowed from the message being validated
 *     or from a literal in this program — never copied, never owned;
 *   - the input value is a borrowed pointer into the parse tree;
 *   - nothing here is freed, so nothing here can be freed twice.
 *
 * `loc` IS A PATH, NOT A STRING, and that is not a refinement. The wire
 * requires `["body","action"]` and `["body",1]` — a key path and an ARRAY
 * INDEX in the same list — so a `char *` would have to render `["body",1]` as
 * text and then hope nobody quoted the 1. Two element kinds, three slots.
 * ========================================================================== */

typedef enum {                  /* [WIRE] */
    OE_LOC_KEY = 0, /* a member name: rendered as a JSON string */
    OE_LOC_IDX      /* an array index: rendered as a JSON number */
} oe_loc_kind;

/* [WIRE] One element of a `loc` path.
 *
 * `key` is an oe_str and not the `const char *` the design sketch used, for a
 * reason that is security rather than taste: an `extra_forbidden` item's `loc`
 * IS THE ATTACKER'S KEY, borrowed straight out of the frame being validated.
 * It is not NUL-terminated, it may contain a NUL, and there is nowhere in a
 * no-allocation struct to copy it to. It reaches a wire buffer only as a JSON
 * string node handed to the writer, which is the rule that makes reflecting it
 * safe at all. */
typedef struct {                /* [WIRE] */
    oe_loc_kind kind;
    oe_str      key; /* OE_LOC_KEY */
    int64_t     idx; /* OE_LOC_IDX */
} oe_loc;

/* [WIRE] The `ctx` object, which is present on some slugs and absent on most.
 * It has exactly one member in every item the reference has been observed to
 * produce — `{"ge":0}`, `{"gt":0.0}`, `{"error":"Expecting value"}` — and the
 * three value kinds below are the three that have been seen. The int/real
 * distinction is on the wire: `greater_than_equal` on an integer field emits
 * `{"ge":0}` and `greater_than` on a float field emits `{"gt":0.0}` (corpus
 * cases 17 and 24), so a ctx that carried only doubles would be wrong on one
 * of them. */
typedef enum {                  /* [WIRE] */
    OE_CTX_NONE = 0, /* the key is omitted entirely */
    OE_CTX_INT,
    OE_CTX_REAL,
    OE_CTX_STR
} oe_ctx_kind;

typedef struct {                /* [WIRE] */
    oe_ctx_kind kind;
    oe_str      key; /* "ge", "gt", "error", ... */
    int64_t     i;
    double      d;
    oe_str      s;
} oe_diag_ctx;

/* [WIRE] The `input` member: the value that was actually validated, echoed
 * back. Three kinds, because the reference echoes three different things:
 *
 *   OE_INPUT_JSON       a node from the parse tree — `-1`, `"x"`, `{"amount":1}`.
 *                       A NULL pointer renders as JSON `null`.
 *   OE_INPUT_STR        raw bytes rendered as a JSON string. This is the
 *                       `model_attributes_type` case, where the body was never
 *                       parsed and the input is the body TEXT: corpus case 15
 *                       echoes `"input":"{}"` — a two-character string, not an
 *                       object.
 *   OE_INPUT_EMPTY_OBJ  the literal `{}`. The `json_invalid` case (corpus case
 *                       23), where the reference reports the input as an empty
 *                       dict regardless of what the unparseable bytes were.
 *
 * The default of zero is OE_INPUT_JSON with a NULL node, which renders `null`
 * — a zeroed item is therefore inert rather than dangerous. */
typedef enum {                  /* [WIRE] */
    OE_INPUT_JSON = 0,
    OE_INPUT_STR,
    OE_INPUT_EMPTY_OBJ
} oe_input_kind;

typedef struct {                /* [WIRE] */
    oe_input_kind  kind;
    const oe_json *json; /* OE_INPUT_JSON; NULL renders as null */
    oe_str         str;  /* OE_INPUT_STR                        */
} oe_diag_input;

/* [WIRE] One error item. `type` is the pydantic slug and `msg` is its exact
 * message; both are literals from the slug table in validate.c, never
 * constructed. `loc` is written by oe__diag_loc_key / oe__diag_loc_idx. */
typedef struct {                /* [WIRE] */
    oe_str        type;
    oe_str        msg;
    oe_loc        loc[OE_DIAG_MAX_LOC];
    unsigned char loc_len;
    oe_diag_input input;
    oe_diag_ctx   ctx;
} oe_diag_item;

/* [SDK] The report. Declare one on the stack, initialise it with the origin,
 * add items, hand it to a writer. It is [SDK] rather than [WIRE] because the
 * struct is ours; every field IN it is [WIRE].
 *
 * `overflowed` exists because thirty-three simultaneous field errors is a
 * possible message and silently dropping the thirty-third is a server lying
 * about how wrong an input was. The flag lets the server log the truth while
 * the peer gets the thirty-two that fit. */
typedef struct {                /* [SDK] */
    oe_errs_origin origin;
    unsigned char  count;
    bool           overflowed;
    oe_diag_item   items[OE_DIAG_MAX_ITEMS];
} oe_diag;

/* [SDK] Zero the report and fix its origin. The origin is a constructor
 * argument and not a field you set later, because every item in one report
 * came through one code path and there is no such thing as a report with two
 * origins. */
void oe__diag_init(oe_diag *d, oe_errs_origin origin);

/* [SDK] Append one zeroed item and return it, or NULL when the report is full
 * (which also latches `overflowed`). The returned pointer is into `d` and dies
 * with it, like everything else here. */
oe_diag_item *oe__diag_add(oe_diag *d);

/* [SDK] Append one element to an item's `loc` path. A push past
 * OE_DIAG_MAX_LOC is dropped: the deepest path this protocol produces is two
 * elements, and a report cannot be allowed to fail on its own arithmetic. */
void oe__diag_loc_key(oe_diag_item *item, oe_str key);
void oe__diag_loc_idx(oe_diag_item *item, int64_t idx);

/* =============================================================================
 * 4. RENDERING THE ITEMS — and the `url` rule, which is not what it looks like
 *
 * These two write the same items into the two shapes that carry them:
 *
 *     WS    ..."code":"VALIDATION_ERROR","errors":[ <items> ]}
 *     HTTP  {"detail":[ <items> ]}
 *
 * and the difference between an HTTP request-body failure and everything else
 * is carried by `d->origin`, not inferred from the shape of anything. The full
 * argument is in types.h section 6 and the executable form is one `if` in
 * errors.c; the short version is that `loc:["data"]` is envelope-level and
 * CARRIES a url, so any rule phrased in terms of how envelope-ish a `loc`
 * looks produces the wrong bytes for corpus case 57.
 * ========================================================================== */

/* =============================================================================
 * 4a. REFLECTION — the peer's own bytes, back inside one of our sentences
 *
 * Four CALL SITES, six sentences. The sites: the `type` of an UNKNOWN_TYPE
 * frame, `put_reflected` in src/proto/jsonrpc.c, the Task API's `unknown
 * environment '<name>'`, and the trainer door's `Unknown tool: '<name>'`
 * (src/proto/tool.c, the newest of the four). `put_reflected` is one site and
 * three sentences — a JSON-RPC method name, a session id, and the AGENT door's
 * `Tool not found: <name>` — and the two tool-name sentences are the ones an
 * attacker reaches most cheaply, since a tool name is a string a peer picks
 * outright rather than a field it has to guess.
 * THE REFERENCE CAPS NONE OF THEM — every one is an f-string with the value
 * dropped straight in — so the cap below is ours, and it exists because
 * reflection is the one place an attacker writes into our output and a bound on
 * it is the difference between a mirror and an amplifier.
 *
 * The MARKER is the other half, and it is the half a cap alone gets wrong. A
 * bare sixty-four bytes is indistinguishable from a peer that really sent
 * sixty-four, so a client debugging its own typo would be shown a lie rather
 * than a truncation. pydantic, when IT truncates a reflected value, writes
 * `...` in the middle for exactly this reason (see src/proto/pyrepr.c). Ours
 * goes at the end, because unlike pydantic we have no reason to keep the tail.
 * ========================================================================== */

/* [POLICY] At most OE_REFLECT_MAX bytes of `s`, cut on a UTF-8 character
 * boundary — a message that ends mid-character is invalid UTF-8 and RFC 6455
 * section 8.1 obliges the peer to answer that by dropping the connection.
 *
 * `*cut` is set when the cap fired, and a caller that sees it MUST append
 * OE_REFLECT_MARK. The two are separate so that the marker can be a piece of
 * whatever composer the call site already has rather than needing a buffer of
 * its own; all four call sites are one `if` long. */
#define OE_REFLECT_MARK "..."
oe_str oe__reflect(oe_str s, bool *cut);

/* [WIRE] The bare array, `[{...},{...}]`. This is the value of `errors` in a
 * VALIDATION_ERROR frame; oe__error_write_data calls it for you. */
void oe__diag_write_items(oe_jw *w, const oe_diag *d);

/* [WIRE] The whole 422 body, `{"detail":[...]}`. This is the HTTP transport's
 * entire answer for the two `composed` rows of the table in section 2. */
void oe__diag_write_detail(oe_jw *w, const oe_diag *d);

/* =============================================================================
 * 5. THE ERROR FRAME
 *
 * `{"type":"error","data":{"message":...,"code":...[,extras]}}` — message
 * first, then code, then whatever that code carries.
 *
 * ONE STRUCT DESCRIBES ALL SEVEN, and the fields are the substitutions the
 * seven message formats take:
 *
 *   code               message                                   fields used
 *   -----------------  ----------------------------------------  ------------
 *   INVALID_JSON       "Invalid JSON: <detail>"                  detail
 *   UNKNOWN_TYPE       "Unknown message type: <detail>"          detail
 *   VALIDATION_ERROR   "Invalid message"                         errors
 *   EXECUTION_ERROR    <detail>                                  detail
 *   CAPACITY_REACHED   "Server at capacity: <a>/<m> sessions     active_sessions,
 *                       active. Cannot accept new connections."  max_sessions
 *   FACTORY_ERROR      "Environment factory '<detail>' failed    detail
 *                       to create instance."
 *   SESSION_ERROR      <detail>                                  detail
 *
 * `detail` is one field with one meaning — "the one thing this message has to
 * say" — and the format around it is the table's business, not the caller's.
 * A caller that had to know the prose would be a second place the prose lives.
 * ========================================================================== */
typedef struct {                /* [WIRE] */
    oe_wserr code;

    /* SAFETY: for UNKNOWN_TYPE this is the peer's own `type` value, rendered by
     * src/proto/pyrepr.c and echoed back. It reaches the output only as a JSON
     * string node handed to the writer, and errors.c puts it through
     * oe__reflect — cap plus marker — before it goes anywhere. Every other
     * code's detail is ours or the embedder's. */
    oe_str detail;

    /* VALIDATION_ERROR only, and required there: the items that become
     * `errors`. NULL emits an empty array rather than omitting the key,
     * because the reference's model declares the field. */
    const oe_diag *errors;

    /* CAPACITY_REACHED only. Both appear in the message AND as their own keys
     * in `data`, which is why they are ints here and not text: the message and
     * the extra keys are one fact, so they are one field. */
    int active_sessions;
    int max_sessions;
} oe_wserr_frame;

/* [WIRE] The `data` object alone: `{"message":...,"code":...[,extras]}`. */
void oe__error_write_data(oe_jw *w, const oe_wserr_frame *f);

/* [WIRE] The whole frame: `{"type":"error","data":{...}}`. This is one
 * complete text frame on WS /ws, and it is what oe_session_frame returns for
 * every failure that has a code. */
void oe__error_write_frame(oe_jw *w, const oe_wserr_frame *f);

#endif /* OE_PROTO_ERRORS_H */
