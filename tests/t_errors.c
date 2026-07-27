/* t_errors.c — the error surface, diffed against the captured bytes.
 *
 * Every expected string in the replay cases below was copied out of
 * tests/fixtures/reference-corpus.json and none of it was copied out of a C
 * function. The corpus case number is in a comment beside each one, so a
 * reader who doubts a byte can go and look at the traffic it came from.
 *
 * THE HEADLINE CASE IS `the_origin_flag_decides_two_things_at_one_site`. One
 * error item is rendered twice, under the two origins, and the two renderings
 * differ in exactly the two ways FastAPI's request-body path differs from
 * every other path: a "body" in front of `loc`, and no `url`. Beside it,
 * `an_envelope_level_error_still_carries_a_url` pins corpus case 57 — the
 * case that makes the plausible rule ("envelope errors have no url") false,
 * and the reason the flag exists at all.
 *
 * NOTE WHAT THE TESTS DO NOT DO. No oe_diag in this file is built with an
 * arena, because oe_diag never needs one: it is a struct on the stack of
 * whatever function is already failing, and OE_ENOMEM is one of the things it
 * has to be able to report. The only arena here is the one the OUTPUT bytes
 * are written into.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* One arena per case, freed at the end of it, so the sanitizer pass sees a
 * genuine lifetime and no case can read bytes another case wrote. */
static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(256));

    T_TRUE(a != NULL);
    return a;
}

static oe_json *doc(oe_arena *a, const char *text)
{
    oe_err   st = OE_OK;
    oe_json *v  = oe_json_parse(a, text, strlen(text), &st);

    T_EQ_INT(st, OE_OK);
    T_TRUE(v != NULL);
    return v;
}

/* --- the three things this file renders ----------------------------------- */

static oe_str ws_frame(oe_arena *a, const oe_wserr_frame *f)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__error_write_frame(&w, f);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str http_detail(oe_arena *a, const oe_diag *d)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__diag_write_detail(&w, d);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* --- filling a report ------------------------------------------------------
 * Two helpers, because a test that spends four lines per item stops being
 * readable as a list of expected bytes. `type` and `msg` are the slug and its
 * exact message, which is what validate.c will stamp from its slug table. */

static oe_diag_item *item(oe_diag *d, const char *type, const char *msg)
{
    oe_diag_item *it = oe__diag_add(d);

    T_TRUE(it != NULL);
    if (it != NULL) {
        it->type = oe_str_cstr(type);
        it->msg  = oe_str_cstr(msg);
    }
    return it;
}

static void input_json(oe_diag_item *it, const oe_json *v)
{
    if (it != NULL) {
        it->input.kind = OE_INPUT_JSON;
        it->input.json = v;
    }
}

/* =============================================================================
 * The two tables
 * ========================================================================== */

static void the_seven_codes_are_spelled_the_way_a_client_matches_them(void)
{
    /* A closed set. A client is entitled to switch on it exhaustively, so
     * these are bytes and not names. */
    T_EQ_STR(oe_wserr_name(OE_WSERR_INVALID_JSON), "INVALID_JSON");
    T_EQ_STR(oe_wserr_name(OE_WSERR_UNKNOWN_TYPE), "UNKNOWN_TYPE");
    T_EQ_STR(oe_wserr_name(OE_WSERR_VALIDATION_ERROR), "VALIDATION_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_EXECUTION_ERROR), "EXECUTION_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_CAPACITY_REACHED), "CAPACITY_REACHED");
    T_EQ_STR(oe_wserr_name(OE_WSERR_FACTORY_ERROR), "FACTORY_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_SESSION_ERROR), "SESSION_ERROR");

    /* Not a code, and a value from outside the enum. Both answer, because a
     * client that logs an unrecognised code must not be crashed by its log. */
    T_EQ_STR(oe_wserr_name(OE_WSERR_NONE), "");
    T_EQ_STR(oe_wserr_name((oe_wserr) 99), "");

    /* The count in types.h is the array bound in errors.c: eight rows for
     * seven codes and the absence of one. */
    T_EQ_INT(OE_WSERR_COUNT, 8);
}

static void three_of_the_seven_close_the_socket(void)
{
    /* PROTOCOL.md MUST 8.B.11: a client treats these three as terminal and the
     * other four as recoverable. A client that retries on a terminal code is a
     * client that spins. */
    T_TRUE(oe_wserr_terminal(OE_WSERR_CAPACITY_REACHED));
    T_TRUE(oe_wserr_terminal(OE_WSERR_FACTORY_ERROR));
    T_TRUE(oe_wserr_terminal(OE_WSERR_SESSION_ERROR));

    T_TRUE(!oe_wserr_terminal(OE_WSERR_INVALID_JSON));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_UNKNOWN_TYPE));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_VALIDATION_ERROR));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_EXECUTION_ERROR));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_NONE));
}

