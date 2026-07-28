/* mkseeds.c — the seed corpus, derived from the recorded reference exchanges.
 * Not protocol; see docs/FUZZING.md.
 *
 * WHY A SEED CORPUS IS THE WHOLE GAME FOR THIS PROGRAM. A fuzzer that starts
 * from random bytes spends its entire budget discovering that a request begins
 * with four capital letters and a space. One that starts from
 * `POST /step HTTP/1.1\r\nHost: ...` starts at the router. Every byte in
 * tests/fixtures/reference-corpus.json came off a real Python server, so the
 * seeds below are not plausible traffic — they are the traffic, and mutating
 * them lands in the neighbourhood of valid rather than in the space of noise.
 *
 * WHAT IT WRITES, one file per input, into six directories:
 *
 *   http/     every recorded HTTP request and every WebSocket handshake,
 *             verbatim
 *   json/     every request body and every frame payload in either direction —
 *             the documents, without their envelopes
 *   session/  every WebSocket text frame's payload, which is exactly what
 *             oe_session_frame takes
 *   ws/       those same payloads wrapped in real RFC 6455 frames, masked for a
 *             server to read and unmasked for a client, plus the handful of
 *             frames no recording contains because no reference client sends
 *             them
 *   client/   what a SERVER said, which is the direction our client parses
 *   tool/     the requests recorded against the two servers that HAVE a tool
 *             surface, and only those. The gate on every line of tool code is
 *             `env->tools != NULL`, so a seed captured from an environment
 *             without one puts the mutator outside the wall rather than inside
 *             it — the selection is by PORT, which is a fact the corpus records
 *             about each case, and it is the same fact tests/t_replay.c picks
 *             an environment with
 *
 * The generated corpus is build output and is not committed.
 * tests/fuzz/corpus/ holds the other half: inputs a recording cannot contain,
 * and the regression cases fuzzing has already found.
 *
 * IT PARSES THE FIXTURE WITH THE PARSER IT IS SEEDING, which is deliberate. If
 * oe_json_parse cannot read the corpus file, the corpus file is not what the
 * replay test thinks it is either.
 */
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Bigger than the fixture and bigger than any frame built from it; this program
 * is a build step and its budget is not a security boundary. */
#define SEED_ARENA_MAX ((size_t) (32u * 1024u * 1024u))

static const char *out_root;
static unsigned    written;

/* --- writing one file ------------------------------------------------------ */

static void emit(const char *dir, const char *stem, unsigned index,
                 const char *ext, oe_str body)
{
    char  path[512];
    FILE *f;

    if (body.p == NULL && body.n > 0) {
        return;
    }
    if (snprintf(path, sizeof path, "%s/%s/%03u-%s.%s", out_root, dir, index,
                 stem, ext)
        >= (int) sizeof path) {
        return;
    }
    f = fopen(path, "wb");
    if (f == NULL) {
        (void) fprintf(stderr, "mkseeds: cannot write %s\n", path);
        return;
    }
    if (body.n > 0) {
        (void) fwrite(body.p, 1, body.n, f);
    }
    (void) fclose(f);
    written++;
}

/* --- the fixture ------------------------------------------------------------ */

static oe_str field(const oe_json *obj, const char *key)
{
    oe_str s = oe_str_empty();

    (void) oe_json_str(oe_json_get(obj, oe_str_cstr(key)), &s);
    return s;
}

/* An HTTP message's body is what follows the blank line. Found by scanning
 * rather than by parsing, because a seed generator that needed the parser to
 * work would produce no seeds on the day the parser broke. */
static oe_str body_of(oe_str message)
{
    size_t i;

    for (i = 0; i + 3 < message.n; i++) {
        if (message.p[i] == '\r' && message.p[i + 1] == '\n'
            && message.p[i + 2] == '\r' && message.p[i + 3] == '\n') {
            return oe_str_of(message.p + i + 4, message.n - i - 4);
        }
    }
    return oe_str_empty();
}

/* --- the ws/ directory, where the seeds have to be built rather than copied --
 *
 * A recording holds the payloads, not the frames: the reference client's
 * masking key is random and was never captured, and neither was any frame a
 * conforming client would refuse to send. So the frames are synthesised here,
 * with a FIXED mask key, which is what makes the corpus reproducible.
 *
 * The leading byte is the role selector fuzz_ws.c reads off the front of its
 * input — 0 for a server reading a masked client frame, 1 for a client reading
 * an unmasked server one. */
static void emit_frame(unsigned index, const char *stem, oe_ws_role reader,
                       oe_ws_opcode op, bool fin, oe_str payload, oe_arena *a)
{
    static const unsigned char key[4] = { 0x37, 0xfa, 0x21, 0x3d };
    oe_buf                    *b      = oe_buf_new(a);

    if (b == NULL) {
        return;
    }
    oe_buf_put_char(b, (reader == OE_WS_SERVER) ? (char) 0 : (char) 1);
    oe_ws_write_frame(b, op, fin, payload,
                      (reader == OE_WS_SERVER) ? key : NULL);
    if (!oe_buf_ok(b)) {
        return;
    }
    emit("ws", stem, index, "bin", oe_buf_str(b));
}

/* The two servers in the capture that declare a tool surface: the reference's
 * own MCP echo environment on 8902 and the branch-3 `mcp_server`-only
 * environment on 8906. Named here rather than sniffed from the request text,
 * because "this document mentions tools/call" and "this document was sent to a
 * server that has tools" are different questions and only the second one picks
 * the seeds that reach past the gate. */
