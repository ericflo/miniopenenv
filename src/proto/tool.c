/* =============================================================================
 * tool.c — a tool's answer: five words for a failure, seven ways to say a value.
 *
 * WHAT THIS IS      The implementation of section 9 of <openenv/openenv.h> that
 *                   belongs to no door: the five ToolErrorType spellings, the
 *                   seven result setters, the initialiser the host calls before
 *                   a handler runs, the table lookup, and the three-key row
 *                   both doors publish. It is `src/proto/value.c` one concept
 *                   up — the same trick, over one value instead of a whole
 *                   observation — with the shared half of the tool wire
 *                   underneath it.
 * WHAT THIS IS NOT  A dispatcher, an envelope, or a schema generator. Nothing
 *                   here runs a handler, nothing here writes the `result` or
 *                   `observation` a row is wrapped in, and the argument schema
 *                   inside a row comes from src/proto/schema.c unchanged.
 *                   Nothing here decides that a call failed either — a handler
 *                   does, by calling oe_tool_fail, and this file only remembers
 *                   it.
 * READ THIS AFTER   <openenv/openenv.h> section 9 and src/proto/tool.h, which
 *                   is where the pre-created result and the two spellings are
 *                   explained.
 * KEY FACT          NOTHING IN THIS FILE IS OURS. The five strings come from
 *                   OpenEnv's own `mcp_types.py:198-205` — a `str, Enum` with
 *                   five members, not a library's dump of somebody else's model
 *                   — and the three row keys come from `mcp_types.py:179-195`
 *                   and `http_server.py:945-958`, which are the two places the
 *                   reference writes a tool table with no third-party library
 *                   in the expression. Everything else here is ergonomics with
 *                   zero wire footprint, which is why the setters are [SDK] and
 *                   the two writers are [WIRE].
 * EVIDENCE          Corpus case 74 frame 3 carries one of the five error words
 *                   on a wire: `"error":{"error_type":"tool_not_found",
 *                   "message":"Unknown tool: 'nope'"}`. Frame 2 of the same
 *                   case carries the snake_case row; the live `mcp_server`-only
 *                   branch on 8908 carries the camelCase one. The other four
 *                   error words are declared upstream and have never been
 *                   observed, which is stated at the enum rather than smoothed
 *                   over.
 * ========================================================================== */

#include "proto/tool.h"

#include "openenv/openenv.h"
#include "proto/errors.h"
#include "proto/pyrepr.h"
#include "proto/schema.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* =============================================================================
 * PART 1 — the five words
 * ========================================================================== */

/* A switch and not an array index, so that -Wswitch-enum names any value added
 * to the enum and forgotten here, and so that a value from outside the enum
 * still gets a valid string instead of reading past the end of a table.
 *
 * TWO OF THE FIVE ARE UNREACHABLE FROM THIS PROGRAM AND THEY ARE STILL HERE.
 * `transport_error` is what a client says about a socket, and `timeout` needs a
 * clock, which src/proto/ does not have (tools/check.sh rule 14). They are in
 * the enum because the vocabulary is the reference's and it is CLOSED: a client
 * is entitled to switch on it exhaustively, and an implementation that shipped
 * three of the five would be teaching a smaller protocol than the one that
 * exists. */
const char *oe_toolerr_name(oe_toolerr type)
{
    switch (type) {
    case OE_TOOLERR_NONE:         return "";
    case OE_TOOLERR_EXECUTION:    return "execution_error";
    case OE_TOOLERR_INVALID_ARGS: return "invalid_args";
    case OE_TOOLERR_TRANSPORT:    return "transport_error";
    case OE_TOOLERR_NOT_FOUND:    return "tool_not_found";
    case OE_TOOLERR_TIMEOUT:      return "timeout";
    }
    return ""; /* not reachable through the enum; a logger must not crash */
}

/* =============================================================================
 * PART 2 — the envelope, prepared
 * ========================================================================== */

bool oe__tool_out_init(oe_tool_out *out, oe_arena *a, bool stepwise)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof *out);
    out->stepwise = stepwise;

    /* The one allocation, and the reason the struct needs no arena member. A
     * JSON null is the default answer AND the handle every setter below reaches
     * the arena through. */
    out->result = oe__json_new(a, OE_NULL);
    return out->result != NULL;
}

