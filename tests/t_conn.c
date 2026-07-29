/* t_conn.c — the framing predicates and the five-state machine, with no socket.
 *
 * WHAT THIS PROVES, AND WHY IT CAN. src/server/conn.c is split so that two
 * functions move bytes through a descriptor and one function decides what those
 * bytes mean. Every case below drives the second one: bytes go in through
 * oe__conn_feed, answers come out through oe__conn_pending, and not one of
 * them opens a port, waits for readiness, or takes a millisecond of wall clock.
 * The clock is an argument, so a five-second handshake deadline is tested in
 * no time at all.
 *
 * A connection does hold a descriptor, because it owns and closes one. The one
 * here is the write end of a pipe from src/wire/net.h and not one byte moves
 * through it — the state machine never touches a descriptor, which is the
 * property this file exists to demonstrate.
 *
 * The environment under test is tests/counter_env.h, the literal port of the
 * Python environment the captured corpus was recorded against, so an
 * observation frame here is the same shape a fixture pins.
 */

#include "counter_env.h"
#include "server/conn.h"
#include "t.h"
#include "wire/buf.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <string.h>

/* =============================================================================
 * 1. THE HTTP FRAMING PREDICATE — "is a whole request here yet?"
 * ========================================================================== */

#define REQ_HEALTH "GET /health HTTP/1.1\r\nHost: x\r\n\r\n"
#define REQ_STEP_HEAD                                                          \
    "POST /step HTTP/1.1\r\nHost: x\r\ncontent-type: application/json\r\n"      \
    "content-length: 26\r\n\r\n"
#define REQ_STEP_BODY "{\"action\":{\"amount\":2}}\r\n\r\n"

static void a_request_is_not_here_until_its_blank_line(void)
{
    static const char partial[] = "GET /health HTTP/1.1\r\nHost: x\r\n";
    oe_req_scan       s;

    memset(&s, 0, sizeof s);
    T_EQ_INT(oe__request_complete(&s, partial, sizeof partial - 1),
             OE_FRAMING_INCOMPLETE);
    T_EQ_INT(s.need, 0);

    memset(&s, 0, sizeof s);
    T_EQ_INT(oe__request_complete(&s, REQ_HEALTH, strlen(REQ_HEALTH)),
             OE_FRAMING_COMPLETE);
    /* `need` is what belongs to this request, and for a request with no body it
     * is the head — which is also how the upgrade path knows where the frames
     * begin. */
    T_EQ_INT(s.need, strlen(REQ_HEALTH));
    T_EQ_INT(s.head_len, strlen(REQ_HEALTH));
}

static void a_declared_body_is_waited_for(void)
{
    char        buf[512];
    oe_req_scan s;
    size_t      head = strlen(REQ_STEP_HEAD);
    size_t      i;

    memset(&s, 0, sizeof s);
    memcpy(buf, REQ_STEP_HEAD, head);
    memcpy(buf + head, REQ_STEP_BODY, strlen(REQ_STEP_BODY));

    /* The head alone is not the request: the answer is INCOMPLETE, and the
     * length of the whole thing is now known, which is what makes every
     * subsequent read cost one comparison. */
    T_EQ_INT(oe__request_complete(&s, buf, head), OE_FRAMING_INCOMPLETE);
    T_EQ_INT(s.need, head + 26);

    for (i = 1; i < 26; i++) {
        T_EQ_INT(oe__request_complete(&s, buf, head + i), OE_FRAMING_INCOMPLETE);
    }
    T_EQ_INT(oe__request_complete(&s, buf, head + 26), OE_FRAMING_COMPLETE);

    /* Bytes past the declared length are not part of this request. A pipelined
     * second one dies with the connection, which is half of why request
     * smuggling has nothing to work with here. */
    T_EQ_INT(oe__request_complete(&s, buf, head + strlen(REQ_STEP_BODY)),
             OE_FRAMING_COMPLETE);
    T_EQ_INT(s.need, head + 26);
}

static void the_scan_survives_one_byte_at_a_time(void)
{
    oe_req_scan s;
    size_t      n   = strlen(REQ_HEALTH);
    size_t      i;
    size_t      was = 0;

    memset(&s, 0, sizeof s);
    for (i = 1; i < n; i++) {
        T_EQ_INT(oe__request_complete(&s, REQ_HEALTH, i), OE_FRAMING_INCOMPLETE);
        /* The cursor only ever moves forward. Without it every read rescans
         * from byte zero and the PEER picks how many reads there are. */
        T_TRUE(s.scanned >= was);
        was = s.scanned;
    }
    T_EQ_INT(oe__request_complete(&s, REQ_HEALTH, n), OE_FRAMING_COMPLETE);
}

static void a_head_that_never_ends_is_refused(void)
{
    static char big[OE_HTTP_MAX_HEADER_BYTES + 64];
    oe_req_scan s;

    memset(&s, 0, sizeof s);
    memset(big, 'a', sizeof big);
    memcpy(big, "GET / HTTP/1.1\r\n", 16);
    T_EQ_INT(oe__request_complete(&s, big, sizeof big), OE_FRAMING_REFUSED);
}

static void a_malformed_request_is_complete_because_it_must_be_answered(void)
{
    /* Two Host headers: ambiguous framing, and a 400 the ROUTER composes. The
     * predicate's job is only to say that no further byte can change it. */
    static const char two_hosts[] = "GET /health HTTP/1.1\r\nHost: a\r\n"
                                    "Host: b\r\n\r\n";
    oe_req_scan       s;

    memset(&s, 0, sizeof s);
    T_EQ_INT(oe__request_complete(&s, two_hosts, sizeof two_hosts - 1),
             OE_FRAMING_COMPLETE);
}

/* =============================================================================
 * 2. THE WEBSOCKET FRAMING PREDICATE — "is a whole frame here yet?"
 * ========================================================================== */

static const unsigned char MASK[4] = { 0x37, 0xfa, 0x21, 0x3d };

/* A client frame, masked, exactly as a peer would send it. */
static oe_str client_frame(oe_arena *a, oe_ws_opcode op, bool fin, oe_str payload)
{
    oe_buf *b = oe_buf_new(a);

    oe_ws_write_frame(b, op, fin, payload, MASK);
    return oe_buf_str(b);
}

static void a_frame_header_alone_is_not_a_frame(void)
{
    oe_arena  *a = oe_arena_new(0, 65536);
    oe_str     f = client_frame(a, OE_WS_OP_TEXT, true, OE_STR("hello"));
    oe_ws_fail fail;
    size_t     len = 0;
    size_t     i;

    memset(&fail, 0, sizeof fail);
    T_EQ_INT(f.n, 2 + 4 + 5); /* two header bytes, the mask key, the payload */

    for (i = 0; i < f.n; i++) {
        T_EQ_INT(oe__ws_frame_complete(f.p, i, OE_WS_SERVER, &len, &fail),
                 OE_FRAMING_INCOMPLETE);
        T_EQ_INT(len, 0);
    }
    T_EQ_INT(oe__ws_frame_complete(f.p, f.n, OE_WS_SERVER, &len, &fail),
             OE_FRAMING_COMPLETE);
    T_EQ_INT(len, f.n);
    oe_arena_free(a);
}

static void the_extended_length_form_is_measured_the_same_way(void)
{
    oe_arena  *a    = oe_arena_new(0, 1u << 20);
    char      *body = (char *) oe_arena_alloc(a, 200);
    oe_str     f;
    oe_ws_fail fail;
    size_t     len = 0;

    memset(body, 'x', 200);
    f = client_frame(a, OE_WS_OP_TEXT, true, oe_str_of(body, 200));
    memset(&fail, 0, sizeof fail);

    /* 200 does not fit in seven bits, so the 126 form appears and the header
     * grows by two bytes. The predicate does not read any of that itself: it
     * asks the one function in the program allowed to look at a frame. */
    T_EQ_INT(f.n, 2 + 2 + 4 + 200);
    T_EQ_INT(oe__ws_frame_complete(f.p, f.n - 1, OE_WS_SERVER, &len, &fail),
             OE_FRAMING_INCOMPLETE);
    T_EQ_INT(oe__ws_frame_complete(f.p, f.n, OE_WS_SERVER, &len, &fail),
             OE_FRAMING_COMPLETE);
    T_EQ_INT(len, f.n);
    oe_arena_free(a);
}

static void an_unmasked_client_frame_is_refused_with_1002(void)
{
    /* RFC 6455 5.1: a client MUST mask. A server that accepts an unmasked frame
     * is a server a proxy can be taught to disagree with. */
    static const unsigned char raw[] = { 0x81, 0x02, 'h', 'i' };
    oe_ws_fail                 fail;
    size_t                     len = 0;

    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe__ws_frame_complete((const char *) raw, sizeof raw, OE_WS_SERVER,
                                   &len, &fail),
             OE_FRAMING_REFUSED);
    T_EQ_INT(fail.code, OE_WS_CLOSE_PROTOCOL);
}

