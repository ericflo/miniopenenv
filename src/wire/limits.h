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

/* THE CLIENT'S NUMBER, AND WHY IT IS TWICE THE SERVER'S RATHER THAN SIXTY-FOUR
 * TIMES — which is what it used to be, and what it could not deliver.
 *
 * The first half of the argument is unchanged, and it is why a client's cap has
 * to be larger at all. Applying the server's number here is an interop break
 * rather than a conservative choice:
 *
 *   - The direction a client reads is the LARGE one. One application above
 *     this layer ships 100,800 integers in a single message
 *     (REFERENCE-NOTES.md 9.1) — MEASURED against real uvicorn at 403,316
 *     bytes in one unfragmented frame, comfortably over the 256 KiB above.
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
 * message a real deployment sends it. The exposure is also not the same shape:
 * a server is dialled by strangers, sixty-four at a time, while a client
 * dialled OUT to one address its operator chose, and it holds exactly one peer.
 *
 * THE SECOND HALF IS THE ONE THIS FILE PREVIOUSLY GOT WRONG, AND IT IS WHERE
 * THE NUMBER COMES FROM. The old value was 16 MiB, argued from RESIDENCY alone
 * — one frame, one peer, one buffer, so sixteen megabytes is affordable. But a
 * frame that arrives is a document that then has to be PARSED, and a parse tree
 * is not the size of its source text. OE_JSON_ARENA_PER_BYTE below is that
 * multiplier, measured; this cap is the arena a call gets, divided by it:
 *
 *     OE_CLIENT_MSG_ARENA_MAX / OE_JSON_ARENA_PER_BYTE = 128 MiB / 256 = 512 KiB
 *
 * src/client/client.c holds that division as a STATIC ASSERTION, so a later
 * edit to either number cannot quietly re-open the gap; tests/t_client.c parses
 * a worst-shape document of exactly this size to show the assertion is not
 * merely arithmetic. THAT SHOWING IS THE LOAD-BEARING HALF, and it is why the
 * pair reads 128 MiB / 256 and not 64 MiB / 128: the assertion held at the
 * smaller pair while the promise did not, because the multiplier had been
 * measured over one shape family and the worst family costs 128.23. See
 * OE_JSON_ARENA_PER_BYTE for the sweep that found it.
 *
 * WHAT THE OLD 16 MiB ACTUALLY DELIVERED, measured over a real socket against
 * uvicorn sending one unfragmented frame per step. Three caps, and the smallest
 * one always bit first, so the advertised number was never the number a caller
 * met and the number a caller met depended on the SHAPE of the payload:
 *
 *     one long JSON string   4,194,411 B ok / 4,194,412 B OE_EJSON
 *     dense 3-digit array    2,097,258 B ok / 2,097,262 B OE_ENOMEM
 *     dense 1-digit array    1,048,682 B ok / 1,048,684 B OE_ENOMEM
 *
 * A cap that moves by a factor of four with the shape of the document is not a
 * cap a caller can budget against, and a headline sixteen times any of them is
 * worse than no headline at all. Now there is ONE number, it is this one, and
 * it holds for every shape that has been measured — including the worst found,
 * which is neither a dense array of integers nor an array of one-element arrays
 * but an array of `[` chains at one level short of OE_JSON_MAX_DEPTH, at 128.23
 * bytes of arena per byte of source against the 256 this cap divides by.
 *
 * WHAT IT COSTS, STATED RATHER THAN BURIED. A document over 512 KiB is now
 * refused with 1009 / OE_ETOOBIG at the frame, where before a STRING-shaped one
 * of up to 4 MB would have been delivered. That is a real capability this
 * change gives up, and it is the price of the promise: a cap that only holds
 * for the cheap shapes is the thing being fixed. The motivating case still
 * works, at 403,316 bytes of the 524,288 available — a 23% margin, which is not
 * generous — and an environment that ships appreciably more than 100,800
 * integers per message is refused here where the reference client would have
 * read it. README.md's limitations section says so in the form a caller meets
 * it.
 *
 * The value is the same number as OE_WS_MAX_MESSAGE below, deliberately: on the
 * receiving side of a client there is nothing a per-FRAME cap under the
 * per-MESSAGE cap can protect, since one 512 KiB frame and eight 64 KiB
 * fragments cost the same residency — and now also nothing it can protect
 * against, since the binding resource is the parse and the parse sees the
 * reassembled message either way.
 *
 * docs/SECURITY.md carries this in the form a reader arrives with;
 * docs/NOT-THE-PROTOCOL.md carries what it costs against a live upstream
 * client. */
