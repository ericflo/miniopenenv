/* oe_probe.c — READ:13b — the wire, printed. An annotated frame dumper for any OpenEnv
 * server: ours, the Python reference, or something a third party wrote.
 *
 * WHAT THIS IS. A program that speaks the protocol slowly and out loud. Every
 * byte it sends and every byte it receives is printed, and beside each part is
 * a line naming what that part IS and which rule put it there. Read the output
 * of `--episode` top to bottom and WebSocket stops being a black box: the
 * handshake is four headers and one SHA-1, and a frame header is at most
 * fourteen bytes, printed here in hexadecimal with the meaning of every bit
 * beside it.
 *
 * WHAT THIS IS NOT. A client library, and deliberately not built on ours. This
 * file uses src/wire/ only — sockets, HTTP, RFC 6455, JSON — and nothing from
 * src/proto/ or src/client/. A frame dumper that showed you its own
 * abstractions would be showing you the wrong thing; what scrolls past is the
 * wire, not our idea of the wire. If you want the ergonomic client, that is
 * <openenv/openenv.h> and examples/oe_agent.c.
 *
 * WHAT IT REFUSES. TLS (so `https://` and `wss://` are refused by name rather
 * than by a confusing failure), keep-alive, compression, and any environment
 * knowledge at all: the action it steps with is `{}` unless you pass --action,
 * because an action shape is the environment's business and GET /schema is
 * where it is published.
 *
 * ITS OWN LIMIT, STATED. One 64 KiB input buffer, so a server frame larger
 * than that is reported and ends the run. The library's own reader grows and
 * refuses at OE_WS_MAX_FRAME instead; this program is a demonstration and says
 * so rather than pretending.
 *
 *     oe_probe [URL] [--health] [--metadata] [--schema] [--episode]
 *              [--steps N] [--action JSON] [--past-done]
 *
 * With no mode flag it runs all four, in that order, which is the whole tour.
 *
 * WHY --past-done EXISTS. The protocol says a step taken after `done` returns
 * the terminal observation unchanged, `reward` null and `done` still true — a
 * rule every server here honours and no transcript could show, because this
 * program stopped stepping the moment `done` came back. A rule demonstrated is
 * worth more than a rule asserted, so the flag keeps stepping and prints the
 * exchange. It changes nothing else: an episode that never ends inside --steps
 * never notices it.
 */

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* One buffer for one connection at a time, which is all a lock-step probe ever
 * has. See the banner: a bigger frame than this ends the run with a message. */
#define IN_CAP   ((size_t) 65536)
#define HOST_CAP ((size_t) 256)
#define BASE_CAP ((size_t) 256)

/* Every wait in this program is bounded. A probe that hangs teaches nothing. */
#define PROBE_TIMEOUT_MS 10000

#define EXIT_OK    0
#define EXIT_FAIL  1
#define EXIT_USAGE 2

/* =============================================================================
 * 1. Printing
 *
 * Three prefixes, and the whole output format is these three:
 *
 *     >>   bytes this program sent
 *     <<   bytes the server sent
 *      ~   an annotation. Never bytes; always our prose.
 *
 * Peer bytes reach a terminal here, so every C0 control byte and DEL is escaped
 * on the way out. A server that answered with a raw escape sequence would
 * otherwise be repainting the screen of whoever pointed this program at it, and
 * a diagnostic tool that can be lied to by its subject is not one. Bytes at or
 * above 0x80 pass through: observations are UTF-8 and mangling them would hide
 * the thing being inspected.
 * ========================================================================== */

static void ann(const char *text)
{
    printf("  ~ %s\n", text);
}

/* SOME RULES ARE WORTH SAYING ONCE. The masking rule is true of every frame
 * this program sends, and printing it six times would train a reader to skip
 * the annotations — which are the only thing here that is not already on the
 * wire. So a block of lines carries its own "already said" bit, and the fourth
 * frame prints only what is new about the fourth frame. */
typedef struct {
    bool               said;
    const char *const *lines; /* NULL-terminated */
} note_block;

static void say_once(note_block *b)
{
    size_t i;

    if (b == NULL || b->said) {
        return;
    }
    b->said = true;
    for (i = 0; b->lines[i] != NULL; i++) {
        ann(b->lines[i]);
    }
}

/* Every rule that is true of more than one frame, in one place. Read this
 * array and you have read the annotations. */
