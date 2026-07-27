/* limits.h — READ:12 — every hard cap in the program, one #define per line, each with the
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

/* ONE FIELD, TWO CAPS, AND THE ASYMMETRY IS THE WHOLE LESSON.
 *
 *     A SERVER CHOOSES WHAT IT WILL ACCEPT.
 *     A CLIENT MUST ACCEPT WHAT THE PEER SENDS.
 *
 * Those are different sentences, so they get different numbers, and
 * wire/ws.c picks between them by the role of the side doing the READING —
 * rule 7 in validate_frame, the only place either constant is used.
 *
 * THE SERVER'S NUMBER IS CHOSEN AGAINST A PRODUCT, NOT A VALUE:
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
 * DIVERGENCE, CHOSEN, SCOPED TO THE SERVER, AND IT COSTS SOMETHING. Uvicorn's
 * `ws_max_size` default is 16 MiB (REFERENCE-NOTES.md 5.4), so a reference
 * SERVER accepts a single inbound frame that ours refuses.
 *
 * A MESSAGE IS LOST OVER IT, AND SO IS THE CONNECTION. An earlier version of
 * this note said otherwise — "a large message is still carried, it simply has
 * to arrive as continuation fragments" — and that mitigation depends on a
 * behaviour no real sender has. The paragraph about OE_WS_MAX_FRAME_CLIENT
 * twenty lines below says so about uvicorn, and it is just as true of the
 * genuine upstream `EnvClient`, which is `websockets` and does not fragment
 * either. MEASURED, both servers, same script, one `note` string per step:
 *
 *     100 KB   ours: accepted        reference: accepted
 *     300 KB   ours: closed, 1009    reference: accepted
 *     600 KB   ours: closed, 1009    reference: accepted
 *
 * So the honest statement is: a peer that puts more than 256 KiB in ONE inbound
 * frame loses that message and the socket with it, the reference client is such
 * a peer, and the threshold is somewhere between 100 KB and 300 KB of action
 * payload. tools/interop.sh oracle 2c measures it against a live upstream
 * client, so the day somebody raises this number the test says what changed.
 *
 * The trade is still worth making — the product above is the argument, and an
 * action of a third of a megabyte is not a shape this protocol has ever been
 * observed to carry — but it is a trade, not a free lunch. The largest frame
 * this layer has been observed to carry INBOUND at a server in the captured
 * corpus is under four kilobytes; a capture is a fossil, and the numbers above
 * are what a live peer answered when it was asked. */
#define OE_WS_MAX_FRAME           ((size_t) 262144)     /* 256 KiB, inbound at a server */