#define OE_WS_MAX_FRAME_CLIENT    ((size_t) 524288)     /* 512 KiB, inbound at a client */

/* The REASSEMBLED total across continuation frames, checked against the running
 * total before every append. A per-frame cap alone lets a thousand maximal
 * continuation frames accumulate half a gigabyte; this cap alone lets one frame
 * demand its whole value be resident at once, which is the other half of the
 * same problem and why both numbers exist.
 *
 * IT IS THE ONE THE PARSE BUDGET IS REALLY ABOUT, because the parser is handed
 * the reassembled message and not the frame. So this is the number that must
 * satisfy the division at OE_WS_MAX_FRAME_CLIENT, and the static assertion in
 * src/client/client.c is written against THIS constant with the frame cap
 * checked against it in turn. Equal to the frame cap today, which is what makes
 * one sentence — "half a megabyte of document, whatever its shape" — true of a
 * client whether its peer fragments or not. */
#define OE_WS_MAX_MESSAGE         ((size_t) 524288)     /* 512 KiB, at a client */

/* THE SAME FIELD, SPLIT BY THE READER'S ROLE, FOR THE SAME REASON THE FRAME CAP
 * IS SPLIT — and it is the second half of a defect worth naming, because the
 * per-frame cap alone did not bound a server at all. A peer that opens a
 * fragmented message and never sends FIN keeps the reassembly buffer live for
 * as long as the socket does, so before this constant existed one silent socket
 * could park OE_WS_MAX_MESSAGE — which was then 16 MiB, doubled to ~32 MiB by
 * the growth of the buffer it accumulates in — times OE_MAX_CONNECTIONS. That
 * is where the 620 MB below came from, and it was measured at that value; the
 * client cap has since been lowered to 512 KiB for reasons that have nothing to
 * do with this one, but the defect this constant fixes is a SERVER defect and
 * would be back tomorrow if a server read the client's number. Measured on
 * envs/echo:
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

/* A frame of nothing but '[' is one level of recursion per byte — half a
 * million of them at the client's 512 KiB message cap and a million at the
 * server's 1 MiB one, a quarter of a million in any single server frame: a
 * remote SIGSEGV from one unauthenticated frame. The deepest
 * payload observed against the reference is 5 deep, so 64 is two orders of
 * magnitude of slack and still four orders of magnitude away from the stack.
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
 * string can decode to fewer bytes than it occupies, never more.
 *
 * IT IS NO LONGER REACHABLE THROUGH EITHER TRANSPORT, and that is deliberate
 * rather than accidental: every message this program will read is now smaller
 * than this, so a string can only exceed it in an embedder's own call to
 * oe_json_parse. It used to be the cap a CLIENT met first for string-shaped
 * payloads (4,194,411 bytes accepted, 4,194,412 refused with OE_EJSON, measured
 * over a real socket), and "which of three caps bites first, and it depends on
 * the shape of your document" was exactly the defect OE_WS_MAX_FRAME_CLIENT was
 * lowered to remove. Kept, because a parser handed a document by an embedder
 * still needs a bound and this is the one it has. */
#define OE_JSON_MAX_STRING        ((size_t) 4194304)    /* 4 MiB */

