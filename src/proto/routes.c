/* =============================================================================
 * routes.c — the route table, as data.
 *
 * WHAT THIS IS      Sixteen literal rows and three small functions that read
 *                   them. The table is the whole file; the code below it is
 *                   forty lines of segment splitting.
 * WHAT THIS IS NOT  A router. Nothing here decides what to DO with a row, and
 *                   nothing here touches a socket, a clock or an allocator.
 * READ THIS AFTER   src/proto/routes.h, which explains what each column
 *                   decides. Read the table first and the functions second;
 *                   the functions exist to serve the table, not the reverse.
 * KEY FACT          Row ORDER is protocol. Reading the rows top to bottom is
 *                   reading the reference's decorator calls top to bottom, and
 *                   two observable behaviours fall straight out of it: which of
 *                   the two 404 bodies an unknown two-segment path gets, and
 *                   the key order of /openapi.json's `paths` object.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 3.0.
 * ========================================================================== */

#include "proto/routes.h"

#include "wire/http.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* clang-format off */

/* Method masks, named once so the table reads as a table. WS rows carry no
 * method at all: an OpenEnv WebSocket route is reached through the upgrade
 * handshake, and a plain `GET /ws` never gets this far. */
#define M_GET      OE_HTTP_ALLOW_GET
#define M_POST     OE_HTTP_ALLOW_POST
#define M_GET_HEAD (OE_HTTP_ALLOW_GET | OE_HTTP_ALLOW_HEAD)
#define M_NONE     0u

/* The four flag columns, named in both polarities. Four bare booleans in a row
 * is a shape a reader has to count on their fingers; `TEMPLATED, HTTP, LISTED,
 * ALWAYS` is a shape they can read. The names are #undef'd at the end of the
 * table so they cannot escape into the rest of the file. */
#define TEMPLATED true  /* "/{env_name}/<tail>"                       */
#define FIXED     false /* one literal segment                        */
#define WS        true  /* reached through the RFC 6455 upgrade       */
#define HTTP      false /* reached as an ordinary request             */
#define LISTED    true  /* appears in /openapi.json paths             */
#define UNLISTED  false /* does not                                   */
#define SIM_ONLY  true  /* production mode removes it (404, not 405)  */
#define ALWAYS    false /* present in both modes                      */

/* THE TABLE.
 *
 * Read a row as a sentence: this route answers these methods, at this path,
 * whose fixed second segment is this, its first segment is or is not a
 * wildcard, it is reached over HTTP or over a WebSocket, it is or is not
 * published in /openapi.json, and it does or does not survive production mode.
 *
 * WART-21: /openapi.json is the only route we serve that answers HEAD.
 * claim:       an HTTP server that answers GET answers HEAD.
 * reference:   docs/evidence/REFERENCE-NOTES.md section 3.0 enumerates the four
 *              FastAPI-owned routes as GET,HEAD and all fifteen core routes as
 *              single-method: the framework's own routes went through
 *              Starlette's add_route, whose methods default to GET and HEAD,
 *              and the core routes were each registered with one verb.
 * observed:    HEAD /health -> 405 Method Not Allowed, `allow: GET`,
 *              `content-length: 31`, and no body (corpus case 10).
 * honoured-by: M_GET_HEAD on the /openapi.json row and plain M_GET on every
 *              other GET row, which is what oe__route_allow reports.
 */
