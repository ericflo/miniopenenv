/* http_const.c — the answers that do not depend on an episode: /health,
 * /metadata, /schema, /openapi.json, and the six Task API rows.
 * See src/server/README.md.
 *
 * WHY "CONST". The first four are a function of the environment's const tables
 * alone, so they cannot change while the process runs: a real server builds them
 * once into the permanent arena at startup and memcpy's the same bytes forever.
 * They are built per call here because this file is reachable from a pure
 * function that owns no cache — and building them twice costs microseconds and
 * proves they are the same bytes both times.
 *
 * WHERE THE INTERESTING PART IS. The Task API, at the bottom, and specifically
 * the ORDER of its two refusals: the request body is validated before the
 * environment name is looked at, so `POST /nope/tasks {}` is a 422 about
 * `split` and `POST /nope/tasks {"split":"train"}` is a 404 about `nope`.
 * FastAPI validates a request model before it calls a handler, and the handler
 * is where the name check lives.
 */

#include "openenv/openenv.h"
#include "proto/decode.h"
#include "proto/errors.h"
#include "proto/openapi.h"
#include "proto/routes.h"
#include "proto/schema.h"
#include "proto/types.h"
#include "proto/validate.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/utf8.h"

/* clang-format off */
/* The six keys of GET /metadata, in the order the reference emits them, and the
 * one key of GET /health. Named here so that this file's whole wire surface is
 * one screen of constants. */
#define OE_MK_NAME        "name"
#define OE_MK_DESCRIPTION "description"
#define OE_MK_README      "readme_content"
#define OE_MK_VERSION     "version"
#define OE_MK_AUTHOR      "author"
#define OE_MK_DOC_URL     "documentation_url"
#define OE_MK_STATUS      "status"
#define OE_MK_DETAIL      "detail"
/* The Task API's request models declare exactly these three. */
#define OE_MK_SPLIT       "split"
#define OE_MK_INDEX       "index"
#define OE_MK_START       "start"
#define OE_MK_STOP        "stop"
/* clang-format on */

/* [WIRE] GET /health's entire body. The container readiness contract is the
 * STATUS CODE — one dependency-free server in the reference tree answers
 * {"status":"ok"} here and real clients still drive it — but the conformance
 * validator reads this string, so this is the string. */
#define OE_BODY_HEALTHY "{\"status\":\"healthy\"}"

/* [WIRE] NULL `version` means "1.0.0". Every environment the reference has ever
 * shipped reports it, because the framework's default is a literal. */
#define OE_DEFAULT_VERSION "1.0.0"

void oe__srv_detail_body(oe_jw *w, oe_str text)
{
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_MK_DETAIL));
    /* SAFETY: `text` may contain a path segment the peer chose. It reaches the
     * output only here, as a JSON string node handed to the writer, which
     * escapes it and refuses to emit it if it is not UTF-8. There is no
     * format string anywhere on this path. */
    oe_jw_str(w, text);
    oe_jw_obj_close(w);
}

oe_err oe__srv_our_fault(oe_err e)
{
    return (e == OE_EUTF8) ? OE_EUSAGE : e;
}

/* A body built in the message arena, and the 200 that carries it. Every handler
 * in this file ends with one of these two lines.
 *
 * EVERY BODY IN THIS FILE IS COMPOSED OUT OF THE SERVER'S OWN STRINGS — the
 * `oe_env` block, the route table, a reason phrase — so a writer that refuses
 * one of them is reporting OUR defect and not the peer's. That is what
 * `oe__srv_our_fault` says, and it is said here because here is the one place
 * that knows it. */
static oe_err respond(oe_buf *body, oe_err built, int status, oe_http_res *res)
{
    if (built != OE_OK) {
        return oe__srv_our_fault(built);
    }
    oe_http_res_json(res, status, oe_buf_str(body));
    return OE_OK;
}

/* --- the four constants ---------------------------------------------------- */

