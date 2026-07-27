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

static void peer_open(peer *p, int max_sessions)
{
    memset(p, 0, sizeof *p);
    g_active           = 0;
    g_cfg.env          = &OE_COUNTER_ENV;
    g_cfg.active_sessions = &g_active;
    g_cfg.max_sessions = max_sessions;
    g_cfg.trace        = false;
    g_cfg.log          = NULL;
    g_cfg.log_ctx      = NULL;

    T_EQ_INT(oe_net_wake_open(&p->pipe), OE_OK);
    T_EQ_INT(oe__conn_open(&p->c, p->pipe.wr, &g_cfg, 0), OE_OK);
    p->pipe.wr = -1; /* the connection owns it and will close it */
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

/* Take everything the connection owes, exactly as the socket half would, and
 * keep it for the assertions. */
static oe_str drain(peer *p, int64_t now)
{
    const char *q = NULL;
    size_t      n = 0;

    p->out_n = 0;
    for (;;) {
        oe__conn_pending(&p->c, &q, &n);
        if (n == 0) {
            break;
        }
        if (n > sizeof p->out - p->out_n) {
            n = sizeof p->out - p->out_n;
        }
        memcpy(p->out + p->out_n, q, n);
        p->out_n += n;
        oe__conn_wrote(&p->c, n);
    }
    oe__conn_advance(&p->c, now);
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
    T_RUN(an_upgraded_connection_that_says_nothing_is_reaped);
    T_RUN(a_stateless_upgrade_that_says_nothing_gets_the_shorter_window);
    T_RUN(a_data_frame_puts_the_idle_clock_back_and_a_ping_does_not);
    T_RUN(a_message_that_never_finishes_gets_the_shorter_clock);
    T_RUN(nothing_follows_our_own_close_frame);
    return T_SUMMARY("t_conn");
}