/* =============================================================================
 * PART 3 — the seven result setters, and the failure channel beside them
 *
 * Every one of the SEVEN is `replace()` with one line in front of it, exactly
 * as every setter in value.c is `put()` with one line in front of it. Count
 * them: null, bool, int, real, str, obj, arr.
 *
 * `oe_tool_fail` is at the bottom of this part and is NOT one of them — it
 * never touches `result` at all, which is the point the comment above it makes
 * at length. It is here because it is the other thing a handler can say, not
 * because it is an eighth way to say a value. They return
 * void — or a container — and CANNOT FAIL from an author's point of view: on an
 * exhausted arena nothing is written, the previous value stands, and the
 * poisoned arena becomes one error frame at the encode boundary.
 * ========================================================================== */

/* The result is REPLACED, not mutated: a fresh node of the right kind takes the
 * old one's place, and the old one is left where it was. That is one node's
 * worth of arena per extra call, and it buys the property that matters — a
 * setter either produces a complete value or changes nothing at all, so a
 * handler that calls two of them ends with the second one's answer and never
 * with half of each. */
static oe_json *replace(oe_tool_out *out, oe_kind kind)
{
    oe_json *v;

    if (out == NULL || out->result == NULL) {
        return NULL;
    }
    v = oe__json_new(oe__json_arena(out->result), kind);
    if (v == NULL) {
        return NULL; /* nothing written; the arena reports itself later */
    }
    out->result = v;
    return v;
}

/* A NUL-terminated copy in `a`, handed back as a slice. Both callers want one:
 * a string result is stored as a slice, and a failure message is handed to the
 * host as a `const char *`. Terminating always costs one byte and spares this
 * file a second copy helper.
 *
 * `p == NULL` distinguishes "nothing was copied" from "an empty string was
 * copied", which is the difference between a message that was dropped and a
 * message that was empty. oe_str_empty() is the first; a one-byte allocation
 * holding just the terminator is the second. */
static oe_str copy_in(oe_arena *a, const char *z)
{
    size_t n;
    char  *p;

    if (z == NULL) {
        return oe_str_empty();
    }
    n = strlen(z);
    p = oe_arena_alloc(a, n + 1);
    if (p == NULL) {
        return oe_str_empty();
    }
    if (n > 0) {
        memcpy(p, z, n);
    }
    p[n] = '\0';
    return oe_str_of(p, n);
}

void oe_tool_null(oe_tool_out *out)
{
    (void) replace(out, OE_NULL);
}

void oe_tool_bool(oe_tool_out *out, bool v)
{
    oe_json *n = replace(out, OE_BOOL);

    if (n != NULL) {
        n->as.b = v;
    }
}

void oe_tool_int(oe_tool_out *out, int64_t v)
{
    oe_json *n = replace(out, OE_INT);

    if (n != NULL) {
        n->as.i = v;
    }
}

/* OE_INT and OE_REAL stay apart here for the same reason they stay apart
 * everywhere else in this program: `{"result":3}` and `{"result":3.0}` are two
 * different documents and a peer can tell them apart. */
void oe_tool_real(oe_tool_out *out, double v)
{
    oe_json *n = replace(out, OE_REAL);

    if (n != NULL) {
        n->as.d = v;
    }
}

void oe_tool_str(oe_tool_out *out, const char *v)
{
    oe_json *n = replace(out, OE_STR);

    if (n != NULL) {
        n->as.s = copy_in(oe__json_arena(n), v);
    }
}

oe_json *oe_tool_obj(oe_tool_out *out)
{
    return replace(out, OE_OBJ);
}

oe_json *oe_tool_arr(oe_tool_out *out)
{
    return replace(out, OE_ARR);
}

/* THE ERROR WINS, AND THE RESULT IS LEFT ALONE. A handler that sets a value and
 * then reports a failure has reported a failure; the host reads `error` first
 * and never reaches `result`. Not clearing it is deliberate — a handler that
 * takes a failure back with OE_TOOLERR_NONE gets the value it had already
 * written, which is the only reading of "take it back" that is not surprising.
 *
 * The message is copied so that a buffer on the handler's stack is legal: the
 * host reads this pointer after the handler has returned. On an exhausted arena
 * the copy fails and the message is dropped while the CODE survives — which is
 * the right half to keep, because a client branches on the code and reads the
 * sentence to a human. */
