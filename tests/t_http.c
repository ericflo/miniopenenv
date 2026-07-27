/* t_http.c — a request-smuggling corpus, and the four defaults the reference
 * stack leaks onto the wire.
 *
 * The centre of this file is `the_smuggling_corpus`: a table of requests that
 * two HTTP implementations have historically disagreed about, each with the
 * status code this one answers. It is a table rather than forty functions
 * because the interesting thing about smuggling is the LIST — a reader should
 * be able to see every refused construct at once, and a contributor who relaxes
 * one of them should have to delete a row with a name on it.
 *
 * The response cases are byte-exact against tests/fixtures/reference-corpus.json
 * (case numbers are named in each one). Two headers are missing from the
 * expected bytes and their absence is deliberate: `date`, which needs a wall
 * clock this layer does not have, and `server: uvicorn`, which would be a lie.
 * Everything else, including the ORDER of the headers, is the reference's. */

#include "t.h"

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/str.h"

/* Requests are written as literals and measured with sizeof, never with strlen:
 * two of the rows below contain a NUL on purpose, and a corpus that cannot
 * express the byte an attacker is most likely to try is not a corpus. */
#define LIT(s) ("" s), (sizeof(s) - 1)

/* The same idea for an assertion. It cannot be spelled `T_EQ_MEM(p, n, LIT(s))`
 * because the preprocessor counts a macro's arguments before it expands them,
 * so LIT() supplying two of them only works where a real function is being
 * called. */
#define EQ_LIT(p, n, s) T_EQ_MEM((p), (n), "" s, sizeof(s) - 1)

static oe_arena *arena_new_or_skip(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 1 << 20);

    T_TRUE(a != NULL);
    return a;
}

/* --- framing ----------------------------------------------------------------- */

/* A one-shot scan of a whole buffer: fresh cursor, discarded afterwards. Every
 * assertion below that does not care about resuming goes through this. */
static oe_http_head_state scan1(const char *p, size_t n, size_t *out_len)
{
    size_t scanned = 0;

    return oe_http_head_scan(p, n, &scanned, out_len);
}

static void the_head_ends_at_the_first_blank_line(void)
{
    size_t len = 999;

    /* Nothing yet, and a request line with no blank line after it, are the same
     * answer: come back with more bytes. */
    T_EQ_INT(scan1(LIT(""), &len), OE_HTTP_HEAD_INCOMPLETE);
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\r\n"), &len), OE_HTTP_HEAD_INCOMPLETE);
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\r\nHost: h\r\n"), &len),
             OE_HTTP_HEAD_INCOMPLETE);

    len = 999;
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\r\nHost: h\r\n\r\n"), &len),
             OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 27);

    /* The length is the head ALONE: body bytes that follow are not counted. */
    len = 999;
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\r\nHost: h\r\n\r\nBODY"), &len),
             OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 27);

    /* Lenient on purpose. A peer that ends its lines with a bare LF is framed
     * here so that the parser can refuse it explicitly, instead of the
     * connection hanging until the handshake deadline waiting for a CR. */
    len = 999;
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\nHost: h\n\n"), &len),
             OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 24);

    /* The four ways a line can be empty, each reached from a resumed scan in
     * the case below too: a document that IS a blank line, a CRLF one, and the
     * two mixed spellings. */
    len = 999;
    T_EQ_INT(scan1(LIT("\r\n"), &len), OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 2);
    len = 999;
    T_EQ_INT(scan1(LIT("\n"), &len), OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 1);
    len = 999;
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\r\n\n"), &len), OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 17);
    len = 999;
    T_EQ_INT(scan1(LIT("GET / HTTP/1.1\n\r\n"), &len), OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, 17);
}

/* The reason oe_http_head_scan has a cursor at all. A peer chooses how many
 * bytes each read() returns, so it chooses how many times the connection loop
 * calls this; without a resume point the loop rescans from byte 0 every time
 * and 32 KiB dribbled one byte at a time costs 5.4e8 comparisons. This asserts
 * the total work is LINEAR — every byte examined at most once across the whole
 * feed — and it asserts it by construction: the cursor never moves backwards
 * and never exceeds the bytes held, so the sum of the per-call advances is the
 * length of the feed. */