/* clang-format off */
static const char *const L_REQHEAD[] = {
    "every line above ends CRLF, and the blank line ends the head.",
    "Connection: close — one exchange per connection. This program does not",
    "  pipeline, and neither does the server: it says `connection: close` on",
    "  every response and means it.",
    NULL
};
static const char *const L_LEN7[] = {
    "the 7-bit form: a length under 126 is the length field itself, and no",
    "  further bytes were needed to say so.",
    NULL
};
static const char *const L_LENEXT[] = {
    "126 and 127 are escapes, not lengths: they say the real length follows in",
    "  two or eight big-endian bytes. RFC 6455 also requires the SHORTEST form",
    "  that fits, which is why wire/ws.c refuses a padded one with 1002.",
    NULL
};
static const char *const L_MASKKEY[] = {
    "the four mask bytes: every payload byte on the wire is XORed with them,",
    "  cycling every 4. That is why a capture of a client frame looks like",
    "  noise and a capture of a server frame is readable text.",
    NULL
};
static const char *const L_CONTROL[] = {
    "a control frame: it may arrive between the fragments of a message, it is",
    "  never fragmented itself, and its payload is at most 125 bytes.",
    NULL
};
static const char *const L_ERRCODE[] = {
    "an error frame is a NORMAL thing to receive. `code` is the closed set of",
    "  seven a client branches on; `message` is prose and must never be parsed.",
    NULL
};
static const char *const L_ERRTERM[] = {
    "three of the seven are TERMINAL — CAPACITY_REACHED, FACTORY_ERROR and",
    "  SESSION_ERROR — and mean the socket is already closing. A client that",
    "  retries on a terminal code is a client that spins.",
    NULL
};
static const char *const L_ERRRECOV[] = {
    "the other four leave the socket open: send another frame and carry on.",
    NULL
};
static const char *const L_MASK[] = {
    "a client MUST mask every frame it sends and a server MUST NOT mask any",
    "  (RFC 6455 §5.1). Same protocol, opposite obligations, decided entirely",
    "  by which end of the socket you are. The key is fresh for every frame.",
    NULL
};
static const char *const L_XOR[] = {
    "the payload as we wrote it. On the wire every byte of it is XORed with",
    "  the four-byte key above, which is why a capture looks like noise.",
    NULL
};
static const char *const L_UNMASKED[] = {
    "MASK=0, as a server frame must be. A masked frame from a server is a",
    "  protocol error and closes the socket with 1002.",
    NULL
};
static const char *const L_ENVELOPE[] = {
    "two keys, always in this order: `type`, then `data`. There is no id, no",
    "  sequence number and no correlation field — the protocol is lock-step,",
    "  so the answer to your last frame is the next frame you read.",
    NULL
};
static const char *const L_AUTOREPLY[] = {
    "the reader wrote that reply itself. Three of them are not optional in",
    "  RFC 6455 — a Pong for every Ping, an echo for every Close, and the",
    "  Close that carries a framing error — and a caller that has to remember",
    "  them will one day not.",
    NULL
};
static const char *const L_FOURKEY[] = {
    "the four-key envelope, and it is the whole payload: observation, reward,",
    "  done, metadata. No terminated/truncated pair, no info dict, no episode",
    "  object, no protocol version. The negative space teaches as much as the",
    "  fields do.",
    NULL
};
static const char *const L_DONE[] = {
    "`done` is at the TOP level of `data`, beside `observation` and not inside",
    "  it — and it is the ONLY terminal signal this protocol has: no",
    "  terminated/truncated pair, no info dict. `reward` sits beside it for the",
    "  same reason. Run --schema to see the trap the schema sets around both.",
    NULL
};
static const char *const L_META_NESTED[] = {
    "`metadata` also appears INSIDE observation, unconditionally. It is emitted",
    "  twice on purpose, and the nested copy is the one always present.",
    NULL
};
static const char *const L_META_ABSENT[] = {
    "no top-level `metadata` key: it was empty, and this transport omits an",
    "  empty one. HTTP sends `\"metadata\":null` instead — same value, two",
    "  encodings. WART-04.",
    NULL
};
static const char *const L_RESET[] = {
    "`data` is optional on reset and its contents are NOT validated: the",
    "  reference forwards them as keyword arguments and silently drops whatever",
    "  does not fit reset()'s signature. Over HTTP the same object is a 422.",
    NULL
};
static const char *const L_STEP[] = {
    "the action is the BARE value of `data`. POST /step wraps the identical",
    "  object under an \"action\" key; this transport does not. That asymmetry is",
    "  the single thing a hand-written client gets wrong first.",
    NULL
};
static const char *const L_STATE[] = {
    "`state` carries no `data` key at all. Sending \"data\":{} is a",
    "  VALIDATION_ERROR at loc [\"data\"] — the envelope models forbid extras.",
    NULL
};
static const char *const L_CLOSE[] = {
    "the one message answered with SILENCE. No frame comes back; the server",
    "  breaks its loop and performs the CLOSING HANDSHAKE instead, which is what",
    "  you are about to watch.",
    NULL
};

static note_block N_ERRCODE     = { false, L_ERRCODE };
static note_block N_ERRTERM     = { false, L_ERRTERM };
static note_block N_ERRRECOV    = { false, L_ERRRECOV };
static note_block N_REQHEAD     = { false, L_REQHEAD };
static note_block N_LEN7        = { false, L_LEN7 };
static note_block N_LENEXT      = { false, L_LENEXT };
static note_block N_MASKKEY     = { false, L_MASKKEY };
static note_block N_CONTROL     = { false, L_CONTROL };
static note_block N_MASK        = { false, L_MASK };
static note_block N_XOR         = { false, L_XOR };
static note_block N_UNMASKED    = { false, L_UNMASKED };
static note_block N_ENVELOPE    = { false, L_ENVELOPE };
static note_block N_AUTOREPLY   = { false, L_AUTOREPLY };
static note_block N_FOURKEY     = { false, L_FOURKEY };
static note_block N_DONE        = { false, L_DONE };
static note_block N_META_NESTED = { false, L_META_NESTED };
static note_block N_META_ABSENT = { false, L_META_ABSENT };
static note_block N_RESET       = { false, L_RESET };
static note_block N_STEP        = { false, L_STEP };
static note_block N_STATE       = { false, L_STATE };
static note_block N_CLOSE       = { false, L_CLOSE };
/* clang-format on */

static void bar(const char *title)
{
    size_t n = strlen(title);
    size_t i;

    printf("\n=== %s ", title);
    for (i = n + 5; i < 78; i++) {
        putchar('=');
    }
    putchar('\n');
}

static void put_escaped(oe_str line)
{
    size_t i;

    for (i = 0; i < line.n; i++) {
        unsigned char c = (unsigned char) line.p[i];

        if (c < 0x20 || c == 0x7f) {
            printf("\\x%02x", (unsigned) c);
        } else {
            putchar((int) c);
        }
    }
}

/* A block of bytes, one output line per input line, each carrying `dir`. The
 * CRLF that ends every HTTP line is not printed as \x0d\x0a: it is announced
 * once, in an annotation, because forty escaped line endings hide the header
 * names that are the point. */
static void put_block(const char *dir, oe_str s)
{
    size_t start = 0;
    size_t i;

    for (i = 0; i <= s.n; i++) {
        if (i == s.n || s.p[i] == '\n') {
            oe_str line = oe_str_of(s.p + start, i - start);

            if (line.n > 0 && line.p[line.n - 1] == '\r') {
                line.n--;
            }
            if (i == s.n && line.n == 0 && start == s.n) {
                break; /* trailing newline: no phantom empty line after it */
            }
            if (line.n == 0) {
                printf("%s\n", dir); /* the blank line, with no trailing space */
            } else {
                printf("%s ", dir);
                put_escaped(line);
                putchar('\n');
            }
            start = i + 1;
        }
    }
}

static void put_hex(const char *dir, const char *p, size_t n, const char *what)
{
    size_t i;

    printf("%s ", dir);
    for (i = 0; i < n; i++) {
        printf("%02x ", (unsigned) (unsigned char) p[i]);
    }
    printf("  (%lu bytes: %s)\n", (unsigned long) n, what);
}

/* =============================================================================
 * 2. The target
 *
 * `http://host:port/base` — and the base path is kept, because PROTOCOL §8.B.1
 * derives the WebSocket URL by right-stripping '/' and appending "/ws" to
 * whatever was left. A server behind a path-prefixing proxy is therefore
 * reachable, and no query parameter is ever added.
 * ========================================================================== */

typedef struct {
    char     host[HOST_CAP]; /* NUL-terminated: oe_net_connect takes a C string */
    char     base[BASE_CAP]; /* "" or "/prefix", never with a trailing '/'      */
    uint16_t port;
} probe_target;

static bool copy_cstr(char *dst, size_t cap, oe_str s)
{
    if (s.n + 1 > cap || oe_str_has_nul(s)) {
        return false;
    }
    if (s.n > 0) {
        memcpy(dst, s.p, s.n);
    }
    dst[s.n] = '\0';
    return true;
}