static void our_fourteen_failures_collapse_onto_four_codes_and_silence(void)
{
    /* The collapse is the point: a peer cannot tell OE_EJSON from OE_EDEPTH,
     * because "your document was not acceptable JSON" is all it is owed — and
     * the difference between the two is a cap in our limits.h, which is our
     * configuration and not the protocol. */
    T_EQ_INT(oe__wserr_of(OE_EJSON), OE_WSERR_INVALID_JSON);
    T_EQ_INT(oe__wserr_of(OE_EDEPTH), OE_WSERR_INVALID_JSON);
    T_EQ_INT(oe__wserr_of(OE_ETOOBIG), OE_WSERR_INVALID_JSON);

    T_EQ_INT(oe__wserr_of(OE_EVALID), OE_WSERR_VALIDATION_ERROR);
    T_EQ_INT(oe__wserr_of(OE_EENV), OE_WSERR_EXECUTION_ERROR);
    T_EQ_INT(oe__wserr_of(OE_ENOMEM), OE_WSERR_SESSION_ERROR);
    T_EQ_INT(oe__wserr_of(OE_EUSAGE), OE_WSERR_SESSION_ERROR);

    /* Silence, for five different reasons: nothing went wrong; the peer is
     * gone; RFC 6455 already answered with a close code. None of them has a
     * frame to send. */
    T_EQ_INT(oe__wserr_of(OE_OK), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_EOF), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_EAGAIN), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_ETIMEDOUT), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_EIO), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_EPROTO), OE_WSERR_NONE);
    T_EQ_INT(oe__wserr_of(OE_EUTF8), OE_WSERR_NONE);

    /* Three of the seven codes are unreachable from here, and that is
     * correct: UNKNOWN_TYPE, CAPACITY_REACHED and FACTORY_ERROR are decisions
     * a handler makes, not failures propagating up from anywhere. */
}

static void the_http_table_answers_every_failure(void)
{
    /* Never NULL, for anything, including a value from outside the enum: a
     * server that cannot look up how to say "something went wrong" has nothing
     * left to say. */
    T_TRUE(oe__http_error(OE_OK) != NULL);
    T_TRUE(oe__http_error((oe_err) 99) != NULL);

    T_EQ_INT(oe__http_error(OE_OK)->status, 200);
    T_EQ_INT(oe__http_error(OE_EPROTO)->status, 400);
    T_EQ_INT(oe__http_error(OE_EUTF8)->status, 400);
    T_EQ_INT(oe__http_error(OE_EJSON)->status, 422);
    T_EQ_INT(oe__http_error(OE_EVALID)->status, 422);
    T_EQ_INT(oe__http_error(OE_EDEPTH)->status, 422);
    T_EQ_INT(oe__http_error(OE_ETOOBIG)->status, 413);
    T_EQ_INT(oe__http_error(OE_EENV)->status, 500);
    T_EQ_INT(oe__http_error(OE_ENOMEM)->status, 500);
    T_EQ_INT(oe__http_error(OE_EUSAGE)->status, 500);

    /* A status of zero means: send nothing at all. Writing a status line into
     * a socket the peer has already closed is not a different outcome, it is a
     * different function. */
    T_EQ_INT(oe__http_error(OE_EOF)->status, 0);
    T_EQ_INT(oe__http_error(OE_EAGAIN)->status, 0);
    T_EQ_INT(oe__http_error(OE_ETIMEDOUT)->status, 0);
    T_EQ_INT(oe__http_error(OE_EIO)->status, 0);

    /* The two rows whose body cannot be a constant, because it is the
     * validator's item array. Their `body` is empty and `composed` says why. */
    T_TRUE(oe__http_error(OE_EVALID)->composed);
    T_EQ_INT((int) oe__http_error(OE_EVALID)->body.n, 0);
    T_TRUE(!oe__http_error(OE_EPROTO)->composed);
    T_SLICE_IS(oe__http_error(OE_EPROTO)->body, "{\"detail\":\"Bad Request\"}");
    T_SLICE_IS(oe__http_error(OE_ETOOBIG)->body,
               "{\"detail\":\"Content Too Large\"}");
    T_SLICE_IS(oe__http_error(OE_EUTF8)->body,
               "{\"detail\":\"There was an error parsing the body\"}");
}

static void an_unhandled_failure_is_not_json(void)
{
    /* WART-19. A client must not assume that a non-2xx body parses
     * (PROTOCOL.md MUST 8.B.19), and this row is why: Starlette answers an
     * unhandled error with a PlainTextResponse, which never passes through the
     * JSON encoder the rest of the application uses. */
    const oe_http_error *row = oe__http_error(OE_EENV);

    T_EQ_INT(row->status, 500);
    T_SLICE_IS(row->content_type, "text/plain; charset=utf-8");
    T_SLICE_IS(row->body, "Internal Server Error");

    /* Every other row is JSON, which is what makes the 500 worth a test. */
    T_SLICE_IS(oe__http_error(OE_EPROTO)->content_type, "application/json");
    T_SLICE_IS(oe__http_error(OE_EVALID)->content_type, "application/json");
}

/* =============================================================================
 * THE ORIGIN FLAG — the headline
 * ========================================================================== */