/* THE CLIENT'S NUMBER, AND WHY IT IS SIXTY-FOUR TIMES LARGER.
 *
 * The same reasoning applied to a client gives the opposite answer, and
 * applying the server's number there would be an interop break rather than a
 * conservative choice:
 *
 *   - The direction a client reads is the LARGE one. One application above
 *     this layer ships 100,800 integers in a single message
 *     (REFERENCE-NOTES.md 9.1), which is well over 256 KiB once rendered as
 *     JSON, and it is not an unusual one.
 *   - Uvicorn sends a response as ONE UNFRAGMENTED FRAME. Nothing in the
 *     protocol asks a sender to fragment, and the reference sender does not —
 *     so "a large message can still arrive as continuation fragments" is a
 *     mitigation that depends on a behaviour no server has.
 *   - The reference CLIENT raised its own inbound limit a hundredfold above
 *     its library's default for exactly this reason: `max_message_size_mb`
 *     defaults to 100.0 in `env_client.py:284`, against `websockets`' own
 *     `max_size=2**20`. A client that refuses what every real peer sends is
 *     not hardened; it is broken against the protocol.
 *
 * So a C client capped at the server's 256 KiB would close 1009 on the FIRST
 * message a real deployment sends it. The exposure is also not the same
 * shape: a server is dialled by strangers, sixty-four at a time, while a
 * client dialled OUT to one address its operator chose, and it holds exactly
 * one peer. Committing sixteen megabytes to that peer is a deliberate act.
 *
 * The value is the same number as OE_WS_MAX_MESSAGE below, deliberately: on
 * the receiving side of a client there is nothing a per-FRAME cap under the
 * per-MESSAGE cap can protect, since one 16 MiB frame and sixteen 1 MiB
 * fragments cost the same residency. It is still four hundred times smaller
 * than the amount the reference client will read, so this remains the stricter
 * of the two implementations — it is simply strict at a number no real peer
 * crosses instead of one the first message crosses.
 *
 * The split between this and OE_WS_MAX_FRAME was the last open design question
 * in the project, and this paragraph is its answer. docs/SECURITY.md carries it
 * in the form a reader arrives with; docs/NOT-THE-PROTOCOL.md carries what it
 * costs against a live upstream client.
 *
 * AND IT IS NOT THE LIMIT A CLIENT ACTUALLY MEETS, WHICH IS WORTH KNOWING
 * BEFORE YOU BELIEVE THE HEADLINE. A frame of this size arrives; the DOCUMENT
 * inside it then meets two smaller caps, and one of them is always the first to
 * bite:
 *
 *   OE_JSON_MAX_STRING       4 MiB per string value, so a message carrying
 *                            one long string stops at ~4 MB (OE_EJSON)
 *   OE_CLIENT_MSG_ARENA_MAX  64 MiB divided by the 56-byte JSON node, so a
 *                            DENSE array stops at ~1.1M values — measured, a
 *                            document of 1.5M integers (6 MB of JSON) is
 *                            OE_ENOMEM while 500,000 (2 MB) is fine
 *
 * Measured against a `websockets` server sending one unfragmented frame per
 * step: 4 MB of string ok, 6 MB refused; 2.0 MB of dense array ok, 6.0 MB
 * refused. The motivating case works — atari_env's 100,800 integers is 403 KB
 * and arrives whole — so the decision achieved what it was made for. But 16 MiB
 * is the frame cap and not a promise about documents, and a reader deriving a
 * budget from this line alone would be out by three to four times. */
#define OE_WS_MAX_FRAME_CLIENT    ((size_t) 16777216)   /* 16 MiB, inbound at a client */

/* The REASSEMBLED total across continuation frames, checked against the running
 * total before every append. A per-frame cap alone lets a thousand maximal
 * continuation frames accumulate sixteen gigabytes; this cap alone lets one
 * frame demand its whole value be resident at once, which is the other half of
 * the same problem and why both numbers exist. Kept at the reference's size so
 * that no MESSAGE a peer can send to the reference is refused HERE — at a
 * CLIENT, which is the side that does not choose its message sizes. */
#define OE_WS_MAX_MESSAGE         ((size_t) 16777216)   /* 16 MiB, at a client */

/* THE SAME FIELD, SPLIT BY THE READER'S ROLE, FOR THE SAME REASON THE FRAME CAP
 * IS SPLIT — and it is the second half of a defect worth naming, because the
 * per-frame cap alone did not bound a server at all. A peer that opens a
 * fragmented message and never sends FIN keeps the reassembly buffer live for
 * as long as the socket does, so before this constant existed one silent socket
 * could park OE_WS_MAX_MESSAGE (16 MiB, doubled to ~32 MiB by the growth of the
 * buffer it accumulates in) times OE_MAX_CONNECTIONS. Measured on envs/echo:
 * 40 sockets sending 8 MB of continuation frames each and then going quiet held
 * 620 MB, indefinitely.
 *
 * The value is OE_HTTP_MAX_BODY deliberately, and the symmetry is the lesson:
 * the same action document meets the same ceiling whichever transport carries
 * it. Over this, 1009 — and src/server/conn.c also arms a deadline on a message
 * that has begun and not finished, because a cap bounds the SIZE of a hold and
 * only a clock bounds its DURATION. */