static bool eat_prefix(oe_str *s, oe_str prefix)
{
    if (!oe_str_starts_with(*s, prefix)) {
        return false;
    }
    *s = oe_str_of(s->p + prefix.n, s->n - prefix.n);
    return true;
}

static bool target_parse(const char *url, probe_target *t)
{
    oe_str s    = oe_str_cstr(url);
    oe_str host = oe_str_empty();
    oe_str base = oe_str_empty();
    size_t at   = 0;

    memset(t, 0, sizeof *t);
    t->port = 8000; /* the container contract; see oe_serve_opts.port */

    (void) (eat_prefix(&s, OE_STR("http://")) || eat_prefix(&s, OE_STR("ws://")));

    /* A bracketed IPv6 literal first, because its address contains the ':' that
     * separates a host from a port everywhere else. */
    if (s.n > 0 && s.p[0] == '[') {
        if (!oe_str_chr(s, ']', &at)) {
            return false;
        }
        host = oe_str_of(s.p + 1, at - 1);
        s    = oe_str_of(s.p + at + 1, s.n - at - 1);
    } else {
        size_t cut = s.n;

        if (oe_str_chr(s, '/', &at) && at < cut) {
            cut = at;
        }
        if (oe_str_chr(s, ':', &at) && at < cut) {
            cut = at;
        }
        host = oe_str_of(s.p, cut);
        s    = oe_str_of(s.p + cut, s.n - cut);
    }

    if (s.n > 0 && s.p[0] == ':') {
        uint64_t v   = 0;
        size_t   cut = 0;

        s   = oe_str_of(s.p + 1, s.n - 1); /* past the ':' first, then measure */
        cut = s.n;
        if (oe_str_chr(s, '/', &at)) {
            cut = at;
        }
        if (!oe_parse_u64(oe_str_of(s.p, cut), &v) || v == 0 || v > 65535) {
            return false;
        }
        t->port = (uint16_t) v;
        s       = oe_str_of(s.p + cut, s.n - cut);
    }
    base = s;
    while (base.n > 0 && base.p[base.n - 1] == '/') {
        base.n--; /* rstrip("/"), exactly as the reference client does */
    }
    if (host.n == 0) {
        return false;
    }
    return copy_cstr(t->host, HOST_CAP, host) && copy_cstr(t->base, BASE_CAP, base);
}

/* The Host header value, which carries the port whenever it is not the scheme's
 * default. We always send it, because we always know it. */
static oe_str host_header(oe_arena *a, const probe_target *t)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, t->host);
    oe_buf_put_char(&b, ':');
    oe_buf_put_u64(&b, t->port);
    return oe_buf_str(&b);
}

static oe_str route_of(oe_arena *a, const probe_target *t, const char *route)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, t->base);
    oe_buf_put_cstr(&b, route);
    return oe_buf_str(&b);
}

/* =============================================================================
 * 3. One connection
 *
 * The whole state of this program: where to dial, an arena, a descriptor, and
 * the bytes that have arrived and not yet been consumed. There is no event
 * loop, because a probe is strictly lock-step by definition — it says one thing
 * and then waits for the answer to that thing.
 * ========================================================================== */

typedef struct {
    probe_target t;
    oe_arena    *a;
    int          fd;
    size_t       have;
    char         in[IN_CAP];
} probe;

static oe_err dial(probe *p)
{
    oe_err e;

    p->have = 0;
    e       = oe_net_connect(p->t.host, p->t.port, PROBE_TIMEOUT_MS, &p->fd);
    if (e != OE_OK) {
        fprintf(stderr, "oe_probe: cannot connect to %s:%u (%s)\n", p->t.host,
                (unsigned) p->t.port, oe_err_name(e));
    }
    return e;
}

static void hangup(probe *p)
{
    if (p->fd >= 0) {
        oe_net_close(p->fd);
        p->fd = -1;
    }
    p->have = 0;
}

static oe_err refill(probe *p)
{
    size_t got = 0;
    oe_err e;

    if (p->have >= IN_CAP) {
        return OE_ETOOBIG;
    }
    e = oe_net_read_some(p->fd, p->in + p->have, IN_CAP - p->have, PROBE_TIMEOUT_MS,
                         &got);
    if (e != OE_OK) {
        return e;
    }
    p->have += got;
    return OE_OK;
}

static oe_err send_str(probe *p, oe_str s)
{
    return oe_net_write_all(p->fd, s.p, s.n, PROBE_TIMEOUT_MS);
}

/* =============================================================================
 * 4. HTTP
 *
 * src/wire/http.c parses REQUESTS, because that is what a server does with
 * them. A client needs the mirror image, and rather than grow the library a
 * fifth of a parser this file reads a response the small honest way: find the
 * blank line, read `content-length` more bytes. `Connection: close` means
 * end-of-stream is also an answer, so a server that omits the length still
 * works.
 * ========================================================================== */

/* One header value out of a response head. Names are case-insensitive and
 * folded continuation lines do not exist in anything we will meet. */
static bool head_value(oe_str head, oe_str name, oe_str *out)
{
    oe_str rest = head;

    while (rest.n > 0) {
        oe_str line = rest;
        oe_str key  = oe_str_empty();
        oe_str val  = oe_str_empty();
        size_t at   = 0;

        if (oe_str_chr(rest, '\n', &at)) {
            line = oe_str_of(rest.p, at);
            rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        } else {
            rest = oe_str_empty();
        }
        if (line.n > 0 && line.p[line.n - 1] == '\r') {
            line.n--;
        }
        if (!oe_str_split(line, ':', &key, &val)) {
            continue; /* the status line, or the blank line */
        }
        if (oe_str_ieq(oe_str_trim_ows(key), name)) {
            *out = oe_str_trim_ows(val);
            return true;
        }
    }
    return false;
}

static int status_of(oe_str head)
{
    oe_str   rest = head;
    oe_str   tok  = oe_str_empty();
    uint64_t v    = 0;
    size_t   at   = 0;

    if (!oe_str_chr(rest, ' ', &at)) {
        return 0;
    }
    rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
    tok  = rest;
    if (oe_str_chr(rest, ' ', &at)) {
        tok = oe_str_of(rest.p, at);
    }
    if (!oe_parse_u64(tok, &v) || v > 599) {
        return 0;
    }
    return (int) v;
}

/* GET one route and print the exchange. `out_body` is a slice of p->in and dies
 * at the next call on this probe — the memory rule, applied to a program that
 * has one buffer. */
