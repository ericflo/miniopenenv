/* =============================================================================
 * routes.h — READ:6b — the route table: sixteen rows, and what each column decides.
 *
 * WHAT THIS IS      The complete list of paths an OpenEnv server answers,
 *                   stated once, as data. Three consumers read it: the router
 *                   (which row, and is this method allowed), the /openapi.json
 *                   generator (which rows are published, and in what order),
 *                   and the 405 handler (what goes in the `Allow` header).
 * WHAT THIS IS NOT  A dispatcher. Nothing here calls a handler, and nothing
 *                   here knows what any of these paths DO. It answers "which
 *                   row" and stops.
 * READ THIS AFTER   src/proto/types.h. The table is the surface; the types are
 *                   what travels across it.
 * KEY FACT          Sixteen rows, not nineteen. The reference registers three
 *                   more — /docs, /redoc and /docs/oauth2-redirect — which are
 *                   Swagger UI HTML pages that load JavaScript from a CDN. They
 *                   are classified nowhere in the protocol line and tested by
 *                   no conformance criterion, so they are a documented refusal
 *                   rather than a gap. docs/NOT-THE-PROTOCOL.md has the ledger.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 3.0 (the probed
 *                   route enumeration and the ordering constraint) and 3.8
 *                   (the Task API).
 * ========================================================================== */
#ifndef OE_PROTO_ROUTES_H
#define OE_PROTO_ROUTES_H

#include "wire/http.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* [WIRE] One identifier per row, in registration order. The order is not
 * cosmetic — see the ordering constraint on oe__route_match below — so this
 * enum doubles as the table's index and reading it top to bottom is reading the
 * table top to bottom. */
typedef enum {                  /* [WIRE] */
    OE_ROUTE_NONE = 0,          /* no row matched                            */

    OE_ROUTE_OPENAPI,           /* GET,HEAD /openapi.json                    */
    OE_ROUTE_LIST_ENVIRONMENTS, /* GET      /list_environments               */
    OE_ROUTE_SPLITS,            /* GET      /{env_name}/splits               */
    OE_ROUTE_TASKS,             /* POST     /{env_name}/tasks                */
    OE_ROUTE_NUM_TASKS,         /* POST     /{env_name}/num_tasks            */
    OE_ROUTE_TASK,              /* POST     /{env_name}/task                 */
    OE_ROUTE_TASK_RANGE,        /* POST     /{env_name}/task_range           */
    OE_ROUTE_WS_MCP,            /* WS       /mcp                             */
    OE_ROUTE_RESET,             /* POST     /reset                           */
    OE_ROUTE_STEP,              /* POST     /step                            */
    OE_ROUTE_STATE,             /* GET      /state                           */
    OE_ROUTE_METADATA,          /* GET      /metadata                        */
    OE_ROUTE_HEALTH,            /* GET      /health                          */
    OE_ROUTE_SCHEMA,            /* GET      /schema                          */
    OE_ROUTE_MCP,               /* POST     /mcp                             */
    OE_ROUTE_WS                 /* WS       /ws                              */
} oe_route_id;

/* [SDK] Sixteen. Asserted against the table in tests/t_routes.c, so the two
 * cannot drift and a seventeenth row cannot be added quietly. */
#define OE_ROUTE_COUNT 16

/* [WIRE] One row. Every column is a decision some other file would otherwise
 * make on its own, in more than one place, differently. */
