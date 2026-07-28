/* =============================================================================
 * errors.c — READ:7b — the two mapping tables, and the seven words a peer is allowed to
 * hear.
 *
 * WHAT THIS IS      Every byte this program emits when something has gone
 *                   wrong. Two literal tables collapse our fourteen internal
 *                   failures onto the two vocabularies a peer understands, one
 *                   renderer turns a stack-allocated report into pydantic's
 *                   error items, and seven message formats sit in a column
 *                   where they can be read against the captured bytes.
 * WHAT THIS IS NOT  A place where anything is DECIDED to be wrong. Nothing
 *                   here validates, parses or dispatches; every value arriving
 *                   at these functions was already a failure somewhere else.
 *                   Nothing here allocates either — the report is the caller's
 *                   stack — because OE_ENOMEM is one of the things it reports.
 * READ THIS AFTER   src/proto/errors.h for the shapes, and types.h sections 5
 *                   and 6 for why the `url` rule is not what it looks like.
 * KEY FACT          The `url` key and the `"body"` prefix are TWO CONSEQUENCES
 *                   OF ONE FLAG, decided in write_item() and nowhere else. The
 *                   obvious rule — "envelope errors have no url" — is false,
 *                   was believed by four separate analyses, and produces the
 *                   wrong bytes for corpus case 57. Part 4 is the argument.
 * EVIDENCE          corpus cases 15, 17, 20-24 and 30 (HTTP 422 bodies) and
 *                   54-64 (WebSocket error frames);
 *                   docs/evidence/REFERENCE-NOTES.md sections 3.6 and 4;
 *                   the corrections appendix of docs/evidence/OBSERVED-WIRE.md.
 *
 * Five parts: the seven codes, the HTTP table, the report, THE ITEM RENDERER,
 * and the message formats.
 * ========================================================================== */

#include "proto/errors.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/types.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/utf8.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The keys this file can put on a wire, named once. `grep -n OE_EK_ src/proto/`
 * is the complete list of what an error object may contain. */
/* clang-format off */
#define OE_EK_MESSAGE         "message"
#define OE_EK_CODE            "code"
#define OE_EK_ERRORS          "errors"
#define OE_EK_ACTIVE_SESSIONS "active_sessions"
#define OE_EK_MAX_SESSIONS    "max_sessions"
#define OE_EK_FACTORY_NAME    "factory_name"
#define OE_EK_DETAIL          "detail"
#define OE_EK_TYPE            "type"
#define OE_EK_LOC             "loc"
#define OE_EK_MSG             "msg"
#define OE_EK_INPUT           "input"
#define OE_EK_CTX             "ctx"
#define OE_EK_URL             "url"
#define OE_EK_BODY            "body"
/* clang-format on */

/* =============================================================================
 * PART 1 — THE SEVEN CODES
 *
 * One row each, plus a row for "no code at all". Four columns are what the
 * protocol says about a code (its bytes, whether the socket survives it, the
 * message format around its one substitution, and the extra keys it carries in
 * `data`); one column is ours (whether that substitution came from the peer).
 *
 * CONF-16: the seven WSErrorCode strings, with VALIDATION_ERROR carrying
 * `errors`, CAPACITY_REACHED carrying `active_sessions`/`max_sessions`, and
 * FACTORY_ERROR carrying `factory_name`.
 * ========================================================================== */

/* What goes between a message's prefix and its suffix. Three answers, and the
 * enum exists so that the table says which one rather than the writer guessing
 * from which fields happen to be set. */
typedef enum {
    SUBST_NONE = 0, /* the message is a constant                        */
    SUBST_DETAIL,   /* ... plus the frame's one `detail` slice          */
    SUBST_SESSIONS  /* ... plus "<active>/<max>", CAPACITY_REACHED only */
} subst_kind;

typedef struct {
    const char *name;     /* the bytes of `code`; "" for OE_WSERR_NONE     */
    bool        terminal; /* the reference sends this frame, then closes   */
    oe_str      prefix;   /* message = prefix + <substitution> + suffix    */
    oe_str      suffix;
    subst_kind  subst;
    bool        reflected; /* the substitution is the PEER's bytes         */
    oe_str      fallback;  /* used when a pure-substitution message is empty */
    oe_str      extra[2];  /* the extra keys in `data`; empty when unused  */
} wserr_row;

/* Index names for the table below, so a lookup reads as a name and not as a
 * number. They match the oe_wserr enum's order, but nothing depends on that:
 * the switch in row_for() is what connects the two, and -Wswitch-enum is what
 * keeps it complete. */