static oe_err http_get(probe *p, const char *route, int *out_status, oe_str *out_body)
{
    oe_buf   req;
    oe_str   head     = oe_str_empty();
    oe_str   len_text = oe_str_empty();
    size_t   head_len = 0;
    size_t   scanned  = 0;
    size_t   want     = 0;
    oe_err   e;

    *out_status = 0;
    *out_body   = oe_str_empty();
    oe_arena_reset(p->a);
    if (dial(p) != OE_OK) {
        return OE_EIO;
    }

    oe_buf_init(&req, p->a);
    oe_buf_put_cstr(&req, "GET ");
    oe_buf_put_str(&req, route_of(p->a, &p->t, route));
    oe_buf_put_cstr(&req, " HTTP/1.1\r\nHost: ");
    oe_buf_put_str(&req, host_header(p->a, &p->t));
    oe_buf_put_cstr(&req, "\r\nAccept: application/json\r\nConnection: close\r\n\r\n");
    if (!oe_buf_ok(&req)) {
        hangup(p);
        return OE_ENOMEM;
    }
    put_block(">>", oe_buf_str(&req));
    say_once(&N_REQHEAD);
    e = send_str(p, oe_buf_str(&req));
    if (e != OE_OK) {
        hangup(p);
        return e;
    }

    for (;;) {
        oe_http_head_state st = oe_http_head_scan(p->in, p->have, &scanned, &head_len);

        if (st == OE_HTTP_HEAD_COMPLETE) {
            break;
        }
        if (st == OE_HTTP_HEAD_TOO_LONG) {
            hangup(p);
            return OE_ETOOBIG;
        }
        e = refill(p);
        if (e != OE_OK) {
            hangup(p);
            return e;
        }
    }
    head        = oe_str_of(p->in, head_len);
    *out_status = status_of(head);

    if (head_value(head, OE_STR("content-length"), &len_text)) {
        if (!oe_parse_size(len_text, &want) || want > IN_CAP - head_len) {
            hangup(p);
            return OE_ETOOBIG;
        }
        while (p->have < head_len + want) {
            e = refill(p);
            if (e != OE_OK) {
                hangup(p);
                return e;
            }
        }
    } else {
        /* No length: read until the peer closes, which `Connection: close`
         * makes a legitimate framing rather than a guess. */
        while ((e = refill(p)) == OE_OK) {
            ;
        }
        if (e != OE_EOF) {
            hangup(p);
            return e;
        }
        want = p->have - head_len;
    }

    put_block("<<", head);
    *out_body = oe_str_of(p->in + head_len, want);
    if (want > 0) {
        put_block("<<", *out_body);
    }
    hangup(p);
    return OE_OK;
}

/* =============================================================================
 * 5. The three constant routes
 *
 * Each is one GET and a handful of annotations. What makes them worth printing
 * is that they are the entire machine-readable description OpenEnv publishes: a
 * client that knows only these three can render a form, name the environment
 * and decide whether the server is up, and it can do nothing else.
 * ========================================================================== */

/* A route that answered something other than 200 has nothing for the
 * annotations below to interpret, and pretending otherwise is how a diagnostic
 * tool starts lying. Not implementing a route is a legitimate answer:
 * tour/01_minimal.c serves GET /health and WS /ws and 404s everything else. */
static bool interpretable(int status)
{
    if (status == 200) {
        return true;
    }
    ann("not a 200, so there is nothing below to read. A server is entitled to");
    ann("  answer 404 here — this route is part of the conformance surface, not");
    ann("  of the episode transport, and the two are separable.");
    return false;
}

static bool mode_health(probe *p)
{
    int    status = 0;
    oe_str body   = oe_str_empty();

    bar("GET /health — the readiness contract");
    if (http_get(p, "/health", &status, &body) != OE_OK) {
        return false;
    }
    if (!interpretable(status)) {
        return false; /* the one route whose 200 IS the contract */
    }
    ann("200 means ready. A container provider polls exactly this and only hands");
    ann("  your address to a client after it answers.");
    ann("A conforming client does NOT inspect the body: one dependency-free server");
    ann("  in the reference tree answers {\"status\":\"ok\"} instead of");
    ann("  {\"status\":\"healthy\"} and real clients drive it anyway.");
    return true;
}

static bool mode_metadata(probe *p)
{
    const oe_json *root = NULL;
    int            status = 0;
    oe_str         body   = oe_str_empty();

    bar("GET /metadata — who is answering");
    if (http_get(p, "/metadata", &status, &body) != OE_OK) {
        return false;
    }
    if (!interpretable(status)) {
        return true; /* the exchange completed; the route simply is not there */
    }
    root = oe_json_parse(p->a, body.p, body.n, NULL);
    ann("six keys, always present, always in this order: name, description,");
    ann("  readme_content, version, author, documentation_url. Three of them are");
    ann("  null here — null, not absent. Absent is not one of the options.");
    if (root != NULL) {
        oe_str name = oe_str_empty();

        if (oe_json_str(oe_json_get(root, OE_STR("name")), &name)) {
            printf("  ~ name = ");
            put_escaped(name);
            putchar('\n');
            ann("  which is the environment CLASS name, and NOT the name");
            ann("  GET /list_environments answers with. Two shipped upstream");
            ann("  environments disagree with themselves about this.");
        }
    }
    return true;
}

/* Count what a client can actually act on, which is the question /schema exists
 * to answer. `metadata`, `done` and `reward` are injected by the framework into
 * every environment's schema and belong to OpenEnv rather than to the author —
 * watching them appear in a schema nobody declared them in is the lesson. */
static void schema_summary(const oe_json *schema, const char *side)
{
    const oe_json *model = oe_json_get(schema, oe_str_cstr(side));
    const oe_json *props = oe_json_get(model, OE_STR("properties"));
    size_t         n     = oe_json_len(props);
    size_t         i;

    printf("  ~ %s: %lu properties —", side, (unsigned long) n);
    for (i = 0; i < n; i++) {
        oe_str key = oe_str_empty();

        (void) oe_json_key_at(props, i, &key);
        putchar(' ');
        put_escaped(key);
    }
    putchar('\n');
}