#define OE_WS_MAX_MESSAGE_SERVER  (OE_HTTP_MAX_BODY)    /* 1 MiB, at a server */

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
 * window is closed. */
#define OE_HANDSHAKE_TIMEOUT_MS   5000

/* AND THE WINDOW AFTER THE UPGRADE, WHICH USED TO BE INFINITE. An earlier
 * version disarmed the deadline at the 101 on the reasoning that an idle
 * WebSocket is a client between calls; that is true of /ws, which is capped
 * by max_sessions, and false of /mcp, which holds no session and so was bounded
 * by nothing at all. Measured: 64 plain `GET /mcp` upgrades that then sent
 * nothing held every connection slot permanently, and GET /health stopped
 * answering for the life of the process.
 *
 * Twenty seconds is `websockets`' own ping interval, which is where the
 * reference's equivalent protection comes from: it pings at 20 s and drops a
 * peer that has not ponged 20 s later. We do not send the ping — a server that
 * heartbeats is a server with a timer per connection — so this is the whole
 * mechanism rather than half of it, and a client that means to stay must call
 * something inside the window.
 *
 * IT IS RE-ARMED BY A DATA FRAME AND NOT BY A PING. It used to be re-armed by
 * every inbound frame, which made a heartbeat a way to hold one of only
 * OE_MAX_SESSIONS session slots for free: measured on envs/counter, eight /ws
 * sockets sending a six-byte Ping every fifteen seconds held all eight slots
 * indefinitely, and every honest client got CAPACITY_REACHED. A Ping says the
 * socket is alive, which is exactly what a peer holding a resource for nothing
 * wants to say; a cap that a heartbeat can hold open is not a cap. The rule
 * lives at the re-arm in src/server/conn.c, and src/client/client.c states the
 * caller's half of it. */
#define OE_WS_IDLE_MS             20000

/* The tighter window for a message that has BEGUN and not finished. A peer part
 * way through a fragmented message is not idle — it is holding a reassembly
 * buffer — so it gets the handshake's five seconds and not the idle twenty. */
#define OE_WS_ASSEMBLY_MS         (OE_HANDSHAKE_TIMEOUT_MS)

/* How long a connection that has said its last word waits for the peer to say
 * its own before the descriptor is released. Closing a socket while unread
 * bytes are still in its receive queue sends a reset, and a reset can discard
 * data we have already written — so the goodbye is waited for, briefly, rather
 * than assumed. It bounds the closing handshake too: a peer that stops reading
 * gets its slot back in a second instead of holding it forever. */
#define OE_CONN_LINGER_MS         1000

/* Time budget for a clean shutdown after a termination signal. `docker stop`
 * allows ten seconds before SIGKILL, so exiting in two is the difference
 * between a clean stop and a container that is always killed. */
#define OE_SHUTDOWN_MS            2000

/* HOW LONG THE LOOP STOPS ASKING ABOUT THE LISTENING SOCKET when accept(2) says
 * it cannot take a connection off the queue and an immediate retry would say
 * the same — ENOBUFS, ENOMEM or EPERM, or descriptor exhaustion with no reserve
 * left to spend (see `out_backoff` in wire/net.h). Without it the listener stays
 * readable, poll returns instantly, accept fails instantly, and the loop burns a
 * whole core without answering anybody: measured at 103% of a core, `GET /health`
 * answering nothing at all, and 4.1 GB/minute of log.
 *
 * Fifty milliseconds is chosen so the two costs are both small: at worst it
 * delays a legitimate connection by a twentieth of a second, and at worst it
 * retries twenty times a second while the pressure lasts instead of a hundred
 * thousand. It is not a wire number and no peer can observe it. */
#define OE_ACCEPT_BACKOFF_MS      50

/* Client-side defaults, in the same table as the server's so that both halves
 * of a timeout are visible at once. */
#define OE_CLIENT_CONNECT_MS      10000
#define OE_CLIENT_CALL_MS         60000
#define OE_CLIENT_HEALTH_WAIT_MS  30000