static const oe_route ROUTES[OE_ROUTE_COUNT] = {
    /* id                          methods     path
     *   tail                  templated  transport  openapi   mode      */

    /* The only route in the table that describes the table. It cannot
     * describe itself, so it is not in its own `paths`. */
    { OE_ROUTE_OPENAPI,            M_GET_HEAD, OE_STR_INIT("/openapi.json"),
      OE_STR_INIT(""),        FIXED,     HTTP,      UNLISTED, ALWAYS },

    { OE_ROUTE_LIST_ENVIRONMENTS,  M_GET,      OE_STR_INIT("/list_environments"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   ALWAYS },

    /* The Task API. Two segments, registered FIRST, which is what makes
     * `GET /nope/splits` reach a handler that knows the word "environment"
     * instead of Starlette's generic 404. Every shipped environment answers
     * 501 for all six; routing them is still mandatory. */
    { OE_ROUTE_SPLITS,             M_GET,      OE_STR_INIT("/{env_name}/splits"),
      OE_STR_INIT("splits"),     TEMPLATED, HTTP,   LISTED,   ALWAYS },
    { OE_ROUTE_TASKS,              M_POST,     OE_STR_INIT("/{env_name}/tasks"),
      OE_STR_INIT("tasks"),      TEMPLATED, HTTP,   LISTED,   ALWAYS },
    { OE_ROUTE_NUM_TASKS,          M_POST,     OE_STR_INIT("/{env_name}/num_tasks"),
      OE_STR_INIT("num_tasks"),  TEMPLATED, HTTP,   LISTED,   ALWAYS },
    { OE_ROUTE_TASK,               M_POST,     OE_STR_INIT("/{env_name}/task"),
      OE_STR_INIT("task"),       TEMPLATED, HTTP,   LISTED,   ALWAYS },
    { OE_ROUTE_TASK_RANGE,         M_POST,     OE_STR_INIT("/{env_name}/task_range"),
      OE_STR_INIT("task_range"), TEMPLATED, HTTP,   LISTED,   ALWAYS },

    /* Bare JSON-RPC, no envelope, SPACED separators. Registered here, above
     * the one-segment paths, exactly as the reference does. */
    { OE_ROUTE_WS_MCP,             M_NONE,     OE_STR_INIT("/mcp"),
      OE_STR_INIT(""),        FIXED,     WS,        UNLISTED, ALWAYS },

    /* The stateless HTTP mirror. Each of these three constructs an environment,
     * runs one call, and destroys it, so two POST /step calls in a row both see
     * step 1. Episodes are impossible here; that is what WS /ws is for. */
    { OE_ROUTE_RESET,              M_POST,     OE_STR_INIT("/reset"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   SIM_ONLY },
    { OE_ROUTE_STEP,               M_POST,     OE_STR_INIT("/step"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   SIM_ONLY },
    { OE_ROUTE_STATE,              M_GET,      OE_STR_INIT("/state"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   SIM_ONLY },

    /* The constant surface: three responses that never depend on a request,
     * built once at startup and memcpy'd forever. */
    { OE_ROUTE_METADATA,           M_GET,      OE_STR_INIT("/metadata"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   ALWAYS },
    { OE_ROUTE_HEALTH,             M_GET,      OE_STR_INIT("/health"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   ALWAYS },
    { OE_ROUTE_SCHEMA,             M_GET,      OE_STR_INIT("/schema"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   ALWAYS },

    { OE_ROUTE_MCP,                M_POST,     OE_STR_INIT("/mcp"),
      OE_STR_INIT(""),        FIXED,     HTTP,      LISTED,   ALWAYS },

    /* THE PROTOCOL. One connection is one session is one environment instance,
     * and it is the only thing the reference client speaks. */
    { OE_ROUTE_WS,                 M_NONE,     OE_STR_INIT("/ws"),
      OE_STR_INIT(""),        FIXED,     WS,        UNLISTED, ALWAYS }
};

#undef TEMPLATED
#undef FIXED
#undef WS
#undef HTTP
#undef LISTED
#undef UNLISTED
#undef SIM_ONLY
#undef ALWAYS

/* clang-format on */

const oe_route *oe__routes(size_t *count)
{
    if (count != NULL) {
        *count = OE_ROUTE_COUNT;
    }
    return ROUTES;
}

const oe_route *oe__route_by_id(oe_route_id id)
{
    size_t i;
    for (i = 0; i < OE_ROUTE_COUNT; i++) {
        if (ROUTES[i].id == id) {
            return &ROUTES[i];
        }
    }
    return NULL; /* OE_ROUTE_NONE, and anything not in the enum */
}

const char *oe__route_id_name(oe_route_id id)
{
    /* -Wswitch-enum makes this exhaustive by construction: adding a row to the
     * enum without adding it here is a compile error, not a "(unknown)" in a
     * log six months later. */
    switch (id) {
    case OE_ROUTE_NONE:              return "NONE";
    case OE_ROUTE_OPENAPI:           return "OPENAPI";
    case OE_ROUTE_LIST_ENVIRONMENTS: return "LIST_ENVIRONMENTS";
    case OE_ROUTE_SPLITS:            return "SPLITS";
    case OE_ROUTE_TASKS:             return "TASKS";
    case OE_ROUTE_NUM_TASKS:         return "NUM_TASKS";
    case OE_ROUTE_TASK:              return "TASK";
    case OE_ROUTE_TASK_RANGE:        return "TASK_RANGE";
    case OE_ROUTE_WS_MCP:            return "WS_MCP";
    case OE_ROUTE_RESET:             return "RESET";
    case OE_ROUTE_STEP:              return "STEP";
    case OE_ROUTE_STATE:             return "STATE";
    case OE_ROUTE_METADATA:          return "METADATA";
    case OE_ROUTE_HEALTH:            return "HEALTH";
    case OE_ROUTE_SCHEMA:            return "SCHEMA";
    case OE_ROUTE_MCP:               return "MCP";
    case OE_ROUTE_WS:                return "WS";
    }
    return "?"; /* not reachable through the enum; a logger must not crash */
}

/* Split "/first/second" into its two segments. False for anything that is not
 * exactly two non-empty segments, which is the only shape the Task API has.
 *
 * A THREE-segment path deliberately fails here rather than matching on its
 * first two: `/a/b/splits` is not a Task API request and must fall through to
 * the generic 404, the same answer the reference's own path regex gives it.
 *
 * No allocation, no copying, no percent-decoding — both outputs are slices of
 * the caller's buffer, and the path this receives is the request target exactly
 * as the peer sent it. */
static bool two_segments(oe_str path, oe_str *first, oe_str *second)
{
    oe_str rest;
    size_t slash;

    if (path.n < 2 || path.p[0] != '/') {
        return false;
    }
    rest = oe_str_of(path.p + 1, path.n - 1);

    if (!oe_str_chr(rest, '/', &slash)) {
        return false; /* one segment */
    }
    *first  = oe_str_of(rest.p, slash);
    *second = oe_str_of(rest.p + slash + 1, rest.n - slash - 1);

    if (first->n == 0 || second->n == 0) {
        return false; /* "//x", "/x/" */
    }
    if (oe_str_chr(*second, '/', &slash)) {
        return false; /* three or more */
    }
    return true;
}

/* True when this row claims this path. `env_name` is written only on a
 * templated match, so a caller that ignores `templated` cannot read a slice
 * this function did not put there. */
static bool row_matches(const oe_route *r, oe_str path, oe_str *env_name)
{
    oe_str first;
    oe_str second;

    if (!r->templated) {
        return oe_str_eq(path, r->path);
    }
    if (!two_segments(path, &first, &second)) {
        return false;
    }
    /* The second segment is compared byte for byte. Only the FIRST segment —
     * the environment name — is folded, and that folding belongs to the handler
     * that owns the name, not to the table. */
    if (!oe_str_eq(second, r->tail)) {
        return false;
    }
    if (env_name != NULL) {
        *env_name = first;
    }
    return true;
}

const oe_route *oe__route_match(oe_str path, bool want_ws, oe_str *env_name)
{
    size_t i;

    /* First match wins, in table order. That single sentence is the whole
     * routing algorithm, and it is why the ordering constraint in routes.h is a
     * property of the table rather than a comment in a router. */
    for (i = 0; i < OE_ROUTE_COUNT; i++) {
        if (ROUTES[i].websocket != want_ws) {
            continue;
        }
        if (row_matches(&ROUTES[i], path, env_name)) {
            return &ROUTES[i];
        }
    }
    return NULL;
}

unsigned oe__route_allow(oe_str path)
{
    unsigned allow = 0;
    size_t   i;

    /* The union, not the first hit: "/mcp" is two rows and only one of them is
     * an HTTP row, and a path that ever grew a second method would otherwise
     * advertise half of it. The WebSocket rows contribute M_NONE, so they add
     * nothing and need no special case. */
    for (i = 0; i < OE_ROUTE_COUNT; i++) {
        if (row_matches(&ROUTES[i], path, NULL)) {
            allow |= ROUTES[i].methods;
        }
    }
    return allow;
}