static bool mode_schema(probe *p)
{
    const oe_json *root   = NULL;
    int            status = 0;
    oe_str         body   = oe_str_empty();

    bar("GET /schema — the only machine-readable typing channel");
    if (http_get(p, "/schema", &status, &body) != OE_OK) {
        return false;
    }
    if (!interpretable(status)) {
        return true;
    }
    root = oe_json_parse(p->a, body.p, body.n, NULL);
    ann("three JSON Schema objects: action, observation, state. This is the whole");
    ann("  of what a non-Python client can learn about an environment's shapes.");
    if (root != NULL) {
        schema_summary(root, "action");
        schema_summary(root, "observation");
        schema_summary(root, "state");
    }
    ann("`metadata` in the action, and `done`/`reward`/`metadata` in the");
    ann("  observation, are the framework's, not the author's: every OpenEnv");
    ann("  environment publishes them whether or not it declared them.");
    /* The trap this document sets, and it is the reason this paragraph is HERE
     * and not beside an observation frame: two of the three keys just listed
     * are declared on the observation model and are never serialised inside
     * `observation` on either transport. The schema is where the trap is; the
     * wire is clean. (This note used to hang off the frames, where a reader
     * would hunt for a nested `done` that does not exist. Checked against both
     * transports and all 91 captured cases: it never appears.) */
    ann("AND TWO OF THEM ARE A TRAP. `done` and `reward` are declared on the");
    ann("  observation model here, and NEITHER IS EVER SERIALISED INSIDE");
    ann("  `observation` on any transport — the reference dumps the inner model");
    ann("  with exclude={\"reward\",\"done\"}. Read both from the TOP level of");
    ann("  `data`. Two shipped upstream environments read them from the wrong");
    ann("  place and see the class default forever.");
    ann("`required` is derived from which properties have no `default`.");
    ann("examples/oe_agent.c turns exactly this document into an action.");
    return true;
}

/* =============================================================================
 * 6. The upgrade
 *
 * Four request headers and one answer, and the answer is a SHA-1 the server
 * could only have computed by reading RFC 6455. Both halves are printed and the
 * digest is recomputed here so the equality is visible rather than asserted.
 * ========================================================================== */

static void annotate_accept(oe_str key, oe_str got)
{
    char computed[OE_WS_ACCEPT_LEN];

    if (!oe_ws_accept_token(key, computed, sizeof computed)) {
        return;
    }
    printf("  ~ we computed base64(SHA1(key + \"%s\"))\n", OE_WS_GUID);
    printf("  ~   = ");
    put_escaped(oe_str_of(computed, OE_WS_ACCEPT_LEN));
    putchar('\n');
    printf("  ~ the server said\n  ~   = ");
    put_escaped(got);
    putchar('\n');
    ann(oe_str_eq(got, oe_str_of(computed, OE_WS_ACCEPT_LEN))
            ? "they match. From the next byte on, this socket carries frames."
            : "THEY DIFFER — the answering program never read our request.");
    ann("this proves the peer read the specification and nothing else. It");
    ann("  authenticates nobody: the key is a nonce, not a secret.");
}

static oe_err ws_open(probe *p)
{
    char   keybuf[OE_WS_KEY_B64_LEN];
    oe_str key      = oe_str_empty();
    oe_str accept   = oe_str_empty();
    oe_buf req;
    size_t head_len = 0;
    oe_err e;

    bar("WS /ws — the opening handshake");
    oe_arena_reset(p->a);
    /* Sixteen bytes from the kernel, base64. It is fallible on purpose: a nonce
     * derived from the clock is not a nonce, it merely looks like one to
     * whoever wrote it, so there is no fallback here to reach for. */
    e = oe_ws_client_key(keybuf, sizeof keybuf);
    if (e != OE_OK) {
        fprintf(stderr, "oe_probe: the kernel would not give us 16 random bytes\n");
        return e;
    }
    key = oe_str_of(keybuf, OE_WS_KEY_B64_LEN);
    if (dial(p) != OE_OK) {
        return OE_EIO;
    }

    oe_buf_init(&req, p->a);
    oe_ws_client_write_request(&req, host_header(p->a, &p->t),
                               route_of(p->a, &p->t, "/ws"), key);
    if (!oe_buf_ok(&req)) {
        hangup(p);
        return OE_ENOMEM;
    }
    put_block(">>", oe_buf_str(&req));
    ann("an HTTP request whose purpose is to stop speaking HTTP. Four headers do");
    ann("  all of it: Upgrade, Connection, Sec-WebSocket-Key, -Version: 13.");
    ann("Sec-WebSocket-Key is 16 bytes from the kernel, base64-encoded. Not a");
    ann("  password, not a session id, and never reused.");
    ann("No Sec-WebSocket-Protocol and no Sec-WebSocket-Extensions are offered.");
    ann("  Nothing is negotiated, so nothing can be negotiated away from under");
    ann("  the frame parser — which is why this program links no zlib.");
    e = send_str(p, oe_buf_str(&req));
    if (e != OE_OK) {
        hangup(p);
        return e;
    }

    for (;;) {
        e = oe_ws_client_check(p->in, p->have, key, &head_len);
        if (e == OE_EAGAIN) {
            e = refill(p);
            if (e != OE_OK) {
                hangup(p);
                return e;
            }
            continue;
        }
        break;
    }
    /* The head is printed whether or not it was accepted: a refusal is the more
     * interesting output, and hiding it would make this program useless exactly
     * when it is needed. */
    if (head_len == 0) {
        head_len = p->have;
    }
    put_block("<<", oe_str_of(p->in, head_len));
    if (e != OE_OK) {
        ann("this is not a 101, or it is a 101 that fails one of the four checks.");
        ann("  A plain HTTP server answering 101 by accident is exactly what the");
        ann("  accept-token comparison exists to catch.");
        hangup(p);
        return e;
    }
    if (head_value(oe_str_of(p->in, head_len), OE_STR("sec-websocket-accept"), &accept)) {
        annotate_accept(key, accept);
    }
    /* Anything the server pipelined behind the 101 is already frame bytes: the
     * handshake may declare no body, so there is nothing in between. */
    memmove(p->in, p->in + head_len, p->have - head_len);
    p->have -= head_len;
    return OE_OK;
}

/* =============================================================================
 * 7. One frame, decoded bit by bit
 *
 * This is the function the file exists for. Everything above is how you get a
 * socket into a state where these fourteen bytes mean something.
 * ========================================================================== */

