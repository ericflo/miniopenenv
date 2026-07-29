/* http_handle.c — the HTTP router: which row, which method, which default.
 * See src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. `oe_http_handle` is four questions asked in
 * one order, and the order is the reference's:
 *
 *     1. are these bytes a complete, well-formed HTTP request?
 *     2. does any row of the route table claim this path?
 *     3. if none does, would a path with its trailing slashes removed?
 *     4. does the row that claimed it allow this method?
 *
 * The one thing `production` changes lands inside question 2: the three
 * `simulation_only` rows stop existing, so /reset, /step and /state fall to the
 * 404 of question 3 before the method of question 4 is ever read. Everything
 * else is identical in both modes.
 *
 * Every answer that is not "call a handler" is one of the four defaults a
 * Starlette router emits before any application code runs — a 307, a 405 with
 * an `allow` header, a 404, and the fact that HEAD and OPTIONS are not
 * different mechanisms but ordinary wrong methods. Those four are not chosen
 * behaviour and are documented nowhere upstream, but they are on the wire, so
 * they are part of what a compatible server produces.
 *
 * THIS FUNCTION IS PURE. It is the whole HTTP surface of an OpenEnv server as a
 * function from bytes to bytes: no socket, no clock, no environment block, no
 * file-scope state. The two headers it cannot produce are `date`, which needs a
 * clock, and `server: uvicorn`, which would be false.
 *
 * CONF-21: every JSON answer this file can produce carries
 * `content-type: application/json` and nothing else — no CORS header, no auth
 * header, no header of ours. That is structural rather than disciplined:
 * `oe_http_res` in src/wire/http.h has three header-shaped members (`allow`,
 * `content_type`, `location`) and no extension point, so there is no way to
 * attach a fourth header without editing the type. The one non-JSON answer is
 * WART-19's 500, which is `text/plain` on purpose.
 */

#include "openenv/embed.h"
#include "proto/errors.h"
#include "proto/routes.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <string.h>

/* The `Allow` bit for a method, so the route table's mask can be tested against
 * the request. OE_HTTP_M_OTHER — a syntactically valid token this program has
 * no name for, `PROPFIND` — contributes no bit and is therefore never allowed
 * anywhere, which is the same answer the reference gives it. */
static unsigned method_bit(oe_http_method m)
{
    switch (m) {
    case OE_HTTP_M_GET:     return OE_HTTP_ALLOW_GET;
    case OE_HTTP_M_HEAD:    return OE_HTTP_ALLOW_HEAD;
    case OE_HTTP_M_POST:    return OE_HTTP_ALLOW_POST;
    case OE_HTTP_M_PUT:     return OE_HTTP_ALLOW_PUT;
    case OE_HTTP_M_DELETE:  return OE_HTTP_ALLOW_DELETE;
    case OE_HTTP_M_PATCH:   return OE_HTTP_ALLOW_PATCH;
    case OE_HTTP_M_OPTIONS: return OE_HTTP_ALLOW_OPTIONS;
    case OE_HTTP_M_OTHER:   break;
    }
    return 0u;
}

/* Right-strip '/' from a path. Starlette's redirect_slashes tries the stripped
 * path against the routing table and redirects only if it MATCHES — which is
 * why `GET /health/` is a 307 and `GET /nope/` is a 404 — and it does not try
 * at all for "/" itself, which is why the bare root is a 404 rather than a
 * redirect to the empty path. */
static oe_str rstrip_slashes(oe_str path)
{
    while (path.n > 0 && path.p[path.n - 1] == '/') {
        path.n--;
    }
    return path;
}

/* The body of a status this program composes rather than looks up: the reason
 * phrase, quoted, under `detail`. Corpus cases 7 and 8 pin that shape for 405
 * and 404 and this applies it to the parser's 400/413/414/431/501/505 — a
 * POLICY inference from two samples, and nothing upstream reads either one. */
static oe_err write_status_body(int status, oe_arena *a, oe_buf *out,
                                oe_http_method method)
{
    oe_buf     *body = oe_buf_new(a);
    oe_http_res res;
    oe_jw       w;
    oe_err      e;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe__srv_detail_body(&w, oe_str_cstr(oe_http_reason(status)));
    e = oe_jw_finish(&w);
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(&res, status, oe_buf_str(body));
    oe_http_res_write(out, &res, method);
    return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
}

/* A handler said it could not compose an answer. The table in
 * src/proto/errors.c decides what a peer is told; for an exhausted arena or a
 * failed environment that is WART-19's 500, which is `text/plain` and not JSON
 * — a client must not assume every non-2xx body parses. */
