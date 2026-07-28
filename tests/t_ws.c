/* t_ws.c — RFC 6455, tested as bytes.
 *
 * Two kinds of case, and the split is deliberate.
 *
 *   The HANDSHAKE and FRAMING cases are literal byte arrays transcribed from
 *   RFC 6455 §1.3 and §5.7 and from tests/fixtures/reference-corpus.json. A
 *   framing layer that passes its own round-trip and fails somebody else's
 *   bytes is a framing layer that is wrong in both directions at once, so the
 *   vectors come from outside this repository wherever one exists.
 *
 *   The REFUSAL cases are a table: one row per rule in validate_frame, each
 *   naming the close code the peer has earned. It is a table rather than thirty
 *   functions because the interesting thing about the rule list is the LIST —
 *   a contributor who deletes a rule should have to delete a row with a name on
 *   it, and a reader should see every refusal at once.
 *
 * Nothing here opens a socket. */

#include "t.h"

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/ws.h"

/* Frames contain NULs by construction, so every literal is measured with sizeof
 * and never with strlen. */
#define LIT(s)          ("" s), (sizeof(s) - 1)
#define EQ_LIT(p, n, s) T_EQ_MEM((p), (n), "" s, sizeof(s) - 1)

static oe_arena *arena(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 1 << 21);

    T_TRUE(a != NULL);
    return a;
}

/* --- 1. the opening handshake ---------------------------------------------------- */

static void the_accept_token_is_a_published_vector(void)
{
    char token[OE_WS_ACCEPT_LEN];

    /* RFC 6455 §1.3, printed in the specification itself. If this line is
     * wrong, nothing else in the file matters. */
    T_TRUE(oe_ws_accept_token(OE_STR("dGhlIHNhbXBsZSBub25jZQ=="), token,
                              sizeof token));
    EQ_LIT(token, sizeof token, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    /* The nonce and answer captured from the reference server; corpus case 30. */
    T_TRUE(oe_ws_accept_token(OE_STR("MDEyMzQ1Njc4OWFiY2RlZg=="), token,
                              sizeof token));
    EQ_LIT(token, sizeof token, "BACScCJPNqyz+UBoqMH89VmURoA=");

    /* A third, from the RFC 6455 §4.2.2 worked example. */
    T_TRUE(oe_ws_accept_token(OE_STR("x3JJHMbDL1EzLkh9GBhXDw=="), token,
                              sizeof token));
    EQ_LIT(token, sizeof token, "HSmrc0sMlYUkAGmm5OPpG2HaGWk=");

    /* Refuses rather than truncates, exactly as base64 does. */
    T_TRUE(!oe_ws_accept_token(OE_STR("dGhlIHNhbXBsZSBub25jZQ=="), token, 27));
}

/* The upgrade request as the reference client sends it; corpus case 30. */
#define CAPTURED_UPGRADE                                                       \
    "GET /ws HTTP/1.1\r\n"                                                     \
    "Host: 127.0.0.1:8901\r\n"                                                 \
    "Upgrade: websocket\r\n"                                                   \
    "Connection: Upgrade\r\n"                                                  \
    "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"                          \
    "Sec-WebSocket-Version: 13\r\n\r\n"

static oe_err check_request(const char *req_bytes, size_t n, oe_str *key,
                            int *status)
{
    oe_http_req req;
    int         http_status = 0;

    *status = 0;
    if (oe_http_parse(req_bytes, n, &req, &http_status) != OE_OK) {
        *status = http_status;
        return OE_EPROTO;
    }
    return oe_ws_server_check(&req, key, status);
}

static void a_captured_upgrade_is_accepted_and_answered(void)
{
    oe_arena *a = arena();
    oe_buf    out;
    oe_str    key = oe_str_empty();
    int       status;

    T_EQ_INT(check_request(LIT(CAPTURED_UPGRADE), &key, &status), OE_OK);
    T_EQ_INT(status, 101);
    EQ_LIT(key.p, key.n, "MDEyMzQ1Njc4OWFiY2RlZg==");

    /* The 101 the reference sends, minus `Date` (no wall clock down here) and
     * `server: uvicorn` (which would be a lie). Header ORDER and Title-Case
     * capitalisation are the reference's. */
    oe_buf_init(&out, a);
    oe_ws_server_write_accept(&out, key);
    T_TRUE(oe_buf_ok(&out));
    EQ_LIT(out.p, out.n,
           "HTTP/1.1 101 Switching Protocols\r\n"
           "Upgrade: websocket\r\n"
           "Connection: Upgrade\r\n"
           "Sec-WebSocket-Accept: BACScCJPNqyz+UBoqMH89VmURoA=\r\n\r\n");
    oe_arena_free(a);
}

static void a_handshake_that_is_missing_a_rule_is_refused(void)
{
    struct {
        const char *name;
        const char *req;
        size_t      n;
        int         status;
    } rows[] = {
        /* The method is part of the handshake, not a detail: §4.2.1 says GET. */
        { "not a GET",
          LIT("POST /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\nContent-Length: 0\r\n\r\n"),
          400 },
        { "HTTP/1.0",
          LIT("GET /x HTTP/1.0\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        { "no Upgrade field",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nConnection: Upgrade\r\n"
              "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        { "Upgrade names something else",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: h2c\r\nConnection: Upgrade\r\n"
              "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        { "Connection does not carry the Upgrade token",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: keep-alive\r\n"
              "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        /* SAFETY: a repeated handshake field is two peers disagreeing about
         * what we are answering. Refused, never resolved. */
        { "two keys",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\n"
              "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Key: eDNKSkhNYkRMMUV6TGtoOQ==\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        { "key is not 24 characters",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: shortkey\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        /* Twenty-four characters that are not base64 of sixteen bytes. */
        { "key does not decode",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: !!!!!!!!!!!!!!!!!!!!!!!!\r\n"
              "Sec-WebSocket-Version: 13\r\n\r\n"),
          400 },
        /* §4.4: the wrong version earns a 426 that NAMES the right one, so the
         * client has something to retry with. */
        { "version 8",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 8\r\n\r\n"),
          426 },
        /* SAFETY (desync): an upgrade that DECLARES A BODY. The eight bytes
         * after the blank line are an HTTP entity body to a proxy in front of
         * us and — if this row is ever deleted — WebSocket frame data to us:
         * they spell a masked TEXT frame and a masked PING. Two programs
         * disagreeing about where a message ends is the whole of request
         * smuggling, and this is the one path that keeps the connection alive
         * long enough for the disagreement to matter. */
        { "declares a body",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\nContent-Length: 8\r\n\r\n"
              "\x81\x81\x00\x00\x00\x00\x41\x89"),
          400 },
        /* And `Content-Length: 0`, which is legal HTTP, means nothing on a
         * handshake, and is what a smuggling probe leads with. */
        { "declares an empty body",
          LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
              "Connection: Upgrade\r\nSec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
              "Sec-WebSocket-Version: 13\r\nContent-Length: 0\r\n\r\n"),
          400 }
    };
    size_t i;

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        oe_str key = oe_str_empty();
        int    status;

        oe_t_case = rows[i].name;
        T_EQ_INT(check_request(rows[i].req, rows[i].n, &key, &status), OE_EPROTO);
        T_EQ_INT(status, rows[i].status);
        T_EQ_INT((long long) key.n, 0);
    }
    oe_t_case = "a_handshake_that_is_missing_a_rule_is_refused";
}

