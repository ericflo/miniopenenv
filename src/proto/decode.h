/* =============================================================================
 * decode.h — client to server, and the order the questions are asked in.
 *
 * WHAT THIS IS      The other direction. Three functions turn a peer's bytes
 *                   into something an environment can be called with: one for
 *                   the five client message types on WS /ws, and one each for
 *                   the two request models POST /reset and POST /step declare.
 *                   Between them they are every byte an OpenEnv server ever
 *                   reads and agrees to act on.
 * WHAT THIS IS NOT  The action validator. Nothing here consults an environment's
 *                   field table: this file answers "is this a well-formed
 *                   OpenEnv message, and where inside it is the action" and
 *                   stops, and src/proto/validate.c answers "is that action
 *                   acceptable to THIS environment". The split is the
 *                   reference's own — two models, validated one after the other
 *                   — and it is visible on the wire, because the two failures
 *                   carry different `loc` paths and differ about `url`.
 * READ THIS AFTER   src/proto/types.h sections 3 and 5, then src/proto/errors.h
 *                   for the shapes a refusal takes. src/proto/encode.h is the
 *                   mirror of this file and is worth reading beside it.
 * KEY FACT          THE ORDER IS OBSERVABLE. A frame is parsed, then required
 *                   to be an object, then dispatched on its `type`, and only
 *                   THEN validated as an envelope — so `{"type":"bogus","x":1}`
 *                   is UNKNOWN_TYPE and not VALIDATION_ERROR, even though it is
 *                   both. A decoder that validates first is wrong on the wire
 *                   for every malformed frame that is also unknown. The four
 *                   steps are numbered in src/proto/decode.c and each one names
 *                   the corpus case that pins it.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.2, 3.3 and 3.10;
 *                   corpus cases 12-25 (HTTP request bodies) and 48-67
 *                   (WebSocket frames) in tests/fixtures/reference-corpus.json.
 *
 * THE ONE THING TO CARRY AWAY: the same action is spelled two ways.
 *
 *     POST /step   {"action":{"amount":1},"timeout_s":2.5}   <- WRAPPED
 *     WS   /ws     {"type":"step","data":{"amount":1}}       <- BARE
 *
 * There is no wrapper on the WebSocket, and sending one is not ignored — it is
 * an extra key inside the action and comes back as `extra_forbidden` (corpus
 * case 63). WART-16 is at the line in each decoder that reads the action.
 * ========================================================================== */
#ifndef OE_PROTO_DECODE_H
#define OE_PROTO_DECODE_H

#include "openenv/openenv.h"
#include "proto/errors.h"
#include "proto/pyrepr.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* =============================================================================
 * 1. ONE WEBSOCKET FRAME
 *
 * `oe_ws_decoded` is everything one frame can turn into, and it is one struct
 * rather than four out-parameters because two of its members point INTO the
 * other two: an INVALID_JSON message borrows the parser's diagnostic text and a
 * VALIDATION_ERROR frame borrows the report. Handing those back separately
 * would be handing back a lifetime the caller has to reconstruct.
 *
 * Declare one on the stack, hand it in, and read whichever half the return
 * value points at:
 *
 *     oe_ws_decoded dec;
 *
 *     if (!oe__decode_ws(msg_arena, frame, &dec)) {
 *         oe__error_write_frame(&w, &dec.err);
 *         *should_close = oe_wserr_terminal(dec.err.code);
 *         return OE_OK;
 *     }
 *     switch (dec.msg.kind) { ... }
 *
 * NOTHING IN IT IS OWNED. The message's slices point into the frame, the data
 * object points into the tree the arena holds, and the two diagnostic members
 * are plain storage inside the struct. It dies when the caller's stack frame
 * does, and the frame bytes must outlive it — the buffer-stability invariant
 * from src/wire/json.h, which the connection layer keeps.
 *
 * AND IT MUST NOT BE COPIED. `err.errors` points at `errors`, one member of the
 * same struct, so a copy carries a pointer back into the original. Use it where
 * it was filled in — pass its address, never its value, and never return one.
 * That is the price of the members pointing at each other, and the alternative
 * is four out-parameters whose lifetimes the caller has to relate by hand.
 * ========================================================================== */
typedef struct {                /* [SDK] */
    /* The decoded message. Meaningful only when oe__decode_ws returned true. */
    oe_msg msg;

    /* The frame the peer is owed instead. Meaningful only when it returned
     * false, and complete when it did: code, message substitution and, for
     * VALIDATION_ERROR, a pointer to `errors` below. Hand it straight to
     * oe__error_write_frame; ask oe_wserr_terminal whether the socket lives. */
    oe_wserr_frame err;

    /* The items behind a VALIDATION_ERROR. `err.errors` points here. */
    oe_diag errors;

    /* The parser's complaint, whose text is `err.detail` for INVALID_JSON.
     * It is a member of this struct and not a local of the decoder because the
     * message on the wire is CPython's diagnostic, verbatim, position suffix
     * and all — so it has to outlive the function that produced it. */
    oe_json_diag json;

    /* The peer's `type`, spelled the way Python's `str()` spells it, and
     * `err.detail` for UNKNOWN_TYPE. Here for the same reason `json` is: the
     * reference interpolates the VALUE into its message, so `{"type":[1]}`
     * comes back naming `[1]`, and those bytes are composed rather than
     * borrowed. A string reflects bare and needs no composition, but it goes
     * through the same field so there is one lifetime and not two. */
    oe_pyrepr type_repr;
} oe_ws_decoded;

