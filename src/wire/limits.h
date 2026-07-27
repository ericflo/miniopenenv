/* limits.h — every hard cap in the program, one #define per line, each with the
 * reason it has that value. Not protocol; see docs/TOUR.md.
 *
 * THE ONE PRINCIPLE: a length field is a claim, not a fact. Every claimed length
 * is checked against a constant below on the line after it is parsed, by
 * SUBTRACTION (`claimed > limit - have`) so the check cannot itself overflow,
 * and a wire-derived length is named `claimed_*` until it has been checked — so
 * `grep -rn claimed_ src/` enumerates every point attacker arithmetic enters.
 *
 * None of these is settable at runtime: a limit you can raise from outside is a
 * limit an attacker can raise from outside. The cited values were measured
 * against the reference implementation; see docs/evidence/REFERENCE-NOTES.md. */
#ifndef OE_WIRE_LIMITS_H
#define OE_WIRE_LIMITS_H

#include <stddef.h>

/* Byte counts are size_t and counts/timeouts are int, deliberately: a byte
 * count is compared against a peer's 64-bit claim and must never be promoted
 * through a signed type, while a count of connections is loop arithmetic and
 * reads better as an int. Mixing the two is where -Wconversion earns its keep. */

/* --- WebSocket ------------------------------------------------------------ */

/* THE NUMBER THIS IS CHOSEN AGAINST IS THE PRODUCT, NOT THE VALUE:
 *
 *     OE_WS_MAX_FRAME x OE_MAX_CONNECTIONS = 256 KiB x 64 = 16 MiB
 *
 * because wire/ws.h requires a frame's header AND payload to be resident and
 * contiguous before the frame is delivered. So this cap is not "the largest
 * frame we will read", it is "the memory an unauthenticated peer may command,
 * per connection, twice" — once in the caller's read buffer and once in the
 * reassembly buffer, plus what doubling costs a growing oe_buf to get there.
 * At the reference's own 16 MiB that product is about two gigabytes, which is
 * a memory-exhaustion primitive with a documented reason for its size.
 *
 * DIVERGENCE, chosen. Uvicorn's `ws_max_size` default is 16 MiB
 * (REFERENCE-NOTES.md 5.4), so the reference accepts a single frame this
 * refuses with 1009. Nothing loses a message over it: OE_WS_MAX_MESSAGE stays
 * at 16 MiB, so a large message is still carried — it simply has to arrive as
 * continuation fragments, which is what fragmentation is for and what every
 * client library does above its own write buffer anyway. The largest frame this
 * protocol has ever been observed to carry is under four kilobytes. */
#define OE_WS_MAX_FRAME           ((size_t) 262144)     /* 256 KiB */

/* The REASSEMBLED total across continuation frames, checked against the running
 * total before every append. A per-frame cap alone lets a thousand maximal
 * continuation frames accumulate sixteen gigabytes; this cap alone lets one
 * frame demand its whole value be resident at once, which is the other half of
 * the same problem and why both numbers exist. Kept at the reference's size so
 * that no MESSAGE a peer can send to the reference is refused here. */
#define OE_WS_MAX_MESSAGE         ((size_t) 16777216)   /* 16 MiB */

/* RFC 6455 5.5: "All control frames MUST have a payload length of 125 bytes or
 * less and MUST NOT be fragmented." Not our choice; the RFC's. */
#define OE_WS_MAX_CONTROL_PAYLOAD ((size_t) 125)

/* RFC 6455 4.1: 16 bytes of entropy, base64-encoded, is the nonce length. */
#define OE_WS_KEY_BYTES           ((size_t) 16)
#define OE_WS_KEY_B64_LEN         ((size_t) 24)

/* --- HTTP ----------------------------------------------------------------- */

/* Over this, the request is answered 431 and the connection closed. Chosen to
 * be comfortably above any real request (the largest header block observed
 * against the reference is under 400 bytes) and far below what a slow-loris
 * needs to make a buffer interesting. */
#define OE_HTTP_MAX_HEADER_BYTES  ((size_t) 32768)      /* 32 KiB -> 431 */

/* Same answer, different resource: a header block can be small in bytes and
 * still be thousands of fields. */
#define OE_HTTP_MAX_HEADERS       64                    /*        -> 431 */