enum {
    W_NONE = 0,
    W_INVALID_JSON,
    W_UNKNOWN_TYPE,
    W_VALIDATION_ERROR,
    W_EXECUTION_ERROR,
    W_CAPACITY_REACHED,
    W_FACTORY_ERROR,
    W_SESSION_ERROR
};

/* clang-format off */

/* THE TABLE. Read a row as a sentence: this code is spelled like this, the
 * socket does or does not survive it, its message is this text with this
 * substitution in the middle, those bytes did or did not come from the peer,
 * and `data` carries these extra keys.
 *
 * The message strings are pinned verbatim against captured traffic:
 *   corpus 54  "Invalid JSON: Expecting property name enclosed in double
 *               quotes: line 1 column 2 (char 1)"
 *   corpus 55  "Unknown message type: bogus"
 *   corpus 56  "Unknown message type: "          <- the empty substitution
 *   corpus 57  "Invalid message"
 *   PROTOCOL.md, [probed]:
 *              "Server at capacity: 2/2 sessions active. Cannot accept new
 *               connections."
 *              "Environment factory 'BadFactory' failed to create instance."
 *
 * The array is sized by OE_WSERR_COUNT, which is declared in types.h beside the
 * enum: an eighth code cannot be added without this initialiser failing to
 * compile, which is the only kind of "keep these in sync" instruction worth
 * writing down. */
static const wserr_row WSERR[OE_WSERR_COUNT] = {
    /* name                terminal  prefix / suffix
     *   substitution        reflected  fallback         extra keys        */

    /* Not a code. It exists so that "nothing went wrong" and "this failure
     * has no frame" are the same value, and so that every lookup below can
     * be total. */
    { "",                   false,    OE_STR_INIT(""),
                                      OE_STR_INIT(""),
      SUBST_NONE,           false,    OE_STR_INIT(""),
      { OE_STR_INIT(""), OE_STR_INIT("") } },

    /* The bytes were not JSON. The substitution is our parser's CPython-
     * compatible diagnostic, position suffix and all (WART-14, in
     * json_parse.c) — ours to produce, never the peer's own bytes. */
    { "INVALID_JSON",       false,    OE_STR_INIT("Invalid JSON: "),
                                      OE_STR_INIT(""),
      SUBST_DETAIL,         false,    OE_STR_INIT(""),
      { OE_STR_INIT(""), OE_STR_INIT("") } },

    /* The one row whose substitution is the PEER'S. `{"type":"bogus"}` comes
     * back as "Unknown message type: bogus", and `{}` — no type at all — as
     * "Unknown message type: " with nothing after the space (corpus 56).
     * See SAFETY at reflect() for what the `reflected` column buys. */
    { "UNKNOWN_TYPE",       false,    OE_STR_INIT("Unknown message type: "),
                                      OE_STR_INIT(""),
      SUBST_DETAIL,         true,     OE_STR_INIT(""),
      { OE_STR_INIT(""), OE_STR_INIT("") } },

    /* A constant message. Everything a client could act on is in `errors`,
     * which is why the prose never varies and why no implementation should
     * ever parse it. */
    { "VALIDATION_ERROR",   false,    OE_STR_INIT("Invalid message"),
                                      OE_STR_INIT(""),
      SUBST_NONE,           false,    OE_STR_INIT(""),
      { OE_STR_INIT(OE_EK_ERRORS), OE_STR_INIT("") } },

    /* No prefix and no suffix: the message IS the substitution, which for this
     * code is oe_env.last_error — the environment author's own words, on the
     * wire verbatim. The reference puts str(exception) here.
     * POLICY: the fallback is ours, for a callback that returned non-OK
     * without setting last_error. A client branches on the code (PROTOCOL.md
     * MUST 8.B.11), so the prose is not load-bearing. */
    { "EXECUTION_ERROR",    false,    OE_STR_INIT(""),
                                      OE_STR_INIT(""),
      SUBST_DETAIL,         false,    OE_STR_INIT("Environment error"),
      { OE_STR_INIT(""), OE_STR_INIT("") } },

    /* WART-10: the upgrade is ACCEPTED and only then refused.
     * claim:       a server at capacity refuses the connection.
     * reference:   http_server.py:1494 accepts the WebSocket, :1501 creates
     *              the session; the capacity test is after the accept.
     * observed:    HTTP 101, then one frame
     *              {"type":"error","data":{"message":"Server at capacity: 2/2
     *              sessions active. Cannot accept new connections.",
     *              "code":"CAPACITY_REACHED","active_sessions":2,
     *              "max_sessions":2}}, then close.
     * honoured-by: this row plus oe_session_open(), which returns a greeting
     *              frame — the one frame in the protocol with no client frame
     *              in front of it.
     * The two numbers appear twice, in the message and as their own keys, so
     * they are two ints in the frame struct rather than a caller-formatted
     * string: one fact cannot then be spelled two ways. */
    { "CAPACITY_REACHED",   true,     OE_STR_INIT("Server at capacity: "),
                                      OE_STR_INIT(" sessions active. Cannot accept new connections."),
      SUBST_SESSIONS,       false,    OE_STR_INIT(""),
      { OE_STR_INIT(OE_EK_ACTIVE_SESSIONS), OE_STR_INIT(OE_EK_MAX_SESSIONS) } },

    /* The environment factory returned nothing. `detail` is the factory's
     * name, and it appears twice for the same reason the two numbers above do:
     * the message and the extra key are one fact. */
    { "FACTORY_ERROR",      true,     OE_STR_INIT("Environment factory '"),
                                      OE_STR_INIT("' failed to create instance."),
      SUBST_DETAIL,         false,    OE_STR_INIT(""),
      { OE_STR_INIT(OE_EK_FACTORY_NAME), OE_STR_INIT("") } },

    /* GAP-10: the message of a session-fatal error.
     * unspecified: the reference's text here is a Python AttributeError string
     *              — corpus case 64 pins "'int' object has no attribute
     *              'get'" for a payload of `5` — which is an implementation
     *              detail of CPython's dict, not a protocol message.
     * we chose:    the caller supplies it, so a byte-exact replay can pass the
     *              reference's string and a running server can say something
     *              true instead.
     * a different implementer might: emit a fixed string, and no client would
     *              notice — they branch on `code` (MUST 8.B.11). */
    { "SESSION_ERROR",      true,     OE_STR_INIT(""),
                                      OE_STR_INIT(""),
      SUBST_DETAIL,         false,    OE_STR_INIT("Session error"),
      { OE_STR_INIT(""), OE_STR_INIT("") } }
};
/* clang-format on */