static oe_err write_failure(oe_err e, oe_buf *out, oe_http_method method)
{
    const oe_http_error *row = oe__http_error(e);
    oe_http_res          res;

    if (row->status == 0) {
        return e; /* there is no answer: the peer is gone, or has not finished */
    }

    /* A COMPOSED ROW REACHING HERE IS A CONTRADICTION, AND THE HONEST ANSWER TO
     * A CONTRADICTION IS A 500.
     *
     * errors.h says of the two composed rows — the 200 and the 422 — that
     * "`body` is empty and the caller must supply the bytes". This function is
     * a caller and cannot: by the time a handler has returned OE_EVALID,
     * OE_EJSON or OE_EDEPTH *without* having written its own 422, the report
     * that would have filled one is gone. Sending the row anyway produced
     *
     *     HTTP/1.1 422 Unprocessable Content
     *     content-length: 0
     *     content-type: application/json
     *
     * and returned OE_OK — a response that claims JSON and contains none, with
     * no signal to the caller that anything was missing. That is the
     * silent-short-message failure this program's central safety claim is
     * about, arriving in the error path itself. Reachable from the network: a
     * `POST /step` whose action carries a value nested deep enough that the
     * WRITER runs out of levels while echoing it back latches OE_EDEPTH, which
     * maps to exactly this row.
     *
     * WART-19's 500 is a COMPLETE answer — status, content-type and body — so
     * degrading to it turns a lie into a refusal, which is the trade this
     * program makes everywhere else. */
    if (row->composed) {
        row = oe__http_error(OE_EUSAGE); /* H_INTERNAL: 500, text/plain */
    }

    oe_http_res_init(&res, row->status);
    res.content_type = row->content_type;
    res.body         = row->body;
    oe_http_res_write(out, &res, method);
    return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
}

/* The same row, reachable from a caller that has nothing left but the request
 * bytes. See the contract at src/server/handlers.h. */
oe_err oe__srv_http_refusal(const char *req, size_t req_len, oe_buf *out)
{
    oe_http_req r;
    int         status = 0;

    if (out == NULL || (req == NULL && req_len > 0)) {
        return OE_EUSAGE;
    }
    /* Zeroed for the same measured reason oe_http_handle zeroes its own: a
     * parse that trips its argument guard leaves `method` indeterminate, and
     * `method` is what suppresses the body for HEAD. OE_HTTP_M_OTHER is zero,
     * so an unparseable request gets the body — which is the right way round. */
    memset(&r, 0, sizeof r);
    (void) oe_http_parse(req, req_len, &r, &status);
    return write_failure(OE_ENOMEM, out, r.method);
}

/* Route matching, with the one thing the mode changes folded in. In production
 * mode the three `simulation_only` rows do not exist: matching one is the same
 * as matching nothing, which is what turns a request for /reset into the generic
 * 404 through step 3 below rather than a 405 through step 4. That the removal
 * happens HERE, before the method is ever consulted, is what makes corpus case
 * 43 — `POST /reset`, the correct verb — answer 404 and not 405. `env_name` is
 * written by oe__route_match only on a templated match, and none of the three
 * removed rows is templated, so nulling the row leaves nothing stale behind. */
static const oe_route *match_http_row(oe_str path, bool production,
                                      oe_str *env_name)
{
    const oe_route *row = oe__route_match(path, false, env_name);

    if (row != NULL && production && row->simulation_only) {
        return NULL;
    }
    return row;
}