static void the_origin_flag_decides_two_things_at_one_site(void)
{
    /* ONE item, rendered TWICE. Nothing about the item changes between the two
     * renderings — same slug, same message, same loc, same input. The only
     * difference is which code path in the reference produced it, and that
     * difference is carried by the report, not inferred from the item.
     *
     * WART-22, and the reason it is a wart: the two outputs differ in two
     * places at once, and both of them come from FastAPI's single call to
     * errors(include_url=False) on the request-body path. */
    oe_arena      *a    = arena_new();
    const oe_json *body = doc(a, "{\"type\":\"step\"}");
    oe_diag        pyd;
    oe_diag        http;

    oe__diag_init(&pyd, OE_ERRS_PYDANTIC);
    input_json(item(&pyd, "missing", "Field required"), body);
    oe__diag_loc_key(&pyd.items[0], OE_STR("data"));

    oe__diag_init(&http, OE_ERRS_HTTP_ENVELOPE);
    input_json(item(&http, "missing", "Field required"), body);
    oe__diag_loc_key(&http.items[0], OE_STR("data"));

    /* Direct validation: loc as written, and the url is there. */
    T_SLICE_IS(http_detail(a, &pyd),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"data\"],"
               "\"msg\":\"Field required\",\"input\":{\"type\":\"step\"},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"}]}");

    /* Request-body validation: "body" in front, and no url at all. */
    T_SLICE_IS(http_detail(a, &http),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"body\",\"data\"],"
               "\"msg\":\"Field required\",\"input\":{\"type\":\"step\"}}]}");

    oe_arena_free(a);
}

static void an_envelope_level_error_still_carries_a_url(void)
{
    /* Corpus case 57, and the single most important byte in this file.
     *
     * `loc:["data"]` is as envelope-level as an error gets — it says the whole
     * `data` key was missing from the frame — and it CARRIES a url. So the
     * plausible rule, "field errors have a url and envelope errors do not", is
     * false; it was believed by four separate analyses of this protocol, one
     * of which had probed the running server. The discriminator is the code
     * path, and on the WebSocket every path is plain pydantic. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;
    oe_diag        d;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "missing", "Field required"), doc(a, "{\"type\":\"step\"}"));
    oe__diag_loc_key(&d.items[0], OE_STR("data"));

    memset(&f, 0, sizeof f);
    f.code   = OE_WSERR_VALIDATION_ERROR;
    f.errors = &d;

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{\"type\":\"missing\","
               "\"loc\":[\"data\"],\"msg\":\"Field required\","
               "\"input\":{\"type\":\"step\"},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"}]}}");

    oe_arena_free(a);
}

/* =============================================================================
 * The captured WebSocket error frames
 * ========================================================================== */

static void an_unparseable_frame_carries_the_decoder_s_own_complaint(void)
{
    /* Corpus case 54. The detail is not a literal in this test: it is what our
     * own parser produced for the same nine bytes the reference was given, so
     * this case tests the whole path — CPython's diagnostic table in
     * json_parse.c, the position suffix, and the message format here. */
    oe_arena      *a = arena_new();
    oe_json_diag   jd;
    oe_json       *v = NULL;
    oe_wserr_frame f;

    T_EQ_INT(oe_json_parse_diag(a, "{not json", 9, &v, &jd), OE_EJSON);

    memset(&f, 0, sizeof f);
    f.code   = oe__wserr_of(OE_EJSON);
    f.detail = oe_json_diag_text(&jd);

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid JSON: "
               "Expecting property name enclosed in double quotes: "
               "line 1 column 2 (char 1)\",\"code\":\"INVALID_JSON\"}}");

    oe_arena_free(a);
}

static void an_unknown_type_is_echoed_back_verbatim(void)
{
    /* Corpus case 55, and then case 56 — `{}`, with no `type` key at all,
     * which is an UNKNOWN_TYPE whose substitution is the empty string. The
     * trailing space before the closing quote is in the captured bytes. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code   = OE_WSERR_UNKNOWN_TYPE;
    f.detail = OE_STR("bogus");
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Unknown message type: bogus\",\"code\":\"UNKNOWN_TYPE\"}}");

    f.detail = oe_str_empty();
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Unknown message type: \",\"code\":\"UNKNOWN_TYPE\"}}");

    oe_arena_free(a);
}

static void an_echoed_type_is_capped_before_it_is_reflected(void)
{
    /* SAFETY. UNKNOWN_TYPE is the one message that puts the peer's own bytes
     * inside our prose, so the substitution is capped at OE_REFLECT_MAX and
     * the cut is moved back to a character boundary. A 200-byte type does not
     * become a 200-byte message, and a multi-byte character is never halved —
     * a message that ends mid-character is invalid UTF-8, which the writer
     * refuses to emit, which would cost the whole frame. */
    oe_arena      *a = arena_new();
    char           big[200];
    oe_wserr_frame f;
    size_t         bare;

    memset(&f, 0, sizeof f);
    f.code = OE_WSERR_UNKNOWN_TYPE;

    /* The frame around an empty echo. Everything else in this case is measured
     * against it, so the numbers below are the length of the ECHO and not of
     * the scaffolding. */
    f.detail = oe_str_empty();
    bare     = ws_frame(a, &f).n;

    /* Two hundred bytes in, sixty-four out — PLUS THREE. The marker is not
     * decoration: the reference caps nothing here, so a bare sixty-four bytes
     * would be indistinguishable from a peer that really sent sixty-four, and a
     * client debugging its own typo would be shown a lie rather than a
     * truncation. errors.h section 4a is the argument. */
    memset(big, 'x', sizeof big);
    f.detail = oe_str_of(big, sizeof big);
    T_EQ_INT((int) (ws_frame(a, &f).n - bare),
             (int) OE_REFLECT_MAX + 3);

    /* And with a three-byte character straddling the cap, sixty-THREE plus the
     * marker: the cut moves back to the character boundary rather than halving
     * U+2026. A message that ends mid-character is invalid UTF-8, the writer
     * refuses to emit it, and the whole frame would be lost. */
    memset(big, 'y', sizeof big);
    big[OE_REFLECT_MAX - 1] = (char) 0xe2;
    big[OE_REFLECT_MAX]     = (char) 0x80;
    big[OE_REFLECT_MAX + 1] = (char) 0xa6;
    T_EQ_INT((int) (ws_frame(a, &f).n - bare),
             (int) OE_REFLECT_MAX - 1 + 3);

    /* A type that FITS carries no marker, so the two cases cannot be confused.
     * This is the whole point of the marker and it is one assertion. */
    f.detail = oe_str_of(big, OE_REFLECT_MAX - 1);
    memset(big, 'z', sizeof big);
    T_EQ_INT((int) (ws_frame(a, &f).n - bare), (int) OE_REFLECT_MAX - 1);

    oe_arena_free(a);
}

