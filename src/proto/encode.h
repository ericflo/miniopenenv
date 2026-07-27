/* =============================================================================
 * encode.h — server to client, in bytes. TWO observation encoders, not one.
 *
 * WHAT THIS IS      Every byte an OpenEnv server sends in answer to a reset, a
 *                   step or a state request. Nine functions: two that open a
 *                   writer, two that encode one observation, two that encode
 *                   one state, and three that put the WebSocket frame envelope
 *                   around a payload.
 * WHAT THIS IS NOT  A serialiser you configure. There is no options struct, no
 *                   flag and no transport parameter: the transport is in the
 *                   function's NAME, because the alternative — one function
 *                   with three booleans — is two functions that have been
 *                   hidden inside one. Nothing here allocates, and nothing here
 *                   decides which of a pair to call; the caller knows which
 *                   socket the request arrived on and this file does not.
 * READ THIS AFTER   src/proto/types.h, whose section 1 is the four-key envelope
 *                   and whose section 2 is the divergence table these functions
 *                   execute. Then read src/proto/encode.c top to bottom without
 *                   skipping the comment in the middle — the comment IS the
 *                   design.
 * KEY FACT          One observation has two encodings and they are not
 *                   equivalent. A client that reads `reward` as a double breaks
 *                   on the WebSocket; a client that expects `metadata` to be
 *                   present breaks on the WebSocket; a client that expects
 *                   GET /state to describe the environment breaks on HTTP.
 *                   The divergence is a property of the protocol, not of this
 *                   implementation, and tests/t_encoders.c fails if a future
 *                   reader unifies the pairs.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.3 (the reward
 *                   coercion, [probed]), 3.5 (the base-State response model)
 *                   and 3.10 (the frame envelope); the corrections appendix of
 *                   docs/evidence/OBSERVED-WIRE.md; and corpus cases 3, 12, 18
 *                   and 48 in tests/fixtures/reference-corpus.json.
 *
 * HOW THESE COMPOSE.
 *   Every function below appends to an oe_jw the caller has opened, which is
 *   what lets one frame be built out of three calls with no intermediate
 *   buffer and no second pass:
 *
 *       oe_buf *out = oe_buf_new(msg_arena);
 *       oe_jw   w;
 *       oe__encode_begin_ws(&w, out);
 *       oe__encode_frame_open(&w, OE_RES_OBSERVATION);
 *       oe__encode_obs_ws(&w, obs);
 *       oe__encode_frame_close(&w);
 *       if (oe_jw_finish(&w) != OE_OK) { ... }     <- the ONLY error check
 *
 *   Every one of them returns void and every one is safe on an exhausted arena,
 *   a poisoned buffer, or a writer that has already failed. That is the memory
 *   rule from CONVENTIONS.md section 2: builders cannot fail from the caller's
 *   point of view, the first failure is latched, and nothing is ever half
 *   written. One oe_jw_finish is the whole error surface.
 * ========================================================================== */
#ifndef OE_PROTO_ENCODE_H
#define OE_PROTO_ENCODE_H

#include "openenv/openenv.h"
#include "proto/types.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"

/* =============================================================================
 * Opening a writer — and why even THIS comes in two
 *
 * The reference server serialises its HTTP bodies with CPython's `json` and its
 * WebSocket frames with pydantic's own encoder, which is a different library
 * with a different rule for spelling a float. Both are compact; they disagree
 * about where fixed notation gives way to scientific and about whether a
 * one-digit exponent is padded. A reward of 1e-5 goes out as `1e-05` over HTTP
 * and as `0.00001` over the WebSocket.
 *
 * So the style is not a formatting preference the caller may choose: it is part
 * of the transport's encoding, and picking it is this file's job rather than
 * the server's. src/wire/json_write.h has the full table of the three styles.
 * ========================================================================== */

/* [WIRE] Compact separators, CPython's float repr. POST /reset, POST /step,
 * GET /state, and every other JSON body this server writes over HTTP. */
void oe__encode_begin_http(oe_jw *w, oe_buf *out);

/* [WIRE] Compact separators, pydantic's float rule. Every frame on WS /ws.
 * (WS /mcp is the third style, OE_JSON_SPACED, and belongs to jsonrpc.c.) */
void oe__encode_begin_ws(oe_jw *w, oe_buf *out);

/* =============================================================================
 * The four-key envelope, twice
 *
 * Both write the same four keys in the same order —
 *
 *     {"observation":{...},"reward":<any>,"done":<bool>,"metadata":{...}}
 *
 * — and they disagree about two of the four. `obs` must not be NULL; the
 * server zeroes one and pre-creates its two objects before every environment
 * call, so an environment never produces one that isn't there.
 * ========================================================================== */

/* [WIRE] `reward` is coerced to a JSON float and `metadata` is ALWAYS present,
 * as `null` when it is empty. */
void oe__encode_obs_http(oe_jw *w, const oe_obs *obs);

/* [WIRE] `reward` reaches the peer exactly as the environment wrote it — null,
 * true, 3 and 1.5 are all legal — and `metadata` is OMITTED when empty. */
void oe__encode_obs_ws(oe_jw *w, const oe_obs *obs);

/* =============================================================================
 * The state payload, twice
 *
 * `state` is the object the environment's state callback filled in, or NULL for
 * an environment that has no state callback. Neither encoder requires it to
 * contain anything: the two base fields are the protocol's, not the
 * environment's, and both encoders emit them whether the environment wrote them
 * or not — `null` and `0` are what the base State declares.
 * ========================================================================== */

/* [WIRE] Exactly `episode_id` then `step_count`, and nothing else, whatever the
 * environment wrote. This is the answer to GET /state. */
void oe__encode_state_http(oe_jw *w, const oe_json *state);

/* [WIRE] The two base fields first, then every other member the environment
 * wrote, in the order it wrote them. This is the `data` of a `state` frame. */
void oe__encode_state_ws(oe_jw *w, const oe_json *state);

/* =============================================================================
 * The WebSocket frame envelope
 *
 * {"type":"<one of four>","data":<payload>} — `type` first, always. Strict
 * lock-step: one of these per client frame, no correlation id, no server-
 * initiated push. There is no HTTP counterpart, because over HTTP the payload
 * IS the body.
 * ========================================================================== */

/* [WIRE] Writes `{"type":"...","data":` and leaves the writer expecting exactly
 * one value: the payload. */
void oe__encode_frame_open(oe_jw *w, oe_res_kind kind);

/* [WIRE] Closes the object the frame opened. */
void oe__encode_frame_close(oe_jw *w);

/* [WIRE] The one-call form, for the two frame types whose payload is a tree
 * somebody else already built — an error's `data` from errors.c, a JSON-RPC
 * response from jsonrpc.c. `data` must not be NULL; a NULL latches OE_EUSAGE
 * and no bytes go out. */
void oe__encode_frame_json(oe_jw *w, oe_res_kind kind, const oe_json *data);

#endif /* OE_PROTO_ENCODE_H */