static void a_frame_over_the_cap_is_refused_with_1009(void)
{
    /* The 64-bit length form, declaring one byte more than limits.h allows. The
     * bytes are not there and never will be; the refusal happens on the header
     * alone, which is the only way a cap can bound residency. */
    unsigned char  raw[14];
    oe_ws_fail     fail;
    size_t         len = 0;
    unsigned long long big = (unsigned long long) OE_WS_MAX_FRAME + 1;
    int            i;

    raw[0] = 0x81;
    raw[1] = 0xff; /* MASK set, length form 127 */
    for (i = 0; i < 8; i++) {
        raw[2 + i] = (unsigned char) ((big >> (56 - 8 * i)) & 0xffu);
    }
    memcpy(raw + 10, MASK, 4);
    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe__ws_frame_complete((const char *) raw, sizeof raw, OE_WS_SERVER,
                                   &len, &fail),
             OE_FRAMING_REFUSED);
    T_EQ_INT(fail.code, OE_WS_CLOSE_TOO_BIG);
}

/* =============================================================================
 * 3. THE STATE MACHINE
 *
 * One connection, driven by hand. `feed` puts bytes in, `drain` takes the
 * answer out and reports it, and neither of them is a system call.
 * ========================================================================== */

static int         g_active;
static oe_conn_cfg g_cfg;

typedef struct {
    oe_conn     c;
    oe_net_wake pipe; /* a descriptor to own, never to speak through */
    char        out[65536];
    size_t      out_n;
} peer;

static void peer_open_env(peer *p, int max_sessions, const oe_env *env)
{
    memset(p, 0, sizeof *p);
    g_active           = 0;
    g_cfg.env          = env;
    g_cfg.active_sessions = &g_active;
    g_cfg.max_sessions = max_sessions;
    g_cfg.trace        = false;
    g_cfg.log          = NULL;
    g_cfg.log_ctx      = NULL;

    T_EQ_INT(oe_net_wake_open(&p->pipe), OE_OK);
    T_EQ_INT(oe__conn_open(&p->c, p->pipe.wr, &g_cfg, 0), OE_OK);
    p->pipe.wr = -1; /* the connection owns it and will close it */
}

static void peer_open(peer *p, int max_sessions)
{
    peer_open_env(p, max_sessions, &OE_COUNTER_ENV);
}

static void peer_free(peer *p)
{
    oe__conn_release(&p->c);
    oe_net_wake_close(&p->pipe);
}

/* Deliver bytes and let the machine decide. `now` is a number, not a clock. */
static void feed(peer *p, oe_str bytes, int64_t now)
{
    T_EQ_INT(oe__conn_feed(&p->c, bytes.p, bytes.n), bytes.n);
    oe__conn_advance(&p->c, now);
}

/* Take everything the connection owes into the scratch, exactly as the socket
 * half would, and report whether the answer OUTRAN it.
 *
 * THE CLAMP COMES BEFORE THE ZERO-CHECK, and the order is load-bearing. `out` is
 * 64 KiB; once it is full, `room` is 0. With the two checks the other way round
 * — zero-check first — a connection that still owed bytes never terminated: the
 * clamp set the LOCAL `n` to 0 but oe__conn_wrote(0) consumed nothing, so the
 * next oe__conn_pending re-reported the connection's real, non-zero count, and
 * the loop spun forever on any answer larger than the scratch. Clamping first
 * turns that answer into a clean exit — `n` becomes 0, the zero-check breaks —
 * with `overflow` set so the caller can FAIL BY NAME instead of hanging.
 *
 * That answer is the connection-LIFETIME blind spot the byte diff cannot see:
 * every one of the captured exchanges is small, so no corpus case ever drove an
 * answer past this scratch, and the spin sat here uncaught until a test went
 * looking for it (an_answer_larger_than_the_drain_scratch_is_named_not_a_spin).
 * The `n > room` test is exact: it is true on some iteration if and only if the
 * whole answer exceeds sizeof out, and false for every answer that fits — so the
 * clamp is never taken, and drain() below is byte-for-byte its old self, on any
 * answer a passing case ever produced. */
static bool drain_core(peer *p, int64_t now)
{
    const char *q        = NULL;
    size_t      n        = 0;
    bool        overflow = false;

    p->out_n = 0;
    for (;;) {
        size_t room = sizeof p->out - p->out_n;

        oe__conn_pending(&p->c, &q, &n);
        if (n > room) { /* clamp FIRST — see the note above */
            n        = room;
            overflow = true;
        }
        if (n == 0) {
            break;
        }
        memcpy(p->out + p->out_n, q, n);
        p->out_n += n;
        oe__conn_wrote(&p->c, n);
    }
    oe__conn_advance(&p->c, now);
    return overflow;
}

/* The everyday drainer, used by every case that expects an answer to FIT. An
 * answer that does not is a NAMED failure here rather than a silent truncation
 * or (as it once was) a spin: a size-only test that expects a large answer reads
 * it with a bare pending/wrote discard loop (see BIG_ENV), not with this. */
static oe_str drain(peer *p, int64_t now)
{
    bool answer_outran_the_64_kib_drain_scratch = drain_core(p, now);
    T_TRUE(!answer_outran_the_64_kib_drain_scratch);
    return oe_str_of(p->out, p->out_n);
}