/* THE TWO CAPS HAD TO AGREE, AND THEY DID NOT.
 *
 * The `input` of an error item is the PEER'S value, echoed. But by the time it
 * is written the writer is already three levels deep inside the HTTP envelope
 * (`{"detail":[{"input":<here>}]}`) and four inside the WebSocket one — so with
 * a single shared budget, every document the parser accepted within four levels
 * of the cap was a document the ERROR PATH could not write back. On HTTP that
 * produced a 422 with no body; on the WebSocket it produced OE_EDEPTH, which
 * embed.h defines as "no frame could be composed at all", turning a recoverable
 * VALIDATION_ERROR into a dead session — for a 130-byte frame that broke no
 * rule the peer was told about.
 *
 * OE_JSON_ECHO_HEADROOM is the fix: the WRITER gets eight levels the parser
 * does not, so anything readable is writable. Nothing on any wire changes and
 * the parser's cap is untouched — this asserts the arithmetic rather than a
 * byte. */
static void a_value_at_the_parsers_limit_can_still_be_echoed_back(void)
{
    oe_arena      *a = arena_new();
    int            depth;

    for (depth = OE_JSON_MAX_DEPTH - 4; depth <= OE_JSON_MAX_DEPTH; depth++) {
        oe_buf        *doc = oe_buf_new(a);
        oe_json       *tree;
        oe_diag        d;
        oe_diag_item  *item;
        oe_wserr_frame f;
        oe_str         text;
        oe_err         st = OE_OK;
        int            i;

        /* A value at exactly the depth the parser is willing to accept. */
        for (i = 0; i < depth; i++) {
            oe_buf_put_char(doc, '[');
        }
        for (i = 0; i < depth; i++) {
            oe_buf_put_char(doc, ']');
        }
        text = oe_buf_str(doc);
        tree = oe_json_parse(a, text.p, text.n, &st);
        T_EQ_INT(st, OE_OK); /* the parser accepts it ... */

        oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
        item = oe__diag_add(&d);
        T_TRUE(item != NULL);
        item->type       = OE_STR("extra_forbidden");
        item->msg        = OE_STR("Extra inputs are not permitted");
        item->input.kind = OE_INPUT_JSON;
        item->input.json = tree;
        oe__diag_loc_key(item, OE_STR("z"));

        /* ... and both writers can put it back. Three levels of envelope on
         * one, four on the other, and neither may fail. */
        T_TRUE(http_detail(a, &d).n > 0);

        memset(&f, 0, sizeof f);
        f.code   = OE_WSERR_VALIDATION_ERROR;
        d.origin = OE_ERRS_PYDANTIC;
        f.errors = &d;
        T_TRUE(ws_frame(a, &f).n > 0);

        /* And the frame it produces is a RECOVERABLE one, which is the fact the
         * old arithmetic destroyed. */
        T_TRUE(!oe_wserr_terminal(f.code));
    }
    oe_arena_free(a);
}

/* THE `composed` COLUMN IS A CONTRACT AND NOT A HINT.
 *
 * errors.h says of a composed row that "`body` is empty and the caller must
 * supply the bytes", and src/server/http_handle.c has one caller that CANNOT —
 * by the time a handler has failed without writing its own 422, the report that
 * would have filled one is gone. Sending the row anyway produced a 422 with
 * `content-length: 0` and a `content-type: application/json`, returned as
 * success: a response that claims JSON and contains none, with no signal that
 * anything was missing.
 *
 * The fix degrades a composed row to WART-19's 500, which is a COMPLETE answer.
 * These assertions are the two halves that fix leans on — that a composed row
 * really does have nothing to send, and that the row it degrades TO really does
 * have something. */