static void a_connection_field_with_several_tokens_still_upgrades(void)
{
    oe_str key = oe_str_empty();
    int    status;

    /* A client behind a proxy really does send this, and an equality test
     * against the whole field value fails it for no reason. */
    T_EQ_INT(check_request(
                 LIT("GET /x HTTP/1.1\r\nHost: h\r\nupgrade: WebSocket\r\n"
                     "connection: keep-alive, Upgrade\r\n"
                     "sec-websocket-key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
                     "sec-websocket-version: 13\r\n\r\n"),
                 &key, &status),
             OE_OK);
    T_EQ_INT(status, 101);
}

/* The nonce is checked as a SHAPE, not decoded for its meaning: the digest is
 * taken over the header value as sent. So a key whose final character sets the
 * two bits a "==" group discards is still twenty-four characters of base64 and
 * still sixteen bytes of something, and the reference completes the handshake
 * for it — verified live with exactly this value. Our strict decoder would
 * refuse it, which is why this call site uses the lax one. */
static void a_nonce_with_non_canonical_trailing_bits_still_upgrades(void)
{
    oe_str key = oe_str_empty();
    int    status;

    T_EQ_INT(check_request(
                 LIT("GET /x HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZh==\r\n"
                     "Sec-WebSocket-Version: 13\r\n\r\n"),
                 &key, &status),
             OE_OK);
    T_EQ_INT(status, 101);
    EQ_LIT(key.p, key.n, "MDEyMzQ1Njc4OWFiY2RlZh==");
}

static void a_refusal_names_the_version_we_speak(void)
{
    oe_arena *a = arena();
    oe_buf    out;

    oe_buf_init(&out, a);
    oe_ws_server_write_refusal(&out, 426);
    EQ_LIT(out.p, out.n,
           "HTTP/1.1 426 Upgrade Required\r\ncontent-length: 0\r\n"
           "sec-websocket-version: 13\r\nconnection: close\r\n\r\n");

    oe_buf_clear(&out);
    oe_ws_server_write_refusal(&out, 400);
    EQ_LIT(out.p, out.n,
           "HTTP/1.1 400 Bad Request\r\ncontent-length: 0\r\n"
           "connection: close\r\n\r\n");
    oe_arena_free(a);
}

static void the_client_asks_and_then_checks_the_answer(void)
{
    oe_arena *a   = arena();
    oe_str    key = OE_STR("dGhlIHNhbXBsZSBub25jZQ==");
    oe_buf    out;
    size_t    head = 0;

    oe_buf_init(&out, a);
    oe_ws_client_write_request(&out, OE_STR("example.com:80"), OE_STR("/chat"), key);
    EQ_LIT(out.p, out.n,
           "GET /chat HTTP/1.1\r\n"
           "Host: example.com:80\r\n"
           "Upgrade: websocket\r\n"
           "Connection: Upgrade\r\n"
           "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
           "Sec-WebSocket-Version: 13\r\n\r\n");

    /* The RFC 6455 §1.3 response, plus two fields a real server adds, plus a
     * byte of frame data already in the buffer — the head length is how the
     * caller knows where framing begins. */
    T_EQ_INT(oe_ws_client_check(
                 LIT("HTTP/1.1 101 Switching Protocols\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
                     "Date: Sun, 26 Jul 2026 22:28:33 GMT\r\n"
                     "server: uvicorn\r\n\r\n\x81\x00"),
                 key, &head),
             OE_OK);
    T_EQ_INT((long long) head, 183);

    /* Half an answer is not an answer yet. */
    T_EQ_INT(oe_ws_client_check(LIT("HTTP/1.1 101 Switching Protocols\r\n"), key,
                                &head),
             OE_EAGAIN);
    T_EQ_INT((long long) head, 0);
    oe_arena_free(a);
}

static void a_wrong_answer_is_not_an_upgrade(void)
{
    oe_str key = OE_STR("dGhlIHNhbXBsZSBub25jZQ==");
    size_t head;

    /* One character of the digest changed. A server that echoes a wrong token
     * has not read our request, and framing its bytes would feed the frame
     * parser an unrelated protocol. */
    T_EQ_INT(oe_ws_client_check(
                 LIT("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOp=\r\n\r\n"),
                 key, &head),
             OE_EPROTO);

    /* A 200 carrying every correct field is still a server that answered as
     * HTTP. */
    T_EQ_INT(oe_ws_client_check(
                 LIT("HTTP/1.1 200 OK\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n"),
                 key, &head),
             OE_EPROTO);

    T_EQ_INT(oe_ws_client_check(
                 LIT("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\n\r\n"),
                 key, &head),
             OE_EPROTO);
}