typedef struct {                /* [WIRE] */
    oe_route_id id;

    /* The OE_HTTP_ALLOW_* bit set from wire/http.h. It is what the `Allow`
     * header of a 405 is built from, which is why "which methods does this path
     * take" is stated exactly once in the program rather than once per error
     * site. Zero for the two WebSocket rows: they have no HTTP method, and a
     * plain GET to /ws does not reach this table at all. */
    unsigned methods;

    /* The path as /openapi.json publishes it, verbatim — including the
     * "{env_name}" template braces, which is why the generator can copy this
     * slice and never build a string. */
    oe_str path;

    /* For a templated row, the fixed SECOND segment ("splits", "task_range").
     * Empty for every other row. Storing it beside the template rather than
     * re-splitting the template at match time keeps the matcher free of string
     * scanning it would have to get right twice. */
    oe_str tail;

    bool templated; /* "/{env_name}/<tail>" — matches any first segment       */
    bool websocket; /* reached through the RFC 6455 upgrade, not through HTTP */

    /* Whether the row appears in GET /openapi.json's `paths`. False for exactly
     * three rows: /openapi.json itself, and the two WebSocket routes —
     * WebSocket routes NEVER appear in an OpenAPI document, because OpenAPI 3.1
     * has no way to describe one. The official validator infers the server's
     * mode from this object, so the set is load-bearing rather than decorative. */
    bool in_openapi;

    /* Whether the row exists only in simulation mode. Exactly three rows are
     * true: /reset, /step and /state. Production mode removes those three and
     * leaves everything else — including WS /ws, which still serves reset, step
     * and state, so "production" removes the stateless HTTP mirror and keeps
     * the stateful transport. Removed paths answer 404, never 405.
     *
     * THIS COLUMN IS READ AT RUNTIME. `oe_serve_opts.production` and the
     * `production` parameter of oe_http_handle select the mode; when it is set,
     * the HTTP router in src/server/http_handle.c treats a match on one of these
     * rows as no match at all (so the answer is a 404 decided before the method
     * check), and the /openapi.json generator in src/proto/openapi.c skips them.
     * Simulation is the default and every server but one in the captured corpus
     * ran it, which is why most of this program never looks at the column — but
     * the column is a fact the build now enforces, not a note in a comment. */
    bool simulation_only;
} oe_route;

/* [SDK] The table itself, in registration order, and its length. There is no
 * mutable state behind this: the array is a `static const` inside routes.c and
 * this returns a pointer to it, so the whole of src/proto/ owns not one
 * writable byte of file-scope memory. */
const oe_route *oe__routes(size_t *count);

/* [SDK] A row by id, or NULL for OE_ROUTE_NONE and for anything out of range. */
const oe_route *oe__route_by_id(oe_route_id id);

/* [SDK] The identifier as text, for logs and test output. Never for a peer. */
const char *oe__route_id_name(oe_route_id id);

/* [WIRE] Match a request path against the table, FIRST MATCH WINS, in table
 * order. Returns the row, or NULL when nothing matched — which is Starlette's
 * generic 404 `{"detail":"Not Found"}`.
 *
 * THE ORDERING CONSTRAINT, which is the reason this is a table and not a chain
 * of comparisons: the six two-segment Task API paths are registered BEFORE the
 * one-segment fixed paths, so a two-segment request reaches them first. No
 * shadowing occurs today only because every Task API path is exactly two
 * segments and every fixed path is exactly one. The observable consequence is
 * that `GET /nope/splits` does not get the generic 404 — it reaches the Task
 * API handler and gets a SECOND, distinct 404 body,
 * `{"detail":"unknown environment 'nope'"}`. Two 404 bodies exist, and which
 * one a client sees is decided here, by row order.
 *
 * `want_ws` selects the space to search. It is not a filter bolted on: the
 * reference routes WebSocket connections and HTTP requests through separate
 * tables, and the path "/mcp" genuinely has two different rows — WS /mcp is
 * bare JSON-RPC and POST /mcp is the same dialect over HTTP. Searching one
 * space with the other's flag would answer the wrong one.
 *
 * On a templated match `*env_name` receives the first segment, exactly as sent:
 * not percent-decoded, not lower-cased, and not length-checked. The handler
 * compares it case-insensitively (the reference folds it) and caps what it is
 * willing to reflect back into the 404 body.
 *
 * SAFETY: `env_name` is attacker-controlled and reaches an output buffer only
 * as a JSON string node handed to the writer. `*env_name` is left untouched
 * when the match is not a templated one, so a caller that forgets to check
 * `templated` gets whatever it initialised, never a stale slice. */
const oe_route *oe__route_match(oe_str path, bool want_ws, oe_str *env_name);

/* [WIRE] The union of the method bits of every HTTP row whose path matches,
 * or 0 when no row does. This is the `Allow` header of a 405, and the reason
 * `HEAD /health` answers `405` with `allow: GET` rather than 200 with no body:
 * there is no HEAD support on any core route except /openapi.json, which
 * Starlette registered with GET and HEAD together. */
unsigned oe__route_allow(oe_str path);

#endif /* OE_PROTO_ROUTES_H */