/* HOW MANY BYTES OF ARENA ONE BYTE OF JSON SOURCE TEXT COSTS, WORST CASE. The
 * one number in this file that was MEASURED rather than chosen, and the one
 * that turns a byte cap into a promise: a length cap bounds what will be READ,
 * and only this bounds what can be PARSED.
 *
 * WHERE IT COMES FROM. A node is `sizeof(oe_json)` = 56 bytes, rounded to 64 by
 * OE_ARENA_ALIGN. Its slot in the parent container is `sizeof(oe_json_member)`
 * = 24 bytes, in a vector that DOUBLES, so the copies it abandoned on the way
 * are still charged to the arena — up to four slots' worth per live element.
 * The arena's own chunks double too, which is a further ~1.3x on the total.
 *
 * WHAT IT MEASURES TO, AND THE MISTAKE THAT PRODUCED THE PREVIOUS VALUE. This
 * number was 128, derived from a sweep that varied one shape family's INNER
 * LENGTH and never varied its DEPTH, and 128 was BELOW the true worst case
 * rather than 27% above it. The sweep is now over families. Every figure below
 * is the smallest arena budget at which a 524,288-byte document of that shape
 * survives a client's real decode path — reassembled into the arena with
 * oe_buf_put and then parsed in the same arena, which is what src/client/client.c
 * does — divided by 524,288, bisected to the byte:
 *
 *     dense integers   [1,1,1,…]                             59.00
 *     empty arrays     [[],[],…]                             48.33
 *     short strings    ["a","a",…]                           29.25
 *     flat object      {"ab":1,…}                            22.39
 *     object chains    [{"a":{"a":…1…}},…]  d=1..62    43.77 – 48.14
 *     mixed chains     [[{"a":[…1…]}],…]    d=2..62    64.44 – 76.58
 *     ARRAY CHAINS     [[[…1…]],[[…1…]],…]  d=1        93.25
 *                                           d=2       109.00
 *                                           d=8       121.33
 *                                           d=32      126.83
 *                                           d=48      127.77
 *                                           d=62      128.23   <- the maximum
 *                                           d=63      127.85
 *
 * The array-chain family is the expensive one and it climbs with DEPTH, because
 * each level of `[` buys a whole node and a slot in the vector below it for two
 * source bytes, which is the densest tree-per-byte this grammar allows. It
 * peaks at 128.23 one level short of OE_JSON_MAX_DEPTH and dips at the cap
 * itself only because the element length divides the document differently
 * there. The ratio is stable in length: the same shape measures 128.205 at
 * 64 KiB, 128.198 at 256 KiB and 128.226 at 1 MiB.
 *
 * 256 is the next power of two above 128.23 — 99.6% of margin — and it makes
 * the division at OE_WS_MAX_FRAME_CLIENT exact. The old 128 is what a
 * 524,288-byte document of the worst shape needs to WITHIN 0.2%, which is to
 * say the promise it was supposed to secure failed by a fraction of a percent
 * and failed silently, with an OE_ENOMEM naming a constant of ours.
 *
 * BUDGET PER SOURCE BYTE IS NOT BYTES HANDED OUT, because the budget is what
 * refuses and an arena holds more than it hands out — its last chunk is taken
 * as large as the ceiling still allows. At the 524,288-byte cap, in an arena of
 * exactly OE_CLIENT_MSG_ARENA_MAX, the worst shape has 67,227,072 bytes handed
 * out to it (128.23 per source byte) while the arena reserved 133,693,888
 * (255.00). `V=1 tests/t_client` prints both, beside the same pair for the
 * cheaper `[[1],[1],…]` shape — 48,758,336 handed out, 93.00 per source byte —
 * so neither figure can be mistaken for the other and the gap between the two
 * shapes is visible rather than asserted.
 *
 * IT IS A MEASUREMENT AND NOT A PROOF. It is the worst of the shapes that were
 * tried, not the worst shape that exists — and the previous value of this
 * constant is the standing proof that the distinction is not pedantry. The
 * margin is what covers the difference, and tests/t_client.c parses a maximal
 * document of the worst shape found, through the same copy-then-parse sequence
 * a real call makes, so that the day somebody finds a worse one, a test fails
 * rather than a caller. Do not use it to size a SERVER's arena — see
 * OE_MSG_ARENA_FACTOR, which is a different number for a different promise, and
 * which says so. */