/* --- 2. framing, against the RFC's own examples ---------------------------------- */

static void the_rfc_5_7_frames_round_trip(void)
{
    static const unsigned char key[4] = { 0x37u, 0xfau, 0x21u, 0x3du };
    oe_arena                  *a      = arena();
    oe_buf                     out;

    /* §5.7, first example: a single unmasked text frame carrying "Hello". */
    oe_buf_init(&out, a);
    oe_ws_write_frame(&out, OE_WS_OP_TEXT, true, OE_STR("Hello"), NULL);
    EQ_LIT(out.p, out.n, "\x81\x05Hello");

    /* §5.7, second example: the same message masked, with the RFC's own key. */
    oe_buf_clear(&out);
    oe_ws_write_frame(&out, OE_WS_OP_TEXT, true, OE_STR("Hello"), key);
    EQ_LIT(out.p, out.n, "\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58");

    /* §5.7, third example: "Hel" + "lo" as two fragments. */
    oe_buf_clear(&out);
    oe_ws_write_frame(&out, OE_WS_OP_TEXT, false, OE_STR("Hel"), NULL);
    oe_ws_write_frame(&out, OE_WS_OP_CONT, true, OE_STR("lo"), NULL);
    EQ_LIT(out.p, out.n, "\x01\x03Hel\x80\x02lo");

    /* §5.7, fourth example: an unmasked ping and the masked pong answering it.
     * The pong's payload is the ping's, which is the whole measurement. */
    oe_buf_clear(&out);
    oe_ws_write_frame(&out, OE_WS_OP_PING, true, OE_STR("Hello"), NULL);
    EQ_LIT(out.p, out.n, "\x89\x05Hello");
    oe_buf_clear(&out);
    oe_ws_write_frame(&out, OE_WS_OP_PONG, true, OE_STR("Hello"), key);
    EQ_LIT(out.p, out.n, "\x8a\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58");

    oe_arena_free(a);
}

static void the_writer_always_picks_the_shortest_length_form(void)
{
    oe_arena *a = arena();
    oe_buf    out;
    char      big[65536 + 1];
    oe_str    s;

    memset(big, 'x', sizeof big);
    oe_buf_init(&out, a);

    /* 125 is the last length the 7-bit form can hold. */
    s = oe_str_of(big, 125);
    oe_ws_write_frame(&out, OE_WS_OP_BIN, true, s, NULL);
    T_EQ_INT((long long) out.n, 2 + 125);
    T_EQ_INT((unsigned char) out.p[1], 125);

    /* 126 is the first that cannot, and it uses the 16-bit form — the value
     * 126 in the length field is an escape, not a length. */
    oe_buf_clear(&out);
    s = oe_str_of(big, 126);
    oe_ws_write_frame(&out, OE_WS_OP_BIN, true, s, NULL);
    T_EQ_INT((long long) out.n, 4 + 126);
    EQ_LIT(out.p, 4, "\x82\x7e\x00\x7e");

    oe_buf_clear(&out);
    s = oe_str_of(big, 65535);
    oe_ws_write_frame(&out, OE_WS_OP_BIN, true, s, NULL);
    T_EQ_INT((long long) out.n, 4 + 65535);
    EQ_LIT(out.p, 4, "\x82\x7e\xff\xff");

    /* 65536 is the first length the 64-bit form is allowed to carry. */
    oe_buf_clear(&out);
    s = oe_str_of(big, 65536);
    oe_ws_write_frame(&out, OE_WS_OP_BIN, true, s, NULL);
    T_EQ_INT((long long) out.n, 10 + 65536);
    EQ_LIT(out.p, 10, "\x82\x7f\x00\x00\x00\x00\x00\x01\x00\x00");

    oe_arena_free(a);
}

/* --- 3. the refusal table -------------------------------------------------------- */