static void a_composed_row_has_no_body_and_the_fallback_does(void)
{
    /* clang-format off */
    static const oe_err COMPOSED[]     = { OE_EJSON, OE_EVALID, OE_EDEPTH };
    static const oe_err NOT_COMPOSED[] = { OE_EPROTO, OE_ETOOBIG, OE_EUTF8,
                                           OE_EENV, OE_ENOMEM, OE_EUSAGE };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof COMPOSED / sizeof COMPOSED[0]; i++) {
        const oe_http_error *row = oe__http_error(COMPOSED[i]);

        T_TRUE(row->composed);
        T_EQ_INT((int) row->body.n, 0); /* nothing to send: the caller owed it */
        T_EQ_INT(row->status, 422);
    }
    for (i = 0; i < sizeof NOT_COMPOSED / sizeof NOT_COMPOSED[0]; i++) {
        const oe_http_error *row = oe__http_error(NOT_COMPOSED[i]);

        T_TRUE(!row->composed);
        T_TRUE(row->body.n > 0); /* a complete answer, always */
    }

    /* The row http_handle.c degrades TO, spelled out here because that is the
     * one place a reader would otherwise have to trust a comment. */
    {
        const oe_http_error *row = oe__http_error(OE_EUSAGE);

        T_EQ_INT(row->status, 500);
        T_SLICE_IS(row->content_type, "text/plain; charset=utf-8");
        T_SLICE_IS(row->body, "Internal Server Error");
        T_TRUE(!row->composed);
    }

    /* And the silent row, which is the third kind: no status at all means there
     * is no answer to send, so it must not be mistaken for either. */
    {
        const oe_http_error *row = oe__http_error(OE_EOF);

        T_EQ_INT(row->status, 0);
        T_TRUE(!row->composed);
    }
}

static void the_captured_validation_frames_replay_byte_for_byte(void)
{
    /* Corpus cases 58, 59, 60/61, 62 and 63. Five different mistakes a client
     * can make on one transport, and the whole of the difference between them
     * is the slug, the loc and the input. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;
    oe_diag        d;

    memset(&f, 0, sizeof f);
    f.code   = OE_WSERR_VALIDATION_ERROR;
    f.errors = &d;

    /* 58: {"type":"step","data":{"amount":"nope"}} */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "int_parsing",
                    "Input should be a valid integer, unable to parse string "
                    "as an integer"),
               doc(a, "\"nope\""));
    oe__diag_loc_key(&d.items[0], OE_STR("amount"));
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{"
               "\"type\":\"int_parsing\",\"loc\":[\"amount\"],"
               "\"msg\":\"Input should be a valid integer, unable to parse "
               "string as an integer\",\"input\":\"nope\","
               "\"url\":\"https://errors.pydantic.dev/2.13/v/int_parsing\"}]}}");

    /* 59: {"type":"step","data":{"nope":1}} — the loc IS the attacker's key. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "extra_forbidden", "Extra inputs are not permitted"),
               doc(a, "1"));
    oe__diag_loc_key(&d.items[0], OE_STR("nope"));
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{"
               "\"type\":\"extra_forbidden\",\"loc\":[\"nope\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":1,"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}");

    /* 60 and 61: {"type":"state","data":{}} and {"type":"close","data":{}}.
     * Two different messages, one identical error frame — and case 61 is the
     * one where `close` does NOT close. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "extra_forbidden", "Extra inputs are not permitted"),
               doc(a, "{}"));
    oe__diag_loc_key(&d.items[0], OE_STR("data"));
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{"
               "\"type\":\"extra_forbidden\",\"loc\":[\"data\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":{},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}");

    /* 62: an extra key on the ENVELOPE. All five message models are
     * extra="forbid", so `id` is not ignored — it is an error. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "extra_forbidden", "Extra inputs are not permitted"),
               doc(a, "7"));
    oe__diag_loc_key(&d.items[0], OE_STR("id"));
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{"
               "\"type\":\"extra_forbidden\",\"loc\":[\"id\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":7,"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}");

    /* 63: HTTP-style action wrapping, sent over the WebSocket. The action is
     * the bare value of `data` here, so an "action" key is an extra input and
     * the whole object comes back as `input`. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    input_json(item(&d, "extra_forbidden", "Extra inputs are not permitted"),
               doc(a, "{\"amount\":1}"));
    oe__diag_loc_key(&d.items[0], OE_STR("action"));
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Invalid message\","
               "\"code\":\"VALIDATION_ERROR\",\"errors\":[{"
               "\"type\":\"extra_forbidden\",\"loc\":[\"action\"],"
               "\"msg\":\"Extra inputs are not permitted\","
               "\"input\":{\"amount\":1},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}}");

    oe_arena_free(a);
}

static void a_fatal_frame_says_only_what_it_is(void)
{
    /* Corpus case 64: a valid JSON payload that is not an object. The
     * reference's message is a Python AttributeError string, which is an
     * implementation detail of CPython's dict and not a protocol message —
     * GAP-10 — so the caller supplies it and a byte-exact replay can pass the
     * reference's own bytes, as this case does. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code   = OE_WSERR_SESSION_ERROR;
    f.detail = OE_STR("'int' object has no attribute 'get'");

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"'int' object has no attribute 'get'\","
               "\"code\":\"SESSION_ERROR\"}}");

    /* And the same code with nothing to say still says something. The prose is
     * ours; a client branches on the code. */
    f.detail = oe_str_empty();
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"Session error\","
               "\"code\":\"SESSION_ERROR\"}}");

    oe_arena_free(a);
}

