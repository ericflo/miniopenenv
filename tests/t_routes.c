/* t_routes.c — the route table says what the reference's route table says.
 *
 * The interesting assertions are not "does /health match": they are the three
 * places where ORDER is observable. The published-path order, the fact that a
 * two-segment path reaches the Task API before it reaches the generic 404, and
 * the fact that "/mcp" resolves to a different row depending on which kind of
 * connection asked. Each of those is a captured behaviour, and each one is a
 * property of the table's row order rather than of any code.
 *
 * The expected `paths` list below was read out of the captured /openapi.json
 * (tests/fixtures/reference-corpus.json, case 4) IN ITS INSERTION ORDER, which
 * is the order FastAPI walks app.routes. Reproducing it is how we know our row
 * order is the reference's registration order and not merely a plausible one. */

#include "proto/routes.h"
#include "t.h"
#include "wire/http.h"
#include "wire/str.h"

#include <stddef.h>

static const oe_route *match_http(const char *path)
{
    return oe__route_match(oe_str_cstr(path), false, NULL);
}

static const oe_route *match_ws(const char *path)
{
    return oe__route_match(oe_str_cstr(path), true, NULL);
}

static oe_route_id id_of(const oe_route *r)
{
    return (r == NULL) ? OE_ROUTE_NONE : r->id;
}

/* ------------------------------------------------------------------------- */

static void the_table_has_sixteen_rows_and_the_enum_agrees(void)
{
    size_t           n = 0;
    const oe_route  *t = oe__routes(&n);
    size_t           i;

    T_EQ_INT((int) n, 16);

    /* Row i is enum value i+1: the enum IS the index, which is what lets
     * oe__route_by_id and a reader's eye agree about "the eighth row". */
    for (i = 0; i < n; i++) {
        T_EQ_INT((int) t[i].id, (int) i + 1);
    }
    T_TRUE(oe__route_by_id(OE_ROUTE_NONE) == NULL);
    T_TRUE(oe__route_by_id(OE_ROUTE_WS) == &t[15]);
}

static void the_published_paths_are_the_captured_ones_in_the_captured_order(void)
{
    /* Verbatim from corpus case 4, GET /openapi.json, key order preserved. */
    static const char *const expected[] = {
        "/list_environments",     "/{env_name}/splits",     "/{env_name}/tasks",
        "/{env_name}/num_tasks",  "/{env_name}/task",       "/{env_name}/task_range",
        "/reset",                 "/step",                  "/state",
        "/metadata",              "/health",                "/schema",
        "/mcp"
    };
    size_t          n = 0;
    const oe_route *t = oe__routes(&n);
    size_t          i;
    size_t          k = 0;

    for (i = 0; i < n; i++) {
        if (!t[i].in_openapi) {
            continue;
        }
        T_TRUE(k < sizeof expected / sizeof expected[0]);
        if (k < sizeof expected / sizeof expected[0]) {
            T_EQ_MEM(t[i].path.p, t[i].path.n, expected[k],
                     oe_str_cstr(expected[k]).n);
        }
        k++;
    }
    T_EQ_INT((int) k, 13);
}

static void exactly_three_rows_are_absent_from_the_document(void)
{
    /* /openapi.json cannot describe itself, and OpenAPI 3.1 has no way to
     * describe a WebSocket route at all. */
    T_TRUE(!oe__route_by_id(OE_ROUTE_OPENAPI)->in_openapi);
    T_TRUE(!oe__route_by_id(OE_ROUTE_WS)->in_openapi);
    T_TRUE(!oe__route_by_id(OE_ROUTE_WS_MCP)->in_openapi);
}