static bool has_tool_surface(const oe_json *c)
{
    int64_t port = oe_json_int(oe_json_get(c, OE_STR("port")), 0);

    return port == 8902 || port == 8906;
}

int main(int argc, char **argv)
{
    oe_arena      *a;
    oe_str         doc = oe_str_empty();
    oe_json       *root;
    const oe_json *cases;
    FILE          *f;
    size_t         i;
    unsigned       n_http = 0;
    unsigned       n_json = 0;
    unsigned       n_ws   = 0;
    unsigned       n_sess = 0;
    unsigned       n_client = 0;
    unsigned       n_tool = 0;
    oe_err         e      = OE_OK;
    char          *slurp;
    size_t         got;

    if (argc != 3) {
        (void) fprintf(stderr,
                       "usage: mkseeds <reference-corpus.json> <output-root>\n");
        return 2;
    }
    out_root = argv[2];

    a = oe_arena_new(0, SEED_ARENA_MAX);
    if (a == NULL) {
        return 1;
    }
    slurp = oe_arena_alloc(a, SEED_ARENA_MAX / 2);
    if (slurp == NULL) {
        oe_arena_free(a);
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL) {
        (void) fprintf(stderr, "mkseeds: cannot read %s\n", argv[1]);
        oe_arena_free(a);
        return 1;
    }
    got = fread(slurp, 1, SEED_ARENA_MAX / 2, f);
    (void) fclose(f);
    doc  = oe_str_of(slurp, got);
    root = oe_json_parse(a, doc.p, doc.n, &e);
    if (root == NULL) {
        (void) fprintf(stderr, "mkseeds: %s is not JSON (%s)\n", argv[1],
                       oe_err_name(e));
        oe_arena_free(a);
        return 1;
    }
    cases = oe_json_get(root, OE_STR("cases"));

    for (i = 0; i < oe_json_len(cases); i++) {
        const oe_json *c    = oe_json_at(cases, i);
        oe_str         kind = field(c, "kind");

        if (oe_str_eq(kind, OE_STR("http"))) {
            oe_str req = field(c, "request");
            oe_str rsp = field(c, "response");

            emit("http", "req", n_http++, "raw", req);
            emit("json", "body", n_json++, "json", body_of(req));
            emit("json", "resp", n_json++, "json", body_of(rsp));
            if (has_tool_surface(c)) {
                /* The BODY and not the message: fuzz_tool.c takes one document,
                 * because both of its doors do. */
                emit("tool", "mcp", n_tool++, "json", body_of(req));
            }
        } else {
            const oe_json *frames = oe_json_get(c, OE_STR("frames"));
            size_t         k;

            emit("http", "upgrade", n_http++, "raw", field(c, "handshake_request"));
            for (k = 0; k < oe_json_len(frames); k++) {
                const oe_json *fr  = oe_json_at(frames, k);
                oe_str         in  = field(fr, "request");
                oe_str         out = field(fr, "response");

                emit("session", "frame", n_sess++, "txt", in);
                emit("json", "frame", n_json++, "json", in);
                emit("json", "reply", n_json++, "json", out);
                if (has_tool_surface(c)) {
                    emit("tool", "frame", n_tool++, "txt", in);
                }
                /* The client target reads what a SERVER said, so its seed is
                 * the RESPONSE and not the request — the other direction of the
                 * same exchange. No NUL, so the URL half is empty until the
                 * mutator inserts one. */
                emit("client", "reply", n_client++, "txt", out);
                emit_frame(n_ws++, "client", OE_WS_SERVER, OE_WS_OP_TEXT, true,
                           in, a);
                emit_frame(n_ws++, "server", OE_WS_CLIENT, OE_WS_OP_TEXT, true,
                           out, a);
            }
        }
    }

    /* The frames no recording can contain, because a conforming client does not
     * send them and a conforming server does not answer them. Each one puts the
     * mutator down inside a branch of validate_frame() rather than outside the
     * parser. */
    emit_frame(n_ws++, "ping", OE_WS_SERVER, OE_WS_OP_PING, true,
               OE_STR("heartbeat"), a);
    emit_frame(n_ws++, "pong", OE_WS_SERVER, OE_WS_OP_PONG, true,
               oe_str_empty(), a);
    emit_frame(n_ws++, "close", OE_WS_SERVER, OE_WS_OP_CLOSE, true,
               OE_STR("\x03\xe8" "bye"), a);
    emit_frame(n_ws++, "fragment", OE_WS_SERVER, OE_WS_OP_TEXT, false,
               OE_STR("{\"type\":\"re"), a);
    emit_frame(n_ws++, "continue", OE_WS_SERVER, OE_WS_OP_CONT, true,
               OE_STR("set\",\"data\":{}}"), a);
    emit_frame(n_ws++, "binary", OE_WS_SERVER, OE_WS_OP_BIN, true,
               OE_STR("\x00\x01\x02\xff"), a);
    emit_frame(n_ws++, "utf8", OE_WS_SERVER, OE_WS_OP_TEXT, true,
               OE_STR("\xf0\x9f\x92\xa9\xc2\xb5\xe2\x82\xac"), a);

    (void) printf("mkseeds: %u files from %lu cases -> %s\n", written,
                  (unsigned long) oe_json_len(cases), out_root);
    oe_arena_free(a);
    return 0;
}