static bool contains(oe_str hay, const char *needle)
{
    size_t n = strlen(needle);
    size_t i;

    for (i = 0; n <= hay.n && i + n <= hay.n; i++) {
        if (memcmp(hay.p + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

/* A literal and its length, so that a wrong count cannot be mistaken for a
 * wrong answer. */
#define T_EQ_LIT(got, lit) T_EQ_MEM((got).p, (got).n, lit, sizeof(lit) - 1)

/* The payload of the first text frame in a server-to-client span. Servers do
 * not mask, so the payload starts right after the length. A span that begins
 * with a status line is a handshake with frames behind it, and the frames start
 * after the blank line. */
static oe_str first_text_payload(oe_str span)
{
    oe_ws_frame f;
    oe_ws_fail  fail;
    size_t      at = 0;

    if (span.n > 5 && memcmp(span.p, "HTTP/", 5) == 0) {
        while (at + 4 <= span.n && memcmp(span.p + at, "\r\n\r\n", 4) != 0) {
            at++;
        }
        at = (at + 4 <= span.n) ? at + 4 : span.n;
    }
    memset(&fail, 0, sizeof fail);
    while (at < span.n) {
        if (oe_ws_frame_parse(span.p + at, span.n - at, OE_WS_CLIENT, &f, &fail)
            != OE_OK) {
            break;
        }
        if (f.opcode == OE_WS_OP_TEXT) {
            return oe_str_of(span.p + at + f.header_len, f.payload_len);
        }
        at += f.header_len + f.payload_len;
    }
    return oe_str_empty();
}

static void an_http_request_is_answered_and_the_connection_ends(void)
{
    peer   p;
    oe_str said;

    peer_open(&p, 8);
    feed(&p, OE_STR(REQ_HEALTH), 0);
    T_EQ_INT(p.c.state, OE_CONN_HTTP_RESPONSE);

    said = drain(&p, 0);
    T_TRUE(contains(said, "HTTP/1.1 200 OK"));
    T_TRUE(contains(said, "{\"status\":\"healthy\"}"));
    /* There is no arrow back to READING_REQUEST. One exchange, one connection,
     * `connection: close`, and nothing for a smuggled second request to ride. */
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    peer_free(&p);
}

static void a_plain_get_on_a_websocket_route_is_a_404(void)
{
    peer   p;
    oe_str said;

    /* ws.h warns about exactly this: handing every failed upgrade check to the
     * refusal writer emits 400 where the reference emits 404. A request without
     * an Upgrade header is not a broken handshake, it is an ordinary request
     * for a path the HTTP router does not have. */
    peer_open(&p, 8);
    feed(&p, OE_STR("GET /ws HTTP/1.1\r\nHost: x\r\n\r\n"), 0);
    said = drain(&p, 0);
    T_TRUE(contains(said, "HTTP/1.1 404 Not Found"));
    peer_free(&p);
}

#define UPGRADE                                                                \
    "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade" \
    "\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"                      \
    "Sec-WebSocket-Version: 13\r\n\r\n"

static void an_upgrade_opens_a_session(void)
{
    peer   p;
    oe_str said;

    peer_open(&p, 8);
    feed(&p, OE_STR(UPGRADE), 0);
    T_EQ_INT(p.c.state, OE_CONN_WS_HANDSHAKE);

    said = drain(&p, 0);
    T_TRUE(contains(said, "HTTP/1.1 101 Switching Protocols"));
    /* RFC 6455 4.1's own example key and its own example answer. */
    T_TRUE(contains(said, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));
    /* CONF-12: no subprotocol is negotiated, so the header is absent. */
    T_TRUE(!contains(said, "Sec-WebSocket-Protocol"));

    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);
    T_EQ_INT(g_active, 1);
    /* GAP-08: the pre-upgrade deadline is REPLACED, not disarmed. An idle
     * WebSocket is a client between calls rather than a stalled handshake, so
     * it gets a much longer window — but a window, because a connection with no
     * deadline at all is a connection slot an unauthenticated peer holds
     * forever. See the four reproductions in section 4 below. */
    T_EQ_INT(p.c.deadline_ms, OE_WS_IDLE_MS);
    T_TRUE(!oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS));
    T_TRUE(oe__conn_expired(&p.c, 1000000));

    peer_free(&p);
    T_EQ_INT(g_active, 0); /* releasing the connection releases the session */
}

static void a_full_table_accepts_the_upgrade_and_refuses_in_a_frame(void)
{
    peer   p;
    oe_str said;
    oe_str frame;

    /* WART-10 / CONF-17. A tidier server would answer 503 and never speak
     * WebSocket; the reference accepts the upgrade first, and a client reads
     * active_sessions and max_sessions out of the frame that follows. */
    peer_open(&p, 2);
    g_active = 2;
    feed(&p, OE_STR(UPGRADE), 0);
    said = drain(&p, 0);

    T_TRUE(contains(said, "HTTP/1.1 101 Switching Protocols"));
    frame = first_text_payload(said);
    T_EQ_LIT(frame,
             "{\"type\":\"error\",\"data\":{\"message\":\"Server at capacity: "
             "2/2 sessions active. Cannot accept new connections.\",\"code\":"
             "\"CAPACITY_REACHED\",\"active_sessions\":2,\"max_sessions\":2}}");
    /* The frame, then the close, then the socket. */
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    T_TRUE(p.c.session == NULL);
    T_EQ_INT(g_active, 2); /* the refusal took no slot */
    peer_free(&p);
}

/* Open a connection and get it as far as WS_OPEN. */
static void peer_upgrade(peer *p)
{
    peer_open(p, 8);
    feed(p, OE_STR(UPGRADE), 0);
    (void) drain(p, 0);
    T_EQ_INT(p->c.state, OE_CONN_WS_OPEN);
}

static void a_session_accumulates_across_frames(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    said;

    peer_upgrade(&p);

    /* Two steps in one connection, which is the entire difference between this
     * transport and the HTTP mirror: `total` accumulates here and cannot
     * there. */
    feed(&p, client_frame(a, OE_WS_OP_TEXT, true,
                          OE_STR("{\"type\":\"step\",\"data\":{\"amount\":2}}")),
         0);
    said = drain(&p, 0);
    /* The envelope, exactly as the corpus pins it: `reward` passed through raw
     * (WART-03) and `metadata` hoisted because it is not empty (WART-02). */
    T_EQ_LIT(first_text_payload(said),
             "{\"type\":\"observation\",\"data\":{\"observation\":{\"metadata\":"
             "{\"steps\":1},\"total\":2,\"last_note\":\"\"},\"reward\":2.0,"
             "\"done\":false,\"metadata\":{\"steps\":1}}}");

    feed(&p, client_frame(a, OE_WS_OP_TEXT, true,
                          OE_STR("{\"type\":\"state\"}")),
         0);
    said = drain(&p, 0);
    /* WART-05: the WebSocket dumps the whole state object, `total` included,
     * where GET /state whitelists the two base fields. */
    T_EQ_LIT(first_text_payload(said),
             "{\"type\":\"state\",\"data\":{\"episode_id\":null,"
             "\"step_count\":1,\"total\":2}}");

    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);
    peer_free(&p);
    oe_arena_free(a);
}

static void a_close_message_is_answered_with_silence(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    said;

    /* CONF-18 / WART-11: no reply frame, then Close 1000 with an empty reason.
     * The whole answer is five bytes, and two of them are the code. */
    peer_upgrade(&p);
    feed(&p, client_frame(a, OE_WS_OP_TEXT, true, OE_STR("{\"type\":\"close\"}")),
         0);
    said = drain(&p, 0);
    T_EQ_LIT(said, "\x88\x02\x03\xe8");
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    peer_free(&p);
    oe_arena_free(a);
}

static void a_ping_is_answered_without_ending_the_message(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    said;

    peer_upgrade(&p);
    /* Half a message, then a Ping, then the rest. A server that answered the
     * Ping by abandoning the message being assembled would corrupt one every
     * time a heartbeat landed mid-frame — which is why the reader outlives a
     * single frame. */
    feed(&p, client_frame(a, OE_WS_OP_TEXT, false, OE_STR("{\"type\":\"st")), 0);
    feed(&p, client_frame(a, OE_WS_OP_PING, true, OE_STR("beat")), 0);
    said = drain(&p, 0);
    /* A Pong carrying the Ping's payload back (RFC 6455 5.5.2). The literal is
     * split because "\x04b" is one hex escape and not two bytes. */
    T_EQ_LIT(said, "\x8a\x04" "beat");

    feed(&p, client_frame(a, OE_WS_OP_CONT, true, OE_STR("ate\"}")), 0);
    said = drain(&p, 0);
    T_EQ_LIT(first_text_payload(said),
             "{\"type\":\"state\",\"data\":{\"episode_id\":null,"
             "\"step_count\":0,\"total\":0}}");
    peer_free(&p);
    oe_arena_free(a);
}

static void a_binary_message_is_refused_with_1003(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    said;

    /* MUST 8.A.12: text frames only. */
    peer_upgrade(&p);
    feed(&p, client_frame(a, OE_WS_OP_BIN, true, OE_STR("\x01\x02")), 0);
    said = drain(&p, 0);
    T_TRUE(said.n >= 4);
    T_EQ_INT((unsigned char) said.p[0], 0x88);
    T_EQ_INT((unsigned char) said.p[2], 0x03);
    T_EQ_INT((unsigned char) said.p[3], 0xeb); /* 1003 */
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    peer_free(&p);
    oe_arena_free(a);
}

static void the_handshake_deadline_closes_a_silent_peer(void)
{
    peer p;

    peer_open(&p, 8);
    T_TRUE(!oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS));
    /* Half a request buys no extension: the window is on the whole handshake,
     * not on the last byte, or a slow-loris merely has to breathe. */
    feed(&p, OE_STR("GET /health HTT"), 1);
    T_TRUE(oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS));
    peer_free(&p);
}

static void a_peer_that_stops_speaking_mid_request_is_dropped(void)
{
    peer p;

    peer_open(&p, 8);
    feed(&p, OE_STR("GET /health HTT"), 0);
    T_EQ_INT(p.c.state, OE_CONN_READING_REQUEST);
    T_TRUE(!oe__conn_finished(&p.c));

    /* What oe__conn_recv sets when the peer closes its end. Half a request is
     * not a request, and there is nothing to answer. */
    p.c.peer_done = true;
    oe__conn_advance(&p.c, 0);
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    T_TRUE(oe__conn_finished(&p.c));
    peer_free(&p);
}

static void readiness_follows_the_state(void)
{
    peer p;

    peer_open(&p, 8);
    /* Nothing to say, so: readable only. */
    T_EQ_INT(oe__conn_events(&p.c), OE_POLL_IN);

    T_EQ_INT(oe__conn_feed(&p.c, REQ_HEALTH, strlen(REQ_HEALTH)),
             strlen(REQ_HEALTH));
    oe__conn_advance(&p.c, 0);
    /* An answer is owed, and while one is owed nothing new is read: strict
     * lock-step is the protocol's shape and it bounds resident memory. */
    T_EQ_INT(oe__conn_events(&p.c), OE_POLL_IN | OE_POLL_OUT);

    (void) drain(&p, 0);
    p.c.peer_done = true;
    T_EQ_INT(oe__conn_events(&p.c), 0);
    T_TRUE(oe__conn_finished(&p.c));
    peer_free(&p);
}

/* =============================================================================
 * 4. THE FOUR THINGS THAT USED TO BE UNBOUNDED
 *
 * Every case below is a reproduction of a defect that shipped, written the way
 * the defect was found: an assertion about what the connection HOLDS or how
 * long it holds it, rather than about what it says. None of them needs a socket
 * either, which is the point — all four were invisible to a hermetic suite
 * until somebody asked the arena how big it was.
 * ========================================================================== */

/* A one-shot request with a large body, and the slot afterwards.
 *
 * WHAT WENT WRONG. oe__conn_close RESET both arenas, and a reset keeps every
 * chunk the arena ever took. The recycle that would have handed them back lived
 * only at the top of the NEXT message — and on the HTTP path there is no next
 * message, because every response says `connection: close`. So a slot that once
 * served a megabyte held it for the life of the process, sixty-four times over.
 * Measured on the real binary: 3.69 GB retained after every peer had gone. */