static void a_dribbled_header_block_is_scanned_once_not_once_per_read(void)
{
    enum { FEED = 16384 }; /* under OE_HTTP_MAX_HEADER_BYTES, so never TOO_LONG */
    static char big[FEED];
    size_t      scanned = 0;
    size_t      prev    = 0;
    size_t      len     = 999;
    size_t      have;
    size_t      examined  = 0;
    int         not_incomplete = 0;
    int         went_backwards = 0;
    int         ran_past_the_end = 0;
    size_t      i;

    for (i = 0; i < (size_t) FEED; i++) {
        big[i] = 'x'; /* no CR, no LF: the blank line never comes */
    }

    /* The observations are counted inside the loop and asserted once after it,
     * so this case contributes a FIXED number of checks however many rounds it
     * takes. A check count that moves with the shape of the input cannot tell
     * "the loop ran fewer times" from "a whole case stopped running". */
    for (have = 1; have <= (size_t) FEED; have++) {
        if (oe_http_head_scan(big, have, &scanned, &len)
            != OE_HTTP_HEAD_INCOMPLETE) {
            not_incomplete++;
        }
        if (scanned < prev) {
            went_backwards++; /* it would be rescanning */
        }
        if (scanned > have) {
            ran_past_the_end++;
        }
        examined += scanned - prev;
        prev = scanned;
    }
    T_EQ_INT(not_incomplete, 0);
    T_EQ_INT(went_backwards, 0);
    T_EQ_INT(ran_past_the_end, 0);
    /* 16384 calls, 16384 bytes examined in total — not 16384^2/2. */
    T_EQ_INT(examined, FEED);

    /* And it still finds the end when it finally arrives, from a cursor sitting
     * at the far end of everything it has already looked at. */
    big[FEED - 4] = '\r';
    big[FEED - 3] = '\n';
    big[FEED - 2] = '\r';
    big[FEED - 1] = '\n';
    scanned       = 0;
    T_EQ_INT(oe_http_head_scan(big, (size_t) FEED - 1, &scanned, &len),
             OE_HTTP_HEAD_INCOMPLETE);
    T_EQ_INT(oe_http_head_scan(big, (size_t) FEED, &scanned, &len),
             OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(len, FEED);
}

static void a_header_block_with_no_end_is_refused_rather_than_buffered(void)
{
    oe_arena *a = arena_new_or_skip();
    oe_buf    b;
    size_t    len = 999;
    oe_str    s;
    size_t    i;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "GET / HTTP/1.1\r\nHost: h\r\nX: ");
    for (i = 0; i < OE_HTTP_MAX_HEADER_BYTES; i++) {
        oe_buf_put_char(&b, 'x');
    }
    oe_buf_put_cstr(&b, "\r\n\r\n");
    T_TRUE(oe_buf_ok(&b));
    s = oe_buf_str(&b);

    /* The blank line exists, but it is past the cap, so it is never reached. */
    T_EQ_INT(scan1(s.p, s.n, &len), OE_HTTP_HEAD_TOO_LONG);
    oe_arena_free(a);
}

/* --- the happy path ---------------------------------------------------------- */

static void a_request_becomes_slices_of_the_caller_s_own_bytes(void)
{
    static const char REQ[] = "POST /widgets/7?deep=1&x=2 HTTP/1.1\r\n"
                              "Host: 127.0.0.1:8901\r\n"
                              "Content-Type: application/json\r\n"
                              "Content-Length: 9\r\n"
                              "\r\n"
                              "{\"a\":1.5}";
    oe_http_req req;
    int         status = -1;
    oe_str      v      = oe_str_empty();

    T_EQ_INT(oe_http_parse(REQ, sizeof REQ - 1, &req, &status), OE_OK);
    T_EQ_INT(status, 0); /* always written, even on success */

    T_EQ_INT(req.method, OE_HTTP_M_POST);
    EQ_LIT(req.method_text.p, req.method_text.n, "POST");
    EQ_LIT(req.target.p, req.target.n, "/widgets/7?deep=1&x=2");
    EQ_LIT(req.path.p, req.path.n, "/widgets/7");
    EQ_LIT(req.query.p, req.query.n, "deep=1&x=2");
    T_EQ_INT(req.minor, 1);
    T_EQ_INT(req.header_count, 3);
    T_EQ_INT(req.content_length, 9);
    EQ_LIT(req.host.p, req.host.n, "127.0.0.1:8901");
    EQ_LIT(req.body.p, req.body.n, "{\"a\":1.5}");

    /* Nothing was copied: every slice points into REQ itself. That is the
     * invariant the connection layer owes this parser, stated as an assertion
     * so that a future "let us normalise the path" copies nothing by accident. */
    T_TRUE(req.target.p == REQ + 5);
    T_TRUE(req.body.p == REQ + req.head_len);

    /* Field names are case-insensitive, and only case-insensitive: the stored
     * name keeps the peer's own spelling. */
    T_TRUE(oe_http_header_get(&req, OE_STR("content-type"), &v));
    EQ_LIT(v.p, v.n, "application/json");
    T_TRUE(oe_http_header_get(&req, OE_STR("CONTENT-TYPE"), &v));
    EQ_LIT(v.p, v.n, "application/json");
    T_TRUE(oe_http_header_get(&req, OE_STR("cOnTeNt-TyPe"), &v));
    EQ_LIT(v.p, v.n, "application/json");
    EQ_LIT(req.headers[1].name.p, req.headers[1].name.n, "Content-Type");

    T_TRUE(!oe_http_header_get(&req, OE_STR("authorization"), &v));

    /* ASCII folding only. '[' and '{' are 0x20 apart and are not letters, so a
     * fold that just sets a bit would call these two names equal. */
    T_TRUE(!oe_http_header_get(&req, OE_STR("content{type"), &v));
}