static void an_environment_s_own_words_reach_the_peer_unchanged(void)
{
    /* EXECUTION_ERROR is the whole reason every callback in
     * <openenv/openenv.h> returns oe_err: a void step() would make this frame
     * unreachable. The message is oe_env.last_error, verbatim and unbounded —
     * this format composes nothing, so no buffer of ours can shorten it. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code   = oe__wserr_of(OE_EENV);
    f.detail = OE_STR("kaboom");

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":\"kaboom\","
               "\"code\":\"EXECUTION_ERROR\"}}");

    oe_arena_free(a);
}

static void a_capacity_refusal_states_the_numbers_twice(void)
{
    /* WART-10: the upgrade is accepted and only then refused, so this frame
     * has no client frame in front of it. The two numbers appear in the
     * message AND as their own keys — one fact, two places on the wire, one
     * pair of ints in the struct, so the two spellings cannot disagree. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code            = OE_WSERR_CAPACITY_REACHED;
    f.active_sessions = 2;
    f.max_sessions    = 2;

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Server at capacity: 2/2 sessions active. "
               "Cannot accept new connections.\","
               "\"code\":\"CAPACITY_REACHED\","
               "\"active_sessions\":2,\"max_sessions\":2}}");

    /* Two digits, to prove the number is formatted rather than looked up. */
    f.active_sessions = 16;
    f.max_sessions    = 16;
    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Server at capacity: 16/16 sessions active. "
               "Cannot accept new connections.\","
               "\"code\":\"CAPACITY_REACHED\","
               "\"active_sessions\":16,\"max_sessions\":16}}");

    oe_arena_free(a);
}

static void a_factory_failure_names_the_factory_twice(void)
{
    oe_arena      *a = arena_new();
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code   = OE_WSERR_FACTORY_ERROR;
    f.detail = OE_STR("BadFactory");

    T_SLICE_IS(ws_frame(a, &f),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Environment factory 'BadFactory' failed to create "
               "instance.\",\"code\":\"FACTORY_ERROR\","
               "\"factory_name\":\"BadFactory\"}}");

    oe_arena_free(a);
}

/* =============================================================================
 * The captured HTTP 422 bodies — the same items, the other shape
 * ========================================================================== */

static void the_captured_request_body_errors_replay_byte_for_byte(void)
{
    /* Corpus cases 15, 17, 21, 23, 24 and 30. Every one of them is FastAPI's
     * request-body path, so every one has "body" in front of its loc and none
     * of them has a url. That is one flag, six cases. */
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    /* 15 and 16: a body sent with the wrong Content-Type, or with none. It was
     * never parsed, so `input` is the body TEXT — a two-character string, not
     * an object — and the loc is just ["body"]. */
    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "model_attributes_type",
              "Input should be a valid dictionary or object to extract fields "
              "from");
    if (it != NULL) {
        it->input.kind = OE_INPUT_STR;
        it->input.str  = OE_STR("{}");
    }
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"model_attributes_type\","
               "\"loc\":[\"body\"],\"msg\":\"Input should be a valid "
               "dictionary or object to extract fields from\","
               "\"input\":\"{}\"}]}");

    /* 17: {"seed": -1}. An integer constraint, so ctx carries an integer. */
    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "greater_than_equal",
              "Input should be greater than or equal to 0");
    oe__diag_loc_key(it, OE_STR("seed"));
    input_json(it, doc(a, "-1"));
    if (it != NULL) {
        it->ctx.kind = OE_CTX_INT;
        it->ctx.key  = OE_STR("ge");
        it->ctx.i    = 0;
    }
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"greater_than_equal\","
               "\"loc\":[\"body\",\"seed\"],\"msg\":\"Input should be greater "
               "than or equal to 0\",\"input\":-1,\"ctx\":{\"ge\":0}}]}");

    /* 24: {"timeout_s": 0}. A FLOAT constraint on an integer input, so ctx
     * carries 0.0 and not 0 — which is why oe_diag_ctx distinguishes the two
     * and why the writer forces the trailing ".0". */
    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "greater_than", "Input should be greater than 0");
    oe__diag_loc_key(it, OE_STR("timeout_s"));
    input_json(it, doc(a, "0"));
    if (it != NULL) {
        it->ctx.kind = OE_CTX_REAL;
        it->ctx.key  = OE_STR("gt");
        it->ctx.d    = 0.0;
    }
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"greater_than\","
               "\"loc\":[\"body\",\"timeout_s\"],\"msg\":\"Input should be "
               "greater than 0\",\"input\":0,\"ctx\":{\"gt\":0.0}}]}");

    /* 21: POST /step with no action. THE case that disproves the locality
     * rule: loc ["body","action"] and NO url, while the ws case with the
     * shallower loc ["data"] has one. */
    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "missing", "Field required");
    oe__diag_loc_key(it, OE_STR("action"));
    input_json(it, doc(a, "{}"));
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"missing\","
               "\"loc\":[\"body\",\"action\"],\"msg\":\"Field required\","
               "\"input\":{}}]}");

    /* 30: the Task API's own missing field, same shape. */
    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "missing", "Field required");
    oe__diag_loc_key(it, OE_STR("split"));
    input_json(it, doc(a, "{}"));
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"missing\","
               "\"loc\":[\"body\",\"split\"],\"msg\":\"Field required\","
               "\"input\":{}}]}");

    oe_arena_free(a);
}