/* One row per rule in validate_frame. `role` is what WE are while reading. */
static void every_rule_in_the_frame_parser_has_a_close_code(void)
{
    struct {
        const char *name;
        oe_ws_role  role;
        const char *bytes;
        size_t      n;
        oe_err      err;
        uint16_t    code;
    } rows[] = {
        /* rule 1: no extension is ever negotiated, so a reserved bit cannot
         * have been. One row per bit, because a mask written as 0x40 instead of
         * 0x70 passes a single-bit test. */
        { "RSV1", OE_WS_SERVER, LIT("\xc1\x80\x00\x00\x00\x00"), OE_EPROTO, 1002 },
        { "RSV2", OE_WS_SERVER, LIT("\xa1\x80\x00\x00\x00\x00"), OE_EPROTO, 1002 },
        { "RSV3", OE_WS_SERVER, LIT("\x91\x80\x00\x00\x00\x00"), OE_EPROTO, 1002 },

        /* rule 2: 0x3..0x7 and 0xB..0xF are reserved, and reserved means fail. */
        { "reserved data opcode 3", OE_WS_SERVER,
          LIT("\x83\x80\x00\x00\x00\x00"), OE_EPROTO, 1002 },
        { "reserved control opcode B", OE_WS_SERVER,
          LIT("\x8b\x80\x00\x00\x00\x00"), OE_EPROTO, 1002 },

        /* rule 3: a control frame is never fragmented and never over 125 bytes.
         * The second row claims 126 via the 16-bit form and is refused on the
         * header alone — the payload never has to arrive. */
        { "fragmented ping", OE_WS_SERVER, LIT("\x09\x80\x00\x00\x00\x00"),
          OE_EPROTO, 1002 },
        { "ping of 126 bytes", OE_WS_SERVER,
          LIT("\x89\xfe\x00\x7e\x00\x00\x00\x00"), OE_EPROTO, 1002 },

        /* rule 4: two spellings of one length is a parser differential waiting
         * for a proxy. 125 in the 16-bit form, and 65535 in the 64-bit form. */
        { "non-minimal 16-bit length", OE_WS_SERVER,
          LIT("\x82\xfe\x00\x7d\x00\x00\x00\x00"), OE_EPROTO, 1002 },
        { "non-minimal 64-bit length", OE_WS_SERVER,
          LIT("\x82\xff\x00\x00\x00\x00\x00\x00\xff\xff\x00\x00\x00\x00"),
          OE_EPROTO, 1002 },

        /* rule 5: the most significant bit of the 64-bit form MUST be 0. This
         * is a malformed header, not a request that is merely too large, so it
         * earns 1002 and not 1009. */
        { "64-bit length with the sign bit set", OE_WS_SERVER,
          LIT("\x82\xff\xff\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x00"),
          OE_EPROTO, 1002 },

        /* rule 6: the reference server's own answer, reason string included.
         * See docs/evidence/OBSERVED-WIRE.md. */
        { "unmasked frame at a server", OE_WS_SERVER, LIT("\x81\x05Hello"),
          OE_EPROTO, 1002 },
        { "masked frame at a client", OE_WS_CLIENT,
          LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58"), OE_EPROTO, 1002 },

        /* rule 7: a well-formed claim of more than we will carry. 16 MiB + 1,
         * refused from fourteen header bytes and no payload at all. */
        { "one byte over the frame cap", OE_WS_SERVER,
          LIT("\x82\xff\x00\x00\x00\x00\x01\x00\x00\x01\x00\x00\x00\x00"),
          OE_ETOOBIG, 1009 },
        /* Nine exabytes, which on a 32-bit target is also the narrowing this
         * program does in exactly one place. */
        { "the largest length there is", OE_WS_SERVER,
          LIT("\x82\xff\x7f\xff\xff\xff\xff\xff\xff\xff\x00\x00\x00\x00"),
          OE_ETOOBIG, 1009 }
    };
    size_t i;

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        oe_ws_frame f;
        oe_ws_fail  fail;

        oe_t_case = rows[i].name;
        T_EQ_INT(oe_ws_frame_parse(rows[i].bytes, rows[i].n, rows[i].role, &f,
                                   &fail),
                 rows[i].err);
        T_EQ_INT(fail.code, rows[i].code);
        T_TRUE(fail.reason.n > 0);
    }
    oe_t_case = "every_rule_in_the_frame_parser_has_a_close_code";
}

static void an_incomplete_frame_is_never_an_error(void)
{
    oe_ws_frame f;
    oe_ws_fail  fail;

    /* Nothing, one byte, and a header that promises a payload nobody has sent
     * yet are all the same answer: come back with more bytes. */
    T_EQ_INT(oe_ws_frame_parse(LIT(""), OE_WS_SERVER, &f, &fail), OE_EAGAIN);
    T_EQ_INT(oe_ws_frame_parse(LIT("\x81"), OE_WS_SERVER, &f, &fail), OE_EAGAIN);
    T_EQ_INT(oe_ws_frame_parse(LIT("\x81\x85\x37\xfa"), OE_WS_SERVER, &f, &fail),
             OE_EAGAIN);
    T_EQ_INT(oe_ws_frame_parse(LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f"),
                               OE_WS_SERVER, &f, &fail),
             OE_EAGAIN);
    T_EQ_INT(fail.code, 0);

    /* SAFETY: residency is decided by subtraction. A legal 100000-byte claim
     * with ten bytes present must be "not yet", never a wrapped comparison that
     * says "already here". */
    T_EQ_INT(oe_ws_frame_parse(LIT("\x82\x7f\x00\x00\x00\x00\x00\x01\x86\xa0"),
                               OE_WS_CLIENT, &f, &fail),
             OE_EAGAIN);
    T_EQ_INT(fail.code, 0);

    /* And the exact-fit case is not "not yet". */
    T_EQ_INT(oe_ws_frame_parse(LIT("\x81\x05Hello"), OE_WS_CLIENT, &f, &fail),
             OE_OK);
    T_EQ_INT((long long) f.header_len, 2);
    T_EQ_INT((long long) f.payload_len, 5);
    T_EQ_INT(f.len_bits, 7);
    T_TRUE(f.fin);
    T_TRUE(!f.masked);
    T_EQ_INT(f.opcode, OE_WS_OP_TEXT);

    /* Trailing bytes belong to the next frame and are not consumed. */
    T_EQ_INT(oe_ws_frame_parse(LIT("\x81\x05Hello\x88\x00"), OE_WS_CLIENT, &f,
                               &fail),
             OE_OK);
    T_EQ_INT((long long) (f.header_len + f.payload_len), 7);
}

/* --- 4. reading messages --------------------------------------------------------- */

/* A reader plus the two buffers it needs. Grouped because every case below
 * wants the same three lines, and because the caller owning both buffers is the
 * point of the design. */
typedef struct {
    oe_arena    *a;
    oe_buf       msg;
    oe_buf       out;
    oe_ws_reader r;
} peer;

static void peer_open(peer *pr, oe_ws_role role)
{
    pr->a = arena();
    oe_buf_init(&pr->msg, pr->a);
    oe_buf_init(&pr->out, pr->a);
    oe_ws_reader_init(&pr->r, role, &pr->msg, &pr->out);
}

static void peer_close(peer *pr)
{
    oe_arena_free(pr->a);
}

/* Feed one frame and report what came back. Asserts that the whole span was
 * consumed, which is the invariant every case here relies on. */
static oe_err feed(peer *pr, const char *p, size_t n, oe_ws_msg *ev)
{
    size_t used = 0;
    oe_err e    = oe_ws_read(&pr->r, p, n, ev, &used);

    if (e == OE_OK) {
        T_EQ_INT((long long) used, (long long) n);
    }
    return e;
}

static void a_whole_message_arrives_as_one_event(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58"), &ev),
             OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    EQ_LIT(ev.payload.p, ev.payload.n, "Hello");
    /* A server answers nothing on its own for a data frame. */
    T_EQ_INT((long long) pr.out.n, 0);
    peer_close(&pr);
}