/* Six keys, always present, four of them nullable. The order is the reference's
 * declaration order and `readme_content` sits third — between two strings and
 * before `version` — which is the one position nobody guesses.
 *
 * CONF-04: `name` and `description` are strings and the other four are
 * nullable, which is exactly what the official validator reads. */
static oe_err do_metadata(const oe_env *env, oe_arena *a, oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_jw   w;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);

    /* WART-07: `name` is the environment CLASS's name, not the manifest's.
     * claim:       an environment has a name, and /metadata reports it.
     * reference:   the default metadata implementation fills `name` from
     *              `type(self).__name__` and `description` from
     *              f"{name} environment", so the manifest name never reaches
     *              this endpoint.
     * observed:    a server registered as `counter_env` answers
     *              {"name":"CounterEnvironment","description":"CounterEnvironment
     *              environment",...} while GET /list_environments answers
     *              ["counter_env"].
     * honoured-by: this key reading oe_env.name while the Task API below reads
     *              oe_env.task_env_name. Two members, because they are two
     *              facts. */
    oe_jw_key(&w, OE_STR(OE_MK_NAME));
    oe_jw_str(&w, (env->name != NULL) ? oe_str_cstr(env->name)
                                      : oe_str_empty());

    oe_jw_key(&w, OE_STR(OE_MK_DESCRIPTION));
    oe_jw_str(&w, (env->description != NULL) ? oe_str_cstr(env->description)
                                             : oe_str_empty());

    oe_jw_key(&w, OE_STR(OE_MK_README));
    if (env->readme_content != NULL) {
        oe_jw_str(&w, oe_str_cstr(env->readme_content));
    } else {
        oe_jw_null(&w);
    }

    oe_jw_key(&w, OE_STR(OE_MK_VERSION));
    oe_jw_str(&w, oe_str_cstr((env->version != NULL) ? env->version
                                                     : OE_DEFAULT_VERSION));

    oe_jw_key(&w, OE_STR(OE_MK_AUTHOR));
    if (env->author != NULL) {
        oe_jw_str(&w, oe_str_cstr(env->author));
    } else {
        oe_jw_null(&w);
    }

    oe_jw_key(&w, OE_STR(OE_MK_DOC_URL));
    if (env->documentation_url != NULL) {
        oe_jw_str(&w, oe_str_cstr(env->documentation_url));
    } else {
        oe_jw_null(&w);
    }

    oe_jw_obj_close(&w);
    return respond(body, oe_jw_finish(&w), 200, res);
}

static oe_err do_schema(const oe_env *env, oe_arena *a, oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);

    if (body == NULL) {
        return OE_ENOMEM;
    }
    /* A fault here is a mistake in the environment author's own field table —
     * a `json_default` that is not JSON, a name too long to title — and a real
     * server refuses to bind rather than serving a 200 with a broken body. This
     * seam has nothing to refuse to bind, so it reports the failure and the
     * router renders WART-19's 500. */
    return respond(body, oe__schema_build(env, a, body, NULL), 200, res);
}

static oe_err do_openapi(oe_arena *a, bool production, oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);

    if (body == NULL) {
        return OE_ENOMEM;
    }
    return respond(body, oe__openapi_build(body, production), 200, res);
}

/* --- the Task API ---------------------------------------------------------- */

/* The name this server answers to under `/{env_name}/...`, which is NOT the one
 * GET /metadata reports. NULL means "the same as /metadata's", which is the
 * reference's default too: `env_name` there falls back to the factory's class
 * name when create_app is not given one. */
static oe_str task_name(const oe_env *env)
{
    const char *z = (env->task_env_name != NULL) ? env->task_env_name
                                                 : env->name;
    return (z != NULL) ? oe_str_cstr(z) : oe_str_empty();
}

/* One field of one Task API request model. Four models, three distinct fields
 * between them, and `required` is spelled out rather than derived because these
 * models have no defaults to derive it from — `start` and `stop` are
 * Optional[int] with a default of None, which is a different thing from a field
 * with a JSON default. */
typedef struct {
    const char *name;
    oe_fkind    kind;
    bool        required;
} task_field;