/* The table's row for a code. A switch and not an array index, so that
 * -Wswitch-enum names any code added to the enum and forgotten here, and so
 * that a value from outside the enum still gets a valid row instead of reading
 * past the end of the array. */
static const wserr_row *row_for(oe_wserr code)
{
    switch (code) {
    case OE_WSERR_NONE:             return &WSERR[W_NONE];
    case OE_WSERR_INVALID_JSON:     return &WSERR[W_INVALID_JSON];
    case OE_WSERR_UNKNOWN_TYPE:     return &WSERR[W_UNKNOWN_TYPE];
    case OE_WSERR_VALIDATION_ERROR: return &WSERR[W_VALIDATION_ERROR];
    case OE_WSERR_EXECUTION_ERROR:  return &WSERR[W_EXECUTION_ERROR];
    case OE_WSERR_CAPACITY_REACHED: return &WSERR[W_CAPACITY_REACHED];
    case OE_WSERR_FACTORY_ERROR:    return &WSERR[W_FACTORY_ERROR];
    case OE_WSERR_SESSION_ERROR:    return &WSERR[W_SESSION_ERROR];
    }
    return &WSERR[W_NONE]; /* not reachable through the enum */
}

const char *oe_wserr_name(oe_wserr code)
{
    return row_for(code)->name;
}

bool oe_wserr_terminal(oe_wserr code)
{
    return row_for(code)->terminal;
}

/* Our failure, in the peer's vocabulary. Fourteen values in, five out.
 *
 * The interesting arms are the ones that produce OE_WSERR_NONE, because they
 * are the failures a WebSocket peer is told about by RFC 6455 rather than by
 * OpenEnv: a framing violation is close 1002, invalid UTF-8 in a text frame is
 * close 1007, an oversized frame is close 1009, and a dead socket is nothing at
 * all. Those close codes belong to src/wire/ws.c, one layer down, which is why
 * this layer has no word for them. */