static void describe_frame(const char *dir, const char *p, const oe_ws_frame *f)
{
    unsigned char b0 = (unsigned char) p[0];
    unsigned char b1 = (unsigned char) p[1];

    put_hex(dir, p, f->header_len, "the frame header");
    printf("  ~ byte 0 = 0x%02x   FIN=%d  RSV=%u%u%u  opcode=0x%x (%s)\n", (unsigned) b0,
           f->fin ? 1 : 0, (f->rsv >> 2) & 1u, (f->rsv >> 1) & 1u, f->rsv & 1u,
           (unsigned) f->opcode, oe_ws_opcode_name(f->opcode));
    printf("  ~ byte 1 = 0x%02x   MASK=%d  length field = %u\n", (unsigned) b1,
           f->masked ? 1 : 0, (unsigned) (b1 & 0x7fu));
    /* THE SPLIT THIS FUNCTION MAKES, and it is the rule stated at the top of
     * the file finally applied to the one function that used to ignore it.
     * DATA is printed on every frame, because it changes: the payload length,
     * which length form carried it, the four mask bytes. PROSE is printed once,
     * because it does not: a default run said "no more bytes were needed to say
     * so" nine times and "XORed with it, cycling every 4" six times, which is
     * fifteen of a hundred and sixty annotation lines spent teaching a reader
     * to skip the annotations. */
    if (f->len_bits == 7) {
        printf("  ~ payload = %lu bytes, carried in the length field itself\n",
               (unsigned long) f->payload_len);
        say_once(&N_LEN7);
    } else {
        printf("  ~ payload = %lu bytes; %u is the escape, so the real length is "
               "the next %u bytes big-endian\n",
               (unsigned long) f->payload_len, (unsigned) (b1 & 0x7fu),
               f->len_bits / 8u);
        say_once(&N_LENEXT);
    }
    if (f->masked) {
        printf("  ~ masking key = %02x %02x %02x %02x\n", (unsigned) f->mask[0],
               (unsigned) f->mask[1], (unsigned) f->mask[2], (unsigned) f->mask[3]);
        say_once(&N_MASKKEY);
    }
    if (oe_ws_opcode_is_control(f->opcode)) {
        say_once(&N_CONTROL);
    }
}

/* =============================================================================
 * 8. Reading the payloads for what they mean
 *
 * The annotations below are the reason this is a teaching tool and not a
 * tcpdump. Each one names a rule that is invisible in the bytes and expensive
 * to learn from a failed integration.
 * ========================================================================== */

/* The reward's TYPE is data, not a rule, so it is annotated when it changes and
 * not on every frame. Against envs/rewards.c that is the whole demonstration:
 * the type changes under you mid-episode and this line is where you see it. */
static int g_last_reward_kind = -1;

static void annotate_reward(const oe_json *reward)
{
    oe_kind k = oe_json_kind_of(reward);

    if ((int) k == g_last_reward_kind) {
        return;
    }
    g_last_reward_kind = (int) k;
    switch (k) {
    case OE_NULL:
        /* VERIFIED BEFORE IT WAS WRITTEN, because the earlier version of this
         * annotation said the opposite and was the first reward line a reader
         * ever saw. `curl -s -XPOST .../reset` and `.../step` both answer
         * "reward":null, and src/proto/encode.c's HTTP writer has a `case
         * OE_R_NULL: oe_jw_null(w)` arm for exactly this: Optional[float]
         * admits None, so float() is never applied to it. */
        ann("reward is null, and HTTP does not change that: POST /reset and");
        ann("  POST /step both send \"reward\":null too. WART-03 is about bool and");
        ann("  int, which HTTP coerces to floats; null is the one value the two");
        ann("  transports agree on.");
        break;
    case OE_BOOL:
        ann("reward is a BOOLEAN. WART-03: this transport passes reward through");
        ann("  raw; POST /step would have coerced the same value to 1.0.");
        break;
    case OE_INT:
        ann("reward is an INTEGER, written without a fraction. POST /step would");
        ann("  have sent the same value as x.0 — WART-03, and it is why a client");
        ann("  that parses reward as a double is wrong twice over.");
        break;
    case OE_REAL:
        ann("reward is a float. On this transport that means the environment");
        ann("  produced a float; over HTTP it would mean nothing at all, because");
        ann("  HTTP coerces every reward to one.");
        break;
    case OE_STR:
    case OE_ARR:
    case OE_OBJ:
        ann("reward is neither null, a boolean, nor a number — no conforming");
        ann("  server produces this.");
        break;
    }
}

static void annotate_server_message(oe_arena *a, oe_str text, bool *out_done)
{
    const oe_json *root = oe_json_parse(a, text.p, text.n, NULL);
    const oe_json *data = NULL;
    oe_str         type = oe_str_empty();

    if (root == NULL) {
        ann("this is not JSON. Nothing in OpenEnv sends a non-JSON text frame.");
        return;
    }
    data = oe_json_get(root, OE_STR("data"));
    (void) oe_json_str(oe_json_get(root, OE_STR("type")), &type);
    say_once(&N_ENVELOPE);

    if (oe_str_eq(type, OE_STR("observation"))) {
        const oe_json *inner = oe_json_get(data, OE_STR("observation"));

        say_once(&N_FOURKEY);
        annotate_reward(oe_json_get(data, OE_STR("reward")));
        if (oe_json_get(data, OE_STR("done")) != NULL) {
            *out_done = oe_json_bool(oe_json_get(data, OE_STR("done")), false);
            say_once(&N_DONE);
        }
        if (oe_json_get(data, OE_STR("metadata")) == NULL) {
            say_once(&N_META_ABSENT);
        }
        if (oe_json_get(inner, OE_STR("metadata")) != NULL) {
            say_once(&N_META_NESTED);
        }
    } else if (oe_str_eq(type, OE_STR("state"))) {
        ann("the FULL state dump, every field the environment wrote. GET /state");
        ann("  would have shown you exactly two keys — episode_id and step_count —");
        ann("  because it truncates to the base State model. WART-05: this is the");
        ann("  one place a non-Python client genuinely cannot see everything.");
    } else if (oe_str_eq(type, OE_STR("error"))) {
        oe_str code = oe_str_empty();

        (void) oe_json_str(oe_json_get(data, OE_STR("code")), &code);
        printf("  ~ an error frame. code = ");
        put_escaped(code);
        putchar('\n');
        /* The CODE is data and changes; the rule about codes does not. Same
         * split as describe_frame's. */
        say_once(&N_ERRCODE);
        if (oe_str_eq(code, OE_STR("CAPACITY_REACHED"))
            || oe_str_eq(code, OE_STR("FACTORY_ERROR"))
            || oe_str_eq(code, OE_STR("SESSION_ERROR"))) {
            printf("  ~   ... and it is TERMINAL\n");
            say_once(&N_ERRTERM);
        } else {
            printf("  ~   ... and it is recoverable\n");
            say_once(&N_ERRRECOV);
        }
    } else if (oe_str_eq(type, OE_STR("mcp"))) {
        ann("a JSON-RPC response, wrapped in the same envelope. On WS /mcp the");
        ann("  identical object is sent bare and with SPACED separators.");
    }
}

/* =============================================================================
 * 9. A round: one frame out, one message in
 * ========================================================================== */