static void a_loc_can_hold_an_index_as_well_as_a_key(void)
{
    /* Corpus case 23: a malformed body. `loc` is ["body",1] — a key and a
     * NUMBER in one array — which is the whole reason loc is a path of tagged
     * elements and not a string. `input` is the literal {}: the reference
     * reports an empty dict regardless of what the unparseable bytes were, so
     * this is the OE_INPUT_EMPTY_OBJ case and not a parsed value. */
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    it = item(&d, "json_invalid", "JSON decode error");
    oe__diag_loc_idx(it, 1);
    if (it != NULL) {
        it->input.kind = OE_INPUT_EMPTY_OBJ;
        it->ctx.kind   = OE_CTX_STR;
        it->ctx.key    = OE_STR("error");
        it->ctx.s      = OE_STR("Expecting property name enclosed in double quotes");
    }
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"json_invalid\",\"loc\":[\"body\",1],"
               "\"msg\":\"JSON decode error\",\"input\":{},"
               "\"ctx\":{\"error\":\"Expecting property name enclosed in "
               "double quotes\"}}]}");

    oe_arena_free(a);
}

static void an_action_error_on_http_keeps_its_url(void)
{
    /* Corpus cases 20 and 22. Same transport as the six above and the opposite
     * answer, because the ACTION is validated by a second, plain pydantic call
     * after the envelope has already been accepted. Action-relative loc, url
     * present. CONF-11. */
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    it = item(&d, "int_parsing",
              "Input should be a valid integer, unable to parse string as an "
              "integer");
    oe__diag_loc_key(it, OE_STR("amount"));
    input_json(it, doc(a, "\"x\""));
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"int_parsing\",\"loc\":[\"amount\"],"
               "\"msg\":\"Input should be a valid integer, unable to parse "
               "string as an integer\",\"input\":\"x\","
               "\"url\":\"https://errors.pydantic.dev/2.13/v/int_parsing\"}]}");

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    it = item(&d, "extra_forbidden", "Extra inputs are not permitted");
    oe__diag_loc_key(it, OE_STR("bogus"));
    input_json(it, doc(a, "true"));
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"extra_forbidden\",\"loc\":[\"bogus\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":true,"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}");

    oe_arena_free(a);
}

/* =============================================================================
 * The report itself
 * ========================================================================== */

static void more_than_one_thing_can_be_wrong_at_once(void)
{
    /* The reference reports every field error it finds, in field order, in one
     * array — PROTOCOL.md's example is a `missing` followed by an
     * `extra_forbidden` from a single HTTP-style wrapped action. */
    oe_arena     *a = arena_new();
    oe_diag       d;
    oe_diag_item *it;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    it = item(&d, "missing", "Field required");
    oe__diag_loc_key(it, OE_STR("message"));
    input_json(it, doc(a, "{\"action\":{}}"));
    it = item(&d, "extra_forbidden", "Extra inputs are not permitted");
    oe__diag_loc_key(it, OE_STR("action"));
    input_json(it, doc(a, "{}"));

    T_EQ_INT(d.count, 2);
    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"message\"],"
               "\"msg\":\"Field required\",\"input\":{\"action\":{}},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/missing\"},"
               "{\"type\":\"extra_forbidden\",\"loc\":[\"action\"],"
               "\"msg\":\"Extra inputs are not permitted\",\"input\":{},"
               "\"url\":\"https://errors.pydantic.dev/2.13/v/extra_forbidden\"}]}");

    oe_arena_free(a);
}

static void a_report_that_fills_up_says_so_instead_of_dropping_quietly(void)
{
    /* Thirty-three simultaneous field errors is a possible message. Dropping
     * the thirty-third silently is a server lying about how wrong an input
     * was, so the flag lets the server log the truth while the peer gets the
     * thirty-two that fit. */
    oe_diag d;
    int     i;

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    for (i = 0; i < OE_DIAG_MAX_ITEMS; i++) {
        T_TRUE(oe__diag_add(&d) != NULL);
    }
    T_TRUE(!d.overflowed);
    T_TRUE(oe__diag_add(&d) == NULL);
    T_TRUE(d.overflowed);
    T_EQ_INT(d.count, OE_DIAG_MAX_ITEMS);

    /* And every setter tolerates the NULL, so a caller writes straight-line
     * code and takes no error branch on a diagnostic. */
    oe__diag_loc_key(NULL, OE_STR("x"));
    oe__diag_loc_idx(NULL, 1);
    oe__diag_init(NULL, OE_ERRS_PYDANTIC);
    T_TRUE(oe__diag_add(NULL) == NULL);
}