/* How long to wait between two GET /health attempts. The reference's provider
 * sleeps 0.5 s (`providers.py:291`); this number is not on any wire and is
 * ours. A shorter interval costs a container nothing — it is answering 200 as
 * soon as it can either way — and it is what keeps a test that starts a server
 * and immediately drives it from spending half a second in a sleep. */
#define OE_CLIENT_HEALTH_POLL_MS  100

/* --- Memory budgets ------------------------------------------------------- */
/* Three arenas, strictly nested, each with a MANDATORY hard budget supplied at
 * construction. That budget is the single choke point where an attacker-derived
 * size is refused, which is why no individual call site needs its own guard. */

/* Process lifetime: the constant responses, built once at startup. */
#define OE_PERM_ARENA_MAX         ((size_t) 1048576)    /* 1 MiB */

/* One connection's lifetime: the zeroed per-connection state block. */
#define OE_SESSION_ARENA_MAX      ((size_t) 1048576)    /* 1 MiB */

/* One message. THE ABSOLUTE CEILING, and the only place it is still the budget
 * anything is built with is the CLIENT (OE_CLIENT_MSG_ARENA_MAX below), which
 * holds one peer its operator chose. A server does not get to use it: a legal
 * 1 MiB array of zeroes is about half a million JSON nodes, and 56 bytes each
 * plus the arena's chunk doubling is ~56 MB — so sixty-four connections at this
 * ceiling is four gigabytes, which was measured and is what
 * OE_CONN_MSG_MAX below exists to stop.
 *
 * The budget a message SHOULD get is a function of the message:
 *
 *     min(OE_MSG_ARENA_MAX, OE_MSG_ARENA_FACTOR * msg_len + OE_MSG_ARENA_SLACK)
 *
 * and the honest status of that formula is: the server evaluates it ONCE, at
 * the largest input it will accept, because an arena's budget is fixed at
 * construction and a connection's arena is built before any message length is
 * known. That is OE_CONN_MSG_MAX. A true per-message budget needs one more
 * function on the arena, and it is named here as OPEN rather than described as
 * though it shipped.
 *
 * WHY THE LENGTH WOULD HAVE TO BE THE REASSEMBLED MESSAGE'S AND NOT THE FIRST
 * FRAME'S, for whoever implements it: sizing from the first frame looks
 * equivalent and is not. A legitimate 1 MiB message delivered as many small
 * continuation frames would get a 64 KiB budget from its first fragment and be
 * refused with 1011 — our own budget, blamed on the peer. The length is known
 * before the parse begins because reassembly finishes first. */
#define OE_MSG_ARENA_MAX          ((size_t) 67108864)   /* 64 MiB */
#define OE_MSG_ARENA_FACTOR       ((size_t) 8)
#define OE_MSG_ARENA_SLACK        ((size_t) 65536)      /* 64 KiB */

/* The arena's own geometry. Every allocation is aligned to 16 bytes: C99 has no
 * _Alignof and no max_align_t, and per-type alignment buys a bump allocator
 * serving tree nodes and byte strings exactly nothing. */
#define OE_ARENA_ALIGN            ((size_t) 16)
#define OE_ARENA_CHUNK_MIN        ((size_t) 4096)

/* --- One connection's buffers --------------------------------------------- */
/* The layer above reads into a FIXED-CAPACITY span and hands a parser a
 * complete, resident message; these are the capacities that span can have.
 * Fixed is the whole point: a buffer that moves while a slice into it is live
 * is the use-after-free the zero-copy design exists to make impossible. The
 * invariant is stated in full at the top of src/server/conn.h. */

/* Enough for the largest head, which is all a connection needs to read before
 * it can know how long the whole message is. */
#define OE_CONN_HEAD_CAP          (OE_HTTP_MAX_HEADER_BYTES)

/* One whole frame, header included. Fourteen bytes is the largest header the
 * framing layer can produce (two bytes, an eight-byte length, a four-byte mask
 * key); sixteen makes the arithmetic obviously safe rather than exactly safe. */
