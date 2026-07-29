/* =============================================================================
 * client_codec.h — the same protocol, read from the other end.
 *
 * WHAT THIS IS      The client direction of WS /ws, as pure functions: write
 *                   one of the five client message types, read one of the four
 *                   server response types, and derive the WebSocket URL from a
 *                   base URL. Everything a client owes a server that is not a
 *                   system call is in this file and src/proto/client_codec.c.
 * WHAT THIS IS NOT  A client. Nothing here opens a socket, waits, retries,
 *                   masks a frame or knows that a connection can end.
 *                   src/client/client.c is the program that does those things
 *                   and it is a CALLER of this file, exactly as
 *                   src/server/session.c is a caller of encode.c and decode.c.
 * READ THIS AFTER   src/proto/types.h sections 3 and 4 — the five types and the
 *                   four responses — and then src/proto/decode.h, which is this
 *                   file's mirror image: it reads what this one writes.
 * KEY FACT          THE PURITY CLAIM COVERS BOTH HALVES OF THE PROTOCOL, and
 *                   that is why this file is in src/proto/ rather than beside
 *                   the socket that uses it. `make check` rule 14 forbids a
 *                   syscall here, so every byte a C client sends and every rule
 *                   it applies to what comes back can be tested with no port
 *                   open — which is what tests/t_client.c does before it dials
 *                   anything.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 8.B, the twenty
 *                   numbered client MUSTs; corpus cases 55-78 for the frames in
 *                   both directions; `env_client.py` and `utils.py` in the
 *                   reference for the two behaviours pinned below.
 *
 * THE ONE THING TO CARRY AWAY: A CLIENT IS NOT A SERVER RUN BACKWARDS.
 *
 * Three of its rules have no counterpart on the other side, and each of them is
 * a place a plausible implementation is wrong:
 *
 *   `reward` and `done` are read from the TOP LEVEL of `data`, never from
 *   inside `observation` (MUST 8.B.12). They are MOVED there, not copied: the
 *   reference excludes both keys from the nested dump, so a client that looks
 *   inside the observation finds NOTHING THERE and reports its own lookup
 *   default — an episode that never terminates, from a default argument. Two
 *   shipped upstream environments get this wrong.
 *
 *   `reward` arrives as null, true, false, an integer OR a float (MUST 8.B.13).
 *   A double-only field silently turns `true` into a number that was never
 *   sent, and this transport does not coerce — that is the HTTP encoder's
 *   behaviour and it is the other transport.
 *
 *   Unknown keys inside `observation` are NORMAL (MUST 8.B.15). Environments
 *   add their own fields freely; that is what an observation IS.
 * ========================================================================== */
#ifndef OE_PROTO_CLIENT_CODEC_H
#define OE_PROTO_CLIENT_CODEC_H

#include "openenv/openenv.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/str.h"

#include <stdbool.h>

/* =============================================================================
 * 1. CLIENT -> SERVER: one function for all five message types
 *
 * One function and not five, because the difference between them is a table
 * with three columns and a table is the honest shape for it:
 *
 *     kind    `data`      what the server does with a violation
 *     ------  ----------  --------------------------------------------------
 *     reset   OPTIONAL    forwarded to reset() unvalidated (WART-08)
 *     step    REQUIRED    absent -> VALIDATION_ERROR, loc ["data"]
 *     state   FORBIDDEN   present -> VALIDATION_ERROR, extra_forbidden
 *     close   FORBIDDEN   present -> VALIDATION_ERROR, and it does NOT close
 *     mcp     REQUIRED    the value is a JSON-RPC request object
 *
 * The envelope carries NOTHING ELSE (MUST 8.B.10): no id, no seq, no protocol
 * version, no correlation id. All five server-side models are extra="forbid",
 * so a helpful extra key is a validation error rather than something ignored,
 * and there is nothing to correlate anyway — the transport is strictly
 * lock-step and one request has exactly one response.
 * ========================================================================== */

/* [WIRE] Append one complete client frame's JSON to `out`, compact.
 *
 *   OE_OK      `out` holds one text frame's payload
 *   OE_EUSAGE  the kind/data combination is not one the table above allows, or
 *              `data` is not an object. Nothing is appended: a client that
 *              cannot spell a message must not spend a round trip finding out.
 *   OE_ENOMEM  the arena behind `out` refused
 *
 * `data` of NULL means "no data key", which is legal only for reset, state and
 * close. It is a different fact from an empty object: `{"type":"state"}` is
 * correct and `{"type":"state","data":{}}` is a validation error. */