static void a_body_that_has_not_arrived_yet_is_not_an_error(void)
{
    static const char REQ[] = "POST /widgets HTTP/1.1\r\nHost: h\r\n"
                              "Content-Length: 4\r\n\r\nabcd";
    oe_http_req       req;
    int               status = -1;
    size_t            n;

    /* Every prefix short of the last byte says "come back", and says it with a
     * status of 0 so a caller cannot answer with an uninitialised number. */
    for (n = 0; n < sizeof REQ - 1; n++) {
        status = -1;
        T_EQ_INT(oe_http_parse(REQ, n, &req, &status), OE_EAGAIN);
        T_EQ_INT(status, 0);
    }
    T_EQ_INT(oe_http_parse(REQ, sizeof REQ - 1, &req, &status), OE_OK);
    EQ_LIT(req.body.p, req.body.n, "abcd");

    /* Bytes past one request are not this request's. A pipelined second one is
     * never buffered and never returned; it dies with the connection, which is
     * the other half of refusing to disagree about message boundaries. */
    {
        static const char TWO[] = "POST /widgets HTTP/1.1\r\nHost: h\r\n"
                                  "Content-Length: 4\r\n\r\nabcdGET /x HTTP/1.1\r\n\r\n";
        T_EQ_INT(oe_http_parse(TWO, sizeof TWO - 1, &req, &status), OE_OK);
        EQ_LIT(req.body.p, req.body.n, "abcd");
        T_EQ_INT(req.head_len + req.content_length, 58);
    }
}

/* --- the smuggling corpus ----------------------------------------------------- */

typedef struct {
    const char *why;    /* the finding, not the input */
    const char *req;
    size_t      n;
    oe_err      err;
    int         status; /* 0 when the request is legal */
} smuggle_case;

#define ROW(why, lit, err, st) { (why), "" lit, sizeof(lit) - 1, (err), (st) }