/* Over this, 414. The longest legitimate target this program can receive is a
 * two-segment path; two kilobytes is the conventional ceiling every proxy in
 * the world already imposes. */
#define OE_HTTP_MAX_TARGET        ((size_t) 2048)       /*        -> 414 */

/* Over this, 413. The largest legitimate body is one JSON document describing
 * a single call; a megabyte of it is already absurd. */
#define OE_HTTP_MAX_BODY          ((size_t) 1048576)    /* 1 MiB  -> 413 */

/* --- JSON ----------------------------------------------------------------- */

/* Sixteen megabytes of '[' is roughly eight million levels of recursion: a
 * remote SIGSEGV from one unauthenticated frame. The deepest payload observed
 * against the reference is 5 deep, so 64 is two orders of magnitude of slack
 * and still four orders of magnitude away from the stack.
 * Mirrored in the deep-copy, and mirrored in the writer PLUS the headroom
 * below. */
#define OE_JSON_MAX_DEPTH         64

/* The writer gets more levels than the parser, and the difference is arithmetic
 * rather than generosity.
 *
 * A validation failure ECHOES the offending value back inside an envelope of
 * ours: three levels on HTTP (`{"detail":[{"input":<here>}]}`) and four on the
 * WebSocket (`{"type":...,"data":{"errors":[{"input":<here>}]}}`). So a value
 * the parser accepted at exactly OE_JSON_MAX_DEPTH has to be WRITTEN at
 * OE_JSON_MAX_DEPTH + 4, and without this the peer's own legal document would
 * cost it the answer — on the WebSocket, the whole session, because a writer
 * that latches OE_EDEPTH mid-frame leaves no frame to send.
 *
 * Eight rather than four, because the deepest envelope is four today and a cap
 * that is exactly the current shape is a cap that breaks on the next key. Three
 * bytes per level: twenty-four bytes of one stack frame, and not one byte on
 * any wire — the PARSER's cap is unchanged, so nothing newly deep is accepted. */
#define OE_JSON_ECHO_HEADROOM     8

/* A single string value. Bounded separately from the frame because an escaped
 * string can decode to fewer bytes than it occupies, never more. */
#define OE_JSON_MAX_STRING        ((size_t) 4194304)    /* 4 MiB */

/* --- Concurrency ---------------------------------------------------------- */

/* Deliberately larger than, and distinct from, the session cap: an idle socket
 * that has not spoken is not a session and costs an attacker nothing, so the
 * two resources are budgeted separately. Above this, accept-then-close, so the
 * kernel backlog drains instead of filling. */
#define OE_MAX_CONNECTIONS        64

/* The session cap. It is the number that appears inside a capacity refusal
 * frame, which is why this program does not fork: a per-worker cap reported as
 * a whole-server cap is the server lying about itself on the wire. */
#define OE_MAX_SESSIONS           8

/* --- Time ----------------------------------------------------------------- */

/* A connection that has neither completed a request nor upgraded within this
 * window is closed. It applies to the PRE-upgrade phase only: an idle upgraded
 * connection is normal and is never reaped (the reference does not reap either;
 * its idle timeout defaults to off). */
#define OE_HANDSHAKE_TIMEOUT_MS   5000

/* Time budget for a clean shutdown after a termination signal. `docker stop`
 * allows ten seconds before SIGKILL, so exiting in two is the difference
 * between a clean stop and a container that is always killed. */
#define OE_SHUTDOWN_MS            2000

/* Client-side defaults, in the same table as the server's so that both halves
 * of a timeout are visible at once. */
#define OE_CLIENT_CONNECT_MS      10000
#define OE_CLIENT_CALL_MS         60000
#define OE_CLIENT_HEALTH_WAIT_MS  30000

/* --- Memory budgets ------------------------------------------------------- */
/* Three arenas, strictly nested, each with a MANDATORY hard budget supplied at
 * construction. That budget is the single choke point where an attacker-derived
 * size is refused, which is why no individual call site needs its own guard. */

/* Process lifetime: the constant responses, built once at startup. */
#define OE_PERM_ARENA_MAX         ((size_t) 1048576)    /* 1 MiB */

/* One connection's lifetime: the zeroed per-connection state block. */
#define OE_SESSION_ARENA_MAX      ((size_t) 1048576)    /* 1 MiB */