static void exactly_three_rows_are_simulation_only(void)
{
    size_t          n = 0;
    const oe_route *t = oe__routes(&n);
    size_t          i;
    int             count = 0;

    for (i = 0; i < n; i++) {
        if (t[i].simulation_only) {
            count++;
        }
    }
    T_EQ_INT(count, 3);
    T_TRUE(oe__route_by_id(OE_ROUTE_RESET)->simulation_only);
    T_TRUE(oe__route_by_id(OE_ROUTE_STEP)->simulation_only);
    T_TRUE(oe__route_by_id(OE_ROUTE_STATE)->simulation_only);

    /* WS /ws still serves reset, step and state in production mode. Production
     * removes the stateless HTTP mirror, not the protocol. */
    T_TRUE(!oe__route_by_id(OE_ROUTE_WS)->simulation_only);
}

static void the_fixed_paths_resolve(void)
{
    T_EQ_INT((int) id_of(match_http("/health")), (int) OE_ROUTE_HEALTH);
    T_EQ_INT((int) id_of(match_http("/metadata")), (int) OE_ROUTE_METADATA);
    T_EQ_INT((int) id_of(match_http("/schema")), (int) OE_ROUTE_SCHEMA);
    T_EQ_INT((int) id_of(match_http("/state")), (int) OE_ROUTE_STATE);
    T_EQ_INT((int) id_of(match_http("/reset")), (int) OE_ROUTE_RESET);
    T_EQ_INT((int) id_of(match_http("/step")), (int) OE_ROUTE_STEP);
    T_EQ_INT((int) id_of(match_http("/openapi.json")), (int) OE_ROUTE_OPENAPI);
    T_EQ_INT((int) id_of(match_http("/list_environments")),
             (int) OE_ROUTE_LIST_ENVIRONMENTS);

    /* An unknown path is Starlette's generic 404, and a trailing slash is a
     * DIFFERENT path: /health/ gets a 307 to /health, which the HTTP layer
     * decides and this table deliberately does not. */
    T_TRUE(match_http("/nope") == NULL);
    T_TRUE(match_http("/health/") == NULL);
    T_TRUE(match_http("/") == NULL);
    T_TRUE(match_http("") == NULL);
    T_TRUE(match_http("/HEALTH") == NULL); /* paths are case-SENSITIVE */
}

static void one_path_is_two_rows_and_the_socket_decides_which(void)
{
    const oe_route *http_row = match_http("/mcp");
    const oe_route *ws_row   = match_ws("/mcp");

    T_EQ_INT((int) id_of(http_row), (int) OE_ROUTE_MCP);
    T_EQ_INT((int) id_of(ws_row), (int) OE_ROUTE_WS_MCP);
    T_TRUE(http_row != ws_row);

    /* /ws exists only in the WebSocket space; a plain GET /ws is not a row. */
    T_EQ_INT((int) id_of(match_ws("/ws")), (int) OE_ROUTE_WS);
    T_TRUE(match_http("/ws") == NULL);

    /* ...and no HTTP path leaks into the WebSocket space. */
    T_TRUE(match_ws("/health") == NULL);
    T_TRUE(match_ws("/reset") == NULL);
}

static void a_two_segment_path_reaches_the_task_api_before_the_generic_404(void)
{
    oe_str          env = OE_STR_INIT("<untouched>");
    const oe_route *r;

    r = oe__route_match(OE_STR("/nope/splits"), false, &env);
    T_EQ_INT((int) id_of(r), (int) OE_ROUTE_SPLITS);
    T_TRUE(r != NULL && r->templated);
    T_EQ_MEM(env.p, env.n, "nope", 4);

    /* The env name comes back EXACTLY as sent: not folded, not decoded. The
     * handler folds it, and it is the handler that emits the second 404 body,
     * {"detail":"unknown environment 'nope'"}. */
    r = oe__route_match(OE_STR("/CounterEnvironment/task_range"), false, &env);
    T_EQ_INT((int) id_of(r), (int) OE_ROUTE_TASK_RANGE);
    T_EQ_MEM(env.p, env.n, "CounterEnvironment", 18);

    T_EQ_INT((int) id_of(match_http("/x/tasks")), (int) OE_ROUTE_TASKS);
    T_EQ_INT((int) id_of(match_http("/x/num_tasks")), (int) OE_ROUTE_NUM_TASKS);
    T_EQ_INT((int) id_of(match_http("/x/task")), (int) OE_ROUTE_TASK);
}