oe_wserr oe__wserr_of(oe_err e)
{
    switch (e) {
    case OE_OK:
        return OE_WSERR_NONE;

    /* The transport, not the message. Nothing can be delivered. */
    case OE_EOF:
    case OE_EAGAIN:
    case OE_ETIMEDOUT:
    case OE_EIO:
        return OE_WSERR_NONE;

    /* RFC 6455 answers these with a close code before we are consulted. */
    case OE_EPROTO:
    case OE_EUTF8:
        return OE_WSERR_NONE;

    /* Three ways for a document to be unacceptable, one thing the peer is
     * owed: that it was not JSON we could take. The depth cap and the string
     * cap are ours (limits.h) and the reference has neither, so a peer that
     * could tell them apart from a syntax error would be reading our
     * configuration off the wire. */
    case OE_EJSON:
    case OE_EDEPTH:
    case OE_ETOOBIG:
        return OE_WSERR_INVALID_JSON;

    case OE_EVALID:
        return OE_WSERR_VALIDATION_ERROR;

    /* The environment's own failure, and the reason every callback in
     * <openenv/openenv.h> returns oe_err: a void step() would make this whole
     * branch of the protocol unreachable. */
    case OE_EENV:
        return OE_WSERR_EXECUTION_ERROR;

    /* POLICY: terminal, and neither of these has a reference behaviour to
     * copy. An exhausted arena means we do not know that the session's state
     * is intact, and OE_EUSAGE is a bug in this program; continuing to serve
     * an episode from either is a worse answer than ending it. A different
     * implementer might make the first recoverable — the message arena is
     * per-message and a smaller next message would succeed — at the cost of a
     * client that retries into a server that has nothing left. */
    case OE_ENOMEM:
    case OE_EUSAGE:
        return OE_WSERR_SESSION_ERROR;
    }
    return OE_WSERR_SESSION_ERROR; /* not reachable through the enum */
}

/* =============================================================================
 * PART 2 — THE HTTP TABLE
 *
 * Seven answers for fourteen failures, and the collapse is again the point: a
 * peer learns that its request was unacceptable, never which of our internal
 * conditions decided so.
 * ========================================================================== */

enum {
    H_SILENT = 0,
    H_OK,
    H_UNPROCESSABLE,
    H_BAD_REQUEST,
    H_BAD_BODY,
    H_TOO_LARGE,
    H_INTERNAL,
    H_ROWS
};

/* clang-format off */
static const oe_http_error HTTP_ERRORS[H_ROWS] = {
    /* status  content-type                    body                composed */

    /* There is no answer. The peer closed, or has not finished asking, or the
     * socket is gone — writing a status line into a dead connection is not a
     * different outcome, it is a different function. */
    {   0,     OE_STR_INIT(""),                OE_STR_INIT(""),    false },

    /* Not a failure. The handler's own payload is the body. */
    { 200,     OE_STR_INIT(OE_HTTP_CT_JSON),   OE_STR_INIT(""),    true  },

    /* The validator's answer, and the only status in this table that carries
     * structured detail: {"detail":[{type,loc,msg,input,...}]}. Written by
     * oe__diag_write_detail, because the items are the report's, not the
     * table's. Corpus cases 15, 17, 20-24, 30. */
    { 422,     OE_STR_INIT(OE_HTTP_CT_JSON),   OE_STR_INIT(""),    true  },

    /* Starlette's shape, applied to a status the corpus does not contain:
     * corpus 8 pins {"detail":"Not Found"} and corpus 7 pins
     * {"detail":"Method Not Allowed"} — the reason phrase, quoted, under one
     * key. POLICY: extending that rule to 400 and 413 is our inference from
     * two samples. A different implementer might send an empty body; nothing
     * upstream reads either one. */
    { 400,     OE_STR_INIT(OE_HTTP_CT_JSON),
      OE_STR_INIT("{\"detail\":\"Bad Request\"}"),                  false },

    /* A body that is not UTF-8 never reaches JSON at all.
     * POLICY: the reference's request-body path answers this one from its own
     * except-clause rather than from the validator, so it is a 400 with prose
     * and not a 422 with an item. No corpus case pins it; a different
     * implementer might answer 422 `json_invalid` and no client would care.
     * Note the asymmetry with the WebSocket, where the same bytes are an RFC
     * 6455 violation and cost the connection (close 1007). */
    { 400,     OE_STR_INIT(OE_HTTP_CT_JSON),
      OE_STR_INIT("{\"detail\":\"There was an error parsing the body\"}"), false },

    /* A cap in limits.h, hit above the HTTP parser — a JSON string longer than
     * OE_JSON_MAX_STRING. The parser answers its own 413/414/431 for the caps
     * it owns, because only it knows which one was hit. */
    { 413,     OE_STR_INIT(OE_HTTP_CT_JSON),
      OE_STR_INIT("{\"detail\":\"Content Too Large\"}"),            false },

    /* WART-19: an unhandled failure is not JSON.
     * claim:       every response from a JSON API is JSON.
     * reference:   Starlette's ServerErrorMiddleware answers with a
     *              PlainTextResponse, which never passes through the JSON
     *              encoder the rest of the application uses.
     * observed:    500 Internal Server Error,
     *              `content-type: text/plain; charset=utf-8`, body
     *              `Internal Server Error`.
     * honoured-by: this row, and PROTOCOL.md MUST 8.B.19 telling a client not
     *              to assume a non-2xx body parses. */
    { 500,     OE_STR_INIT("text/plain; charset=utf-8"),
      OE_STR_INIT("Internal Server Error"),                         false }
};
/* clang-format on */

