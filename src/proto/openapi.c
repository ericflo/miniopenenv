/* =============================================================================
 * openapi.c — the route table, walked once, as a document.
 *
 * WHAT THIS IS      Sixty lines that turn src/proto/routes.c into the answer
 *                   to GET /openapi.json. The whole file is one loop.
 * WHAT THIS IS NOT  A second route table. There is exactly one, it is next
 *                   door, and the reason this file is a walk rather than a
 *                   string constant is that a seventeenth route must not be
 *                   able to exist without appearing here.
 * READ THIS AFTER   src/proto/openapi.h, which says what the two conformance
 *                   criteria actually read, and src/proto/routes.c, whose row
 *                   ORDER is this document's key order.
 * KEY FACT          `paths` has thirteen members for sixteen routes in
 *                   simulation mode, and which three are missing is a fact
 *                   about OpenAPI rather than about this server: the two
 *                   WebSocket routes cannot be described in this format at all,
 *                   and /openapi.json cannot describe itself. Production mode
 *                   drops three more — /reset, /step and /state — leaving ten,
 *                   and that omission IS about this server: it is how a
 *                   validator infers the mode.
 * EVIDENCE          corpus cases 4 and 47; docs/evidence/REFERENCE-NOTES.md
 *                   sections 3.0 and 3.1.
 * ========================================================================== */

#include "proto/openapi.h"

#include "proto/routes.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* Every key this file can put on a wire. Eleven, which is the measure of how
 * little of OpenAPI 3.1 is load-bearing here. */
/* clang-format off */
#define OE_OK_OPENAPI     "openapi"
#define OE_OK_INFO        "info"
#define OE_OK_TITLE       "title"
#define OE_OK_VERSION     "version"
#define OE_OK_PATHS       "paths"
#define OE_OK_PARAMETERS  "parameters"
#define OE_OK_NAME        "name"
#define OE_OK_IN          "in"
#define OE_OK_REQUIRED    "required"
#define OE_OK_SCHEMA      "schema"
#define OE_OK_TYPE        "type"
#define OE_OK_RESPONSES   "responses"
#define OE_OK_DESCRIPTION "description"
/* clang-format on */

/* The one templated segment in the whole protocol. Its name is on the wire
 * twice — once inside the path template `/{env_name}/splits`, and once as the
 * `parameters` entry that makes that template legal OpenAPI. */
#define OE_OPENAPI_PATH_PARAM "env_name"
#define OE_OPENAPI_PATH_TITLE "Env Name"

/* The operation key: `get` or `post`, lower-case, as OpenAPI spells a method.
 *
 * Every published row has exactly one verb, which is why this returns one
 * string and not a list. That is not an assumption about OpenAPI, it is a
 * property of the table: the only row the reference registered with two
 * methods is /openapi.json itself (GET and HEAD, WART-21) and that row is not
 * published. An empty answer means a row was added with a method combination
 * this document cannot express, and it is skipped rather than mis-described. */
static oe_str operation_key(unsigned methods)
{
    if (methods == OE_HTTP_ALLOW_GET) {
        return OE_STR("get");
    }
    if (methods == OE_HTTP_ALLOW_POST) {
        return OE_STR("post");
    }
    return oe_str_empty();
}

/* `"parameters":[{"name":"env_name","in":"path","required":true,
 *                 "schema":{"type":"string","title":"Env Name"}}]`
 *
 * Emitted for the six Task API rows and for nothing else. It is not
 * decoration: OpenAPI 3.1 requires that every template variable in a path have
 * a matching path parameter, so a document with `/{env_name}/splits` and no
 * `parameters` is invalid — and a teaching artifact must not publish an
 * invalid document at the endpoint whose entire job is to be read by a
 * validator. */