static void the_smuggling_corpus(void)
{
    static const smuggle_case rows[] = {
        /* --- the framing headers, which are the whole attack surface ------- */
        ROW("duplicate Content-Length, values agreeing",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n",
            OE_EPROTO, 400),
        ROW("duplicate Content-Length, values conflicting",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 6\r\nContent-Length: 0\r\n\r\nsmuggl",
            OE_EPROTO, 400),
        ROW("duplicate Content-Length differing only in case of the name",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 0\r\ncontent-length: 6\r\n\r\nsmuggl",
            OE_EPROTO, 400),
        ROW("one Content-Length holding a comma list",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 6, 6\r\n\r\nsmuggl",
            OE_EPROTO, 400),
        ROW("negative Content-Length",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: -1\r\n\r\n", OE_EPROTO, 400),
        ROW("signed-positive Content-Length",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: +1\r\n\r\n", OE_EPROTO, 400),
        ROW("hexadecimal Content-Length",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 0x10\r\n\r\n", OE_EPROTO, 400),
        ROW("empty Content-Length is not a Content-Length of zero",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length:\r\n\r\n", OE_EPROTO, 400),
        ROW("Content-Length that overflows 64 bits",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 18446744073709551616\r\n\r\n",
            OE_EPROTO, 400),
        ROW("Content-Length over the body cap",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 1048577\r\n\r\n",
            OE_ETOOBIG, 413),

        /* Any Transfer-Encoding at all, refused before the value is read: the
         * TE.CL desync needs a server that ignores an encoding it does not
         * understand while still honouring the length. */
        ROW("Transfer-Encoding: chunked",
            "POST /w HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
            OE_EPROTO, 501),
        ROW("Transfer-Encoding: identity",
            "POST /w HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: identity\r\n\r\n",
            OE_EPROTO, 501),
        ROW("Transfer-Encoding beside a Content-Length (the classic TE.CL)",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 6\r\n"
            "Transfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
            OE_EPROTO, 501),
        ROW("Content-Length beside a Transfer-Encoding (the classic CL.TE)",
            "POST /w HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n"
            "Content-Length: 6\r\n\r\n0\r\n\r\n",
            OE_EPROTO, 501),
        ROW("Transfer-Encoding hidden behind an unusual spelling",
            "POST /w HTTP/1.1\r\nHost: h\r\nTRANSFER-encoding: chunked\r\n\r\n",
            OE_EPROTO, 501),

        /* --- line terminators ---------------------------------------------- */
        ROW("bare LF terminating every line",
            "POST /w HTTP/1.1\nHost: h\nContent-Length: 0\n\n", OE_EPROTO, 400),
        ROW("bare LF terminating one line among CRLFs",
            "POST /w HTTP/1.1\r\nHost: h\nContent-Length: 0\r\n\r\n", OE_EPROTO, 400),
        ROW("bare CR inside a header value",
            "POST /w HTTP/1.1\r\nHost: h\r\nX: a\rb\r\n\r\n", OE_EPROTO, 400),
        ROW("bare CR ending the request line",
            "POST /w HTTP/1.1\rHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("CRLF LF as the blank line",
            "POST /w HTTP/1.1\r\nHost: h\r\n\n", OE_EPROTO, 400),

        /* --- header syntax --------------------------------------------------- */
        ROW("whitespace before the colon",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length : 6\r\n\r\nsmuggl",
            OE_EPROTO, 400),
        ROW("a tab before the colon",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length\t: 6\r\n\r\nsmuggl",
            OE_EPROTO, 400),
        ROW("obs-fold: a continuation line beginning with a space",
            "POST /w HTTP/1.1\r\nHost: h\r\nX: a\r\n b\r\n\r\n", OE_EPROTO, 400),
        ROW("obs-fold: a continuation line beginning with a tab",
            "POST /w HTTP/1.1\r\nHost: h\r\nX: a\r\n\tb\r\n\r\n", OE_EPROTO, 400),
        ROW("a header line with no colon at all",
            "POST /w HTTP/1.1\r\nHost: h\r\nNonsense\r\n\r\n", OE_EPROTO, 400),
        ROW("an empty header name",
            "POST /w HTTP/1.1\r\nHost: h\r\n: v\r\n\r\n", OE_EPROTO, 400),
        ROW("a NUL inside a header value",
            "POST /w HTTP/1.1\r\nHost: h\r\nX: a\0b\r\n\r\n", OE_EPROTO, 400),
        ROW("a NUL inside a header name",
            "POST /w HTTP/1.1\r\nHost: h\r\nX\0Y: v\r\n\r\n", OE_EPROTO, 400),
        ROW("a control character inside a header value",
            "POST /w HTTP/1.1\r\nHost: h\r\nX: a\x01\x62\r\n\r\n", OE_EPROTO, 400),

        /* --- Host, which is both a framing rule and a reflection hazard ------ */
        ROW("no Host on an HTTP/1.1 request",
            "POST /w HTTP/1.1\r\nContent-Length: 0\r\n\r\n", OE_EPROTO, 400),
        ROW("two Host headers",
            "POST /w HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", OE_EPROTO, 400),
        ROW("an empty Host",
            "POST /w HTTP/1.1\r\nHost:\r\n\r\n", OE_EPROTO, 400),
        ROW("a space inside the Host we would reflect into a location",
            "POST /w HTTP/1.1\r\nHost: a b\r\n\r\n", OE_EPROTO, 400),
        ROW("a high byte inside the Host we would reflect into a location",
            "POST /w HTTP/1.1\r\nHost: a\xc3\xa9\r\n\r\n", OE_EPROTO, 400),

        /* --- the request line ------------------------------------------------ */
        ROW("an empty request line",
            "\r\nGET /w HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("two spaces between the method and the target",
            "GET  /w HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a space inside the target",
            "GET /w idget HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a method that is not a token",
            "GE(T /w HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("absolute-form target: a second, disagreeing statement of the host",
            "GET http://elsewhere/w HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("asterisk-form target",
            "OPTIONS * HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a control byte in the target",
            "GET /w\x01 HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a high byte in the target",
            "GET /w\xff HTTP/1.1\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("no version at all",
            "GET /w\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a version with trailing junk",
            "GET /w HTTP/1.1x\r\nHost: h\r\n\r\n", OE_EPROTO, 400),
        ROW("a version we understand the shape of but cannot speak",
            "GET /w HTTP/2.0\r\nHost: h\r\n\r\n", OE_EPROTO, 505),
        ROW("a minor version from the future",
            "GET /w HTTP/1.9\r\nHost: h\r\n\r\n", OE_EPROTO, 505),

        /* --- and the things that are simply legal ---------------------------- */
        ROW("HTTP/1.0 needs no Host",
            "GET /w HTTP/1.0\r\n\r\n", OE_OK, 0),
        ROW("optional whitespace around a value is trimmed, not rejected",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: \t 0 \t \r\n\r\n", OE_OK, 0),
        ROW("a field value may hold obs-text, because real clients send it",
            "GET /w HTTP/1.1\r\nHost: h\r\nUser-Agent: caf\xc3\xa9/1.0\r\n\r\n", OE_OK, 0),
        ROW("leading zeros are 1*DIGIT and therefore a length",
            "POST /w HTTP/1.1\r\nHost: h\r\nContent-Length: 0004\r\n\r\nabcd", OE_OK, 0),
        ROW("a method we have no name for is still a syntactically valid token",
            "PROPFIND /w HTTP/1.1\r\nHost: h\r\n\r\n", OE_OK, 0)
    };
    size_t i;

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        oe_http_req req;
        int         status = -1;
        oe_err      e;

        oe_t_case = rows[i].why;
        e         = oe_http_parse(rows[i].req, rows[i].n, &req, &status);
        T_EQ_INT(e, rows[i].err);
        T_EQ_INT(status, rows[i].status);
    }
    oe_t_case = "the_smuggling_corpus";
}

static void the_caps_are_answered_with_status_codes_and_not_with_memory(void)
{
    oe_arena   *a = arena_new_or_skip();
    oe_buf      b;
    oe_http_req req;
    oe_str      s;
    int         status = -1;
    size_t      i;

    /* A target one byte over the cap. 414, not a truncated route match. */
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "GET /");
    for (i = 0; i < OE_HTTP_MAX_TARGET; i++) {
        oe_buf_put_char(&b, 'x');
    }
    oe_buf_put_cstr(&b, " HTTP/1.1\r\nHost: h\r\n\r\n");
    T_TRUE(oe_buf_ok(&b));
    s = oe_buf_str(&b);
    T_EQ_INT(oe_http_parse(s.p, s.n, &req, &status), OE_ETOOBIG);
    T_EQ_INT(status, 414);

    /* One header more than the count cap. A header block can be tiny in bytes
     * and still be thousands of fields, so the two caps are separate. */
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "GET /w HTTP/1.1\r\nHost: h\r\n");
    for (i = 0; i < (size_t) OE_HTTP_MAX_HEADERS; i++) {
        oe_buf_put_cstr(&b, "X: y\r\n");
    }
    oe_buf_put_cstr(&b, "\r\n");
    T_TRUE(oe_buf_ok(&b));
    s = oe_buf_str(&b);
    T_EQ_INT(oe_http_parse(s.p, s.n, &req, &status), OE_ETOOBIG);
    T_EQ_INT(status, 431);

    /* Exactly the count cap is fine — Host is one of the 64. */
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "GET /w HTTP/1.1\r\nHost: h\r\n");
    for (i = 0; i + 1 < (size_t) OE_HTTP_MAX_HEADERS; i++) {
        oe_buf_put_cstr(&b, "X: y\r\n");
    }
    oe_buf_put_cstr(&b, "\r\n");
    T_TRUE(oe_buf_ok(&b));
    s = oe_buf_str(&b);
    T_EQ_INT(oe_http_parse(s.p, s.n, &req, &status), OE_OK);
    T_EQ_INT(req.header_count, OE_HTTP_MAX_HEADERS);

    /* A header block over the byte cap, blank line and all. 431. */
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "GET /w HTTP/1.1\r\nHost: h\r\nX: ");
    for (i = 0; i < OE_HTTP_MAX_HEADER_BYTES; i++) {
        oe_buf_put_char(&b, 'x');
    }
    oe_buf_put_cstr(&b, "\r\n\r\n");
    T_TRUE(oe_buf_ok(&b));
    s = oe_buf_str(&b);
    T_EQ_INT(oe_http_parse(s.p, s.n, &req, &status), OE_ETOOBIG);
    T_EQ_INT(status, 431);

    oe_arena_free(a);
}