static void a_slot_gives_the_memory_back_when_the_peer_hangs_up(void)
{
    peer   p;
    size_t big_msg;
    size_t big_conn;
    size_t body_len = 200000;
    char  *body;
    oe_buf req;
    oe_arena *a = oe_arena_new(0, 1u << 20);

    peer_open(&p, 8);

    /* A body large enough to force both arenas well past their keep
     * thresholds: the input buffer grows in `a`, and the parse tree plus the
     * echoed diagnostic grow in `msg`. */
    body = (char *) oe_arena_alloc(a, body_len);
    memset(body, 'A', body_len);
    oe_buf_init(&req, a);
    oe_buf_put_cstr(&req, "POST /step HTTP/1.1\r\nHost: x\r\n"
                          "content-type: application/json\r\ncontent-length: ");
    /* 22 = the exact length of `{"action":{"note":"` plus `"}}` around it.
     * A content-length that does not match the bytes is a request the
     * framing predicate waits forever for, which is a slower way to fail
     * this test than the assertion it was written to make. */
    oe_buf_put_u64(&req, (uint64_t) (body_len + 22));
    oe_buf_put_cstr(&req, "\r\n\r\n{\"action\":{\"note\":\"");
    oe_buf_put_str(&req, oe_str_of(body, body_len));
    oe_buf_put_cstr(&req, "\"}}");
    T_TRUE(oe_buf_ok(&req));

    {
        const char *q = req.p;
        size_t      left = req.n;

        /* Fed in slices, exactly as a socket would deliver it: the buffer grows
         * once, when the declared length is known, and never again. */
        while (left > 0) {
            size_t took = oe__conn_feed(&p.c, q, left);

            if (took == 0) {
                break;
            }
            q += took;
            left -= took;
            oe__conn_advance(&p.c, 0);
        }
    }
    /* Not `drain`: its 64 KiB scratch cannot hold a 200 KB answer, and the
     * point here is the SIZE rather than the bytes. So the answer is discarded
     * the way a socket would take it, in whatever chunks are offered. */
    {
        const char *q = NULL;
        size_t      n = 0;

        for (;;) {
            oe__conn_pending(&p.c, &q, &n);
            if (n == 0) {
                break;
            }
            oe__conn_wrote(&p.c, n);
        }
    }
    T_EQ_INT(p.c.state, OE_CONN_HTTP_RESPONSE);

    big_msg  = oe_arena_reserved(p.c.msg);
    big_conn = oe_arena_reserved(p.c.a);
    /* Both really did grow: the input buffer in `a`, the echoed answer in
     * `msg`. Without this the assertions below would pass on a connection that
     * never allocated anything. */
    T_TRUE(big_conn > OE_CONN_ARENA_KEEP);
    T_TRUE(big_msg > OE_CONN_MSG_KEEP);

    /* THE ASSERTION. The peer hangs up; the slot must not still be holding its
     * peak. Both numbers go back under the thresholds wire/limits.h names. */
    oe__conn_close(&p.c);
    T_TRUE(oe_arena_reserved(p.c.msg) <= OE_CONN_MSG_KEEP);
    T_TRUE(oe_arena_reserved(p.c.a) <= OE_CONN_ARENA_KEEP);
    T_TRUE(oe_arena_reserved(p.c.a) < big_conn);
    T_TRUE(oe_arena_reserved(p.c.msg) < big_msg);

    peer_free(&p);
    oe_arena_free(a);
}

/* =============================================================================
 * THE COUNTEREXAMPLE THAT CLOSED THE PER-MESSAGE BUDGET QUESTION — a message
 * arena sized by the ANSWER and not by the message. docs/MEMORY.md, under
 * "What was open, and how it closed", is the shipped account of it.
 *
 * wire/limits.h used to record, as an open item, that a message SHOULD be given
 * `OE_MSG_ARENA_FACTOR * msg_len + OE_MSG_ARENA_SLACK` instead of the flat
 * per-connection ceiling it gets. The premise of that formula is that what one
 * message costs is a function of that message's length.
 *
 * It is not, and this case is why. The message arena holds the peer's message
 * AND the environment's answer, and on a server the answer is the large
 * direction: an environment returns an observation of whatever size its task
 * has, in reply to an action of thirty-five bytes. Only one of the two lengths
 * is known before the arena is used, and it is the small one.
 *
 * The environment below is the shape tests/t_client.c already forks a server
 * for, driven here with no socket at all so the number is visible.
 * ========================================================================== */

#define BIG_OBS_N ((size_t) 400000)

static char big_obs[BIG_OBS_N];

/* clang-format off */
static const oe_field BIG_ACTION_FIELDS[] = {
    { "amount", OE_F_INT, "1", NULL },
    OE_FIELDS_END
};
static const oe_field BIG_OBS_FIELDS[] = {
    { "blob", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

typedef struct {
    int64_t steps;
} big_state;

static oe_err big_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    ((big_state *) self)->steps = 0;
    oe_obj_set_str(out->fields, "blob", "");
    return OE_OK;
}

static oe_err big_step(void *self, const oe_json *action, oe_obs *out)
{
    (void) action;
    ((big_state *) self)->steps += 1;
    /* The whole point: the action said nothing about how large this would be. */
    oe_obj_set_strn(out->fields, "blob", big_obs, BIG_OBS_N);
    out->reward = OE_REWARD_INT(0);
    return OE_OK;
}

static oe_err big_state_fn(void *self, oe_json *out)
{
    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", ((big_state *) self)->steps);
    return OE_OK;
}

static const oe_env BIG_ENV = {
    .name               = "BigObservationEnvironment",
    .description        = "an observation far larger than the action",
    .task_env_name      = "big_env",
    .action_fields      = BIG_ACTION_FIELDS,
    .observation_fields = BIG_OBS_FIELDS,
    .state_size         = sizeof(big_state),
    .reset              = big_reset,
    .step               = big_step,
    .state              = big_state_fn
};

static void the_message_arena_is_sized_by_the_answer_and_not_by_the_message(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    frame;
    size_t    answered = 0;
    size_t    reserved;

    memset(big_obs, 'x', sizeof big_obs);

    peer_open_env(&p, 8, &BIG_ENV);
    feed(&p, OE_STR(UPGRADE), 0);
    (void) drain(&p, 0);
    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);

    frame = client_frame(a, OE_WS_OP_TEXT, true,
                         OE_STR("{\"type\":\"step\",\"data\":{\"amount\":1}}"));
    feed(&p, frame, 0);

    /* Not `drain`: its 64 KiB scratch cannot hold this answer, and the SIZE is
     * the assertion rather than the bytes. Nothing here advances the machine,
     * because the next advance would begin a new message and recycle the very
     * arena being measured. */
    for (;;) {
        const char *q = NULL;
        size_t      n = 0;

        oe__conn_pending(&p.c, &q, &n);
        if (n == 0) {
            break;
        }
        answered += n;
        oe__conn_wrote(&p.c, n);
    }
    reserved = oe_arena_reserved(p.c.msg);

    /* Thirty-five bytes in, four hundred thousand out. */
    T_TRUE(answered > BIG_OBS_N);

    /* THE ASSERTION. What this message cost the arena is not a small multiple
     * of the message — it is three orders of magnitude more, and the formula
     * that was once recorded as the budget a message SHOULD get would have
     * refused it with 1011: our own budget, blamed on a peer that asked for one
     * step. Nothing about `frame` predicts `reserved`, and nothing can, because
     * the number is a property of the environment. */
    T_TRUE(reserved > OE_MSG_ARENA_FACTOR * frame.n + OE_MSG_ARENA_SLACK);
    T_TRUE(reserved > (size_t) 1000 * frame.n);

    /* And it is still inside the ceiling a connection really gets, which is the
     * other half of why that ceiling is the right shape: it is the one number
     * that bounds an answer nobody can size in advance. */
    T_TRUE(reserved <= OE_CONN_MSG_MAX);

    peer_free(&p);
    oe_arena_free(a);
}

/* THE SPIN drain() USED TO TURN A BIG ANSWER INTO — the connection-lifetime bug
 * the byte diff cannot see. BIG_ENV answers BIG_OBS_N bytes to a 35-byte step;
 * capture that in a 64 KiB scratch and it overflows. Against the pre-fix order
 * (zero-check ahead of the clamp) this case HANGS: oe__conn_wrote(0) consumes
 * nothing while oe__conn_pending keeps re-offering the same bytes, and only a
 * wall-clock timeout ends it — witnessed on a 32-bit build, where OVER_BUDGET's
 * body slips under the parse budget and the un-refused answer is this large.
 * Against the fixed order the loop RETURNS, having filled the scratch exactly and
 * reported the overflow, which is what makes an oversized answer a named failure
 * rather than a hang. It drives the shared loop through drain_core so it can
 * assert the overflow it EXPECTS; the everyday drain() would (correctly) fail by
 * name on the same answer. The real assertion this case makes is that the line
 * below returns at all. */