static void fragments_become_one_message_and_nothing_before_the_last(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_SERVER);

    /* "Hel" with FIN clear: absorbed, and NOT delivered. Delivering a fragment
     * is how a JSON parser one layer up sees half a document. */
    T_EQ_INT(feed(&pr, LIT("\x01\x83\x00\x00\x00\x00Hel"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_NONE);
    T_EQ_INT((long long) ev.payload.n, 0);

    T_EQ_INT(feed(&pr, LIT("\x80\x82\x00\x00\x00\x00lo"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    EQ_LIT(ev.payload.p, ev.payload.n, "Hello");

    /* And the reader is ready for a second message in the same buffers. */
    T_EQ_INT(feed(&pr, LIT("\x81\x82\x00\x00\x00\x00hi"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    EQ_LIT(ev.payload.p, ev.payload.n, "hi");
    peer_close(&pr);
}

static void a_control_frame_may_sit_between_two_fragments(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x01\x83\x00\x00\x00\x00Hel"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_NONE);

    /* §5.4: control frames MAY be injected in the middle of a fragmented
     * message. A reader that treats them as a state-machine violation
     * disconnects every peer whose keepalive timer fires mid-message. */
    T_EQ_INT(feed(&pr, LIT("\x89\x82\x00\x00\x00\x00hi"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_PING);
    EQ_LIT(ev.payload.p, ev.payload.n, "hi");
    /* §5.5.2: the pong carries the ping's payload back, unchanged. */
    EQ_LIT(pr.out.p, pr.out.n, "\x8a\x02hi");

    /* The message survives the interruption intact. */
    T_EQ_INT(feed(&pr, LIT("\x80\x82\x00\x00\x00\x00lo"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    EQ_LIT(ev.payload.p, ev.payload.n, "Hello");
    peer_close(&pr);
}

static void a_pong_is_reported_and_never_answered(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x8a\x82\x00\x00\x00\x00hi"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_PONG);
    EQ_LIT(ev.payload.p, ev.payload.n, "hi");
    T_EQ_INT((long long) pr.out.n, 0); /* answering a pong with a pong is a loop */
    peer_close(&pr);
}

static void the_fragmentation_state_rules_are_enforced(void)
{
    peer      pr;
    oe_ws_msg ev;

    /* A continuation with nothing to continue. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x80\x82\x00\x00\x00\x00lo"), &ev), OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    peer_close(&pr);

    /* A new data frame while a fragmented message is open. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x01\x83\x00\x00\x00\x00Hel"), &ev), OE_OK);
    T_EQ_INT(feed(&pr, LIT("\x81\x82\x00\x00\x00\x00hi"), &ev), OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    peer_close(&pr);
}

static void an_unmasked_client_frame_is_close_1002_incorrect_masking(void)
{
    peer      pr;
    oe_ws_msg ev;
    size_t    used = 99;

    /* The single most load-bearing case in this file: it is the observed
     * behaviour of the reference server, reason string included. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(oe_ws_read(&pr.r, LIT("\x81\x05Hello"), &ev, &used), OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    EQ_LIT(pr.r.fail.reason.p, pr.r.fail.reason.n, "incorrect masking");

    /* And the frame that carries it is already written: 0x88, a 19-byte
     * payload, 0x03EA = 1002, then the reason. */
    EQ_LIT(pr.out.p, pr.out.n, "\x88\x13\x03\xea" "incorrect masking");

    /* A failed reader stays failed and writes no second close. */
    T_EQ_INT(feed(&pr, LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58"), &ev),
             OE_EPROTO);
    T_EQ_INT((long long) pr.out.n, 4 + 17);
    peer_close(&pr);
}

static void a_client_reader_refuses_a_masked_server_frame(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_CLIENT);
    T_EQ_INT(feed(&pr, LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58"), &ev),
             OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    EQ_LIT(pr.r.fail.reason.p, pr.r.fail.reason.n, "incorrect masking");

    /* The close a client writes is masked, so only its length is fixed: two
     * header bytes, four key bytes, nineteen payload bytes. */
    T_EQ_INT((long long) pr.out.n, 2 + 4 + 19);
    T_EQ_INT((unsigned char) pr.out.p[0], 0x88);
    T_EQ_INT((unsigned char) pr.out.p[1], 0x80u | 19u);
    peer_close(&pr);
}

static void a_client_masks_every_frame_with_a_fresh_key(void)
{
    oe_arena   *a = arena();
    oe_buf      out;
    oe_ws_frame f;
    oe_ws_fail  fail;
    size_t      first_key_at;
    unsigned char key1[4];

    oe_buf_init(&out, a);
    T_EQ_INT(oe_ws_send(&out, OE_WS_CLIENT, OE_WS_OP_TEXT, true, OE_STR("Hello")),
             OE_OK);
    T_EQ_INT((long long) out.n, 11);

    /* A server reader — the peer this frame is aimed at — accepts it and
     * recovers the payload, which is the only test of masking that matters. */
    T_EQ_INT(oe_ws_frame_parse(out.p, out.n, OE_WS_SERVER, &f, &fail), OE_OK);
    T_TRUE(f.masked);
    T_EQ_INT((long long) f.payload_len, 5);
    memcpy(key1, f.mask, sizeof key1);
    first_key_at = out.n;

    /* A second frame gets a different key. This can collide once in four
     * billion; if it ever fails twice in a row, the entropy source is the bug. */
    T_EQ_INT(oe_ws_send(&out, OE_WS_CLIENT, OE_WS_OP_TEXT, true, OE_STR("Hello")),
             OE_OK);
    T_EQ_INT(oe_ws_frame_parse(out.p + first_key_at, out.n - first_key_at,
                               OE_WS_SERVER, &f, &fail),
             OE_OK);
    T_TRUE(memcmp(key1, f.mask, sizeof key1) != 0);

    /* A server never masks, and so can never fail for want of entropy. */
    oe_buf_clear(&out);
    T_EQ_INT(oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_TEXT, true, OE_STR("Hello")),
             OE_OK);
    EQ_LIT(out.p, out.n, "\x81\x05Hello");
    oe_arena_free(a);
}

/* --- 5. UTF-8, which is why the validator is incremental ------------------------- */

static void a_character_split_across_two_frames_is_one_character(void)
{
    peer      pr;
    oe_ws_msg ev;

    /* U+00E9 is 0xC3 0xA9. Cut between the two bytes, each frame on its own is
     * invalid UTF-8 and the message is not. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x01\x81\x00\x00\x00\x00\xc3"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_NONE);
    T_EQ_INT(feed(&pr, LIT("\x80\x81\x00\x00\x00\x00\xa9"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    EQ_LIT(ev.payload.p, ev.payload.n, "\xc3\xa9");
    peer_close(&pr);
}

static void invalid_utf8_in_a_text_frame_is_close_1007(void)
{
    peer      pr;
    oe_ws_msg ev;

    /* 0xC0 0xAF is the overlong encoding of '/', the classic path-traversal
     * smuggle. It is refused at the byte that broke it. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x81\x82\x00\x00\x00\x00\xc0\xaf"), &ev), OE_EUTF8);
    T_EQ_INT(pr.r.fail.code, 1007);
    EQ_LIT(pr.out.p, 4, "\x88\x19\x03\xef");
    peer_close(&pr);

    /* A message that ENDS mid-character is invalid even though every byte in it
     * was a legal prefix — the check only the caller of an incremental
     * validator can make. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x81\x81\x00\x00\x00\x00\xc3"), &ev), OE_EUTF8);
    T_EQ_INT(pr.r.fail.code, 1007);
    peer_close(&pr);

    /* The same bytes in a BINARY frame are just bytes. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x82\x82\x00\x00\x00\x00\xc0\xaf"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_BINARY);
    EQ_LIT(ev.payload.p, ev.payload.n, "\xc0\xaf");
    peer_close(&pr);
}

/* --- 6. the closing handshake ---------------------------------------------------- */

static void a_close_is_echoed_and_ends_the_stream(void)
{
    peer      pr;
    oe_ws_msg ev;
    size_t    used = 0;

    peer_open(&pr, OE_WS_SERVER);
    /* 0x03E8 is 1000, and "bye" is the peer's reason. */
    T_EQ_INT(feed(&pr, LIT("\x88\x85\x00\x00\x00\x00\x03\xe8" "bye"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_CLOSE);
    T_EQ_INT(ev.close_code, 1000);
    EQ_LIT(ev.payload.p, ev.payload.n, "bye");

    /* THE WHOLE PAYLOAD BACK, code and reason: `websockets` answers with
     * write_close_frame(close_rcvd), so the reference puts these exact seven
     * bytes on the wire and a conformance suite that byte-compares the closing
     * handshake sees the frame it sent. The reason is the peer's own bytes,
     * already validated as UTF-8 — echoing it is not inventing one. */
    EQ_LIT(pr.out.p, pr.out.n, "\x88\x05\x03\xe8" "bye");

    /* After a close there is nothing more to read, and nothing more is sent. */
    T_EQ_INT(oe_ws_read(&pr.r, LIT("\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58"),
                        &ev, &used),
             OE_EOF);
    T_EQ_INT((long long) used, 0);
    T_EQ_INT((long long) pr.out.n, 7);
    peer_close(&pr);
}

static void a_close_with_no_code_is_answered_with_no_code(void)
{
    peer      pr;
    oe_ws_msg ev;

    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x88\x80\x00\x00\x00\x00"), &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_CLOSE);
    /* 1005 is what a local API reports; it is never bytes. */
    T_EQ_INT(ev.close_code, OE_WS_CLOSE_NONE);
    EQ_LIT(pr.out.p, pr.out.n, "\x88\x00");
    peer_close(&pr);
}

static void a_malformed_close_body_is_a_framing_error(void)
{
    peer      pr;
    oe_ws_msg ev;

    /* One byte is neither an empty body nor a code: half a big-endian integer
     * is not a small one. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x88\x81\x00\x00\x00\x00\x03"), &ev), OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    peer_close(&pr);

    /* 1005 means "no code was sent" and cannot itself be sent. 0x03ED = 1005. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x88\x82\x00\x00\x00\x00\x03\xed"), &ev), OE_EPROTO);
    T_EQ_INT(pr.r.fail.code, 1002);
    peer_close(&pr);

    /* 0x0BB8 = 3000 is registered space and perfectly legal. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x88\x82\x00\x00\x00\x00\x0b\xb8"), &ev), OE_OK);
    T_EQ_INT(ev.close_code, 3000);
    peer_close(&pr);

    /* The reason is UTF-8 too, and it is not exempt because it is short. */
    peer_open(&pr, OE_WS_SERVER);
    T_EQ_INT(feed(&pr, LIT("\x88\x84\x00\x00\x00\x00\x03\xe8\xc0\xaf"), &ev),
             OE_EUTF8);
    T_EQ_INT(pr.r.fail.code, 1007);
    peer_close(&pr);
}

static void the_close_codes_that_may_appear_on_a_wire(void)
{
    uint16_t code;

    for (code = 1000u; code <= 1014u; code++) {
        bool want = (code <= 1003u) || (code >= 1007u);

        T_TRUE(oe_ws_close_code_valid(code) == want);
    }
    /* 1004 was never assigned; 1005 and 1006 describe things a frame cannot
     * report about itself. */
    T_TRUE(!oe_ws_close_code_valid(1004));
    T_TRUE(!oe_ws_close_code_valid(1005));
    T_TRUE(!oe_ws_close_code_valid(1006));
    /* 1012 Service Restart, 1013 Try Again Later and 1014 Bad Gateway are in
     * the IANA registry even though they are not in RFC 6455 §7.4.1, the
     * `websockets` library lists all three, and the reference server echoes
     * them cleanly. Refusing 1013 would fail the closing handshake with any
     * load-shedding proxy that sends it. */
    T_TRUE(oe_ws_close_code_valid(1012));
    T_TRUE(oe_ws_close_code_valid(1013));
    T_TRUE(oe_ws_close_code_valid(1014));
    /* 1015 is "the TLS handshake failed", which no frame can report; above it
     * the registry is empty until 3000. */
    T_TRUE(!oe_ws_close_code_valid(1015));
    T_TRUE(!oe_ws_close_code_valid(1016));
    T_TRUE(!oe_ws_close_code_valid(2999));
    T_TRUE(oe_ws_close_code_valid(3000));
    T_TRUE(oe_ws_close_code_valid(4999));
    T_TRUE(!oe_ws_close_code_valid(5000));
    T_TRUE(!oe_ws_close_code_valid(0));
}

/* "Half a frame is never mistaken for a frame" (ws.h) has to hold on the
 * OUT-OF-MEMORY path too, which is the one path where it used to fail: the
 * header was written first and the payload reservation failed after it, leaving
 * a bare header announcing 2000 bytes that were not there. That matters because
 * the failing writer is reader_fail(), which deliberately ignores the return of
 * oe_ws_send_close — so the truncated header is what would actually go out. */
static void a_frame_that_does_not_fit_writes_no_header_either(void)
{
    oe_arena *a = oe_arena_new(0, 512);
    oe_buf    out;
    char      payload[2000];
    size_t    i;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    for (i = 0; i < sizeof payload; i++) {
        payload[i] = 'x';
    }
    oe_buf_init(&out, a);
    oe_ws_write_frame(&out, OE_WS_OP_TEXT, true,
                      oe_str_of(payload, sizeof payload), NULL);
    T_TRUE(!oe_buf_ok(&out));
    T_EQ_INT((long long) oe_buf_len(&out), 0); /* not `81 7e 07 d0` */

    oe_arena_free(a);

    /* And a frame that DOES fit still writes, so this is a refusal and not a
     * wall. A fresh arena, because the tight one above has nothing left. */
    a = arena();
    if (a == NULL) {
        return;
    }
    oe_buf_init(&out, a);
    oe_ws_write_frame(&out, OE_WS_OP_TEXT, true, OE_STR("hi"), NULL);
    T_TRUE(oe_buf_ok(&out));
    EQ_LIT(out.p, out.n, "\x81\x02hi");
    oe_arena_free(a);
}

static void a_close_reason_is_cut_on_a_character_boundary(void)
{
    oe_arena *a = arena();
    oe_buf    out;
    char      reason[200]; /* 50 whole characters */
    size_t    i;

    /* U+1F600 is 0xF0 0x9F 0x98 0x80. A reason has 123 bytes of room after the
     * two code bytes, and 123 is not a multiple of four — so a cut at byte 123
     * lands inside a character and produces a close frame the peer is obliged
     * to answer with 1007. Thirty whole characters is what fits. */
    for (i = 0; i + 4 <= sizeof reason; i += 4) {
        reason[i]     = '\xf0';
        reason[i + 1] = '\x9f';
        reason[i + 2] = '\x98';
        reason[i + 3] = '\x80';
    }
    oe_buf_init(&out, a);
    T_EQ_INT(oe_ws_send_close(&out, OE_WS_SERVER, 1011,
                              oe_str_of(reason, sizeof reason)),
             OE_OK);
    /* 2 header + 2 code + 30 whole characters = 122 payload bytes. */
    T_EQ_INT((long long) out.n, 2 + 2 + 120);
    T_EQ_INT((unsigned char) out.p[1], 122);
    T_EQ_INT((unsigned char) out.p[out.n - 1], 0x80u);

    /* A code of 1005, or of zero, means "no code" and produces an empty body:
     * there is no way to send a reason without a code. */
    oe_buf_clear(&out);
    T_EQ_INT(oe_ws_send_close(&out, OE_WS_SERVER, OE_WS_CLOSE_NONE,
                              OE_STR("ignored")),
             OE_OK);
    EQ_LIT(out.p, out.n, "\x88\x00");
    oe_arena_free(a);
}

/* --- 7. the caps ----------------------------------------------------------------- */

/* Two bytes below `cap`, then one frame of three and one of two.
 *
 * Deliberately white-box: the accumulated counter is set rather than reached by
 * sending a megabyte, because the check under test is one line and the
 * alternative is a test nobody runs under a sanitizer. A per-frame cap alone
 * would let a thousand maximal continuation frames assemble a quarter of a
 * gigabyte at a server's OE_WS_MAX_FRAME. */
static void message_cap_holds_at(oe_ws_role role, size_t cap)
{
    peer        pr;
    oe_ws_msg   ev;
    bool        srv = (role == OE_WS_SERVER);
    /* A client reads SERVER frames, which are never masked; a server reads
     * CLIENT frames, which always are. Same field, opposite obligation, so the
     * same cap has to be reached with two different byte strings. */
    const char *over   = srv ? "\x80\x83\x00\x00\x00\x00" "abc" : "\x80\x03" "abc";
    size_t      over_n = srv ? 9u : 5u;
    const char *fits   = srv ? "\x80\x82\x00\x00\x00\x00" "ab" : "\x80\x02" "ab";
    size_t      fits_n = srv ? 8u : 4u;

    peer_open(&pr, role);
    pr.r.in_message  = true;
    pr.r.msg_is_text = false;
    pr.r.msg_len     = cap - 2;

    T_EQ_INT(feed(&pr, over, over_n, &ev), OE_ETOOBIG);
    T_EQ_INT(pr.r.fail.code, 1009);
    /* 0x03F1 = 1009. A client masks its Close, so only the first two header
     * bytes and the code are comparable across the two roles. */
    T_EQ_INT((unsigned char) pr.out.p[0], 0x88);
    peer_close(&pr);

    /* Two bytes fit exactly, and exactly is allowed. */
    peer_open(&pr, role);
    pr.r.in_message  = true;
    pr.r.msg_is_text = false;
    pr.r.msg_len     = cap - 2;
    T_EQ_INT(feed(&pr, fits, fits_n, &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_BINARY);
    peer_close(&pr);
}

static void the_reassembled_total_is_what_is_capped(void)
{
    /* ONE FIELD, TWO CAPS, PICKED BY THE READER'S ROLE — the same asymmetry the
     * per-FRAME cap has, though not the same direction, and the difference is
     * worth the paragraph. Before the split, a peer that opened a fragmented
     * message and never sent FIN parked a whole message cap per socket and
     * every individual frame was legal.
     *
     * THE CLIENT'S IS NOW THE SMALLER OF THE TWO, which reads backwards until
     * you separate the two things a length cap can mean. A SERVER's number
     * bounds what a stranger may make it READ, and if the parse then does not
     * fit its arena the answer is a defined 1011 — a server owes a stranger no
     * parse. A CLIENT's number is an advertisement to the one peer its operator
     * chose, so it has to bound what can be read AND what can be built out of
     * it, which makes it that handle's message arena divided by the measured
     * cost of parsing a byte (OE_JSON_ARENA_PER_BYTE). Dividing is what made it
     * smaller. src/client/client.c asserts the division at compile time. */
    message_cap_holds_at(OE_WS_CLIENT, OE_WS_MAX_MESSAGE);
    message_cap_holds_at(OE_WS_SERVER, OE_WS_MAX_MESSAGE_SERVER);
    T_TRUE(OE_WS_MAX_MESSAGE < OE_WS_MAX_MESSAGE_SERVER);

    /* And the two really are different numbers on the same field: one more byte
     * at the client's ceiling is refused by a client and carried by a server. */
    {
        peer      pr;
        oe_ws_msg ev;

        peer_open(&pr, OE_WS_CLIENT);
        pr.r.in_message  = true;
        pr.r.msg_is_text = false;
        pr.r.msg_len     = OE_WS_MAX_MESSAGE;
        T_EQ_INT(feed(&pr, LIT("\x80\x01" "a"), &ev), OE_ETOOBIG);
        peer_close(&pr);

        peer_open(&pr, OE_WS_SERVER);
        pr.r.in_message  = true;
        pr.r.msg_is_text = false;
        pr.r.msg_len     = OE_WS_MAX_MESSAGE;
        T_EQ_INT(feed(&pr, LIT("\x80\x81\x00\x00\x00\x00" "a"), &ev), OE_OK);
        peer_close(&pr);
    }
}

static void an_exhausted_arena_is_1011_and_not_the_peer_s_fault(void)
{
    oe_arena    *a = oe_arena_new(0, (size_t) 4096);
    oe_buf       msg, out;
    oe_ws_reader r;
    oe_ws_msg    ev;
    size_t       used = 0;
    char         frame[8 + 8000];

    T_TRUE(a != NULL);

    /* A masked binary frame of 8000 bytes (0x1F40) arriving at a reader whose
     * arena is budgeted at four kilobytes. The frame is legal, well under every
     * cap, and simply does not fit. */
    memset(frame, 0, sizeof frame);
    frame[0] = (char) 0x82;
    frame[1] = (char) 0xfe;
    frame[2] = (char) 0x1f;
    frame[3] = (char) 0x40;
    /* the four mask bytes are zero, so the payload is its own plaintext */

    oe_buf_init(&msg, a);
    oe_buf_init(&out, a);
    oe_ws_reader_init(&r, OE_WS_SERVER, &msg, &out);

    T_EQ_INT(oe_ws_read(&r, frame, sizeof frame, &ev, &used), OE_ENOMEM);
    /* 1011 and not 1009: the peer asked for something we had agreed to carry.
     * Blaming it for our budget teaches a client to retry with a smaller
     * message that also fails. */
    T_EQ_INT(r.fail.code, 1011);
    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_accept_token_is_a_published_vector);
    T_RUN(a_captured_upgrade_is_accepted_and_answered);
    T_RUN(a_handshake_that_is_missing_a_rule_is_refused);
    T_RUN(a_connection_field_with_several_tokens_still_upgrades);
    T_RUN(a_nonce_with_non_canonical_trailing_bits_still_upgrades);
    T_RUN(a_refusal_names_the_version_we_speak);
    T_RUN(the_client_asks_and_then_checks_the_answer);
    T_RUN(a_wrong_answer_is_not_an_upgrade);

    T_RUN(the_rfc_5_7_frames_round_trip);
    T_RUN(the_writer_always_picks_the_shortest_length_form);
    T_RUN(every_rule_in_the_frame_parser_has_a_close_code);
    T_RUN(an_incomplete_frame_is_never_an_error);

    T_RUN(a_whole_message_arrives_as_one_event);
    T_RUN(fragments_become_one_message_and_nothing_before_the_last);
    T_RUN(a_control_frame_may_sit_between_two_fragments);
    T_RUN(a_pong_is_reported_and_never_answered);
    T_RUN(the_fragmentation_state_rules_are_enforced);
    T_RUN(an_unmasked_client_frame_is_close_1002_incorrect_masking);
    T_RUN(a_client_reader_refuses_a_masked_server_frame);
    T_RUN(a_client_masks_every_frame_with_a_fresh_key);

    T_RUN(a_character_split_across_two_frames_is_one_character);
    T_RUN(invalid_utf8_in_a_text_frame_is_close_1007);

    T_RUN(a_close_is_echoed_and_ends_the_stream);
    T_RUN(a_close_with_no_code_is_answered_with_no_code);
    T_RUN(a_malformed_close_body_is_a_framing_error);
    T_RUN(the_close_codes_that_may_appear_on_a_wire);
    T_RUN(a_frame_that_does_not_fit_writes_no_header_either);
    T_RUN(a_close_reason_is_cut_on_a_character_boundary);

    T_RUN(the_reassembled_total_is_what_is_capped);
    T_RUN(an_exhausted_arena_is_1011_and_not_the_peer_s_fault);
    return T_SUMMARY("t_ws");
}