#define OE_JSON_ARENA_PER_BYTE    ((size_t) 256)

/* WORD SIZE, AND WHY AN OVER-BUDGET TEST CANNOT HARDCODE ITS SIZE. Every ratio
 * in the sweep above — 59.00 for dense integers, 128.23 for the worst shape — is
 * a 64-bit figure, because the arena cost of a parsed byte is dominated by two
 * structures that are pointer-scaled: sizeof(oe_json) (a kind, the two arena
 * guard fields, and a union whose largest member is two pointers and two size_t)
 * and sizeof(oe_json_member) (an oe_str and a pointer) — see wire/json.h. Halve
 * the word and both roughly halve, so the whole sweep roughly halves: the plan's
 * 32-bit measurement put the worst shape near 64.6 against this build's 128.23,
 * i.e. almost exactly a factor of sizeof(void*).
 *
 * OE_JSON_ARENA_PER_BYTE itself does NOT change: it is a fixed over-provisioning
 * factor a client multiplies a byte cap by, and 256 covers the 64-bit worst case
 * with room to spare, so it covers the cheaper 32-bit one too. What changes is a
 * TEST that means to send a document too big for a FIXED byte budget (t_conn.c's
 * OVER_BUDGET, t_client.c's too_big). The bytes needed to overrun a fixed budget
 * scale as 1 / cost-per-byte, so they scale as 1 / sizeof(void*): they must
 * DOUBLE on a 32-bit build. Both tests therefore derive their size from
 * sizeof(void*) rather than pin the 64-bit number — a hardcoded 64-bit size
 * leaves a 32-bit build UNDER budget, where the refusal never fires and the
 * answer is large enough that a naive drain loop spins on it. */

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
 * A MESSAGE'S BUDGET IS THIS CEILING AND NOT A FUNCTION OF THE MESSAGE, and
 * that is a decision with a measurement behind it rather than a corner nobody
 * turned. This file used to record, as OPEN, that a message ought to be given
 *
 *     min(OE_MSG_ARENA_MAX, OE_MSG_ARENA_FACTOR * msg_len + OE_MSG_ARENA_SLACK)
 *
 * evaluated at its OWN length, through a set-the-budget call on the arena from
 * `begin_message` in src/server/conn.c. It was built that way and measured, and
 * the formula's premise is false at a server. Three numbers, all from this tree:
 *
 *   1. A CEILING IS NOT A RESERVATION. An arena takes memory when something
 *      asks for it and never because of what it was permitted, so lowering a
 *      budget saves nothing at all — it only changes which messages are
 *      refused. t_arena.c's `a_ceiling_costs_nothing_until_it_is_used` holds
 *      two arenas 133 times apart at identical `reserved` for identical work.
 *
 *   2. THE ARENA HOLDS THE ANSWER TOO, AND NOTHING KNOWS ITS LENGTH IN ADVANCE.
 *      A 41-byte inbound frame answered with a 400,000-byte reply costs
 *      this arena 2,804,356 bytes: 68,399 times the message that asked for it,
 *      and 42 times what the formula would have allowed that message. Measured
 *      by t_conn.c's `the_message_arena_is_sized_by_the_answer_and_not_by_the
 *      _message`; tests/t_client.c drives the same shape over a real socket.
 *      Sizing a budget from the message sizes it from the SMALL direction.
 *
 *   3. NO SLOPE RESCUES IT. With the formula in place, the smallest
 *      OE_MSG_ARENA_FACTOR that keeps that exchange working is 31,983 —
 *      bisected, rebuilding at every step — at which a 52-byte frame is allowed
 *      1,728,652 bytes and the formula has already saturated this ceiling for
 *      every frame of 271 bytes or more. Every message this protocol carries is
 *      shorter than that. So the per-message budget would be the ceiling
 *      wherever it did not simply refuse, and it would still not be SAFE: the
 *      slope that rescued the test is a property of one caller's reply, not of
 *      any peer's message.
 *
 * What the formula was wanted for — bounding node amplification — the peer's
 * own length already bounds, because a parse cannot cost more than
 * OE_JSON_ARENA_PER_BYTE times its source text and this ceiling caps that in
 * turn. docs/MEMORY.md, under "What was open, and how it closed", is the long
 * form — and it is the long form on purpose: it ships, where the author's own
 * notes under reference/ do not, that directory being gitignored.
 *
 * ONE LINE OF THE OLD NOTE IS WORTH KEEPING, for anyone who revisits this: if a
 * length were ever used, it would have to be the REASSEMBLED message's and not
 * the first frame's. A legitimate 1 MiB message delivered as small continuation
 * frames would get a 64 KiB budget from its first fragment and be refused with
 * 1011 — our own budget, blamed on the peer.
 *
 * AND THE FACTOR OF 8 IS NOT A PARSE GUARANTEE, WHICH IS HALF OF WHY THE ABOVE
 * CAME OUT THE WAY IT DID. OE_JSON_ARENA_PER_BYTE is 256, thirty-two times
 * this, so a message that GOT `8 * msg_len` and happened to be shaped
 * like `[[1],[1],…]` would be refused by its own budget — which is the other
 * half of why the per-message form was measured and then not shipped. The gap
 * between the two constants is deliberate at a SERVER: a server owes
 * a stranger no parse, only a defined refusal (500 on HTTP, 1011 on the
 * WebSocket), and paying 128x for sixty-four unauthenticated connections is the
 * memory-exhaustion primitive this whole block exists to refuse. A CLIENT is
 * the other case — it advertises what it will read to a peer its operator
 * chose — and OE_WS_MAX_FRAME_CLIENT is that advertisement divided by the
 * measured 256 rather than by this 8. */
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
 * THE PRODUCT THIS PROGRAM ENFORCES, stated once so nobody has to derive it —
 * and it is stated in BYTES first, because the file asks you to multiply it out
 * and an earlier version of this block rounded OE_CONN_ARENA_MAX to 2.09 MiB
 * when it is 2.125, and so printed 666 MiB for a product that is 668:
 *
 *     worst-case resident = OE_MAX_CONNECTIONS x (OE_CONN_MSG_MAX + OE_CONN_ARENA_MAX)
 *                         = 64 x (8,716,288 + 2,228,224)
 *                         = 700,448,768 bytes
 *                         = 64 x (8.3125 MiB + 2.125 MiB) = 668 MiB
 *
 * and it is TRANSIENT, because both arenas are recycled when the connection
 * closes rather than merely reset. Before that recycle existed the same attack
 * measured 3.69 GB, retained after every peer had disconnected, from 63 MiB of
 * traffic. Neither number is a guess; both came off /proc/self/status.
 *
 * What it costs: a request whose PARSE TREE needs more than this is refused
 * with a 500 (HTTP) or 1011 (WebSocket) rather than answered. MEASURED, by
 * bisection against an arena of exactly this budget, over the same shape
 * families swept at OE_JSON_ARENA_PER_BYTE: a dense array of one-digit integers
 * stops at 131,074 bytes of source text, `[[1],[1],…]` at 87,244, and the worst
 * shape found — an array of `[` chains at depth 62 — at 67,536. An earlier
 * version of this note said "roughly 290 KB", derived from the 56-byte node
 * alone; that ignored the member vector, the 16-byte alignment and the arena's
 * chunk doubling, and it was optimistic by two to three times. A later one said
 * 87,241 was the worst shape, which was the same missing depth sweep that made
 * OE_JSON_ARENA_PER_BYTE too small, and was optimistic by 23%.
 *
 * SIXTY-SEVEN KILOBYTES IS THE MEASURED FLOOR AND 34,048 IS THE GUARANTEED ONE.
 * The measured figure is the worst of the shapes that were tried; the
 * shape-independent floor is this budget divided by OE_JSON_ARENA_PER_BYTE
 * (8,716,288 / 256), and that one holds for any document whatsoever. An
 * operator budgets against 34,048; a reader wondering what an ordinary payload
 * gets reads 67,536.
 *
 * SO THE 1 MiB BODY CAP IS NOT A PROMISE TO PARSE A MEGABYTE, and the
 * difference between the two kinds of cap is the lesson: OE_HTTP_MAX_BODY
 * bounds what a stranger may make this program READ, and this bounds what it
 * will build out of what it read. A server owes a stranger the first and not
 * the second, and answers the difference with a defined refusal. A CLIENT owes
 * the peer its operator chose both — which is why OE_WS_MAX_FRAME_CLIENT is
 * derived from its arena and OE_HTTP_MAX_BODY is not derived from this one.
 * Thirty-four kilobytes guaranteed, and sixty-seven for anything shaped like a
 * real payload, is still far above any action this protocol has been observed to
 * carry — the largest in tests/fixtures/reference-corpus.json is under 20 KB —
 * and far below what one stranger may command. That is the trade, and it is the
 * reason the factor is a named constant. */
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
 * on the way, and the budget has to cover the abandoned sizes AND the final
 * one. The abandoned sizes are a doubling sequence, so they sum to under twice
 * their largest, which is under twice OE_CLIENT_IN_MAX; the final allocation is
 * one more OE_CLIENT_IN_MAX on top. Hence three, not two.
 *
 * IT SAID TWO UNTIL THIS WAS MEASURED, AND TWO IS EXACTLY ONE ABANDONED COPY
 * SHORT. The derivation counted the intermediate sizes and forgot that the
 * buffer they were abandoned FOR also has to be paid for. The symptom was a
 * client that answered OE_ENOMEM ten bytes below its own advertised frame cap —
 * 524,278 bytes of payload accepted against the 524,288 it advertises, the ten
 * being the frame header that has to be resident beside the payload — which is
 * the same defect this file was just corrected for, four orders of magnitude
 * smaller and one layer down. Measured before and after against a live
 * `websockets` server, and pinned by
 * `a_read_buffer_can_actually_reach_its_own_ceiling` in tests/t_client.c, which
 * replays the growth loop rather than needing a peer to send half a megabyte.
 *
 * The waste is transient by construction: the client releases the whole arena
 * and starts small again the moment its buffer is empty, which is the same
 * reasoning as OE_CONN_MSG_KEEP below applied to a client. */
#define OE_CLIENT_SOCK_ARENA_MAX  (3 * OE_CLIENT_IN_MAX + ((size_t) 65536))

/* The other direction a client reads, and it has nothing to do with frames: an
 * HTTP response to one of the thirteen describing routes. It starts at
 * OE_CLIENT_IN_START like everything else here and grows to fit a declared
 * length, up to this.
 *
 * IT USED TO BE THE SERVER'S OWN TWO CAPS ADDED TOGETHER — 32 KiB + 1 MiB —
 * on the reasoning that a client which refused a response its peer was entitled
 * to send would be refusing bytes this very program will emit. That reasoning
 * was about the wrong resource, and it left the second transport exactly where
 * the WebSocket had been: a body of up to 1,081,344 bytes was READ and then
 * parsed into the same arena, so what a caller actually got back was whichever
 * inner cap its document's SHAPE reached first. Bisected over a real socket
 * through oe_client_get, one JSON body per response:
 *
 *                         largest accepted   first refused
 *     dense integers            749,778         749,779    OE_ENOMEM
 *     `[[1],[1],…]`             672,374         672,375    OE_ENOMEM
 *     `[` chains at depth 59    523,294         523,295    OE_ENOMEM
 *
 * Three shape-dependent numbers, none of them a number the caller was shown, and
 * all three OE_ENOMEM — which is the very defect the WebSocket division was
 * introduced to remove, surviving one transport over.
 *
 * SO IT IS NOW A CLIENT'S PROMISE AND NOT THE SERVER'S TWO CAPS ADDED UP: the
 * same OE_CLIENT_MSG_ARENA_MAX / OE_JSON_ARENA_PER_BYTE that OE_WS_MAX_MESSAGE
 * is, because both transports parse into the same arena and a cap that is not
 * bounded by the parse is not a cap. The third static assertion in
 * src/client/client.c is what holds it there. Re-bisected the same way, all
 * three shapes now stop at the same byte — 524,194 accepted, 524,195 refused,
 * OE_ETOOBIG — the 94 bytes of difference from this constant being the response
 * head that has to fit beside the body. A client's read cap is bounded by its
 * parse; a SERVER's is not, and OE_HTTP_MAX_BODY is deliberately still the
 * larger number — a server owes a stranger the read and not the parse, which is
 * the whole argument at OE_CONN_MSG_MAX.
 *
 * What it costs: nothing observed. The largest HTTP response body in
 * tests/fixtures/reference-corpus.json is GET /openapi.json at 17,082 bytes —
 * these routes carry a schema and a version string, and half a megabyte of one
 * is not a thing the reference has ever been seen to send. */
#define OE_CLIENT_HTTP_MAX        ((size_t) 524288)     /* 512 KiB */

/* The scratch arena oe_client_pump uses, and it is deliberately tiny: that call
 * reads CONTROL frames only, a control payload is at most 125 bytes (§5.5), and
 * a Pong is that plus a four-byte mask and a header. It is separate from the
 * message arena for one reason — a keepalive that invalidated the values the
 * caller is still reading would be unusable in the loop it exists for. */
#define OE_CLIENT_PUMP_ARENA_MAX  ((size_t) 4096)

/* One call's arena: the outbound frame, the reassembled inbound message, the
 * parse tree over it, and everything oe_result points at. A CEILING and not a
 * reservation — an ordinary exchange costs a few kilobytes — and it is
 * deliberately larger than a maximal message, because a document parses into
 * considerably more than its own length in nodes. Past this, the answer is one
 * OE_ENOMEM from the call rather than an OOM kill.
 *
 * IT IS THE NUMERATOR OF THE CLIENT'S ADVERTISED CAP, which is the direction
 * that matters and is the opposite of how it reads. This budget is not chosen
 * to fit OE_WS_MAX_MESSAGE; OE_WS_MAX_MESSAGE is chosen to fit this, by
 * dividing it by the measured OE_JSON_ARENA_PER_BYTE. Raise this and a client
 * may advertise more; lower it and it must advertise less. The static assertions
 * in src/client/client.c are what make that sentence enforceable rather than
 * aspirational, and MEASURED against this exact budget the worst shape found —
 * an array of maximal-depth `[` chains — parses at 1,046,808 bytes, 99.7% above
 * the 524,288 advertised, which is the margin the rounding to a power of two
 * buys.
 *
 * IT WAS 64 MiB, AND THE DOUBLING IS THE PRICE OF THE PROMISE. At 64 MiB and
 * the old OE_JSON_ARENA_PER_BYTE of 128 the division came out at exactly
 * 524,288 with no slack at all, so the static assertion passed while the promise
 * failed: measured, a 524,288-byte frame of the worst shape was refused with
 * OE_ENOMEM in an arena of exactly that budget (67,108,032 of 67,108,864 bytes
 * handed out), and the true ceiling for that shape was 523,404 bytes. The
 * alternative was to lower the advertised cap to 256 KiB, which refuses the
 * motivating case at the top of this file — the 403,316-byte single frame
 * measured against real uvicorn — and gives up the whole reason the number was
 * derived. So the numerator moved instead. It is a
 * CEILING and not a reservation — nothing allocates it, an ordinary exchange
 * costs a few kilobytes, and a handle that never meets a large message never
 * asks the allocator for more than its buffers — but it is the number an
 * embedder budgeting worst case must now use, and README.md's limitations
 * section and src/client/README.md say so. */
#define OE_CLIENT_MSG_ARENA_MAX   ((size_t) 134217728)  /* 128 MiB */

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