static void only_two_non_empty_segments_are_a_task_api_path(void)
{
    oe_str env = OE_STR_INIT("<untouched>");

    T_TRUE(match_http("/a/b/splits") == NULL);  /* three segments */
    T_TRUE(match_http("//splits") == NULL);     /* empty env name */
    T_TRUE(match_http("/nope/") == NULL);       /* empty tail     */
    T_TRUE(match_http("/nope/spl") == NULL);    /* tail is compared byte for byte */
    T_TRUE(match_http("/nope/SPLITS") == NULL); /* and case-sensitively */
    T_TRUE(match_http("nope/splits") == NULL);  /* origin-form requires the '/' */

    /* A non-templated match must not write through env_name: a caller that
     * forgets to check `templated` reads what it initialised, never a slice
     * belonging to some earlier request. */
    (void) oe__route_match(OE_STR("/health"), false, &env);
    T_EQ_MEM(env.p, env.n, "<untouched>", 11);
}

static void the_allow_header_comes_from_the_table(void)
{
    /* Captured: GET /reset -> 405 `allow: POST`; HEAD /health -> 405
     * `allow: GET`; GET /mcp -> 405 `allow: POST`. */
    T_EQ_INT((int) oe__route_allow(OE_STR("/reset")), (int) OE_HTTP_ALLOW_POST);
    T_EQ_INT((int) oe__route_allow(OE_STR("/step")), (int) OE_HTTP_ALLOW_POST);
    T_EQ_INT((int) oe__route_allow(OE_STR("/health")), (int) OE_HTTP_ALLOW_GET);
    T_EQ_INT((int) oe__route_allow(OE_STR("/state")), (int) OE_HTTP_ALLOW_GET);

    /* "/mcp" is two rows; the WebSocket one contributes no method, so the
     * union is still exactly POST. */
    T_EQ_INT((int) oe__route_allow(OE_STR("/mcp")), (int) OE_HTTP_ALLOW_POST);

    /* WART-21: the one route that answers HEAD. */
    T_EQ_INT((int) oe__route_allow(OE_STR("/openapi.json")),
             (int) (OE_HTTP_ALLOW_GET | OE_HTTP_ALLOW_HEAD));

    /* No row, no Allow: the answer is 404, not 405 with an empty header. */
    T_EQ_INT((int) oe__route_allow(OE_STR("/nope")), 0);

    /* A Task API path allows only its own verb, which is how GET /x/tasks
     * becomes a 405 rather than a 404. */
    T_EQ_INT((int) oe__route_allow(OE_STR("/x/tasks")), (int) OE_HTTP_ALLOW_POST);
    T_EQ_INT((int) oe__route_allow(OE_STR("/x/splits")), (int) OE_HTTP_ALLOW_GET);
}

static void every_row_names_itself(void)
{
    size_t          n = 0;
    const oe_route *t = oe__routes(&n);
    size_t          i;

    T_EQ_STR(oe__route_id_name(OE_ROUTE_NONE), "NONE");
    for (i = 0; i < n; i++) {
        const char *name = oe__route_id_name(t[i].id);
        T_TRUE(name != NULL && name[0] != '?' && name[0] != '\0');
    }
}

int main(void)
{
    T_RUN(the_table_has_sixteen_rows_and_the_enum_agrees);
    T_RUN(the_published_paths_are_the_captured_ones_in_the_captured_order);
    T_RUN(exactly_three_rows_are_absent_from_the_document);
    T_RUN(exactly_three_rows_are_simulation_only);
    T_RUN(the_fixed_paths_resolve);
    T_RUN(one_path_is_two_rows_and_the_socket_decides_which);
    T_RUN(a_two_segment_path_reaches_the_task_api_before_the_generic_404);
    T_RUN(only_two_non_empty_segments_are_a_task_api_path);
    T_RUN(the_allow_header_comes_from_the_table);
    T_RUN(every_row_names_itself);
    return T_SUMMARY("t_routes");
}