/* clang-format off */
static const task_field TASK_SPLIT_ONLY[] = {
    { OE_MK_SPLIT, OE_F_STR, true },
    { NULL,        OE_F_STR, false }
};
static const task_field TASK_SPLIT_INDEX[] = {
    { OE_MK_SPLIT, OE_F_STR, true  },
    { OE_MK_INDEX, OE_F_INT, true  },
    { NULL,        OE_F_STR, false }
};
static const task_field TASK_SPLIT_RANGE[] = {
    { OE_MK_SPLIT, OE_F_STR, true  },
    { OE_MK_START, OE_F_INT, false },
    { OE_MK_STOP,  OE_F_INT, false },
    { NULL,        OE_F_STR, false }
};
/* clang-format on */

static bool table_declares(const task_field *t, oe_str key)
{
    size_t i;

    for (i = 0; t[i].name != NULL; i++) {
        if (oe_str_eq(key, oe_str_cstr(t[i].name))) {
            return true;
        }
    }
    return false;
}

/* The same shape src/proto/validate.c produces for an action, against a
 * different table: declared fields in declaration order, then extra="forbid" in
 * the order the peer sent its keys. It is a separate loop and not a call into
 * validate.c because these models are the PROTOCOL's own and carry none of the
 * base `Action` fields that one injects — `{"metadata":{}}` is a legal action
 * everywhere and an extra_forbidden here. */
static void validate_task_body(oe_arena *a, const oe_json *body,
                               const task_field *fields, oe_diag *d)
{
    size_t i;
    size_t n;

    for (i = 0; fields[i].name != NULL; i++) {
        oe_str         name = oe_str_cstr(fields[i].name);
        const oe_json *v    = oe_json_get(body, name);
        oe_json       *made = NULL;
        oe_verr_slug   slug = OE_VERR_MISSING;
        oe_diag_item  *item;

        if (v == NULL || oe_json_is_null(v)) {
            if (!fields[i].required) {
                continue; /* Optional[...] = None */
            }
            if (v == NULL) {
                item = oe__verr_add(d, OE_VERR_MISSING);
                oe__diag_loc_key(item, name);
                if (item != NULL) {
                    /* Corpus case 30: the input is the object that lacked the
                     * key, `{}`, and not the key's absent value. */
                    item->input.kind = OE_INPUT_JSON;
                    item->input.json = body;
                }
                continue;
            }
        }
        /* The coerced value is discarded, and that is the difference between
         * this loop and the one in src/proto/validate.c: an action's validated
         * object is handed to an environment, and a Task API request's is
         * handed to nothing, because every route it belongs to answers 404 or
         * 501. What is on the wire is the REFUSAL, and the refusal needs the
         * slug rather than the value. */
        if (!oe__validate_coerce(a, fields[i].kind, v, &made, &slug)) {
            item = oe__verr_add(d, slug);
            oe__diag_loc_key(item, name);
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = v;
            }
        }
    }

    n = oe_json_len(body);
    for (i = 0; i < n; i++) {
        oe_str        key;
        oe_diag_item *item;

        /* SAFETY: the duplicate-key test below is a backwards scan of this same
         * object, so without this the loop is O(n^2) in the number of keys the
         * peer sent — 40,000 of them in a 560 KB body measured at 1.9 seconds
         * of CPU. Once the report has overflowed no later key can change a
         * byte, so stopping is byte-identical and bounds the work at 33 scans.
         * The same three lines guard the other two extra="forbid" loops, in
         * src/proto/decode.c and src/proto/validate.c. */
        if (d->overflowed) {
            break;
        }
        if (!oe_json_key_at(body, i, &key) || table_declares(fields, key)) {
            continue;
        }
        if (oe_json_get(body, key) != oe_json_at(body, i)) {
            continue; /* a duplicate key; only the last one exists to complain about */
        }
        item = oe__verr_add(d, OE_VERR_EXTRA_FORBIDDEN);
        oe__diag_loc_key(item, key);
        if (item != NULL) {
            item->input.kind = OE_INPUT_JSON;
            item->input.json = oe_json_at(body, i);
        }
    }
}