#define OE_CONN_WS_CAP            (OE_WS_MAX_FRAME + 16)

/* The largest legal request: the head cap plus the body cap. A connection that
 * meets a declared body grows its buffer to exactly this ONCE and never again,
 * at a moment when no slice into it exists — which is what makes that one
 * growth legal rather than an exception to the invariant. */
#define OE_CONN_REQ_CAP           (OE_HTTP_MAX_HEADER_BYTES + OE_HTTP_MAX_BODY)

/* One connection's whole budget: the head buffer, the one buffer it may grow
 * into, the caller's per-connection state block, and slack for chunk headers.
 * A CEILING and not a reservation — a connection that only ever reads request
 * heads costs about forty kilobytes, and this is the number an attacker cannot
 * get past.
 *
 * "COSTS FORTY KILOBYTES" IS TRUE OF A CONNECTION AND WAS NOT TRUE OF A SLOT,
 * and the difference is the whole reason src/server/conn.c recycles. An arena
 * that is RESET keeps every chunk it ever took (arena.h says so out loud), the
 * slots are reused, and this server has no keep-alive — so one 1 MiB body left
 * a slot holding OE_CONN_REQ_CAP for the life of the process, sixty-four times
 * over. Measured: 72 MB of steady state after a burst that had long since hung
 * up. The fix is four lines in oe__conn_close and the constant below. */
#define OE_CONN_ARENA_MAX         (OE_CONN_HEAD_CAP + OE_CONN_REQ_CAP           \
                                   + OE_SESSION_ARENA_MAX + ((size_t) 65536))

/* THE PER-CONNECTION MESSAGE BUDGET, AND THE ONE NUMBER THIS FILE ASKS YOU TO
 * MULTIPLY OUT. It is the formula at OE_MSG_ARENA_MAX evaluated at the largest
 * input a SERVER will accept — OE_CONN_REQ_CAP, which is also comfortably above
 * OE_WS_MAX_MESSAGE_SERVER, so one number covers both transports:
 *
 *     8 x (32 KiB + 1 MiB) + 64 KiB  =  8.31 MiB
 *
 * THE PRODUCT THIS PROGRAM ENFORCES, stated once so nobody has to derive it:
 *
 *     worst-case resident = OE_MAX_CONNECTIONS x (OE_CONN_MSG_MAX + OE_CONN_ARENA_MAX)
 *                         = 64 x (8.31 MiB + 2.09 MiB)
 *                         = 666 MiB
 *
 * and it is TRANSIENT, because both arenas are recycled when the connection
 * closes rather than merely reset. Before that recycle existed the same attack
 * measured 3.69 GB, retained after every peer had disconnected, from 63 MiB of
 * traffic. Neither number is a guess; both came off /proc/self/status.
 *
 * What it costs: a request whose PARSE TREE needs more than this is refused
 * with a 500 (HTTP) or 1011 (WebSocket) rather than answered. At 56 bytes per
 * JSON node that is a dense numeric array of roughly 290 KB of source text —
 * far above any action shape this protocol has been observed to carry, and far
 * below what one stranger may command. That is the trade, and it is the reason
 * the factor is a named constant rather than a literal. */
#define OE_CONN_MSG_MAX           (OE_MSG_ARENA_FACTOR * OE_CONN_REQ_CAP        \
                                   + OE_MSG_ARENA_SLACK)

/* --- one client's buffers ---------------------------------------------------
 * The mirror of the block above, and it is a different shape for one reason:
 * a client reads what a server WRITES, and that is the large direction. So
 * where the connection layer sizes its buffer once and never moves it, the
 * client starts small and grows to fit a frame it did not choose the size of —
 * up to OE_WS_MAX_FRAME_CLIENT, which is the number the asymmetry note at the
 * top of this file argues for. */

/* What a client's read buffer costs when nothing unusual has happened. Every
 * frame this protocol has ever been observed to carry fits, so the growth path
 * below is for real environments rather than for the common case. */