static void an_answer_larger_than_the_drain_scratch_is_named_not_a_spin(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    bool      overflow;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    memset(big_obs, 'x', sizeof big_obs);

    peer_open_env(&p, 8, &BIG_ENV);
    feed(&p, OE_STR(UPGRADE), 0);
    (void) drain(&p, 0); /* the 101 handshake, which fits */
    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);

    feed(&p, client_frame(a, OE_WS_OP_TEXT, true,
                          OE_STR("{\"type\":\"step\",\"data\":{\"amount\":1}}")),
         0);

    overflow = drain_core(&p, 0);   /* old order: never returns from here */
    T_TRUE(overflow);               /* the answer outran the scratch, and it said so */
    T_TRUE(p.out_n == sizeof p.out); /* it filled the scratch, then STOPPED */

    peer_free(&p);
    oe_arena_free(a);
}

/* An upgraded connection that says nothing.
 *
 * WHAT WENT WRONG. advance_handshake set `deadline_ms = 0`, and 0 means "no
 * deadline". A /ws socket at least consumed a session slot; a /mcp socket
 * consumed neither, so sixty-four of them from one client took every connection
 * slot permanently and GET /health stopped answering for the life of the
 * process. Measured, with ~150 bytes per socket and nothing sent afterwards. */
static void an_upgraded_connection_that_says_nothing_is_reaped(void)
{
    peer p;

    peer_upgrade(&p);
    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);

    /* Armed, not disarmed. */
    T_TRUE(p.c.deadline_ms != 0);
    T_TRUE(!oe__conn_expired(&p.c, OE_WS_IDLE_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_WS_IDLE_MS));
    peer_free(&p);
}

/* An /mcp socket that has never spoken gets the SHORTER window, because it
 * holds nothing at all — no session, no environment instance, and no place in
 * any cap but the connection cap. Its first frame promotes it to the ordinary
 * idle window, so a real MCP client is not punished for thinking. Measured on
 * the real binary: 64 silent /mcp upgrades deny service for under seven seconds
 * with this line and for twenty without it. */
#define UPGRADE_MCP                                                            \
    "GET /mcp HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade" \
    "\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"                      \
    "Sec-WebSocket-Version: 13\r\n\r\n"

static void a_stateless_upgrade_that_says_nothing_gets_the_shorter_window(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;

    peer_open(&p, 8);
    feed(&p, OE_STR(UPGRADE_MCP), 0);
    (void) drain(&p, 0);
    T_EQ_INT(p.c.state, OE_CONN_WS_OPEN);
    T_EQ_INT(p.c.route, OE_ROUTE_WS_MCP);
    T_EQ_INT(g_active, 0); /* it took no session slot, which IS the problem */

    T_TRUE(!oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_HANDSHAKE_TIMEOUT_MS));

    /* One word, and it is an ordinary connection with the ordinary window. */
    feed(&p, client_frame(a, OE_WS_OP_TEXT, true,
                          OE_STR("{\"jsonrpc\":\"2.0\",\"id\":1,"
                                 "\"method\":\"initialize\"}")),
         100);
    (void) drain(&p, 100);
    T_TRUE(!oe__conn_expired(&p.c, 100 + OE_WS_IDLE_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, 100 + OE_WS_IDLE_MS));
    peer_free(&p);
    oe_arena_free(a);
}

/* ... and one that SPEAKS keeps its socket, which is the other half — while one
 * that only breathes does not, which is the half this test used to have
 * backwards.
 *
 * It asserted that a Ping put the clock back, on the reasoning that a client
 * with its own heartbeat is trying hardest to stay. The reasoning is wrong for
 * the resource involved: a /ws socket holds one of only OE_MAX_SESSIONS session
 * slots, and a Ping is six bytes that say nothing except "still here", which is
 * exactly what a peer holding a slot for free wants to say. MEASURED against
 * build/san/bin/counter with the old rule: eight /ws sockets sending one Ping
 * every fifteen seconds held all eight slots indefinitely at about three bytes
 * a second, and an honest client attempting an episode at t=0/15/30/45/60 s got
 * `{"code":"CAPACITY_REACHED","active_sessions":8,"max_sessions":8}` and a
 * Close every single time.
 *
 * THE COST OF THE FIX, STATED: a client that means to keep a /ws socket must
 * now send a DATA frame inside OE_WS_IDLE_MS. A heartbeat is no longer enough,
 * and an agent that thinks for longer than twenty seconds between steps must
 * raise that constant. That is the trade — a cap a heartbeat can hold open is
 * not a cap. */
static void a_data_frame_puts_the_idle_clock_back_and_a_ping_does_not(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;

    peer_upgrade(&p); /* upgraded at t=0, so the deadline is OE_WS_IDLE_MS */

    /* The Ping is still ANSWERED — §5.5.2 owes a Pong and the reader writes it
     * — and it buys no time at all: the deadline is the one the upgrade armed. */
    feed(&p, client_frame(a, OE_WS_OP_PING, true, OE_STR("beat")), 15000);
    (void) drain(&p, 15000);
    T_TRUE(!oe__conn_expired(&p.c, OE_WS_IDLE_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_WS_IDLE_MS));

    /* A data frame is the conversation, and it does put the clock back. */
    feed(&p, client_frame(a, OE_WS_OP_TEXT, true,
                          OE_STR("{\"type\":\"step\",\"data\":{\"amount\":1}}")),
         15000);
    (void) drain(&p, 15000);
    T_TRUE(!oe__conn_expired(&p.c, 15000 + OE_WS_IDLE_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, 15000 + OE_WS_IDLE_MS));
    peer_free(&p);
    oe_arena_free(a);
}

/* A fragmented message that never sends FIN.
 *
 * WHAT WENT WRONG. advance_ws calls begin_message only when `!c->in_msg`, so a
 * message that never finishes keeps `in_msg` true forever and its reassembly
 * buffer is never reclaimed. With the deadline disarmed there was nothing else
 * to stop it: measured, 40 sockets sending 8 MB of continuations each held
 * 620 MB ten seconds after they went quiet, and would have held it forever.
 * Two things bound it now — a shorter clock here, and OE_WS_MAX_MESSAGE_SERVER
 * on the size. */
static void a_message_that_never_finishes_gets_the_shorter_clock(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;

    peer_upgrade(&p);
    feed(&p, client_frame(a, OE_WS_OP_TEXT, false, OE_STR("{\"type\":\"st")), 0);
    /* `ws.in_message` and not `in_msg`: the first is the RFC's fragmentation
     * state, which is what decides the clock, and the second is this file's
     * "an arena is in use, do not reset it" flag, which goes back to true the
     * moment the next message begins. Only the first means "half a message is
     * parked in a buffer". */
    T_TRUE(p.c.ws.in_message);

    /* Assembly, not idle: a peer holding a reassembly buffer is not resting. */
    T_TRUE(!oe__conn_expired(&p.c, OE_WS_ASSEMBLY_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_WS_ASSEMBLY_MS));
    T_TRUE(OE_WS_ASSEMBLY_MS < OE_WS_IDLE_MS);

    /* Finishing it puts the connection back on the ordinary idle clock. */
    feed(&p, client_frame(a, OE_WS_OP_CONT, true, OE_STR("ate\"}")), 0);
    (void) drain(&p, 0);
    T_TRUE(!p.c.ws.in_message);
    T_TRUE(!oe__conn_expired(&p.c, OE_WS_IDLE_MS - 1));
    T_TRUE(oe__conn_expired(&p.c, OE_WS_IDLE_MS));
    peer_free(&p);
    oe_arena_free(a);
}

/* Nothing is written after our own Close.
 *
 * WHAT WENT WRONG. Three sites composed a Close directly onto `out` without
 * telling the reader, so `sent_close` stayed false and the reader's Pong guard
 * — which is exactly that flag — never fired. A peer that pipelined Pings
 * behind its data frame got Pongs appended AFTER our goodbye, which is us
 * breaking §5.5.1 in our own closing handshake, and it is a ~1:1 amplifier
 * besides. */