const oe_http_error *oe__http_error(oe_err e)
{
    switch (e) {
    case OE_OK:
        return &HTTP_ERRORS[H_OK];

    case OE_EOF:
    case OE_EAGAIN:
    case OE_ETIMEDOUT:
    case OE_EIO:
        return &HTTP_ERRORS[H_SILENT];

    case OE_EPROTO:
        return &HTTP_ERRORS[H_BAD_REQUEST];

    /* All three become one 422 carrying one `json_invalid` or one field item.
     * OE_EDEPTH is here rather than with the caps because what the peer is
     * owed is "this document was not acceptable", and the reference expresses
     * exactly that with a `json_invalid` whose ctx.error is the decoder's
     * complaint. */
    case OE_EJSON:
    case OE_EVALID:
    case OE_EDEPTH:
        return &HTTP_ERRORS[H_UNPROCESSABLE];

    case OE_ETOOBIG:
        return &HTTP_ERRORS[H_TOO_LARGE];

    case OE_EUTF8:
        return &HTTP_ERRORS[H_BAD_BODY];

    /* An environment that failed, an arena that is spent, and a bug of ours
     * are one answer on this transport: the peer is owed the fact that the
     * request did not happen and nothing else. */
    case OE_EENV:
    case OE_ENOMEM:
    case OE_EUSAGE:
        return &HTTP_ERRORS[H_INTERNAL];
    }
    return &HTTP_ERRORS[H_INTERNAL]; /* not reachable through the enum */
}

/* =============================================================================
 * PART 3 — THE REPORT
 *
 * Three functions, no allocation, and every one of them safe on a NULL. A
 * diagnostic that can fail is a diagnostic that will fail while reporting the
 * failure that mattered.
 * ========================================================================== */

void oe__diag_init(oe_diag *d, oe_errs_origin origin)
{
    if (d == NULL) {
        return;
    }
    memset(d, 0, sizeof *d);
    d->origin = origin;
}

oe_diag_item *oe__diag_add(oe_diag *d)
{
    oe_diag_item *item;

    if (d == NULL) {
        return NULL;
    }
    if (d->count >= (unsigned char) OE_DIAG_MAX_ITEMS) {
        /* Not silence: the server logs the flag, and a peer that was told
         * about thirty-two of thirty-three problems has still been told the
         * truth about the thirty-two. */
        d->overflowed = true;
        return NULL;
    }
    item = &d->items[d->count];
    memset(item, 0, sizeof *item);
    d->count = (unsigned char) (d->count + 1);
    return item;
}

/* The two path pushes. A fourth element is dropped rather than reported: the
 * deepest `loc` this protocol produces is two, the render-time `"body"` prefix
 * is not stored, and a report must not be able to fail on its own arithmetic. */
static oe_loc *loc_push(oe_diag_item *item)
{
    oe_loc *slot;

    if (item == NULL || item->loc_len >= (unsigned char) OE_DIAG_MAX_LOC) {
        return NULL;
    }
    slot = &item->loc[item->loc_len];
    item->loc_len = (unsigned char) (item->loc_len + 1);
    return slot;
}

void oe__diag_loc_key(oe_diag_item *item, oe_str key)
{
    oe_loc *slot = loc_push(item);

    if (slot == NULL) {
        return;
    }
    slot->kind = OE_LOC_KEY;
    slot->key  = key;
}

void oe__diag_loc_idx(oe_diag_item *item, int64_t idx)
{
    oe_loc *slot = loc_push(item);

    if (slot == NULL) {
        return;
    }
    slot->kind = OE_LOC_IDX;
    slot->idx  = idx;
}

/* =============================================================================
 * PART 4 — THE ITEM RENDERER, AND THE `url` RULE
 *
 * One error item is six keys at most, in this order:
 *
 *     {"type":...,"loc":[...],"msg":...,"input":...[,"ctx":{...}][,"url":...]}
 *
 * GAP-09: the relative order of `ctx` and `url`.
 * unspecified: no captured item carries both — corpus 17 and 24 have `ctx` and
 *              no `url`, corpus 20 and 22 have `url` and no `ctx` — so the
 *              corpus cannot decide which comes first.
 * we chose:    `ctx` then `url`, which is the order pydantic's own error
 *              dictionaries are built in.
 * a different implementer might: emit `url` first, and every captured case
 *              would still match byte for byte, which is exactly why this is
 *              recorded rather than asserted.
 * ========================================================================== */