static void a_path_deeper_than_the_protocol_produces_is_dropped(void)
{
    /* Three slots, and the render-time "body" prefix is not one of them. The
     * deepest loc this protocol emits is two elements, so the fourth push is
     * dropped rather than reported: a report must not be able to fail on its
     * own arithmetic. */
    oe_arena *a = arena_new();
    oe_diag   d;
    int       i;

    oe__diag_init(&d, OE_ERRS_HTTP_ENVELOPE);
    (void) item(&d, "missing", "Field required");
    for (i = 0; i < OE_DIAG_MAX_LOC + 4; i++) {
        oe__diag_loc_idx(&d.items[0], (int64_t) i);
    }
    T_EQ_INT(d.items[0].loc_len, OE_DIAG_MAX_LOC);

    T_SLICE_IS(http_detail(a, &d),
               "{\"detail\":[{\"type\":\"missing\",\"loc\":[\"body\",0,1,2],"
               "\"msg\":\"Field required\",\"input\":null}]}");

    oe_arena_free(a);
}

static void an_exhausted_arena_produces_no_frame_at_all(void)
{
    /* The rule the whole memory model rests on, restated for the one path that
     * has to work when memory is what failed: the REPORT needs no memory at
     * all — the oe_diag below is on this stack and no arena was consulted to
     * fill it — but the bytes do, and when the buffer cannot take them the
     * answer is a refusal, never a short frame. */
    oe_arena      *msg = oe_arena_new(0, KIB(4));
    oe_wserr_frame f;
    oe_diag        d;
    oe_buf        *b;
    oe_jw          w;

    T_TRUE(msg != NULL);
    b = oe_buf_new(msg);
    T_TRUE(b != NULL);

    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    (void) item(&d, "missing", "Field required");

    memset(&f, 0, sizeof f);
    f.code   = oe__wserr_of(OE_ENOMEM);
    f.detail = OE_STR("out of memory");

    T_TRUE(oe_arena_alloc(msg, KIB(64)) == NULL); /* over budget: latched */
    T_TRUE(!oe_arena_ok(msg));

    oe__encode_begin_ws(&w, b);
    oe__error_write_frame(&w, &f);
    T_EQ_INT(oe_jw_finish(&w), OE_ENOMEM);
    T_EQ_INT((int) oe_buf_len(b), 0);

    oe_arena_free(msg);
}

static void a_frame_with_no_code_is_not_a_frame(void)
{
    /* OE_WSERR_NONE means there is nothing to send, and asking for it anyway
     * is a caller bug rather than an empty frame: nothing is written, and the
     * one error check every writer already owes reports it. */
    oe_arena      *a = arena_new();
    oe_wserr_frame f;
    oe_buf        *b = oe_buf_new(a);
    oe_jw          w;

    memset(&f, 0, sizeof f);
    f.code = OE_WSERR_NONE;

    oe__encode_begin_ws(&w, b);
    oe__error_write_frame(&w, &f);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);
    T_EQ_INT((int) oe_buf_len(b), 0);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_origin_flag_decides_two_things_at_one_site);
    T_RUN(an_envelope_level_error_still_carries_a_url);

    T_RUN(the_seven_codes_are_spelled_the_way_a_client_matches_them);
    T_RUN(three_of_the_seven_close_the_socket);
    T_RUN(our_fourteen_failures_collapse_onto_four_codes_and_silence);
    T_RUN(the_http_table_answers_every_failure);
    T_RUN(an_unhandled_failure_is_not_json);

    T_RUN(an_unparseable_frame_carries_the_decoder_s_own_complaint);
    T_RUN(an_unknown_type_is_echoed_back_verbatim);
    T_RUN(an_echoed_type_is_capped_before_it_is_reflected);
    T_RUN(a_value_at_the_parsers_limit_can_still_be_echoed_back);
    T_RUN(a_composed_row_has_no_body_and_the_fallback_does);
    T_RUN(the_captured_validation_frames_replay_byte_for_byte);
    T_RUN(a_fatal_frame_says_only_what_it_is);
    T_RUN(an_environment_s_own_words_reach_the_peer_unchanged);
    T_RUN(a_capacity_refusal_states_the_numbers_twice);
    T_RUN(a_factory_failure_names_the_factory_twice);

    T_RUN(the_captured_request_body_errors_replay_byte_for_byte);
    T_RUN(a_loc_can_hold_an_index_as_well_as_a_key);
    T_RUN(an_action_error_on_http_keeps_its_url);

    T_RUN(more_than_one_thing_can_be_wrong_at_once);
    T_RUN(a_report_that_fills_up_says_so_instead_of_dropping_quietly);
    T_RUN(a_path_deeper_than_the_protocol_produces_is_dropped);
    T_RUN(an_exhausted_arena_produces_no_frame_at_all);
    T_RUN(a_frame_with_no_code_is_not_a_frame);

    return T_SUMMARY("t_errors");
}