static void nothing_follows_our_own_close_frame(void)
{
    oe_arena *a = oe_arena_new(0, 65536);
    peer      p;
    oe_str    said;
    size_t    at    = 0;
    int       close_frames = 0;
    int       after_close  = 0;

    peer_upgrade(&p);

    /* One message that ends the session, and two Pings pipelined behind it in
     * the SAME read — which is what a peer does when it is not waiting. */
    feed(&p, client_frame(a, OE_WS_OP_TEXT, true, OE_STR("{\"type\":\"close\"}")), 0);
    feed(&p, client_frame(a, OE_WS_OP_PING, true, OE_STR("a")), 0);
    feed(&p, client_frame(a, OE_WS_OP_PING, true, OE_STR("b")), 0);
    said = drain(&p, 0);

    while (at < said.n) {
        oe_ws_frame f;
        oe_ws_fail  fail;

        memset(&fail, 0, sizeof fail);
        if (oe_ws_frame_parse(said.p + at, said.n - at, OE_WS_CLIENT, &f, &fail)
            != OE_OK) {
            break;
        }
        if (f.opcode == OE_WS_OP_CLOSE) {
            close_frames++;
        } else if (close_frames > 0) {
            after_close++;
        }
        at += f.header_len + f.payload_len;
    }
    T_EQ_INT(close_frames, 1); /* exactly one, never two */
    T_EQ_INT(after_close, 0);  /* and not one byte behind it */
    peer_free(&p);
    oe_arena_free(a);
}

static void a_shutdown_says_1001_before_it_hangs_up(void)
{
    peer   p;
    oe_str said;

    peer_upgrade(&p);
    oe__conn_going_away(&p.c, 0);
    said = drain(&p, 0);
    T_TRUE(said.n >= 4);
    T_EQ_INT((unsigned char) said.p[0], 0x88);
    T_EQ_INT((unsigned char) said.p[2], 0x03);
    T_EQ_INT((unsigned char) said.p[3], 0xe9); /* 1001 going away */
    T_EQ_INT(p.c.state, OE_CONN_CLOSING);
    peer_free(&p);
}

/* =============================================================================
 * A STRANGER OVER THE PARSE BUDGET IS OWED WORDS, NOT A CLOSED SOCKET
 *
 * wire/limits.h justifies OE_CONN_MSG_MAX — the whole flat-ceiling trade — with
 * the sentence "a server owes a stranger no parse, only a defined refusal (500
 * on HTTP, 1011 on the WebSocket)". That sentence was false for as long as it
 * had been written, and the reason is one line: `c->out` is built on `c->msg`,
 * the arena the parse just exhausted, and `oe_buf_clear` clears a length rather
 * than a latch. So the refusal was composed into a dead buffer and the peer got
 * zero bytes. MEASURED against build/rel/bin/counter over a real socket: a
 * `POST /step` of 100,037 bytes got NO REPLY and a closed socket, and so did
 * 87,037, 500,037 and a 200,039-byte dense array.
 *
 * These two cases are what stops it coming back. They assert BYTES CAME OUT
 * first, because that is the part that was missing, and only then which bytes.
 * ========================================================================== */

/* A dense array of one-digit integers, `want` bytes exactly. Cheap per byte —
 * 59 bytes of arena per source byte on a 64-bit build, about half that on a
 * 32-bit one, the least expensive family measured on either — which is the
 * point: if even THIS shape exhausts the budget at a legal length, the refusal
 * path is reachable by anything. (The halving is why OVER_BUDGET below scales
 * with sizeof(void*).) */
static oe_str dense_array(oe_arena *a, size_t want)
{
    oe_buf b;
    bool   first = true;

    oe_buf_init(&b, a);
    oe_buf_put_char(&b, '[');
    while (oe_buf_len(&b) + (first ? 0u : 1u) + 1u + 1u <= want) {
        if (!first) {
            oe_buf_put_char(&b, ',');
        }
        oe_buf_put_char(&b, '1');
        first = false;
    }
    while (oe_buf_len(&b) + 1 < want) {
        oe_buf_put_char(&b, ' ');
    }
    oe_buf_put_char(&b, ']');
    return oe_buf_ok(&b) ? oe_buf_str(&b) : oe_str_empty();
}

/* An array of short `[` chains, `want` bytes exactly and WS_CHAIN_DEPTH deep.
 *
 * The WebSocket path needs this where the HTTP path uses the dense array above,
 * and the reason is the frame cap. A single inbound frame is capped at
 * OE_WS_MAX_FRAME (256 KiB), and on a 32-bit build the cheapest shape cannot
 * cost enough INSIDE that cap to overrun OE_CONN_MSG_MAX: measured, a maximal
 * dense frame reserves ~7.7 MB against the 8.31 MB budget and FITS. A few levels
 * of nesting buy a whole node and a slot per two source bytes, dense enough that
 * even the halved 32-bit cost clears the budget well under the frame cap.
 * WS_CHAIN_DEPTH is 8 for two reasons at once: deep enough for that, and shallow
 * enough that the step envelope's four object levels plus this stay clear of
 * OE_JSON_MAX_DEPTH — a document that trips the depth cap would be refused for
 * the wrong reason. Mirrors chain_doc in tests/t_client.c, which sweeps depth. */
#define WS_CHAIN_DEPTH ((size_t) 8)

static oe_str deep_array(oe_arena *a, size_t want)
{
    oe_buf b;
    size_t elem  = 2 * WS_CHAIN_DEPTH + 1; /* '[' x d, '1', ']' x d */
    bool   first = true;
    size_t k;

    oe_buf_init(&b, a);
    oe_buf_put_char(&b, '[');
    while (oe_buf_len(&b) + (first ? 0u : 1u) + elem + 1u <= want) {
        if (!first) {
            oe_buf_put_char(&b, ',');
        }
        for (k = 0; k < WS_CHAIN_DEPTH; k++) {
            oe_buf_put_char(&b, '[');
        }
        oe_buf_put_char(&b, '1');
        for (k = 0; k < WS_CHAIN_DEPTH; k++) {
            oe_buf_put_char(&b, ']');
        }
        first = false;
    }
    while (oe_buf_len(&b) + 1 < want) {
        oe_buf_put_char(&b, ' ');
    }
    oe_buf_put_char(&b, ']');
    return oe_buf_ok(&b) ? oe_buf_str(&b) : oe_str_empty();
}

/* The connection's read buffer grows once, to meet a declared length, so a
 * request larger than OE_CONN_HEAD_CAP arrives over several feeds exactly as it
 * would over several reads. */
static void feed_all(peer *p, oe_str bytes, int64_t now)
{
    size_t at = 0;

    while (at < bytes.n) {
        size_t took = oe__conn_feed(&p->c, bytes.p + at, bytes.n - at);

        T_TRUE(took > 0);
        if (took == 0) {
            return;
        }
        at += took;
        oe__conn_advance(&p->c, now);
    }
}

/* 200,000 bytes of dense integers needs about 11.8 MB of parse tree against the
 * 8.31 MiB one connection may have — over the budget by a comfortable margin at
 * the CHEAPEST shape, and a quarter of what OE_HTTP_MAX_BODY permits a stranger
 * to send.
 *
 * DERIVED FROM sizeof(void*), NOT PINNED AT 200,000, because that 11.8 MB is a
 * 64-bit figure. The per-source-byte parse cost is pointer-scaled and halves on
 * a 32-bit build (wire/limits.h, beside OE_JSON_ARENA_PER_BYTE), while the budget
 * this must overrun — OE_CONN_MSG_MAX — is a fixed byte count. So the bytes
 * needed to clear it must DOUBLE when the word halves, and 8 / sizeof(void*) is
 * exactly that multiplier: 1 on a 64-bit build (200,000) and 2 on a 32-bit one
 * (400,000), each producing the same ~11.8 MB tree against the same ceiling. Pin
 * the 64-bit number instead and `gcc -m32` sends a body that fits: no refusal
 * fires, the un-refused answer overruns drain's scratch, and the test that was
 * supposed to see a 500/1011 hangs on it instead. */
#define OVER_BUDGET ((size_t) 200000 * 8 / sizeof(void *))

/* The WebSocket path's over-budget size: SMALLER than OVER_BUDGET because it must
 * fit one frame (OE_WS_MAX_FRAME), and paired with deep_array rather than the
 * dense one because the cheapest shape cannot overrun the budget inside a frame
 * on a 32-bit build. Same sizeof(void*) derivation — 100,000 bytes on a 64-bit
 * build, 200,000 on a 32-bit one — MEASURED to overrun (1011) and to stay under
 * the frame cap on both. */
#define OVER_BUDGET_WS ((size_t) 100000 * 8 / sizeof(void *))

