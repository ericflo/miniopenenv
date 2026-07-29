/* =============================================================================
 * embed.h — READ:9 — the OpenEnv protocol as pure functions.
 *
 * WHAT THIS IS      The protocol, callable. Four functions between them contain
 *                   every byte an OpenEnv server will ever put on a wire, and
 *                   not one of them opens a socket, reads a clock, consults the
 *                   environment block, or allocates from anything but the arena
 *                   you supplied. Bytes in, bytes out, no side effects you
 *                   cannot see in the signature.
 * WHAT THIS IS NOT  A server. Nothing here accepts a connection, frames an RFC
 *                   6455 message, decides when to read, or knows that time
 *                   passes. `oe_serve` in <openenv/openenv.h> is the program
 *                   that does those things, and it is a caller of this file
 *                   rather than a peer of it.
 * READ THIS AFTER   <openenv/openenv.h>, which is the same protocol stated for
 *                   somebody who wants to WRITE an environment. This file is
 *                   for somebody who wants to HOST one: in a game loop, in a
 *                   test harness, in a fuzzer, behind a transport we have never
 *                   heard of.
 * KEY FACT          This is simultaneously the embedding seam, the fuzz seam
 *                   and the TEST seam, and that is not a coincidence — it is
 *                   the reason the purity is worth enforcing. tests/t_replay.c
 *                   drives the entire captured reference corpus through these
 *                   functions in a few milliseconds with no socket, no port, no
 *                   Python and no network. A protocol that can only be exercised
 *                   by starting a server is a protocol nobody exercises.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3 and 4;
 *                   tests/fixtures/reference-corpus.json, which is what these
 *                   four functions are diffed against.
 *
 * THE TWO TRANSPORTS, AND WHY THEY HAVE DIFFERENT SHAPES.
 *
 *   WS /ws    is STATEFUL. One connection is one session is one environment
 *             instance, and it is the only place an episode can exist. So it
 *             has an open, a per-frame call, and a close.
 *
 *   HTTP      is STATELESS. `POST /reset`, `POST /step` and `GET /state`
 *             construct an environment, run one call and destroy it, so two
 *             `POST /step` calls in a row both report step 1. That is not our
 *             simplification — it is the reference's behaviour, reproduced, and
 *             it is why oe_http_handle takes no session at all.
 *
 * THE MEMORY RULE, AS IT APPLIES HERE.
 *   You supply two arenas and they have different lifetimes:
 *
 *     the SESSION arena   lives as long as the connection. It holds the
 *                         environment's zeroed state block. Reset it and the
 *                         session handle is dangling.
 *     the MESSAGE arena   lives for ONE frame or ONE request. You never name it
 *                         in these calls: it is the arena behind the `oe_buf`
 *                         you pass, and everything each call allocates — the
 *                         parse tree, the observation, the reply — comes out of
 *                         it. Reset it between messages, and the previous
 *                         reply's bytes die with it.
 *
 *   Nothing here needs freeing and nothing here has an owner but you.
 * ========================================================================== */
#ifndef OPENENV_EMBED_H
#define OPENENV_EMBED_H

#include "openenv/openenv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =============================================================================
 * 1. The output buffer
 *
 * An append-only span of bytes growing out of an arena. It is the only output
 * type in this header, and it is a type rather than a `char *, size_t *` pair
 * for one reason: a serialiser that writes into a fixed buffer and returns the
 * size it WOULD have needed is a buffer overread waiting for a tired reader.
 * There is no such function in this library.
 *
 * These four are declared in <openenv/openenv.h>'s neighbour src/wire/buf.h as
 * well; C permits the repetition and an embedder who never sees src/ needs them
 * here.
 * ========================================================================== */