static void our_own_mistakes_are_reported_as_ours(void)
{
    oe_http_req req;
    int         status = -1;

    T_EQ_INT(oe_http_parse(NULL, 4, &req, &status), OE_EUSAGE);
    T_EQ_INT(oe_http_parse("x", 1, NULL, &status), OE_EUSAGE);
    T_EQ_INT(oe_http_parse("x", 1, &req, NULL), OE_EUSAGE);
    T_EQ_INT(oe_http_parse(NULL, 0, &req, &status), OE_EAGAIN);
}

/* --- the four Starlette defaults, byte for byte ------------------------------- */

/* Every response case is the same three steps, so they are one function: parse
 * the captured request, build the response the router would have built, and
 * diff the bytes. */
static void expect_response(const char *req_bytes, size_t req_n,
                            const oe_http_res *res, const char *want, size_t want_n)
{
    oe_arena   *a = arena_new_or_skip();
    oe_buf      b;
    oe_http_req req;
    oe_str      got;
    int         status = -1;

    T_EQ_INT(oe_http_parse(req_bytes, req_n, &req, &status), OE_OK);
    oe_buf_init(&b, a);
    oe_http_res_write(&b, res, req.method);
    T_TRUE(oe_buf_ok(&b));
    got = oe_buf_str(&b);
    T_EQ_MEM(got.p, got.n, want, want_n);
    oe_arena_free(a);
}

/* Corpus case 6. The redirect is computed from the peer's own Host header,
 * which is why the parser insists on having exactly one and holds it to the
 * target's alphabet. */