/* The 422 body. Same writer, same items, same origin as POST /step's envelope
 * report: `loc` prefixed with "body" and no `url`, because this is FastAPI's
 * request-body path and that is the only path in the stack that strips it. */
static oe_err write_unprocessable(const oe_diag *d, oe_arena *a,
                                  oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_jw   w;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe__diag_write_detail(&w, d);
    return respond(body, oe_jw_finish(&w), 422, res);
}

/* A composed `{"detail":"..."}` answer: the second 404 and the 501. The three
 * slices are concatenated in order, in a buffer, and only then handed to the
 * writer — there is no format string on this path and no place for one, which
 * is what makes reflecting a peer's own path segment into a response safe. */
static oe_err write_detail(oe_str p1, oe_str p2, oe_str p3, int status,
                           oe_arena *a, oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_buf *text = oe_buf_new(a);
    oe_jw   w;

    if (body == NULL || text == NULL) {
        return OE_ENOMEM;
    }
    oe_buf_put_str(text, p1);
    oe_buf_put_str(text, p2);
    oe_buf_put_str(text, p3);
    if (!oe_buf_ok(text)) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe__srv_detail_body(&w, oe_buf_str(text));
    return respond(body, oe_jw_finish(&w), status, res);
}

/* The Python method name a 501 blames, one per row. It is the name of the
 * Environment method the handler looked for and did not find, which is why
 * these are Python identifiers rather than route names.
 *
 * THE SPELLING IS CAPTURED NOW, AND IT CONFIRMS THE CHOICE. Corpus cases 91-95
 * are the five 501s, taken from the live reference against `counter_env` — the
 * REGISTERED name, so the getattr is reached rather than the second 404 — and
 * all five method names below match the reference byte for byte. This was GAP-20
 * while it was uncaptured: every earlier Task API case named `CounterEnvironment`,
 * the class name, and was answered by the name check first, so the corpus had
 * never held a 501 (NEXT item 24 closed that). The names are the ones FastAPI
 * publishes as its own operationIds in GET /openapi.json
 * (`list_splits__env_name__splits_get` and its four siblings), which are the
 * handler functions that perform the getattr. */
static oe_str task_method(oe_route_id id)
{
    switch (id) {
    case OE_ROUTE_SPLITS:     return OE_STR("list_splits");
    case OE_ROUTE_TASKS:      return OE_STR("list_tasks");
    case OE_ROUTE_NUM_TASKS:  return OE_STR("num_tasks");
    case OE_ROUTE_TASK:       return OE_STR("get_task");
    case OE_ROUTE_TASK_RANGE: return OE_STR("get_task_range");

    case OE_ROUTE_NONE:
    case OE_ROUTE_OPENAPI:
    case OE_ROUTE_LIST_ENVIRONMENTS:
    case OE_ROUTE_WS_MCP:
    case OE_ROUTE_RESET:
    case OE_ROUTE_STEP:
    case OE_ROUTE_STATE:
    case OE_ROUTE_METADATA:
    case OE_ROUTE_HEALTH:
    case OE_ROUTE_SCHEMA:
    case OE_ROUTE_MCP:
    case OE_ROUTE_WS:
        break;
    }
    return OE_STR(""); /* not a Task API row; the caller never asks */
}

/* Which model this row declares, or NULL for the one row that takes no body. */
static const task_field *task_model(oe_route_id id)
{
    switch (id) {
    case OE_ROUTE_TASKS:
    case OE_ROUTE_NUM_TASKS:  return TASK_SPLIT_ONLY;
    case OE_ROUTE_TASK:       return TASK_SPLIT_INDEX;
    case OE_ROUTE_TASK_RANGE: return TASK_SPLIT_RANGE;

    case OE_ROUTE_SPLITS: /* GET, so there is no body to declare */
    case OE_ROUTE_NONE:
    case OE_ROUTE_OPENAPI:
    case OE_ROUTE_LIST_ENVIRONMENTS:
    case OE_ROUTE_WS_MCP:
    case OE_ROUTE_RESET:
    case OE_ROUTE_STEP:
    case OE_ROUTE_STATE:
    case OE_ROUTE_METADATA:
    case OE_ROUTE_HEALTH:
    case OE_ROUTE_SCHEMA:
    case OE_ROUTE_MCP:
    case OE_ROUTE_WS:
        break;
    }
    return NULL;
}