static oe_err ws_send_text(probe *p, oe_str payload, note_block *notes)
{
    oe_buf      frame;
    oe_ws_frame f;
    oe_ws_fail  fail;
    oe_err      e;
    const char *p_bytes = NULL;
    size_t      n       = 0;

    oe_buf_init(&frame, p->a);
    e = oe_ws_send(&frame, OE_WS_CLIENT, OE_WS_OP_TEXT, true, payload);
    if (e != OE_OK || !oe_buf_ok(&frame)) {
        return (e != OE_OK) ? e : OE_ENOMEM;
    }
    oe_buf_bytes(&frame, &p_bytes, &n);

    /* Parsed back with the SAME function the server will use on it, reading as
     * a server would — which is the only honest way to show a frame you built:
     * if the dump and the server ever disagreed, the dump would be the lie. */
    memset(&f, 0, sizeof f);
    memset(&fail, 0, sizeof fail);
    if (oe_ws_frame_parse(p_bytes, n, OE_WS_SERVER, &f, &fail) == OE_OK) {
        describe_frame(">>", p_bytes, &f);
        say_once(&N_MASK);
    }
    put_block(">>", payload);
    say_once(&N_XOR);
    say_once(notes);
    return send_str(p, oe_buf_str(&frame));
}

/* Read frames until one whole MESSAGE is delivered, dumping each frame header
 * on the way. Pings, pongs and the close echo are answered by the reader
 * itself; they are printed here because watching RFC 6455 answer its own
 * obligations is most of what this program is for. */
static oe_err ws_recv(probe *p, oe_buf *msg, oe_buf *out, oe_ws_msg *ev)
{
    oe_ws_reader r;

    oe_ws_reader_init(&r, OE_WS_CLIENT, msg, out);
    memset(ev, 0, sizeof *ev);

    for (;;) {
        oe_ws_frame f;
        oe_ws_fail  fail;
        size_t      used = 0;
        oe_err      e;

        memset(&f, 0, sizeof f);
        memset(&fail, 0, sizeof fail);
        if (oe_ws_frame_parse(p->in, p->have, OE_WS_CLIENT, &f, &fail) == OE_OK) {
            describe_frame("<<", p->in, &f);
            if (!f.masked) {
                say_once(&N_UNMASKED);
            }
        }
        e = oe_ws_read(&r, p->in, p->have, ev, &used);
        memmove(p->in, p->in + used, p->have - used);
        p->have -= used;

        if (oe_buf_ok(out) && oe_buf_len(out) > 0) {
            /* Whatever RFC 6455 obliged us to say back is already written by the
             * reader: a Pong for a Ping, the echo of a Close, the Close carrying
             * a framing error. Saying it is all there is to do. */
            const char *reply_p = NULL;
            size_t      reply_n = 0;

            oe_buf_bytes(out, &reply_p, &reply_n);
            put_hex(">>", reply_p, reply_n, "a whole frame, header and payload");
            say_once(&N_AUTOREPLY);
            (void) send_str(p, oe_buf_str(out));
            oe_buf_clear(out);
        }
        if (e == OE_EAGAIN) {
            e = refill(p);
            if (e != OE_OK) {
                return e;
            }
            continue;
        }
        if (e != OE_OK) {
            return e;
        }
        if (ev->kind == OE_WS_EV_NONE) {
            ann("a fragment, absorbed. This message is not finished: reassembly");
            ann("  continues, and a UTF-8 character may be split across the join.");
            continue;
        }
        return OE_OK;
    }
}

/* =============================================================================
 * 10. The episode
 * ========================================================================== */

static bool episode_round(probe *p, oe_str payload, note_block *notes,
                          bool *out_done, int n)
{
    oe_buf    msg, out;
    oe_ws_msg ev;
    oe_err    e;

    printf("\n--- frame %d %s\n", n, "-------------------------------------------------");
    oe_buf_init(&msg, p->a);
    oe_buf_init(&out, p->a);
    if (ws_send_text(p, payload, notes) != OE_OK) {
        fprintf(stderr, "oe_probe: the server hung up while we were writing\n");
        return false;
    }
    e = ws_recv(p, &msg, &out, &ev);
    if (e == OE_ETOOBIG) {
        /* The limit is this program's, not the protocol's, and saying which is
         * the difference between a diagnostic and a rumour. */
        fprintf(stderr,
                "oe_probe: that frame does not fit this program's %lu-byte\n"
                "          buffer. The library's reader grows and refuses at\n"
                "          OE_WS_MAX_FRAME instead; see the banner.\n",
                (unsigned long) IN_CAP);
        return false;
    }
    if (e != OE_OK) {
        fprintf(stderr, "oe_probe: no answer (%s)\n", oe_err_name(e));
        return false;
    }
    if (ev.kind != OE_WS_EV_TEXT) {
        ann("that was not a text frame, so it is not this protocol.");
        return false;
    }
    put_block("<<", ev.payload);
    annotate_server_message(p->a, ev.payload, out_done);
    return true;
}

static bool mode_episode(probe *p, const char *action_json, int steps,
                         bool past_done)
{
    oe_buf    msg, out;
    oe_ws_msg ev;
    oe_buf    step_frame;
    bool      done = false;
    int       n    = 1;
    int       i;

    if (ws_open(p) != OE_OK) {
        return false;
    }
    bar("WS /ws — the episode");
    ann("strictly lock-step from here: one frame out, exactly one frame back.");
    ann("  Nothing is pipelined and nothing arrives unbidden.");

    if (!episode_round(p, OE_STR("{\"type\":\"reset\",\"data\":{}}"), &N_RESET,
                       &done, n++)) {
        hangup(p);
        return false;
    }
    oe_buf_init(&step_frame, p->a);
    oe_buf_put_cstr(&step_frame, "{\"type\":\"step\",\"data\":");
    oe_buf_put_cstr(&step_frame, action_json);
    oe_buf_put_char(&step_frame, '}');
    if (!oe_buf_ok(&step_frame)) {
        hangup(p);
        return false;
    }
    /* Without --past-done this stops at the terminal frame, which is what a
     * client normally wants. With it, the steps left over are spent PAST the
     * end on purpose: that is the only way this program can show a rule that
     * only exists after `done`. */
    for (i = 0; i < steps && (past_done || !done); i++) {
        bool was_done = done;

        if (!episode_round(p, oe_buf_str(&step_frame), &N_STEP, &done, n++)) {
            hangup(p);
            return false;
        }
        if (was_done) {
            ann("that step was taken AFTER done, and this is the whole rule: the");
            ann("  terminal observation came back unchanged, `reward` is null, and");
            ann("  `done` is still true. Stepping past the end is not an error and");
            ann("  does not begin anything — only reset starts the next episode.");
        }
    }
    if (done) {
        ann("done is true. There is no terminated/truncated pair in OpenEnv and no");
        ann("  episode object: this one boolean is the whole terminal signal.");
    }
    if (!episode_round(p, OE_STR("{\"type\":\"state\"}"), &N_STATE, &done, n++)) {
        hangup(p);
        return false;
    }

    /* The last exchange has no reply frame, so it is not a round. */
    printf("\n--- frame %d %s\n", n, "-------------------------------------------------");
    oe_buf_init(&msg, p->a);
    oe_buf_init(&out, p->a);
    if (ws_send_text(p, OE_STR("{\"type\":\"close\"}"), &N_CLOSE) != OE_OK) {
        hangup(p);
        return false;
    }
    if (ws_recv(p, &msg, &out, &ev) == OE_OK && ev.kind == OE_WS_EV_CLOSE) {
        printf("  ~ close code %u — 1000 is `the work is finished`.\n",
               (unsigned) ev.close_code);
        ann("the reader has already echoed this Close for us. Both sides have now");
        ann("  said goodbye, which is the difference between a closed socket and a");
        ann("  dropped one: a drop loses whatever the peer was still saying.");
    }
    hangup(p);
    return true;
}