static void write_input(oe_jw *w, const oe_diag_input *in)
{
    switch (in->kind) {
    case OE_INPUT_JSON:
        /* NULL is a legitimate absence here and must not reach oe_jw_json,
         * which treats a NULL tree as a caller bug and latches OE_EUSAGE. */
        if (in->json == NULL) {
            oe_jw_null(w);
        } else {
            oe_jw_json(w, in->json);
        }
        break;
    case OE_INPUT_STR:
        oe_jw_str(w, in->str);
        break;
    case OE_INPUT_EMPTY_OBJ:
        oe_jw_obj_open(w);
        oe_jw_obj_close(w);
        break;
    }
}

static void write_ctx(oe_jw *w, const oe_diag_ctx *ctx)
{
    oe_jw_obj_open(w);
    oe_jw_key(w, ctx->key);
    switch (ctx->kind) {
    case OE_CTX_NONE:
        oe_jw_null(w); /* not reachable: the caller tests the kind first */
        break;
    case OE_CTX_INT:
        oe_jw_int(w, ctx->i);
        break;
    case OE_CTX_REAL:
        /* `{"gt":0.0}` and not `{"gt":0}`. The constraint on a float field is
         * a float, and the writer's forced `.0` is what makes corpus case 24
         * match. */
        oe_jw_real(w, ctx->d);
        break;
    case OE_CTX_STR:
        oe_jw_str(w, ctx->s);
        break;
    }
    oe_jw_obj_close(w);
}

/* The documentation URL: a fixed base plus the slug, composed into the
 * caller's stack because there is nowhere else to put it and nothing here may
 * allocate. Returns false when it would not fit, in which case the key is
 * omitted — unreachable with the eighteen slugs validate.c owns, and present
 * because `type` is an oe_str and a future caller could pass anything. */
static bool url_for(char *dst, size_t cap, oe_str slug, oe_str *out)
{
    size_t base = sizeof(OE_PYDANTIC_URL_BASE) - 1;

    if (cap < base || slug.n > cap - base) { /* by subtraction: cannot overflow */
        return false;
    }
    memcpy(dst, OE_PYDANTIC_URL_BASE, base);
    if (slug.n > 0) {
        memcpy(dst + base, slug.p, slug.n);
    }
    *out = oe_str_of(dst, base + slug.n);
    return true;
}

/* WART-22: whether an error item carries `url` is decided by the CODE PATH
 * that produced it, not by what the item says.
 * claim:       an error's shape is a function of the error, so two items with
 *              the same slug and the same depth of `loc` have the same keys.
 * reference:   fastapi/_compat/v2.py:187 calls
 *              `exc.errors(include_url=False)` and prefixes `loc` with
 *              "body". That one call site is the only place in the stack that
 *              strips the key, and it is the same place the prefix is added.
 *              Every other path — including the WebSocket handler's own
 *              model_validate — uses plain `.errors()` and keeps it.
 * observed:    http  loc:["amount"]         int_parsing      HAS url
 *              http  loc:["body","action"]  missing          NO url
 *              http  loc:["bogus"]          extra_forbidden  HAS url
 *              ws    loc:["amount"]         int_parsing      HAS url
 *              ws    loc:["data"]           missing          HAS url   <-- 57
 * honoured-by: the two `if`s below, both reading `from_request_body`, which
 *              came from the caller as oe_diag.origin and was not inferred
 *              from anything.
 *
 * THE LAST ROW IS THE WHOLE POINT. `loc:["data"]` is an envelope-level error
 * and it CARRIES a url, so the plausible rule — "field errors have a url,
 * envelope errors do not" — is false, and a validator that infers the answer
 * from the shape of `loc` emits the wrong bytes for corpus case 57 while
 * passing every other case. It was believed by four separate analyses of this
 * protocol, including one that had probed the running server.
 *
 * CONF-11: action-validation failures carry an action-relative `loc`;
 * envelope-validation failures carry one prefixed with "body". */