/* [SDK] A buffer growing out of `a`.
 *
 * THE `_new` SUFFIX IS A LIE HERE, AND IT IS THE ONLY ONE. CONVENTIONS.md
 * section 4 makes `oe_*_new` the one suffix that transfers ownership and says
 * there are three — oe_arena, oe_server, oe_client — and this is a fourth
 * spelling with no fourth owner: the header and the bytes both belong to the
 * arena you passed, there is no oe_buf_free, and resetting the arena releases
 * everything whether you do anything or not.
 *
 * The name is src/wire/buf.h's, where `_new` means only "the handle lives in
 * the arena too" (the alternative, oe_buf_init, puts it on your stack). It is
 * kept rather than renamed because the wire layer has ninety call sites and the
 * cost of the exception is this paragraph. Read the rule as: three things you
 * FREE, and oe_buf_new is not one of them. */
oe_buf *oe_buf_new(oe_arena *a);
void    oe_buf_bytes(const oe_buf *b, const char **p, size_t *n);    /* [SDK] */
size_t  oe_buf_len(const oe_buf *b);                                 /* [SDK] */

/* [SDK] False when the arena refused, or when a builder decided the message must
 * not exist. Either way `b` holds a PREFIX or nothing, never a whole message —
 * ask this once, where the bytes would otherwise go out. */
bool oe_buf_ok(const oe_buf *b);

/* =============================================================================
 * 2. WS /ws — the stateful half
 * ========================================================================== */

/* [SDK] One session: one environment instance and the state block it was given.
 * Opaque, and it lives in the session arena you supply — so it is exactly as
 * valid as that arena and not one reset longer. */
typedef struct oe_session oe_session;

/* [WIRE] Open a session, and produce the frame that says you could not.
 *
 * `active` is how many sessions you already hold and `max` is your cap (0 means
 * no cap). Three outcomes, all reported through the out-parameters rather than
 * the return value:
 *
 *   accepted   *out is the session, *greeting is EMPTY, *should_close is false.
 *   refused    *out is NULL, *greeting holds ONE complete text frame, and
 *              *should_close is true: send that frame and close the socket.
 *   broken     the return value is non-OK. There was not enough memory to
 *              compose an answer, so there is no answer; close the socket.
 *
 * THIS FUNCTION EXISTS BECAUSE OF ONE OBSERVED BEHAVIOUR. The reference ACCEPTS
 * the WebSocket upgrade and only then sends `CAPACITY_REACHED` or
 * `FACTORY_ERROR` — so those two frames answer no client message at all. A
 * design with only oe_session_frame() could not emit them, and a server that
 * refused at the handshake instead would be tidier and would not be the
 * protocol.
 *
 * `greeting` and the session do not share an arena on purpose: the frame is a
 * message and dies with the message arena; the session is a connection and
 * lives in the session arena. */
oe_err oe_session_open(const oe_env *env, int active, int max,
                       oe_arena *session_arena, oe_session **out,
                       oe_buf *greeting, bool *should_close);

/* [SDK] End the session: run the environment's `fini` callback, if it declared
 * one, and mark the handle spent.
 *
 * This is NOT a fourth thing you own. The memory rule in <openenv/openenv.h>
 * says exactly three types have a `_free` — `oe_arena`, `oe_server`,
 * `oe_client` — and this is none of them: every byte of a session belongs to
 * the arena you passed to oe_session_open, and resetting that arena releases it
 * whether you call this or not. What this call releases is whatever the
 * ENVIRONMENT acquired, which is the one thing the arena cannot know about.
 * Calling it twice is safe; using the session afterwards is not. */
void oe_session_free(oe_session *s);

/* [WIRE] THE PROTOCOL, LITERALLY. One inbound text frame in; zero or one
 * outbound frames appended to `out`.
 *
 * Zero happens exactly once, for `{"type":"close"}` — the single message the
 * reference answers with silence, and the reason this appends to a buffer
 * instead of returning one. Ask oe_buf_len(out) if you need to know.
 *
 * `*should_close` is true after a `close` message and after the three terminal
 * error codes (`CAPACITY_REACHED`, `FACTORY_ERROR`, `SESSION_ERROR`). The other
 * four error codes leave the socket open, because a validation failure is a bad
 * message and not a bad session — send the frame and wait for the next one.
 *
 * Returns OE_OK for every outcome the PROTOCOL has a word for, including every
 * way the frame can be wrong: those are frames in `out`, not return values. A
 * non-OK return means no frame could be composed at all, `out` holds a partial
 * message that must be discarded, and the connection is over. */