/* =============================================================================
 * 11. main
 * ========================================================================== */

static void usage(FILE *out)
{
    fprintf(out,
            "oe_probe — print every byte of an OpenEnv exchange, annotated.\n\n"
            "usage: oe_probe [URL] [--health] [--metadata] [--schema] [--episode]\n"
            "                [--steps N] [--action JSON] [--past-done]\n\n"
            "  URL          http://host:port[/base]. Default http://127.0.0.1:8000.\n"
            "               https:// and wss:// are refused: no TLS. Put a local\n"
            "               reverse proxy in front and probe that.\n"
            "  --health     GET /health, the readiness contract.\n"
            "  --metadata   GET /metadata, the six keys.\n"
            "  --schema     GET /schema, the three JSON Schema objects.\n"
            "  --episode    WS /ws: handshake, reset, steps, state, close.\n"
            "  --steps N    how many steps to take. Default 3; stops at done unless\n"
            "               --past-done.\n"
            "  --action J   the JSON object to step with. Default {} — this program\n"
            "               knows nothing about any environment, and an action shape\n"
            "               is published at GET /schema, not compiled in here.\n"
            "  --past-done  keep stepping after done, to SHOW what a step past the\n"
            "               end returns: the terminal observation unchanged, reward\n"
            "               null, done still true.\n\n"
            "With no mode flag it runs all four, in that order.\n");
}

static const char *value_of(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        return NULL;
    }
    *i += 1;
    return argv[*i];
}

int main(int argc, char **argv)
{
    static probe p; /* 64 KiB of input buffer: too much for a stack frame. */
    const char  *url    = "http://127.0.0.1:8000";
    const char  *action = "{}";
    bool         health = false, metadata = false, schema = false, episode = false;
    bool         any    = false;
    bool         okay   = true;
    bool         past_done = false;
    int          steps  = 3;
    int          i;

    for (i = 1; i < argc; i++) {
        oe_str a = oe_str_cstr(argv[i]);

        if (oe_str_eq(a, OE_STR("--help"))) {
            usage(stdout);
            return EXIT_OK;
        } else if (oe_str_eq(a, OE_STR("--health"))) {
            health = any = true;
        } else if (oe_str_eq(a, OE_STR("--metadata"))) {
            metadata = any = true;
        } else if (oe_str_eq(a, OE_STR("--schema"))) {
            schema = any = true;
        } else if (oe_str_eq(a, OE_STR("--episode"))) {
            episode = any = true;
        } else if (oe_str_eq(a, OE_STR("--steps"))) {
            uint64_t    v = 0;
            const char *t = value_of(argc, argv, &i);

            if (t == NULL || !oe_parse_u64(oe_str_cstr(t), &v) || v == 0 || v > 1000) {
                fprintf(stderr, "oe_probe: --steps needs a number from 1 to 1000\n");
                return EXIT_USAGE;
            }
            steps = (int) v;
        } else if (oe_str_eq(a, OE_STR("--past-done"))) {
            past_done = true;
        } else if (oe_str_eq(a, OE_STR("--action"))) {
            action = value_of(argc, argv, &i);
            if (action == NULL) {
                fprintf(stderr, "oe_probe: --action needs a JSON object\n");
                return EXIT_USAGE;
            }
        } else if (oe_str_starts_with(a, OE_STR("--"))) {
            fprintf(stderr, "oe_probe: unknown flag\n");
            usage(stderr);
            return EXIT_USAGE;
        } else {
            url = argv[i];
        }
    }
    if (!any) {
        health = metadata = schema = episode = true;
    }

    /* Refused by NAME rather than by a confusing failure five layers down. The
     * limit is real and it is ours: this program links no TLS library, and a
     * reverse proxy on the loopback is what the reference's own cloud provider
     * puts in front of a server for exactly this reason. */
    if (oe_str_starts_with(oe_str_cstr(url), OE_STR("https://"))
        || oe_str_starts_with(oe_str_cstr(url), OE_STR("wss://"))) {
        fprintf(stderr, "oe_probe: no TLS. This program speaks plaintext only;\n"
                        "          put a local reverse proxy in front of the\n"
                        "          server and probe that. The transcript is\n"
                        "          docs/PACKAGING.md section 5.\n");
        return EXIT_USAGE;
    }
    p.fd = -1;
    if (!target_parse(url, &p.t)) {
        fprintf(stderr, "oe_probe: cannot read that URL\n");
        return EXIT_USAGE;
    }
    p.a = oe_arena_new(0, OE_MSG_ARENA_MAX);
    if (p.a == NULL) {
        fprintf(stderr, "oe_probe: out of memory before we started\n");
        return EXIT_FAIL;
    }

    printf("oe_probe — http://%s:%u%s\n", p.t.host, (unsigned) p.t.port, p.t.base);
    printf("  >> is what this program sent.  << is what the server sent.\n");
    printf("  ~  is annotation: our prose, never bytes.\n");
    printf("  It uses no protocol code of ours — only sockets, HTTP, RFC 6455 and\n");
    printf("  JSON — so what scrolls past is the wire itself.\n");

    /* The action is validated HERE rather than at the server, because a typo in
     * a shell argument should not be reported as a protocol error by a program
     * whose whole job is telling you what the protocol did. */
    if (oe_json_parse(p.a, action, strlen(action), NULL) == NULL) {
        fprintf(stderr, "oe_probe: --action is not JSON\n");
        oe_arena_free(p.a);
        return EXIT_USAGE;
    }

    if (health) {
        okay = mode_health(&p) && okay;
    }
    if (metadata) {
        okay = mode_metadata(&p) && okay;
    }
    if (schema) {
        okay = mode_schema(&p) && okay;
    }
    if (episode) {
        okay = mode_episode(&p, action, steps, past_done) && okay;
    }

    hangup(&p);
    oe_arena_free(p.a);
    printf("\n%s\n", okay ? "oe_probe: every exchange completed."
                          : "oe_probe: something did not complete — see above.");
    return okay ? EXIT_OK : EXIT_FAIL;
}