static void write_item(oe_jw *w, const oe_diag_item *item, oe_errs_origin origin)
{
    /* Read once, used twice. One flag, two consequences, one function: that is
     * the entire implementation of the rule above. */
    bool   from_request_body = (origin == OE_ERRS_HTTP_ENVELOPE);
    char   url[OE_DIAG_MSG_MAX];
    oe_str url_slice;
    size_t depth = item->loc_len;
    size_t i;

    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_EK_TYPE));
    oe_jw_str(w, item->type);

    /* Consequence 1 of 2: the prefix. It is written, never stored, so the
     * validator that filled this item never had to know which transport it was
     * validating for. */
    oe_jw_key(w, OE_STR(OE_EK_LOC));
    oe_jw_arr_open(w);
    if (from_request_body) {
        oe_jw_str(w, OE_STR(OE_EK_BODY));
    }
    for (i = 0; i < depth; i++) {
        switch (item->loc[i].kind) {
        case OE_LOC_KEY:
            /* SAFETY: an `extra_forbidden` loc is the attacker's own key. It
             * reaches the wire only here, as a JSON string node handed to the
             * writer, which escapes it and refuses it if it is not UTF-8. */
            oe_jw_str(w, item->loc[i].key);
            break;
        case OE_LOC_IDX:
            /* `["body",1]` — corpus case 23. A number, not a quoted digit. */
            oe_jw_int(w, item->loc[i].idx);
            break;
        }
    }
    oe_jw_arr_close(w);

    oe_jw_key(w, OE_STR(OE_EK_MSG));
    oe_jw_str(w, item->msg);

    oe_jw_key(w, OE_STR(OE_EK_INPUT));
    write_input(w, &item->input);

    if (item->ctx.kind != OE_CTX_NONE) {
        oe_jw_key(w, OE_STR(OE_EK_CTX));
        write_ctx(w, &item->ctx);
    }

    /* Consequence 2 of 2: the key itself. */
    if (!from_request_body && url_for(url, sizeof url, item->type, &url_slice)) {
        oe_jw_key(w, OE_STR(OE_EK_URL));
        oe_jw_str(w, url_slice);
    }

    oe_jw_obj_close(w);
}

void oe__diag_write_items(oe_jw *w, const oe_diag *d)
{
    size_t n = (d != NULL) ? (size_t) d->count : (size_t) 0;
    size_t i;

    oe_jw_arr_open(w);
    if (d != NULL) {
        for (i = 0; i < n; i++) {
            write_item(w, &d->items[i], d->origin);
        }
    }
    oe_jw_arr_close(w);
}

/* The HTTP body, which is the same items under a different key. Two transports,
 * one renderer — and the only reason they produce different bytes at all is
 * the origin flag threaded through the report. */
void oe__diag_write_detail(oe_jw *w, const oe_diag *d)
{
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_EK_DETAIL));
    oe__diag_write_items(w, d);
    oe_jw_obj_close(w);
}

/* =============================================================================
 * PART 5 — THE MESSAGE FORMATS AND THE FRAME
 *
 * A message is prefix + substitution + suffix, composed into a fixed buffer on
 * this function's own stack. Two rules make that safe:
 *
 *   - a piece that does not fit is dropped WHOLE, never truncated. A cut
 *     through a multi-byte character produces invalid UTF-8, the writer refuses
 *     to emit it (RFC 6455 §8.1 obliges the peer to drop the connection over
 *     one), and the whole frame is lost. Losing a word beats losing a session.
 *   - the two formats that are nothing but their substitution do not compose at
 *     all: they hand the caller's slice straight to the writer, so an
 *     environment's error message is never bounded by a buffer of ours.
 * ========================================================================== */

typedef struct {
    char   b[OE_DIAG_MSG_MAX];
    size_t n;
} msg_buf;

static void mb_put(msg_buf *m, oe_str s)
{
    /* By subtraction, so the comparison cannot overflow, and whole-or-nothing,
     * so the result is always valid UTF-8 if the pieces were. */
    if (s.n == 0 || s.n > sizeof m->b - m->n) {
        return;
    }
    memcpy(m->b + m->n, s.p, s.n);
    m->n += s.n;
}

static void mb_put_int(msg_buf *m, int v)
{
    char     digits[12];
    char     ordered[12];
    size_t   n = 0;
    size_t   i;
    unsigned u;

    if (v < 0) {
        mb_put(m, OE_STR("-"));
        u = (unsigned) (-(v + 1)) + 1u; /* INT_MIN has no positive twin */
    } else {
        u = (unsigned) v;
    }
    do {
        digits[n] = (char) ('0' + (int) (u % 10u));
        n++;
        u /= 10u;
    } while (u != 0u && n < sizeof digits);

    for (i = 0; i < n; i++) {
        ordered[i] = digits[n - 1 - i];
    }
    mb_put(m, oe_str_of(ordered, n));
}