oe_err oe_session_frame(oe_session *s, const char *in_json, size_t in_len,
                        oe_buf *out, bool *should_close);

/* =============================================================================
 * 3. WS /mcp — the same dialect, a different framing
 *
 * A second WebSocket route, carrying bare JSON-RPC with no envelope and — this
 * is real, and it is the same server — SPACED separators, `", "` and `": "`,
 * where every other byte this program emits is compact.
 *
 * It takes no session because it has none: `/mcp` creates no environment
 * instance and remembers nothing between frames. A `tools/call` on this route
 * therefore runs against an environment built for that ONE frame and destroyed
 * before the answer is written — the reference gives this socket a session for
 * its lifetime, and src/server/mcp.c states the divergence and its cost at the
 * line that pays it. `{"type":"mcp"}` on `/ws` is the framing that DOES reach a
 * live instance, because that transport has one.
 * ========================================================================== */

/* [WIRE] One frame on WS /mcp: bare JSON-RPC 2.0, spaced, always exactly one
 * response frame. There is no close message on this route and no error that
 * ends it, so there is no `should_close` to report. */
oe_err oe_ws_mcp_frame(const oe_env *env, const char *in_json, size_t in_len,
                       oe_buf *out);

/* =============================================================================
 * 4. HTTP — the stateless half
 * ========================================================================== */

/* [WIRE] One complete HTTP/1.1 request in, one complete HTTP/1.1 response out:
 * status line, headers and body, ready to write to a socket.
 *
 * `req` must hold the WHOLE request — head and body — because this function
 * never reads. If it does not, the answer is OE_EAGAIN and nothing is appended;
 * read more bytes and call again. Every other outcome, including every way the
 * request can be malformed, is a complete response in `out` and a return of
 * OE_OK. A non-OK return other than OE_EAGAIN means `out` must be discarded.
 *
 * `req` may be NULL only when `req_len` is 0 — the same contract
 * oe_session_frame keeps for its own bytes-and-length pair. Anything else is
 * OE_EUSAGE with nothing appended, and OE_EUSAGE never becomes a response: a
 * bug of the caller's is not a status the peer is owed.
 *
 * STATELESS BY CONSTRUCTION. `/reset`, `/step` and `/state` build an
 * environment, run one call and destroy it inside this function, so `total`
 * never accumulates across two calls. That is WART-01, it is the reference's
 * own behaviour, and it is the reason a `POST /step` demo looks broken and is
 * not: HTTP is an inspection API, and WS /ws is where episodes live.
 *
 * `production` selects the server MODE, and it is a parameter rather than a
 * field on `env` because it is the host's choice and not the environment's:
 * the same environment serves both. false is simulation, which is what all but
 * one of the captured servers ran and what every other seam here assumes. true
 * is PRODUCTION mode — the reference's `ServerMode.PRODUCTION` — under which the
 * three `simulation_only` rows /reset, /step and /state cease to exist: a
 * request to one is answered by the generic 404 BEFORE the method is looked at
 * (corpus case 43 is `POST /reset`, the correct verb, and still 404 not 405),
 * and GET /openapi.json omits them from `paths`. Nothing else changes, and
 * WS /ws is reached through the connection layer rather than this function, so
 * the stateful transport is untouched in either mode.
 *
 * The two headers this cannot produce are `date`, which needs a clock this
 * layer does not have, and `server: uvicorn`, which would be false. */
oe_err oe_http_handle(const oe_env *env, const char *req, size_t req_len,
                      bool production, oe_arena *msg_arena, oe_buf *out);

#ifdef __cplusplus
}
#endif

#endif /* OPENENV_EMBED_H */