void oe_tool_fail(oe_tool_out *out, oe_toolerr type, const char *message)
{
    oe_str m;

    if (out == NULL) {
        return;
    }
    m = copy_in(oe__json_arena(out->result), message);

    out->error   = type;
    out->message = m.p;
}

/* =============================================================================
 * PART 4 — the table, read
 *
 * Two functions, and between them they are everything both doors do with an
 * `oe_env.tools` before they start writing their own envelope.
 * ========================================================================== */

const oe_tool *oe__tool_find(const oe_tool *tools, oe_str name)
{
    size_t i;

    /* An empty name cannot match, and saying so first is the whole of what
     * makes a non-string `params.name` safe: the agent door's guard is Python's
     * truth test, so `{"name": 5}` reaches a lookup with nothing to look up,
     * and `oe_json_str` handed the caller an empty slice rather than failing.
     * The reference answers that request "Tool not found: 5" — a name it did
     * not find — and so do we. */
    if (name.n == 0) {
        return NULL;
    }
    for (i = 0; tools != NULL && tools[i].name != NULL; i++) {
        if (oe_str_eq(oe_str_cstr(tools[i].name), name)) {
            return &tools[i];
        }
    }
    return NULL;
}

bool oe__tool_arg_undeclared(const oe_tool *tool, const oe_json *args,
                             oe_arena *a)
{
    const oe_json *props        = NULL;  /* a literal schema's `properties`     */
    bool           have_literal = false; /* whether a literal schema was set    */
    size_t         i;
    size_t         n;

    if (tool == NULL || !oe_json_is_obj(args)) {
        return false;
    }
    /* `args_schema_json` WINS over `args` (openenv.h), so when it is set the
     * declared set is its `properties` — even when that is absent, which then
     * declares nothing and refuses every key, the empty `{}` schema's own
     * behaviour. The literal parsed at boot, so `st` is a formality here. */
    if (tool->args_schema_json != NULL) {
        oe_err   st     = OE_OK;
        oe_json *schema = oe_json_parse(a, tool->args_schema_json,
                                        strlen(tool->args_schema_json), &st);

        have_literal = true;
        if (st == OE_OK) {
            props = oe_json_get(schema, OE_STR("properties"));
        }
    }

    n = oe_json_len(args);
    for (i = 0; i < n; i++) {
        oe_str key;
        bool   declared;

        if (!oe_json_key_at(args, i, &key)) {
            continue;
        }
        /* A duplicate key is judged once, at its surviving occurrence, because
         * the reference reads `arguments` into a dict and `**` sees the last. */
        if (oe_json_get(args, key) != oe_json_at(args, i)) {
            continue;
        }
        if (have_literal) {
            declared = props != NULL && oe_json_get(props, key) != NULL;
        } else {
            size_t j;

            declared = false;
            for (j = 0; tool->args != NULL && tool->args[j].name != NULL; j++) {
                if (oe_str_eq(oe_str_cstr(tool->args[j].name), key)) {
                    declared = true;
                    break;
                }
            }
        }
        if (!declared) {
            return true;
        }
    }
    return false;
}

/* THE SENTENCE FOR A NAME THAT IS NOT THERE, composed once for both step doors.
 *
 * Three pieces and no allocation: a constant prefix, the peer's own name
 * rendered as Python renders it, and — when the cap fired — the three bytes
 * that stop a truncation from reading like a short name.
 *
 * SAFETY: THE PEER'S OWN TOOL NAME, REFLECTED — the newest of the four sites
 * errors.h section 4a governs, and the one an attacker reaches most cheaply,
 * since a tool name is a string a peer picks outright. `oe__reflect` caps it at
 * OE_REFLECT_MAX on a UTF-8 character boundary and OE_REFLECT_MARK says that it
 * did, so a truncation cannot be read as a short name. The buffer bound is not
 * argued but PROVED, by the `oe__tool_msg_fits` array below: prefix + cap +
 * marker + terminator must fit OE_TOOL_MSG_MAX or the file stops compiling.
 * Measured against build/san/bin/echo_tools: a 300-byte name comes back as 64
 * bytes and `...`, where the reference echoes all 300. */