static void a_body_over_the_parse_budget_is_refused_in_words_on_http(void)
{
    oe_arena *a = oe_arena_new(0, 4u << 20);
    peer      p;
    oe_buf    req;
    oe_buf    body;
    oe_str    said;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    oe_buf_init(&body, a);
    oe_buf_put_cstr(&body, "{\"amount\":");
    oe_buf_put_str(&body, dense_array(a, OVER_BUDGET));
    oe_buf_put_cstr(&body, "}");
    T_TRUE(oe_buf_ok(&body));

    oe_buf_init(&req, a);
    oe_buf_put_cstr(&req, "POST /step HTTP/1.1\r\nHost: x\r\n"
                          "content-type: application/json\r\ncontent-length: ");
    oe_buf_put_i64(&req, (int64_t) oe_buf_len(&body));
    oe_buf_put_cstr(&req, "\r\n\r\n");
    oe_buf_put_str(&req, oe_buf_str(&body));
    T_TRUE(oe_buf_ok(&req));

    peer_open(&p, 8);
    feed_all(&p, oe_buf_str(&req), 0);
    said = drain(&p, 0);

    /* THE ASSERTION THAT WAS FAILING SILENTLY. */
    T_TRUE(said.n > 0);
    T_TRUE(contains(said, "HTTP/1.1 500 Internal Server Error"));
    /* WART-19's 500 is text/plain and carries a body, so a client is not left
     * to parse an empty document as JSON. */
    T_TRUE(contains(said, "content-type: text/plain"));
    peer_free(&p);
    oe_arena_free(a);
}

static void a_message_over_the_parse_budget_is_refused_in_words_on_ws(void)
{
    oe_arena  *a = oe_arena_new(0, 4u << 20);
    peer       p;
    oe_buf     msg;
    oe_str     said;
    oe_ws_frame f;
    oe_ws_fail  fail;
    size_t      at = 0;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    peer_upgrade(&p);
    (void) drain(&p, 0); /* the 101 */

    oe_buf_init(&msg, a);
    oe_buf_put_cstr(&msg, "{\"type\":\"step\",\"data\":{\"action\":{\"n\":");
    oe_buf_put_str(&msg, deep_array(a, OVER_BUDGET_WS));
    oe_buf_put_cstr(&msg, "}}}");
    T_TRUE(oe_buf_ok(&msg));
    /* One frame, under OE_WS_MAX_FRAME, so the framing layer is not what refuses:
     * the budget is. This is exactly why the shape is deep_array and not the
     * dense one — under this cap, on a 32-bit word, only the costlier shape
     * overruns the budget. */
    T_TRUE(oe_buf_len(&msg) < OE_WS_MAX_FRAME);

    feed_all(&p, client_frame(a, OE_WS_OP_TEXT, true, oe_buf_str(&msg)), 0);
    said = drain(&p, 0);

    T_TRUE(said.n > 0);
    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe_ws_frame_parse(said.p, said.n, OE_WS_CLIENT, &f, &fail), OE_OK);
    T_EQ_INT(f.opcode, OE_WS_OP_CLOSE);
    /* 1011 is "our end failed", which is the truth: the peer's document was
     * legal and this server's budget was not big enough for it. */
    at = f.header_len;
    T_TRUE(f.payload_len >= 2);
    T_EQ_INT((unsigned char) said.p[at], 0x03);
    T_EQ_INT((unsigned char) said.p[at + 1], 0xf3); /* 1011 */
    peer_free(&p);
    oe_arena_free(a);
}

/* =============================================================================
 * 5. FAULT INJECTION — every ENOMEM site on the real path, refused in words
 *
 * NEXT item 19. The two cases just above
 * (a_body_over_the_parse_budget_is_refused_in_words_on_http and its WebSocket
 * twin) prove the refusal path fires when a PEER overruns the budget with one
 * enormous document. But that reaches rearm_for_refusal at a single allocation
 * site — the last one, where the oversized parse tree finally clears
 * OE_CONN_MSG_MAX — and the bug that helper fixes (a 500 or a 1011 composed into
 * the arena that just refused, so the peer gets a bare FIN) could hide at any of
 * the hundred-odd OE_ENOMEM sites a request walks on the way there.
 *
 * So this sweep fails them ONE AT A TIME. OE_ARENA_FAIL_AFTER (src/wire/arena.c)
 * makes the nth message-arena allocation return NULL exactly as an out-of-memory
 * system would; the sweep walks n from 1 up the whole answer and asserts, at
 * every n, that the peer got a WHOLE refusal — a 500 whose body length matches
 * its Content-Length, a complete 1011 Close frame — and never a truncated answer
 * that a latch let escape half-built. The injection is scoped to c->msg, the
 * arena the answer is composed in, so it steps over the connection arena's input
 * buffer (grown before the answer, and not where this bug lives) and lands only
 * on the sites a peer's own document can exhaust.
 *
 * The loop finds its own end: past the last allocation the round makes, the
 * injection never fires, the answer is the ordinary 200 or observation, and the
 * sweep stops. Revert rearm_for_refusal and every n here fails on a zero-byte
 * answer — the single-n assertion the two cases above make, made at every one.
 *
 * No T_ macro runs inside the per-n loop, on purpose: a sweep of hundreds of
 * rounds contributes a fixed handful of checks, not one per allocation, so the
 * pinned check sum does not move with a codec's allocation count.
 * ========================================================================== */

#define FAILREQ_HTTP                                                           \
    "POST /step HTTP/1.1\r\nHost: x\r\n"                                        \
    "content-type: application/json\r\ncontent-length: 23\r\n\r\n"             \
    "{\"action\":{\"amount\":2}}"

#define FAILMSG_WS "{\"type\":\"step\",\"data\":{\"amount\":2}}"

typedef enum { OE_RR_REFUSAL = 0, OE_RR_NORMAL, OE_RR_BAD } oe_rr;

/* The Content-Length a response declares, or -1 if it declares none. The writer
 * emits it lowercased with one following space (src/wire/http.c), which is all
 * this has to find. */
static long http_content_length(const char *p, size_t head_n)
{
    static const char key[] = "content-length: ";
    size_t            klen  = sizeof key - 1;
    size_t            i;

    for (i = 0; i + klen <= head_n; i++) {
        if (memcmp(p + i, key, klen) == 0) {
            size_t j = i + klen;
            long   v = 0;

            if (j >= head_n || p[j] < '0' || p[j] > '9') {
                return -1;
            }
            for (; j < head_n && p[j] >= '0' && p[j] <= '9'; j++) {
                v = v * 10 + (p[j] - '0');
            }
            return v;
        }
    }
    return -1;
}

/* The status of a WHOLE HTTP response, or 0 if it is not whole. Whole is a
 * status line, a blank line, and a body whose length is exactly the
 * Content-Length the head declared — so a truncated-but-valid frame, the thing
 * this sweep forbids, returns 0 here, its body short of its own header. */
static int http_whole_status(oe_str said)
{
    size_t i;
    size_t hdr_end = 0;
    long   clen;
    int    status;

    if (said.n < 12 || memcmp(said.p, "HTTP/1.1 ", 9) != 0) {
        return 0;
    }
    for (i = 9; i < 12; i++) {
        if (said.p[i] < '0' || said.p[i] > '9') {
            return 0;
        }
    }
    status = (said.p[9] - '0') * 100 + (said.p[10] - '0') * 10 + (said.p[11] - '0');

    for (i = 0; i + 4 <= said.n; i++) {
        if (memcmp(said.p + i, "\r\n\r\n", 4) == 0) {
            hdr_end = i + 4;
            break;
        }
    }
    if (hdr_end == 0) {
        return 0; /* no blank line: the head itself is truncated */
    }
    clen = http_content_length(said.p, i);
    if (clen < 0 || hdr_end + (size_t) clen != said.n) {
        return 0; /* body short of, or past, its declared length */
    }
    return status;
}

/* Walk every frame in a server->client span. Reports whether all of them parse
 * WHOLE (nothing truncated, consumed cleanly to the end), the first opcode, and
 * the Close code if a Close is present (-1 none, 0 a code-less one). */
static bool ws_span_whole(oe_str span, int *close_code, int *first_op)
{
    size_t at = 0;

    *close_code = -1;
    *first_op   = -1;
    while (at < span.n) {
        oe_ws_frame f;
        oe_ws_fail  fail;

        memset(&fail, 0, sizeof fail);
        if (oe_ws_frame_parse(span.p + at, span.n - at, OE_WS_CLIENT, &f, &fail)
            != OE_OK) {
            return false; /* a partial or broken frame */
        }
        if (*first_op < 0) {
            *first_op = (int) f.opcode;
        }
        if (f.opcode == OE_WS_OP_CLOSE) {
            *close_code = (f.payload_len >= 2)
                ? (((int) (unsigned char) span.p[at + f.header_len] << 8)
                   | (int) (unsigned char) span.p[at + f.header_len + 1])
                : 0;
        }
        at += f.header_len + f.payload_len;
    }
    return at == span.n;
}

/* Set up a bare connection on a pipe descriptor it will own — no T_ macros, so
 * the sweep above stays free of them. `wake` is neutralised on success. */