/* CONF-20: the six Task API routes are registered, `env_name` is matched
 * case-insensitively, a mismatch is the second 404 and a match is a 501 naming
 * the method — which is a conforming answer for an environment with no task
 * set, and every environment this project ships has none.
 *
 * GAP-24: whether to implement the Task API's five provider-backed routes.
 * unspecified: the six routes are mandatory to REGISTER (CONF-20), but a 501 is
 *              a conforming answer for a provider-less environment and every
 *              environment this project ships is provider-less. Whether to grow
 *              the oe_env callbacks that would answer them with real task data —
 *              list_splits, list_tasks, num_tasks, get_task, get_task_range, and
 *              the reference's _normalize_split fold — is not the protocol's to
 *              decide.
 * we chose:    decline, on evidence. No upstream client consumes these routes:
 *              grepping trl/, verifiers/, prime-rl/ and torchforge/ for the paths
 *              and for the EnvClient task methods found nothing that calls them,
 *              so the callbacks would be dead code graded only by a test we wrote.
 *              interop/task_env.py stands a reference env WITH a provider, and the
 *              corpus holds the divergence as REFUSED (cases 97-102): the
 *              reference answers real dataset rows and a 400 for a bad index, and
 *              we answer 501. docs/PROTOCOL.md section 2 documents every shape.
 * a different implementer might: implement them. That is the NAMED RE-OPEN
 *              CONDITION — the day an upstream client consumes these routes,
 *              oe_env grows the five callbacks and the _normalize_split fold, and
 *              corpus cases 97-102 flip from REFUSED to REPLAY. */
static oe_err do_task_api(const oe_env *env, const oe_route *row,
                          oe_str env_name, const oe_http_req *req, oe_arena *a,
                          oe_http_res *res)
{
    const task_field *model = task_model(row->id);
    oe_str            reflected;
    bool              reflect_cut = false;

    if (model != NULL) {
        oe_http_decoded dec;
        oe_str          content_type = oe_str_empty();
        oe_err          e;

        (void) oe_http_header_get(req, OE_STR("content-type"), &content_type);
        e = oe__decode_body(a, req->body, content_type, true, &dec);
        if (e == OE_EVALID) {
            return write_unprocessable(&dec.errors, a, res);
        }
        if (e != OE_OK) {
            return e;
        }
        validate_task_body(a, dec.body, model, &dec.errors);
        if (dec.errors.count > 0 || dec.errors.overflowed) {
            /* Corpus case 30: `POST /CounterEnvironment/tasks {}` is a 422
             * about `split` even though `CounterEnvironment` is not a name this
             * server answers to. The body is validated by the framework and the
             * name is checked by the handler, so the 422 wins. */
            return write_unprocessable(&dec.errors, a, res);
        }
    }

    /* SAFETY: the reflected segment is the peer's own bytes, put through
     * oe__reflect — capped at OE_REFLECT_MAX on a character boundary so an
     * over-long path cannot inflate a response, and MARKED when the cap fired
     * so the peer can tell sixty-four bytes from a truncation of six hundred.
     * The reference caps nothing here; errors.h section 4a is the argument. It
     * is written as a JSON string node either way, so it cannot forge a key. */
    reflected = oe__reflect(env_name, &reflect_cut);

    if (!oe_str_ieq(env_name, task_name(env))) {
        /* THE SECOND 404. Two distinct 404 bodies exist on an OpenEnv server
         * and which one a client sees is decided by the route table's ORDER:
         * the six two-segment Task API rows are registered before the
         * one-segment fixed paths, so `GET /nope/splits` reaches this handler
         * and never Starlette's generic `{"detail":"Not Found"}`.
         *
         * The match is case-INSENSITIVE, which is the reference's own fold, so
         * corpus cases 26 and 27 differ only in case and get the same answer —
         * each reflecting the case the peer sent.
         *
         * WART-15: a server with two different 404 bodies, and a name that
         * disagrees with the one at GET /metadata.
         * claim:       one server, one shape for "that is not here".
         * reference:   the Task API routes are registered as `/{env_name}/…`
         *              ahead of the fixed paths, and their handler checks the
         *              captured segment against the REGISTERED name before it
         *              does anything else — so a two-segment miss is answered
         *              by application code with its own body while a
         *              one-segment miss falls through to Starlette's.
         * observed:    GET /nope           -> {"detail":"Not Found"}
         *              GET /nope/splits    -> {"detail":"unknown environment
         *                                      'nope'"}
         *              GET /CounterEnvironment/splits -> the same second body,
         *              even though GET /metadata on that very server answers
         *              {"name":"CounterEnvironment",…} (corpus cases 8, 28, 26
         *              and 1). The name /metadata publishes is not the name
         *              this route accepts; see WART-07 above.
         * honoured-by: this branch and the route table's order in
         *              src/proto/routes.c, where the six templated rows precede
         *              every fixed one-segment path for exactly this reason. */
        return write_detail(OE_STR("unknown environment '"), reflected,
                            reflect_cut ? OE_STR(OE_REFLECT_MARK "'")
                                        : OE_STR("'"),
                            404, a, res);
    }
    return write_detail(task_method(row->id),
                        OE_STR(" is not supported for this environment"),
                        oe_str_empty(), 501, a, res);
}