/* The one arithmetic relation this function's memcpys depend on, checked by the
 * compiler rather than by a reader: prefix + a capped reflection + the marker +
 * a terminator must fit the buffer. C99 has no _Static_assert, so this is the
 * negative-array-size idiom src/proto/pyrepr.c uses for the same job — shrink
 * OE_TOOL_MSG_MAX or lengthen the prefix and this line stops compiling. */
typedef char oe__tool_msg_fits[
    ((sizeof OE_TOOL_UNKNOWN_PREFIX - 1) + OE_REFLECT_MAX
     + (sizeof OE_REFLECT_MARK - 1) + 1 <= OE_TOOL_MSG_MAX) ? 1 : -1];

const char *oe__tool_unknown_message(oe_tool_msg *out, oe_str name)
{
    oe_pyrepr rendered;
    oe_str    text;
    bool      cut = false;
    size_t    n;

    if (out == NULL) {
        return "";
    }
    /* Rendered first and capped second, which is the order jsonrpc.c uses for
     * `Tool not found: <name>`: the cap is a bound on what goes on the WIRE. */
    text = oe__reflect(oe__pyrepr_of_str(&rendered, name), &cut);

    memcpy(out->b, OE_TOOL_UNKNOWN_PREFIX, sizeof OE_TOOL_UNKNOWN_PREFIX - 1);
    n = sizeof OE_TOOL_UNKNOWN_PREFIX - 1;
    if (text.n > 0) {
        memcpy(out->b + n, text.p, text.n);
        n += text.n;
    }
    if (cut) {
        memcpy(out->b + n, OE_REFLECT_MARK, sizeof OE_REFLECT_MARK - 1);
        n += sizeof OE_REFLECT_MARK - 1;
    }
    out->b[n] = '\0';
    return out->b;
}

/* =============================================================================
 * PART 5 — the table, written
 *
 * One array of three-key rows, and the ONLY difference between the two doors is
 * the third key's spelling. tool.h argues why that difference is a correctness
 * rule; this is the two lines that execute it.
 * ========================================================================== */

/* A switch and not a ternary, so that -Wswitch-enum names any third door that
 * is added to the enum and forgotten here. */
static oe_str schema_key(oe_tool_spelling spelling)
{
    switch (spelling) {
    case OE_TOOL_SNAKE: return OE_STR(OE_TK_SCHEMA_SNAKE);
    case OE_TOOL_CAMEL: return OE_STR(OE_TK_SCHEMA_CAMEL);
    }
    return OE_STR(OE_TK_SCHEMA_SNAKE); /* not reachable through the enum */
}

oe_err oe__tool_write_table(oe_jw *w, const oe_tool *tools,
                            oe_tool_spelling spelling, const oe_env *env,
                            oe_arena *a, oe_schema_fault *fault)
{
    size_t i;

    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }

    oe_jw_arr_open(w);
    for (i = 0; tools != NULL && tools[i].name != NULL; i++) {
        oe_err e;

        oe_jw_obj_open(w);

        oe_jw_key(w, OE_STR(OE_TK_NAME));
        oe_jw_str(w, oe_str_cstr(tools[i].name));

        /* WART-28's first half: `description or ""`. A NULL description is an
         * EMPTY STRING on the wire and never an omitted key, because
         * oe_str_cstr(NULL) is the empty slice and this line does not ask. */
        oe_jw_key(w, OE_STR(OE_TK_DESCRIPTION));
        oe_jw_str(w, oe_str_cstr(tools[i].description));

        oe_jw_key(w, schema_key(spelling));
        e = oe__schema_write_tool_args(w, &tools[i], env, a, fault);
        if (e != OE_OK) {
            /* A mistake in the author's own const table, already named down to
             * the tool and the field. Nothing more is written: the document is
             * a prefix and the caller discards it, which for a server that
             * checked its tables at boot is a branch no request can reach. */
            return e;
        }

        oe_jw_obj_close(w);
    }
    oe_jw_arr_close(w);
    return OE_OK;
}