static oe_err fault_conn_open(oe_conn *c, oe_conn_cfg *cfg, int *active,
                              oe_net_wake *wake, const oe_env *env)
{
    memset(cfg, 0, sizeof *cfg);
    *active              = 0;
    cfg->env             = env;
    cfg->active_sessions = active;
    cfg->max_sessions    = 8;

    if (oe_net_wake_open(wake) != OE_OK) {
        return OE_ENOMEM;
    }
    if (oe__conn_open(c, wake->wr, cfg, 0) != OE_OK) {
        oe_net_wake_close(wake);
        return OE_ENOMEM;
    }
    wake->wr = -1; /* the connection owns and will close it */
    return OE_OK;
}

/* Drain everything owed into `buf`, exactly as the socket half would, and settle
 * the machine. The answers here — a step observation, a 500, a 1011 — are all
 * tiny, so the buffer bound is a safety net rather than a case under test. */
static size_t fault_drain(oe_conn *c, char *buf, size_t cap)
{
    size_t used = 0;

    for (;;) {
        const char *q = NULL;
        size_t      k = 0;

        oe__conn_pending(c, &q, &k);
        if (k == 0 || used + k > cap) {
            break;
        }
        memcpy(buf + used, q, k);
        used += k;
        oe__conn_wrote(c, k);
    }
    oe__conn_advance(c, 0);
    return used;
}

/* One HTTP /step round with the nth message-arena allocation forced to fail. */
static oe_rr run_http_round_failing(long n)
{
    oe_conn     c;
    oe_conn_cfg cfg;
    int         active;
    oe_net_wake wake;
    char        out[4096];
    size_t      out_n;
    bool        fired;
    int         status;
    oe_rr       result;

    if (fault_conn_open(&c, &cfg, &active, &wake, &OE_COUNTER_ENV) != OE_OK) {
        return OE_RR_BAD;
    }
    oe__conn_feed(&c, FAILREQ_HTTP, sizeof(FAILREQ_HTTP) - 1);
    oe__arena_fail_after(c.msg, n);
    oe__conn_advance(&c, 0);
    fired = oe__arena_fail_fired();
    oe__arena_fail_after(NULL, 0);

    out_n  = fault_drain(&c, out, sizeof out);
    status = http_whole_status(oe_str_of(out, out_n));
    if (fired) {
        result = (status == 500) ? OE_RR_REFUSAL : OE_RR_BAD;
    } else {
        result = (status == 200) ? OE_RR_NORMAL : OE_RR_BAD;
    }
    oe__conn_release(&c);
    oe_net_wake_close(&wake);
    return result;
}

/* One WebSocket /ws step frame with the nth message-arena allocation failing. */
static oe_rr run_ws_frame_failing(long n)
{
    oe_conn     c;
    oe_conn_cfg cfg;
    int         active;
    oe_net_wake wake;
    oe_arena   *fa;
    oe_str      frame;
    char        out[4096];
    char        junk[4096];
    size_t      out_n;
    bool        fired;
    int         close_code;
    int         first_op;
    oe_rr       result;

    if (fault_conn_open(&c, &cfg, &active, &wake, &OE_COUNTER_ENV) != OE_OK) {
        return OE_RR_BAD;
    }
    /* Upgrade first — its allocations are not under test, so they run before the
     * arm — then drain the 101 and discard it, which is the advance that carries
     * the connection to WS_OPEN. */
    oe__conn_feed(&c, UPGRADE, sizeof(UPGRADE) - 1);
    oe__conn_advance(&c, 0);
    (void) fault_drain(&c, junk, sizeof junk);
    if (c.state != OE_CONN_WS_OPEN) {
        oe__conn_release(&c);
        oe_net_wake_close(&wake);
        return OE_RR_BAD;
    }

    fa    = oe_arena_new(0, 65536);
    frame = client_frame(fa, OE_WS_OP_TEXT, true, OE_STR(FAILMSG_WS));
    oe__conn_feed(&c, frame.p, frame.n);
    oe__arena_fail_after(c.msg, n);
    oe__conn_advance(&c, 0);
    fired = oe__arena_fail_fired();
    oe__arena_fail_after(NULL, 0);

    out_n = fault_drain(&c, out, sizeof out);
    oe_arena_free(fa);

    if (!ws_span_whole(oe_str_of(out, out_n), &close_code, &first_op)) {
        result = OE_RR_BAD; /* truncated or unparseable, either way a failure */
    } else if (fired) {
        result = (close_code == 1011) ? OE_RR_REFUSAL : OE_RR_BAD;
    } else {
        result = (first_op == OE_WS_OP_TEXT && close_code != 1011) ? OE_RR_NORMAL
                                                                   : OE_RR_BAD;
    }
    oe__conn_release(&c);
    oe_net_wake_close(&wake);
    return result;
}

static void a_single_allocation_failure_never_truncates_the_http_answer(void)
{
    long n;
    int  injectable = 0;
    int  saw_normal = 0;
    int  first_bad  = 0;

    for (n = 1; n <= 4000 && !first_bad && !saw_normal; n++) {
        oe_rr r = run_http_round_failing(n);

        if (r == OE_RR_REFUSAL) {
            injectable++;
        } else if (r == OE_RR_NORMAL) {
            saw_normal = 1;
        } else {
            first_bad = (int) n;
        }
    }
    if (first_bad != 0) {
        printf("      HTTP fail-after N=%d: neither a whole 500 nor a whole 200\n",
               first_bad);
    }
    T_TRUE(first_bad == 0);  /* every single failure refused in a WHOLE 500 */
    T_TRUE(saw_normal);      /* and the sweep walked off the end of the round */
    T_TRUE(injectable >= 8); /* which really did have many ENOMEM sites */
}

static void a_single_allocation_failure_never_truncates_the_ws_frame(void)
{
    long n;
    int  injectable = 0;
    int  saw_normal = 0;
    int  first_bad  = 0;

    for (n = 1; n <= 4000 && !first_bad && !saw_normal; n++) {
        oe_rr r = run_ws_frame_failing(n);

        if (r == OE_RR_REFUSAL) {
            injectable++;
        } else if (r == OE_RR_NORMAL) {
            saw_normal = 1;
        } else {
            first_bad = (int) n;
        }
    }
    if (first_bad != 0) {
        printf("      WS fail-after N=%d: neither a whole 1011 nor a whole "
               "observation\n", first_bad);
    }
    T_TRUE(first_bad == 0);  /* every single failure refused in a WHOLE 1011 */
    T_TRUE(saw_normal);      /* the sweep reached the ordinary observation */
    T_TRUE(injectable >= 8); /* after many ENOMEM sites inside one frame */
}

int main(void)
{
    T_RUN(a_request_is_not_here_until_its_blank_line);
    T_RUN(a_declared_body_is_waited_for);
    T_RUN(the_scan_survives_one_byte_at_a_time);
    T_RUN(a_head_that_never_ends_is_refused);
    T_RUN(a_malformed_request_is_complete_because_it_must_be_answered);

    T_RUN(a_frame_header_alone_is_not_a_frame);
    T_RUN(the_extended_length_form_is_measured_the_same_way);
    T_RUN(an_unmasked_client_frame_is_refused_with_1002);
    T_RUN(a_frame_over_the_cap_is_refused_with_1009);

    T_RUN(an_http_request_is_answered_and_the_connection_ends);
    T_RUN(a_plain_get_on_a_websocket_route_is_a_404);
    T_RUN(an_upgrade_opens_a_session);
    T_RUN(a_full_table_accepts_the_upgrade_and_refuses_in_a_frame);
    T_RUN(a_session_accumulates_across_frames);
    T_RUN(a_close_message_is_answered_with_silence);
    T_RUN(a_ping_is_answered_without_ending_the_message);
    T_RUN(a_binary_message_is_refused_with_1003);
    T_RUN(the_handshake_deadline_closes_a_silent_peer);
    T_RUN(a_peer_that_stops_speaking_mid_request_is_dropped);
    T_RUN(readiness_follows_the_state);
    T_RUN(a_shutdown_says_1001_before_it_hangs_up);

    T_RUN(a_slot_gives_the_memory_back_when_the_peer_hangs_up);
    T_RUN(the_message_arena_is_sized_by_the_answer_and_not_by_the_message);
    T_RUN(an_answer_larger_than_the_drain_scratch_is_named_not_a_spin);
    T_RUN(an_upgraded_connection_that_says_nothing_is_reaped);
    T_RUN(a_stateless_upgrade_that_says_nothing_gets_the_shorter_window);
    T_RUN(a_data_frame_puts_the_idle_clock_back_and_a_ping_does_not);
    T_RUN(a_message_that_never_finishes_gets_the_shorter_clock);
    T_RUN(nothing_follows_our_own_close_frame);
    T_RUN(a_body_over_the_parse_budget_is_refused_in_words_on_http);
    T_RUN(a_message_over_the_parse_budget_is_refused_in_words_on_ws);

    T_RUN(a_single_allocation_failure_never_truncates_the_http_answer);
    T_RUN(a_single_allocation_failure_never_truncates_the_ws_frame);
    return T_SUMMARY("t_conn");
}