static void a_trailing_slash_is_a_307_carrying_a_location(void)
{
    static const char REQ[] = "GET /health/ HTTP/1.1\r\n"
                              "Host: 127.0.0.1:8901\r\n"
                              "Connection: close\r\n\r\n";
    oe_http_req       req;
    oe_http_res       res;
    int               status = -1;

    T_EQ_INT(oe_http_parse(REQ, sizeof REQ - 1, &req, &status), OE_OK);
    oe_http_res_redirect_slash(&res, req.host, req.target);

    expect_response(REQ, sizeof REQ - 1, &res,
                    LIT("HTTP/1.1 307 Temporary Redirect\r\n"
                        "content-length: 0\r\n"
                        "location: http://127.0.0.1:8901/health\r\n"
                        "connection: close\r\n\r\n"));
}

static void a_redirect_keeps_the_query_and_strips_every_trailing_slash(void)
{
    static const char REQ[] = "GET /a/b///?x=1&y=2 HTTP/1.1\r\nHost: h:9\r\n\r\n";
    oe_http_req       req;
    oe_http_res       res;
    int               status = -1;

    T_EQ_INT(oe_http_parse(REQ, sizeof REQ - 1, &req, &status), OE_OK);
    oe_http_res_redirect_slash(&res, req.host, req.target);
    expect_response(REQ, sizeof REQ - 1, &res,
                    LIT("HTTP/1.1 307 Temporary Redirect\r\n"
                        "content-length: 0\r\n"
                        "location: http://h:9/a/b?x=1&y=2\r\n"
                        "connection: close\r\n\r\n"));
}

/* Corpus case 7: the Allow value comes from the route table's method mask, so
 * "which methods does this path take" is stated once and reflected everywhere. */
static void the_wrong_method_is_a_405_carrying_an_allow(void)
{
    static const char REQ[] = "GET /reset HTTP/1.1\r\n"
                              "Host: 127.0.0.1:8901\r\n"
                              "Connection: close\r\n\r\n";
    oe_http_res       res;

    oe_http_res_not_allowed(&res, OE_HTTP_ALLOW_POST);
    expect_response(REQ, sizeof REQ - 1, &res,
                    LIT("HTTP/1.1 405 Method Not Allowed\r\n"
                        "allow: POST\r\n"
                        "content-length: 31\r\n"
                        "content-type: application/json\r\n"
                        "connection: close\r\n\r\n"
                        "{\"detail\":\"Method Not Allowed\"}"));
}

/* Corpus case 8 (an unknown path) and case 9 (the site root, which has no web
 * interface and is therefore not special either). */
static void an_unknown_path_is_a_404_with_a_json_body(void)
{
    static const char REQ[] = "GET /nope HTTP/1.1\r\n"
                              "Host: 127.0.0.1:8901\r\n"
                              "Connection: close\r\n\r\n";
    static const char ROOT[] = "GET / HTTP/1.1\r\n"
                               "Host: 127.0.0.1:8901\r\n"
                               "Connection: close\r\n\r\n";
    static const char WANT[] = "HTTP/1.1 404 Not Found\r\n"
                               "content-length: 22\r\n"
                               "content-type: application/json\r\n"
                               "connection: close\r\n\r\n"
                               "{\"detail\":\"Not Found\"}";
    oe_http_res       res;

    oe_http_res_not_found(&res);
    expect_response(REQ, sizeof REQ - 1, &res, WANT, sizeof WANT - 1);
    expect_response(ROOT, sizeof ROOT - 1, &res, WANT, sizeof WANT - 1);
}

/* Corpus cases 10 and 11. The fourth default is not a fourth mechanism: there
 * is no HEAD or OPTIONS support on any route, so both verbs fall into the
 * wrong-method case like any other. The only thing HEAD changes is that the
 * body is not sent — while content-length still describes the body a GET would
 * have received, which is RFC 7231 §4.3.2 and is also exactly what the capture
 * shows. */
static void head_and_options_are_405_because_nothing_handles_them(void)
{
    static const char HEAD_REQ[] = "HEAD /health HTTP/1.1\r\nHost: h\r\n"
                                   "Connection: close\r\n\r\n";
    static const char OPT_REQ[]  = "OPTIONS /health HTTP/1.1\r\nHost: h\r\n"
                                   "Connection: close\r\n\r\n";
    oe_http_res       res;

    oe_http_res_not_allowed(&res, OE_HTTP_ALLOW_GET);

    expect_response(HEAD_REQ, sizeof HEAD_REQ - 1, &res,
                    LIT("HTTP/1.1 405 Method Not Allowed\r\n"
                        "allow: GET\r\n"
                        "content-length: 31\r\n"
                        "content-type: application/json\r\n"
                        "connection: close\r\n\r\n"));

    expect_response(OPT_REQ, sizeof OPT_REQ - 1, &res,
                    LIT("HTTP/1.1 405 Method Not Allowed\r\n"
                        "allow: GET\r\n"
                        "content-length: 31\r\n"
                        "content-type: application/json\r\n"
                        "connection: close\r\n\r\n"
                        "{\"detail\":\"Method Not Allowed\"}"));
}