#define OE_CLIENT_IN_START        ((size_t) 65536)      /* 64 KiB */

/* And the ceiling it may double up to: one whole maximal frame, header
 * included. Sixteen bytes for the header makes the arithmetic obviously safe
 * rather than exactly safe, exactly as OE_CONN_WS_CAP does. */
#define OE_CLIENT_IN_MAX          (OE_WS_MAX_FRAME_CLIENT + 16)

/* The arena that buffer grows in. An arena cannot release a block, so doubling
 * from OE_CLIENT_IN_START to OE_CLIENT_IN_MAX abandons every intermediate size
 * on the way, and the sum of those is under twice the last one — hence the
 * factor of two. The waste is transient by construction: the client releases
 * the whole arena and starts small again the moment its buffer is empty, which
 * is the same reasoning as OE_CONN_MSG_KEEP below applied to a client. */
#define OE_CLIENT_SOCK_ARENA_MAX  (2 * OE_CLIENT_IN_MAX + ((size_t) 65536))

/* The other direction a client reads, and it has nothing to do with frames: an
 * HTTP response to one of the thirteen describing routes. It starts at
 * OE_CLIENT_IN_START like everything else here and grows to fit a declared
 * length, up to this. The number is the server's own two caps added together,
 * deliberately: a client that refused a response its peer was entitled to send
 * would be refusing bytes this very program will emit. */
#define OE_CLIENT_HTTP_MAX        (OE_HTTP_MAX_HEADER_BYTES + OE_HTTP_MAX_BODY)

/* The scratch arena oe_client_pump uses, and it is deliberately tiny: that call
 * reads CONTROL frames only, a control payload is at most 125 bytes (§5.5), and
 * a Pong is that plus a four-byte mask and a header. It is separate from the
 * message arena for one reason — a keepalive that invalidated the values the
 * caller is still reading would be unusable in the loop it exists for. */
#define OE_CLIENT_PUMP_ARENA_MAX  ((size_t) 4096)

/* One call's arena: the outbound frame, the reassembled inbound message, the
 * parse tree over it, and everything oe_result points at. A CEILING and not a
 * reservation — an ordinary exchange costs a few kilobytes — and it is
 * deliberately larger than a maximal message, because a 16 MiB document parses
 * into considerably more than 16 MiB of nodes. Past this, the answer is one
 * OE_ENOMEM from the call rather than an OOM kill. */
#define OE_CLIENT_MSG_ARENA_MAX   (OE_MSG_ARENA_MAX)    /* 64 MiB */

/* THE RECYCLE THRESHOLD, AND WHERE IT IS APPLIED — the second half matters,
 * because it was wrong.
 *
 * A reset keeps every chunk the arena has already taken from the allocator,
 * which is what makes a reset cheap and what makes a high-water mark
 * PERMANENT: one maximal message leaves that connection holding its peak for as
 * long as the SLOT lives, times the connection cap. So an arena that grew past
 * this is freed and re-created instead of reset, and the next round starts from
 * a fresh small one.
 *
 * It is applied at TWO moments and both are necessary. At the top of each
 * message, which is what bounds a long-lived WebSocket that once received
 * something large. And at CLOSE — which is the one this constant used to miss
 * entirely, because the HTTP path never reaches a second message: every
 * response says `connection: close` and means it, so an HTTP connection is
 * exactly one message and a recycle that only fires at the start of the NEXT
 * one never fires at all. Both call sites are the same four-line helper in
 * src/server/conn.c, which is the only way to keep them from drifting apart
 * again. */
#define OE_CONN_MSG_KEEP          ((size_t) 262144)     /* 256 KiB */

/* The same threshold for the connection-lifetime arena, which holds the input
 * buffer. A connection that only ever read request heads is under it and is
 * reset; one that grew its buffer to meet a declared body or an upgrade is over
 * it and is returned to the allocator when the peer hangs up. */
#define OE_CONN_ARENA_KEEP        (OE_CONN_HEAD_CAP + ((size_t) 65536))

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