/* GET /list_environments — a one-element array holding this server's own Task
 * API name. Not a catalogue: an OpenEnv server is one environment, and the
 * endpoint exists so that a client which expects a registry finds a
 * well-formed, one-row answer instead of a 404. */
static oe_err do_list_environments(const oe_env *env, oe_arena *a,
                                   oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_jw   w;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    oe_jw_str(&w, task_name(env));
    oe_jw_arr_close(&w);
    return respond(body, oe_jw_finish(&w), 200, res);
}

/* --- the rows -------------------------------------------------------------- */

oe_err oe__srv_const_route(const oe_env *env, const oe_route *row,
                           oe_str env_name, const oe_http_req *req,
                           bool production, oe_arena *a, oe_http_res *res)
{
    if (env == NULL || row == NULL || req == NULL || a == NULL || res == NULL) {
        return OE_EUSAGE;
    }

    switch (row->id) {
    case OE_ROUTE_HEALTH:
        /* CONF-02: 200 with a JSON body, answered before any environment
         * exists — which is what makes it a readiness probe rather than a
         * liveness one. */
        oe_http_res_json(res, 200, OE_STR(OE_BODY_HEALTHY));
        return OE_OK;

    case OE_ROUTE_METADATA:
        return do_metadata(env, a, res);
    case OE_ROUTE_SCHEMA:
        return do_schema(env, a, res);
    case OE_ROUTE_OPENAPI:
        return do_openapi(a, production, res);
    case OE_ROUTE_LIST_ENVIRONMENTS:
        return do_list_environments(env, a, res);

    case OE_ROUTE_SPLITS:
    case OE_ROUTE_TASKS:
    case OE_ROUTE_NUM_TASKS:
    case OE_ROUTE_TASK:
    case OE_ROUTE_TASK_RANGE:
        return do_task_api(env, row, env_name, req, a, res);

    case OE_ROUTE_NONE:
    case OE_ROUTE_WS_MCP:
    case OE_ROUTE_RESET:
    case OE_ROUTE_STEP:
    case OE_ROUTE_STATE:
    case OE_ROUTE_MCP:
    case OE_ROUTE_WS:
        break; /* another file's rows */
    }
    return OE_EUSAGE;
}