/* --- the writer itself --------------------------------------------------------- */

static void the_writer_emits_a_fixed_length_and_nothing_optional(void)
{
    oe_arena   *a = arena_new_or_skip();
    oe_buf      b;
    oe_http_res res;
    oe_str      got;

    /* A 200 with a body: content-length, content-type, close. Corpus case 0's
     * shape, minus the two headers only the reference can produce. */
    oe_http_res_json(&res, 200, OE_STR("{\"status\":\"ok\"}"));
    oe_buf_init(&b, a);
    oe_http_res_write(&b, &res, OE_HTTP_M_GET);
    got = oe_buf_str(&b);
    EQ_LIT(got.p, got.n, "HTTP/1.1 200 OK\r\n"
                 "content-length: 15\r\n"
                 "content-type: application/json\r\n"
                 "connection: close\r\n\r\n"
                 "{\"status\":\"ok\"}");

    /* No content type, no body: content-length is still there, because a
     * response whose length is implied by the close is the ambiguity this whole
     * file exists to refuse. */
    oe_http_res_init(&res, 500);
    oe_buf_init(&b, a);
    oe_http_res_write(&b, &res, OE_HTTP_M_GET);
    got = oe_buf_str(&b);
    EQ_LIT(got.p, got.n, "HTTP/1.1 500 Internal Server Error\r\n"
                 "content-length: 0\r\n"
                 "connection: close\r\n\r\n");

    /* Several allowed methods render in a fixed order, so that a header nobody
     * can predict is not something a test has to tolerate. (Upstream's is a
     * Python set, so upstream's is not predictable — but every route in this
     * program takes exactly one method, so the difference never reaches a
     * wire.) */
    oe_http_res_not_allowed(&res, OE_HTTP_ALLOW_POST | OE_HTTP_ALLOW_GET
                                      | OE_HTTP_ALLOW_DELETE);
    oe_buf_init(&b, a);
    oe_http_res_write(&b, &res, OE_HTTP_M_PUT);
    got = oe_buf_str(&b);
    EQ_LIT(got.p, got.n, "HTTP/1.1 405 Method Not Allowed\r\n"
                 "allow: GET, POST, DELETE\r\n"
                 "content-length: 31\r\n"
                 "content-type: application/json\r\n"
                 "connection: close\r\n\r\n"
                 "{\"detail\":\"Method Not Allowed\"}");

    oe_arena_free(a);
}

/* SAFETY: header injection is refused AT THE REFLECTION SITE, not only at the
 * parse site. oe_http_res_write is public and the router above it chooses these
 * four spans — and http.h's own notes contemplate percent-decoding a path in
 * that router, and a decoded path can contain CR, LF and NUL by construction.
 * Without this check, a target carrying CRLF produces a complete second
 * response of the attacker's design behind the first.
 *
 * The refusal is the WHOLE response. Nothing is escaped and nothing is
 * truncated: a half-sanitised header is a header somebody has to reason about,
 * and no bytes at all is a header nobody has to. */
static void a_field_that_would_split_the_header_block_writes_nothing(void)
{
    static const char CRLF_TARGET[]
        = "/health\r\nx-injected: yes\r\n\r\nHTTP/1.1 200 OK\r\n"
          "content-length: 5\r\n\r\npwned";
    struct {
        const char *name;
        int         field; /* 0 content_type, 1 host, 2 path, 3 query */
        const char *bad;
        size_t      n;
    } rows[] = {
        { "content-type with CRLF", 0, LIT("application/json\r\nset-cookie: a=b") },
        { "content-type with a bare LF", 0, LIT("application/json\nx: y") },
        { "content-type with a NUL", 0, LIT("application/json\0x: y") },
        { "redirect host with CRLF", 1, LIT("h\r\nx-injected: yes") },
        { "redirect path with a whole second response", 2,
          CRLF_TARGET, sizeof CRLF_TARGET - 1 },
        { "redirect query with CRLF", 3, LIT("?a=1\r\nx: y") },
        { "redirect path with a NUL", 2, LIT("/a\0b") },
        { "redirect path with a raw space", 2, LIT("/a b") }
    };
    oe_arena *a = arena_new_or_skip();
    size_t    i;

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        oe_http_res res;
        oe_buf      b;
        oe_str      bad = oe_str_of(rows[i].bad, rows[i].n);

        oe_t_case = rows[i].name;
        oe_http_res_json(&res, 307, OE_STR("{}"));
        res.redirect_host  = OE_STR("127.0.0.1:8000");
        res.redirect_path  = OE_STR("/health");
        res.redirect_query = oe_str_empty();
        switch (rows[i].field) {
        case 0:  res.content_type   = bad; break;
        case 1:  res.redirect_host  = bad; break;
        case 2:  res.redirect_path  = bad; break;
        default: res.redirect_query = bad; break;
        }

        oe_buf_init(&b, a);
        oe_http_res_write(&b, &res, OE_HTTP_M_GET);
        T_TRUE(!oe_buf_ok(&b));
        T_EQ_INT((long long) oe_buf_len(&b), 0);
    }
    oe_t_case = "a_field_that_would_split_the_header_block_writes_nothing";

    /* And the same response with clean fields still writes, so the guard is a
     * refusal and not a wall. */
    {
        oe_http_res res;
        oe_buf      b;

        oe_http_res_redirect_slash(&res, OE_STR("127.0.0.1:8000"),
                                   OE_STR("/health/?x=1"));
        oe_buf_init(&b, a);
        oe_http_res_write(&b, &res, OE_HTTP_M_GET);
        T_TRUE(oe_buf_ok(&b));
        T_TRUE(oe_buf_len(&b) > 0);
    }
    oe_arena_free(a);
}