/* One message. The ceiling, not the budget: a legal 16 MiB array of ones is
 * about eight million nodes, so a flat ceiling would let one frame reserve
 * hundreds of megabytes. The actual budget is derived from the input,
 *
 *     min(OE_MSG_ARENA_MAX, OE_MSG_ARENA_FACTOR * msg_len + OE_MSG_ARENA_SLACK)
 *
 * so a small message can only ever cost a small arena, and exhaustion is one
 * clean error response rather than an OOM kill.
 *
 * `msg_len` IS THE REASSEMBLED MESSAGE'S LENGTH, NOT THE FIRST FRAME'S. Sizing
 * from the first frame looks equivalent and is not: a legitimate 16 MiB message
 * delivered as many small continuation frames would get a 64 KiB budget from
 * its first fragment and be refused with 1011 — our own budget, blamed on the
 * peer. The length is known before the parse begins because reassembly finishes
 * first. */
#define OE_MSG_ARENA_MAX          ((size_t) 67108864)   /* 64 MiB */
#define OE_MSG_ARENA_FACTOR       ((size_t) 8)
#define OE_MSG_ARENA_SLACK        ((size_t) 65536)      /* 64 KiB */

/* The arena's own geometry. Every allocation is aligned to 16 bytes: C99 has no
 * _Alignof and no max_align_t, and per-type alignment buys a bump allocator
 * serving tree nodes and byte strings exactly nothing. */
#define OE_ARENA_ALIGN            ((size_t) 16)
#define OE_ARENA_CHUNK_MIN        ((size_t) 4096)

/* --- Diagnostics ---------------------------------------------------------- */
/* The structured-error report is caller-owned and stack-allocated, so that
 * reporting an out-of-memory condition does not itself need memory. These are
 * the dimensions of that fixed struct. Overflowing the item count sets a flag
 * the server logs; it never silently drops. */
#define OE_DIAG_MAX_ITEMS         32
#define OE_DIAG_MAX_LOC           3
#define OE_DIAG_MSG_MAX           ((size_t) 256)

/* An echoed path segment is capped before it is reflected into a SENTENCE.
 * Reflection is where an attacker writes into our output; the cap bounds how
 * much. (The reflected bytes still go out as a JSON string node, never as a
 * format argument — see the injection row in docs/SECURITY.md.)
 *
 * A cut is always followed by a three-byte "..." so the receiver can tell a
 * truncation from a peer that really did send sixty-four bytes; the reference
 * emits these values uncapped, so the marker is the honest way to diverge. */
#define OE_REFLECT_MAX            ((size_t) 64)

/* The other reflection, and it is four orders of magnitude larger: the layer
 * above echoes a WHOLE REQUEST BODY back as a diagnostic value when the body
 * was never parsed, because the framework being reproduced hands the raw bytes
 * to its validator and the validator reports what it was given.
 *
 * The cap is ours; the reference has none. It is on the INPUT rather than on
 * the output because JSON escaping is an amplifier, not a mirror: a body of
 * 0x01 bytes becomes six characters per byte, so 1 MiB in is 6 MiB out, in a
 * message arena, on a route that needs no authentication and not even a valid
 * content type. A kibibyte is generous — the captured case echoes two bytes. */
#define OE_REFLECT_ECHO_MAX       ((size_t) 1024)

/* The reference's validation library truncates the repr of an offending value
 * inside its own error TEXT: over fifty bytes it emits repr[:25] + "..." +
 * repr[-24:], each end moved back to a UTF-8 character boundary. Probed against
 * the exact version the reference ran — 'A'*48 comes back whole and 'A'*49
 * comes back cut. The layer above reproduces it; these are its three numbers. */
#define OE_PYREPR_LIMIT           ((size_t) 50)
#define OE_PYREPR_HEAD            ((size_t) 25)
#define OE_PYREPR_TAIL            ((size_t) 24)

/* The buffer those three are composed into. It has to hold 25 + 3 + 24 = 52,
 * and it is STRICTLY GREATER than OE_REFLECT_MAX so that a caller which also
 * applies the reflection cap can still see that its own cut fired: at exactly
 * OE_REFLECT_MAX the two cuts are indistinguishable and the marker is lost. */
#define OE_PYREPR_MAX             ((size_t) 96)

#endif /* OE_WIRE_LIMITS_H */