oe_err oe__client_encode(oe_buf *out, oe_msg_kind kind, const oe_json *data);

/* =============================================================================
 * 2. SERVER -> CLIENT: one decoded response frame
 *
 * `oe_result` in <openenv/openenv.h> is the public half of this — the four
 * envelope keys plus the error code — and this struct is that plus the two
 * things a client sometimes needs and an environment never does: which of the
 * four response types arrived, and the raw `data` object under it.
 *
 * NOTHING IN IT IS OWNED. Every pointer is into the parse tree, which is in the
 * arena the caller passed, so all of it dies at that arena's next reset. That
 * is the memory rule from <openenv/openenv.h>, stated for one struct.
 * ========================================================================== */
typedef struct {                /* [SDK] */
    /* [WIRE] which of the four response types this frame was. */
    oe_res_kind kind;

    /* [WIRE] the whole `data` value: the four-key envelope for an observation,
     * the full state dump for a state, the JSON-RPC response for an mcp, the
     * message/code object for an error. Never NULL after OE_OK. */
    const oe_json *data;

    /* [WIRE] the envelope, read the way MUST 8.B.12-15 say to read it. Filled
     * for OE_RES_OBSERVATION and OE_RES_ERROR; zeroed for the other two. */
    oe_result result;
} oe_res_msg;

/* [WIRE] Decode one text frame from WS /ws.
 *
 *   OE_OK      *out is a response frame
 *   OE_EJSON   the bytes are not a JSON document
 *   OE_EVALID  they are, and they are not a server frame: not an object, no
 *              `type`, a `type` that is not one of the four, or a `data` that
 *              is missing or not an object
 *   OE_ENOMEM  the arena refused
 *   OE_EUSAGE  a NULL argument
 *
 * A client is LENIENT below the envelope and STRICT at it. An unknown key
 * inside `observation` is normal and an absent `reward` is a null one, because
 * environments differ and servers gain fields; but a frame whose `type` this
 * program has never heard of is a frame it must not guess about, since the
 * lock-step contract means the next thing on the socket is the answer to the
 * NEXT request. */
oe_err oe__client_decode(oe_arena *a, oe_str frame, oe_res_msg *out);

/* [WIRE] The four JSON shapes `reward` arrives in, as the tagged union that
 * keeps all four (MUST 8.B.13). A value that is absent or null is
 * OE_REWARD_NULL; anything that is not a number or a boolean is too, because
 * inventing a number for it would be worse than reporting nothing. */
oe_reward oe__reward_of(const oe_json *v);

/* [WIRE] The seven WSErrorCode strings, read rather than written.
 * OE_WSERR_NONE for anything else — including a code this program has never
 * heard of, which a client must survive: the set is closed today and the
 * message beside it is still prose a human can read. */
oe_wserr oe__wserr_of_name(oe_str name);

/* =============================================================================
 * 3. THE URL — five lines of the reference, reproduced exactly
 *
 * MUST 8.B.1, and it is `utils.py:48-55` plus one line of `env_client.py:359`:
 *
 *     ws_url = url.rstrip("/")
 *     if   ws_url.startswith("http://")  : ws_url = "ws://"  + ws_url[7:]
 *     elif ws_url.startswith("https://") : ws_url = "wss://" + ws_url[8:]
 *     elif not ws_url.startswith(("ws://", "wss://")):
 *                                          ws_url = "ws://"  + ws_url
 *     self._ws_url = f"{ws_url}/ws"
 *
 * Four facts a reader should take from those five lines, because each of them
 * is a thing a rewrite gets wrong:
 *
 *   - rstrip strips ALL trailing slashes, not one.
 *   - a base URL with a path keeps it. `http://h/env/` becomes `ws://h/env/ws`,
 *     which is how a server behind a path-prefixing proxy stays reachable.
 *   - a bare host with no scheme is legal input and becomes `ws://`.
 *   - NO QUERY PARAMETER IS EVER ADDED. There is no session id, no token and
 *     no protocol version to put in one; the URL is the whole request.
 * ========================================================================== */

/* [WIRE] base URL -> the WebSocket URL to dial, allocated in `a`.
 * OE_EUSAGE for an empty base URL or one the arena could not hold. */
oe_err oe__client_ws_url(oe_arena *a, oe_str base_url, oe_str *out);

#endif /* OE_PROTO_CLIENT_CODEC_H */