static void an_exhausted_arena_produces_no_bytes_rather_than_some(void)
{
    /* A body four times the arena's whole budget. The writer still returns
     * void and is still safe to call: the append that cannot fit writes NOTHING
     * — not a truncated prefix, not into a scratch page, which would be a heap
     * overflow with attacker-chosen length — and the buffer latches. The one
     * check happens here, at the point where the bytes would have gone out, and
     * the caller throws the whole half-built response away. */
    static char big[2048];

    oe_arena   *a = oe_arena_new(0, 512);
    oe_buf      b;
    oe_http_res res;

    T_TRUE(a != NULL);
    if (a == NULL) {
        return;
    }
    memset(big, 'x', sizeof big);
    oe_http_res_json(&res, 200, oe_str_of(big, sizeof big));
    oe_buf_init(&b, a);
    oe_http_res_write(&b, &res, OE_HTTP_M_GET);
    T_TRUE(!oe_buf_ok(&b));
    /* Whatever did fit is a fragment, never a message: the peer sees none of
     * it, because the caller looked at oe_buf_ok before writing. */
    T_TRUE(oe_buf_len(&b) < sizeof big);
    oe_arena_free(a);
}

static void every_status_this_program_emits_has_a_reason_phrase(void)
{
    /* 422 is "Unprocessable Content" in RFC 9110 and in the capture; the older
     * "Unprocessable Entity" is what most references still print, and one wrong
     * word here is one wrong byte on the wire. */
    T_EQ_STR(oe_http_reason(200), "OK");
    T_EQ_STR(oe_http_reason(307), "Temporary Redirect");
    T_EQ_STR(oe_http_reason(400), "Bad Request");
    T_EQ_STR(oe_http_reason(404), "Not Found");
    T_EQ_STR(oe_http_reason(405), "Method Not Allowed");
    T_EQ_STR(oe_http_reason(413), "Content Too Large");
    T_EQ_STR(oe_http_reason(414), "URI Too Long");
    T_EQ_STR(oe_http_reason(422), "Unprocessable Content");
    T_EQ_STR(oe_http_reason(431), "Request Header Fields Too Large");
    T_EQ_STR(oe_http_reason(500), "Internal Server Error");
    T_EQ_STR(oe_http_reason(501), "Not Implemented");
    T_EQ_STR(oe_http_reason(505), "HTTP Version Not Supported");

    /* A status we never emit still gets a syntactically valid status line: a
     * logger must not be the thing that produces malformed bytes. */
    T_EQ_STR(oe_http_reason(299), "Unknown");
}

int main(void)
{
    T_RUN(the_head_ends_at_the_first_blank_line);
    T_RUN(a_dribbled_header_block_is_scanned_once_not_once_per_read);
    T_RUN(a_header_block_with_no_end_is_refused_rather_than_buffered);
    T_RUN(a_request_becomes_slices_of_the_caller_s_own_bytes);
    T_RUN(a_body_that_has_not_arrived_yet_is_not_an_error);
    T_RUN(the_smuggling_corpus);
    T_RUN(the_caps_are_answered_with_status_codes_and_not_with_memory);
    T_RUN(our_own_mistakes_are_reported_as_ours);
    T_RUN(a_trailing_slash_is_a_307_carrying_a_location);
    T_RUN(a_redirect_keeps_the_query_and_strips_every_trailing_slash);
    T_RUN(the_wrong_method_is_a_405_carrying_an_allow);
    T_RUN(an_unknown_path_is_a_404_with_a_json_body);
    T_RUN(head_and_options_are_405_because_nothing_handles_them);
    T_RUN(the_writer_emits_a_fixed_length_and_nothing_optional);
    T_RUN(a_field_that_would_split_the_header_block_writes_nothing);
    T_RUN(an_exhausted_arena_produces_no_bytes_rather_than_some);
    T_RUN(every_status_this_program_emits_has_a_reason_phrase);
    return T_SUMMARY("t_http");
}