oe_err oe_http_handle(const oe_env *env, const char *req, size_t req_len,
                      bool production, oe_arena *msg_arena, oe_buf *out)
{
    const oe_route *row;
    oe_http_req     r;
    oe_http_res     res;
    /* `r` is memset below rather than merely declared, and the reason is a
     * measured one: oe_http_parse zeroes it too, but only AFTER its own
     * argument guard, so a caller that trips that guard leaves every field
     * indeterminate — and `r.method` is READ two lines later and again by
     * oe_http_res_write, which suppresses the body for HEAD. Poisoned stack,
     * same input, same binary: 113 bytes with a body, or 93 bytes with the
     * headers still claiming `content-length: 20`. This costs nothing and makes
     * that unreachable even if a future parser gains another early return. */
    oe_str          env_name = oe_str_empty();
    oe_str          stripped;
    int             status = 0;
    oe_err          e;

    memset(&r, 0, sizeof r);

    /* The `req == NULL && req_len > 0` arm is what oe_session_frame already
     * promises for its own bytes-and-length pair, and this function was the one
     * seam of the three that promised neither that nor NULL-tolerance. Now it
     * matches its sibling, and embed.h says so. */
    if (env == NULL || msg_arena == NULL || out == NULL
        || (req == NULL && req_len > 0)) {
        return OE_EUSAGE;
    }

    /* --- 1. is the request even here, and is it well formed? ---------------- */
    e = oe_http_parse(req, req_len, &r, &status);
    if (e == OE_EAGAIN) {
        /* Not an error and not an answer: this function never reads, so an
         * incomplete request is the caller's cue to read more. Nothing is
         * appended, so a caller that loops cannot accumulate half-answers. */
        return OE_EAGAIN;
    }
    if (e == OE_EUSAGE) {
        /* A USAGE ERROR IS NEVER A PEER ERROR. The parser returns this from its
         * own argument guard, BEFORE it has set `*out_status`, so treating it
         * like the statuses below would emit `HTTP/1.1 0 Unknown` — an invalid
         * status line — for a bug that is ours. Returning it means every
         * remaining failure has a status the parser chose. */
        return OE_EUSAGE;
    }
    if (e != OE_OK) {
        /* The parser owns these statuses because only it knows which cap was
         * hit or which byte was wrong: 400 for a malformed request or an
         * ambiguous framing, 413/414/431 for a cap, 501 for a transfer coding
         * we refuse to guess about, 505 for a version. */
        return write_status_body(status, msg_arena, out, r.method);
    }

    /* --- 2. which row? ------------------------------------------------------ */
    row = match_http_row(r.path, production, &env_name);

    /* --- 3. or would a row match without the trailing slashes? --------------
     *
     * CONF-22: the three Starlette-compatible defaults, and all three are here
     * rather than in a handler because none of them is an environment's
     * business — a trailing slash is a 307 carrying `location`, a path that
     * matches no row is a 404 with `{"detail":"Not Found"}`, and step 4 below
     * is the 405 with `allow`. */
    if (row == NULL) {
        stripped = rstrip_slashes(r.path);
        if (stripped.n > 0 && stripped.n != r.path.n
            && match_http_row(stripped, production, NULL) != NULL) {
            /* 307, not 301: the method and body must survive the redirect, and
             * a POST that silently became a GET would lose an action. The
             * `location` is built from the peer's OWN Host header and is always
             * `http://`, which is a trap named at the line that writes it in
             * src/wire/http.c. */
            oe_http_res_init(&res, 307);
            oe_http_res_redirect_slash(&res, r.host, r.target);
            oe_http_res_write(out, &res, r.method);
            return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
        }
        oe_http_res_not_found(&res);
        oe_http_res_write(out, &res, r.method);
        return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
    }

    /* --- 4. does that row take this method? -------------------------------- */
    if ((row->methods & method_bit(r.method)) == 0u) {
        /* `allow` is the UNION of the method bits of every row whose path
         * matches, computed by the route table rather than by this file, so
         * "which methods does this path take" is stated exactly once in the
         * program. HEAD and OPTIONS arrive here like any other wrong method:
         * there is no HEAD support on any core route and no OPTIONS support
         * anywhere, and the absence of code IS the behaviour (corpus cases 10
         * and 11). */
        oe_http_res_not_allowed(&res, oe__route_allow(r.path));
        oe_http_res_write(out, &res, r.method);
        return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
    }

    /* --- 5. the answer -----------------------------------------------------
     * `res` is zeroed first so that a handler which returned OE_OK without
     * filling it in produces a visibly impossible `HTTP/1.1 0` rather than a
     * plausible response assembled out of this function's stack. The contract
     * in handlers.h says OE_OK means the answer is complete; this is what makes
     * a breach of it loud. */
    oe_http_res_init(&res, 0);

    switch (row->id) {
    case OE_ROUTE_HEALTH:
    case OE_ROUTE_METADATA:
    case OE_ROUTE_SCHEMA:
    case OE_ROUTE_OPENAPI:
    case OE_ROUTE_LIST_ENVIRONMENTS:
    case OE_ROUTE_SPLITS:
    case OE_ROUTE_TASKS:
    case OE_ROUTE_NUM_TASKS:
    case OE_ROUTE_TASK:
    case OE_ROUTE_TASK_RANGE:
        e = oe__srv_const_route(env, row, env_name, &r, production, msg_arena,
                                &res);
        break;

    case OE_ROUTE_RESET:
    case OE_ROUTE_STEP:
    case OE_ROUTE_STATE:
        e = oe__srv_stateless_route(env, row, &r, msg_arena, &res);
        break;

    case OE_ROUTE_MCP:
        e = oe__srv_mcp_route(env, &r, msg_arena, &res);
        break;

    case OE_ROUTE_WS:
    case OE_ROUTE_WS_MCP:
        /* A WebSocket row cannot be reached through this function: those two
         * paths are matched in the other routing space (`want_ws`), and a plain
         * GET to /ws never gets here — the upgrade is decided by the connection
         * layer, before any of this. */
        e = OE_EUSAGE;
        break;

    case OE_ROUTE_NONE:
        e = OE_EUSAGE; /* oe__route_match never returns this row */
        break;
    }

    if (e != OE_OK) {
        return write_failure(e, out, r.method);
    }
    oe_http_res_write(out, &res, r.method);
    return oe_buf_ok(out) ? OE_OK : OE_ENOMEM;
}