/* [WIRE] Decode one text frame from WS /ws.
 *
 * Returns true when *out holds a message to act on, and false when it holds the
 * error frame to send instead. There is no third answer and no oe_err: every
 * way this can fail is a way the PROTOCOL has a word for, and the four words it
 * can reach are the four codes a decoder is allowed to decide —
 *
 *     INVALID_JSON      the bytes were not a JSON document      recoverable
 *     SESSION_ERROR     they were, and it was not an object     TERMINAL
 *     UNKNOWN_TYPE      `type` was absent or not one of five    recoverable
 *     VALIDATION_ERROR  the envelope was wrong for that type    recoverable
 *
 * — which is why the return type is a bool and not an oe_err. An exhausted
 * arena also lands on SESSION_ERROR, by the same route every other exhausted
 * arena in this program does (oe__wserr_of in errors.c). */
bool oe__decode_ws(oe_arena *a, oe_str frame, oe_ws_decoded *out);

/* The two functions that turn a `type` string into one of the five kinds and
 * back — oe_msg_kind_of and oe_msg_kind_name — are declared in
 * src/proto/types.h beside the enum they name, and defined in decode.c because
 * this is the file that turns a `type` into a decision. */

/* =============================================================================
 * 2. ONE HTTP REQUEST BODY
 *
 * The other transport asks the same question in a different shape, and it gets
 * a different answer type — an `oe_err` — for a reason worth a sentence: the
 * HTTP failures already have a table. `oe__http_error` in errors.h maps
 * OE_EVALID to a composed 422 and OE_ENOMEM to the 500, so a decoder that
 * returns one of those has said everything the transport needs. The WebSocket
 * has no such table because three of its four refusals are DECISIONS rather
 * than failures propagating up from anywhere, and a decision names its own code.
 *
 *   OE_OK      *out is filled in; `body` is never NULL
 *   OE_EVALID  at least one item is in `out->errors`; answer 422 with
 *              oe__diag_write_detail
 *   OE_ENOMEM  the arena refused; answer 500
 *   OE_EUSAGE  a NULL argument. A bug in the caller.
 *
 * The report's origin is OE_ERRS_HTTP_ENVELOPE and this is the ONLY place in
 * the program that uses that value: every `loc` below comes back prefixed with
 * `"body"` and carries no `url`, which is FastAPI's request-body path and
 * nothing else. types.h section 6 is the argument; errors.c executes it.
 * ========================================================================== */
typedef struct {                /* [SDK] */
    /* The request body as an object. Never NULL after OE_OK — a POST /reset
     * with no body at all decodes to an empty object, because that is what
     * `Body(default_factory=ResetRequest)` constructs (corpus case 14). */
    const oe_json *body;

    /* POST /step only: the value of the `action` key, which is the object the
     * environment's field table then validates. NULL for /reset. */
    const oe_json *action;

    /* The items behind an OE_EVALID, ready for oe__diag_write_detail. */
    oe_diag errors;

    /* The parse diagnostic. Its message is the `ctx.error` of a `json_invalid`
     * item and its character offset is that item's `loc` index, so it has to
     * outlive the decode for the same reason the WebSocket one does. */
    oe_json_diag json;
} oe_http_decoded;

/* [WIRE] The body-reading rule ALONE, with no request model behind it: is there
 * a body at all, does its Content-Type make it one, is it JSON, and is that JSON
 * an object. Four questions, four items, in the order a request meets them —
 * `missing`, `model_attributes_type`, `json_invalid`, `model_attributes_type`.
 *
 * Both functions below run this first and then check the fields their own model
 * declares. It is exported because the Task API declares four more models with
 * four more field sets and the SAME rule in front of them, and a second copy of
 * WART-18 is a second place for it to be subtly different.
 *
 * `body_required` is the difference between a parameter declared with a default
 * factory and one declared bare: POST /reset passes false and an absent body
 * becomes an empty object, POST /step passes true and an absent body is a
 * `missing` item. */
oe_err oe__decode_body(oe_arena *a, oe_str body, oe_str content_type,
                       bool body_required, oe_http_decoded *out);

/* [WIRE] `POST /reset` — request model ResetRequest, `extra="allow"`.
 *
 *     {"seed": int|null,          optional, ge=0
 *      "episode_id": string|null, optional, maxLength 255
 *      ...any other keys}         forwarded, never rejected
 *
 * The body is optional ENTIRELY, and `content_type` decides whether the bytes
 * that are there count as one: see WART-18 at the top of decode.c. Note what
 * this validates that the WebSocket's `reset` does not — `seed:-1` is a 422
 * here and a 200 there (corpus cases 17 and 52). That is WART-08, and it is the
 * sharpest single illustration that the two transports are not one protocol
 * with two framings. */
oe_err oe__decode_reset_http(oe_arena *a, oe_str body, oe_str content_type,
                             oe_http_decoded *out);

/* [WIRE] `POST /step` — request model StepRequest, `extra="allow"`.
 *
 *     {"action": object,          REQUIRED, and the action is WRAPPED in it
 *      "timeout_s": number|null,  optional, gt=0 — validated, then ignored
 *      "request_id": string|null, optional, maxLength 255 — never echoed
 *      ...any other keys}         forwarded, never rejected
 *
 * `timeout_s` is the protocol's one field that is checked and then has no
 * effect whatsoever (GAP-06), and reproducing that faithfully means a client
 * sending `timeout_s: 0` gets a 422 from a server that would not have honoured
 * a valid one either. */
oe_err oe__decode_step_http(oe_arena *a, oe_str body, oe_str content_type,
                            oe_http_decoded *out);

#endif /* OE_PROTO_DECODE_H */