/* SAFETY: the cap and the marker, argued in errors.h section 4a and applied at
 * all FOUR of the program's reflection sites from here — errors.c:799 (the
 * UNKNOWN_TYPE detail), src/server/http_const.c (the Task API's environment
 * name), src/proto/jsonrpc.c's `put_reflected` (which serves three sentences:
 * an unknown session id, an unknown method, and the agent door's `Tool not
 * found: <name>`), and src/proto/tool.c (the trainer door's `Unknown tool:
 * '<name>'`). The last is the newest and the one an attacker reaches most
 * cheaply, since a tool name is a string a peer picks outright. */
oe_str oe__reflect(oe_str s, bool *cut)
{
    *cut = (s.n > OE_REFLECT_MAX);
    if (*cut) {
        s.n = oe_utf8_truncate(s.p, OE_REFLECT_MAX);
    }
    return s;
}

static void write_message(oe_jw *w, const wserr_row *row, const oe_wserr_frame *f)
{
    msg_buf m;

    /* The pass-through: EXECUTION_ERROR and SESSION_ERROR are their
     * substitution and nothing else, so there is nothing to compose and no
     * length of somebody else's prose that this function needs an opinion
     * about. */
    if (row->subst == SUBST_DETAIL && row->prefix.n == 0 && row->suffix.n == 0) {
        oe_jw_str(w, f->detail.n > 0 ? f->detail : row->fallback);
        return;
    }

    m.n = 0;
    mb_put(&m, row->prefix);
    switch (row->subst) {
    case SUBST_NONE:
        break;
    case SUBST_DETAIL:
        if (row->reflected) {
            /* The one row whose substitution is the PEER'S, so the one row that
             * meets the cap and the marker. */
            bool   cut  = false;
            oe_str kept = oe__reflect(f->detail, &cut);

            mb_put(&m, kept);
            if (cut) {
                mb_put(&m, OE_STR(OE_REFLECT_MARK));
            }
        } else {
            mb_put(&m, f->detail);
        }
        break;
    case SUBST_SESSIONS:
        mb_put_int(&m, f->active_sessions);
        mb_put(&m, OE_STR("/"));
        mb_put_int(&m, f->max_sessions);
        break;
    }
    mb_put(&m, row->suffix);

    oe_jw_str(w, oe_str_of(m.b, m.n));
}

/* The extra keys, whose NAMES come from the table and whose VALUES cannot,
 * because they are an array, two integers and a string. Four codes carry
 * nothing at all, which is the majority and is why `data` usually has exactly
 * two keys. */
static void write_extras(oe_jw *w, const wserr_row *row, const oe_wserr_frame *f)
{
    switch (f->code) {
    case OE_WSERR_VALIDATION_ERROR:
        oe_jw_key(w, row->extra[0]);
        oe__diag_write_items(w, f->errors);
        break;

    case OE_WSERR_CAPACITY_REACHED:
        oe_jw_key(w, row->extra[0]);
        oe_jw_int(w, (int64_t) f->active_sessions);
        oe_jw_key(w, row->extra[1]);
        oe_jw_int(w, (int64_t) f->max_sessions);
        break;

    case OE_WSERR_FACTORY_ERROR:
        /* The same slice that went into the message. One fact, two places on
         * the wire, one field in the struct. */
        oe_jw_key(w, row->extra[0]);
        oe_jw_str(w, f->detail);
        break;

    case OE_WSERR_NONE:
    case OE_WSERR_INVALID_JSON:
    case OE_WSERR_UNKNOWN_TYPE:
    case OE_WSERR_EXECUTION_ERROR:
    case OE_WSERR_SESSION_ERROR:
        break; /* `data` is message and code, and that is the whole object */
    }
}

void oe__error_write_data(oe_jw *w, const oe_wserr_frame *f)
{
    const wserr_row *row;

    if (f == NULL || f->code == OE_WSERR_NONE) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }
    row = row_for(f->code);

    oe_jw_obj_open(w);

    /* `message` before `code`, in every captured frame. A client reads the
     * second one. */
    oe_jw_key(w, OE_STR(OE_EK_MESSAGE));
    write_message(w, row, f);

    oe_jw_key(w, OE_STR(OE_EK_CODE));
    oe_jw_str(w, oe_str_cstr(row->name));

    write_extras(w, row, f);

    oe_jw_obj_close(w);
}

void oe__error_write_frame(oe_jw *w, const oe_wserr_frame *f)
{
    if (f == NULL || f->code == OE_WSERR_NONE) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }
    oe__encode_frame_open(w, OE_RES_ERROR);
    oe__error_write_data(w, f);
    oe__encode_frame_close(w);
}