static void write_path_parameter(oe_jw *w)
{
    oe_jw_key(w, OE_STR(OE_OK_PARAMETERS));
    oe_jw_arr_open(w);
    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_OK_NAME));
    oe_jw_str(w, OE_STR(OE_OPENAPI_PATH_PARAM));

    oe_jw_key(w, OE_STR(OE_OK_IN));
    oe_jw_str(w, OE_STR("path"));

    oe_jw_key(w, OE_STR(OE_OK_REQUIRED));
    oe_jw_bool(w, true);

    oe_jw_key(w, OE_STR(OE_OK_SCHEMA));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_OK_TYPE));
    oe_jw_str(w, OE_STR("string"));
    oe_jw_key(w, OE_STR(OE_OK_TITLE));
    oe_jw_str(w, OE_STR(OE_OPENAPI_PATH_TITLE));
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
    oe_jw_arr_close(w);
}

/* One operation. `responses` is here because an operation with none says
 * nothing at all about what the route does, and "Successful Response" is the
 * description FastAPI generates for every 200 in the captured document — so it
 * is the reference's word rather than ours. */
static void write_operation(oe_jw *w, const oe_route *row)
{
    oe_jw_obj_open(w);

    if (row->templated) {
        write_path_parameter(w);
    }

    oe_jw_key(w, OE_STR(OE_OK_RESPONSES));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR("200"));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_OK_DESCRIPTION));
    oe_jw_str(w, OE_STR("Successful Response"));
    oe_jw_obj_close(w);
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
}

/* CONF-03: GET /openapi.json returns a document whose `info.version` is a
 * string beginning "1." and whose `paths` lists every HTTP route we publish.
 *
 * CONF-07: mode consistency — /reset, /step and /state appear together or not
 * at all. All three are `simulation_only` rows in the table, so the `production`
 * bit decides the whole trio in one place: false publishes all three (the
 * simulation arm), true skips all three (the production arm), and the criterion
 * is satisfied by the column rather than by a runtime agreement between two
 * files. */
void oe__openapi_write(oe_jw *w, bool production)
{
    size_t          count = 0;
    const oe_route *table = oe__routes(&count);
    size_t          i;

    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_OK_OPENAPI));
    oe_jw_str(w, OE_STR(OE_OPENAPI_SPEC_VERSION));

    oe_jw_key(w, OE_STR(OE_OK_INFO));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_OK_TITLE));
    oe_jw_str(w, OE_STR(OE_OPENAPI_TITLE));
    /* The whole of criterion 1, and the only version number in OpenEnv. */
    oe_jw_key(w, OE_STR(OE_OK_VERSION));
    oe_jw_str(w, OE_STR(OE_OPENAPI_INFO_VERSION));
    oe_jw_obj_close(w);

    /* THE WALK. In table order, which is the reference's registration order,
     * which is the key order of the captured document — the two-segment Task
     * API paths before the one-segment fixed ones, exactly as corpus case 4
     * has them. Nothing here sorts anything. */
    oe_jw_key(w, OE_STR(OE_OK_PATHS));
    oe_jw_obj_open(w);
    for (i = 0; i < count; i++) {
        const oe_route *row = &table[i];
        oe_str          verb;

        if (!row->in_openapi) {
            continue; /* the two WebSocket rows, and this route itself */
        }
        if (production && row->simulation_only) {
            continue; /* production removes /reset, /step and /state together */
        }
        verb = operation_key(row->methods);
        if (verb.n == 0) {
            continue; /* a method combination this format cannot express */
        }

        /* The path is written straight out of the table, template braces and
         * all. That is what `oe_route.path` is FOR: the row already holds the
         * published spelling, so this generator never builds a string. */
        oe_jw_key(w, row->path);
        oe_jw_obj_open(w);
        oe_jw_key(w, verb);
        write_operation(w, row);
        oe_jw_obj_close(w);
    }
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
}

oe_err oe__openapi_build(oe_buf *out, bool production)
{
    oe_jw w;

    /* Compact, and CPython's float repr — this body goes out over HTTP, which
     * is the transport src/wire/json_write.h calls encoder A. There is not a
     * single number in the document, so the float rule never fires; the style
     * is still chosen deliberately, because "which encoder does this transport
     * use" is a question every writer in this program answers explicitly. */
    oe_jw_init(&w, out, OE_JSON_COMPACT);
    oe__openapi_write(&w, production);
    return oe_jw_finish(&w);
}
