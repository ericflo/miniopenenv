/* =============================================================================
 * openenv.h — READ:3 — miniopenenv: the OpenEnv protocol in C99.
 *
 * WHAT THIS IS      Everything you need to write an OpenEnv environment or an
 *                   OpenEnv client. Read it top to bottom and you know the
 *                   protocol: seven error strings, four envelope keys, one
 *                   tagged reward, two callbacks.
 * WHAT THIS IS NOT  A framework. There is no registry, no plugin loader, no
 *                   config file, no inheritance, no lifecycle beyond
 *                   create/destroy, and no main loop you must adopt.
 * READ THIS AFTER   tour/01_minimal.c, which serves the protocol with no
 *                   library at all. That file is the honest existence proof;
 *                   this file is the ergonomics.
 * KEY FACT          Every declaration below carries exactly one tag:
 *                     [WIRE]   bytes a non-C client sees, or a name that
 *                              appears in them. Change it and Python notices.
 *                     [SDK]    our ergonomics, zero wire footprint. Change it
 *                              and only C callers notice.
 *                     [POLICY] our free choice, and yours to change. A
 *                              different implementer could legitimately differ.
 *                   `make docs` turns those tags into docs/BOUNDARY.md, a
 *                   three-column index of every one of them, and the marker
 *                   ledger docs/WARTS.md beside it. Both are GENERATED and
 *                   `make check` fails if either is stale, so the index of what
 *                   is and is not protocol cannot drift from the code. This
 *                   project exists because "built ON the protocol" and "built
 *                   INTO the protocol" are easy to confuse; the tags are the
 *                   direct answer.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 2, 3, 4 and 8;
 *                   docs/evidence/OBSERVED-WIRE.md for the literal bytes.
 *
 * THE MEMORY RULE, ONCE:
 *   Nothing this library hands you needs freeing.
 *   Everything this library hands you dies at your next call on that handle.
 *   Exactly three things you own and must free: oe_server, oe_client, oe_arena.
 *   Need something to outlive the next call?  oe_json_dup(v, your_arena).
 *   The long version is docs/MEMORY.md.
 * ========================================================================== */
#ifndef OPENENV_OPENENV_H
#define OPENENV_OPENENV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* [SDK] Our version, "0.1.0". Not the protocol's — see the note below. */
const char *oe_version(void);

/* [WIRE] There is NO protocol version anywhere in OpenEnv: no field, no header,
 * no handshake, no negotiation. The official validator derives a profile string
 * "openenv-http/1.x" client-side from GET /openapi.json info.version, which is
 * the literal "1.0.0" the framework hardcodes for every environment ever
 * shipped. We therefore export no oe_protocol_version(): inventing one would be
 * the exact error this project exists to prevent. The absence is the lesson. */

/* =============================================================================
 * 1. Errors
 *
 * TWO enums, deliberately. oe_err is OUR problem report and never reaches a
 * socket; oe_wserr is THE PROTOCOL's vocabulary and is on the wire in every
 * error frame. Merging them would teach that our implementation details are
 * observable, which is the confusion this project exists to end.
 * docs/ERRORS.md is the one-page version.
 * ========================================================================== */

/* This enum is spelled out a second time in src/wire/err.h, because a header we
 * install must not reach into src/ and src/wire/ must not see this file's
 * application vocabulary. tools/check.sh rule 9 compares the two, value for
 * value, so they cannot drift. The guard is what lets one translation unit
 * include both spellings. */
#ifndef OE_ERR_DEFINED
#define OE_ERR_DEFINED

typedef enum {                  /* [SDK] */
    OE_OK = 0,
    OE_EOF,        /* peer closed cleanly between messages          */
    OE_EAGAIN,     /* would block; the loop will come back          */
    OE_ETIMEDOUT,  /* a deadline expired                            */
    OE_EIO,        /* socket error; we do not care which            */
    OE_EPROTO,     /* peer violated HTTP or RFC 6455 framing        */
    OE_EJSON,      /* bytes are not JSON                            */
    OE_EVALID,     /* valid JSON, invalid OpenEnv message           */
    OE_ETOOBIG,    /* a declared length exceeded a cap in limits.h  */
    OE_ENOMEM,     /* arena budget exhausted                        */
    OE_EDEPTH,     /* JSON nesting exceeded OE_JSON_MAX_DEPTH       */
    OE_EUTF8,      /* invalid UTF-8 where UTF-8 is required         */
    OE_EENV,       /* the environment implementation failed         */
    OE_EUSAGE      /* a bug in our code or yours                    */
} oe_err;

#endif /* OE_ERR_DEFINED */

/* [SDK] The identifier as text, for logs and test output — never for a peer.
 * Total: a value outside the enum still gets a string back, because a logger
 * must not be the thing that crashes. */
const char *oe_err_name(oe_err e);

/* [WIRE] The seven WSErrorCode strings. A CLOSED set: a conforming client is
 * entitled to switch on it exhaustively, and the reference has exactly these.
 * Each name below is emitted verbatim as the `code` member of an error frame's
 * data object. The strings, the extra keys each one carries, and which ones
 * close the socket are all documented in src/proto/types.h. */
typedef enum {                  /* [WIRE] */
    OE_WSERR_NONE = 0,          /* not an error frame                             */
    OE_WSERR_INVALID_JSON,      /* recoverable                                    */
    OE_WSERR_UNKNOWN_TYPE,      /* recoverable                                    */
    OE_WSERR_VALIDATION_ERROR,  /* recoverable; carries "errors"                  */
    OE_WSERR_EXECUTION_ERROR,   /* recoverable; your step() returned non-OK       */
    OE_WSERR_CAPACITY_REACHED,  /* TERMINAL; carries active_sessions/max_sessions */
    OE_WSERR_FACTORY_ERROR,     /* TERMINAL; carries factory_name                 */
    OE_WSERR_SESSION_ERROR      /* TERMINAL                                       */
} oe_wserr;

/* [WIRE] "VALIDATION_ERROR", "CAPACITY_REACHED", ... — the bytes themselves. */
const char *oe_wserr_name(oe_wserr code);

/* [WIRE] True when the reference sends this frame and then closes. A client
 * that retries on a terminal code is a client that spins. */
bool oe_wserr_terminal(oe_wserr code);

/* =============================================================================
 * 2. Memory
 *
 * A bump allocator with a MANDATORY hard budget. On exhaustion it returns NULL
 * and latches ok=false; every builder in section 3 tests that first and writes
 * NOTHING — it never hands back a short scratch buffer, because a small buffer
 * for a large request is a specification for a heap overflow. So builders
 * cannot fail from your point of view, and the one real check happens once, at
 * the encode boundary, inside the library.
 * ========================================================================== */

/* Spelled a second time in src/wire/arena.h, guarded apart; see the note on
 * oe_err above. Same for oe_buf, oe_json and oe_kind below. */
#ifndef OE_ARENA_DEFINED
#define OE_ARENA_DEFINED
typedef struct oe_arena oe_arena;                                  /* [SDK] */
#endif

#ifndef OE_BUF_DEFINED
#define OE_BUF_DEFINED
typedef struct oe_buf oe_buf;   /* [SDK] append-only, arena-backed byte buffer */
#endif

oe_arena *oe_arena_new(size_t first_chunk, size_t hard_limit); /* [SDK] NULL on OOM */
void      oe_arena_reset(oe_arena *a);                             /* [SDK] */
void      oe_arena_free(oe_arena *a);                              /* [SDK] */
bool      oe_arena_ok(const oe_arena *a);                          /* [SDK] */
size_t    oe_arena_used(const oe_arena *a);                        /* [SDK] */

/* =============================================================================
 * 3. Values
 *
 * One tagged type, and two properties that are on the wire rather than in our
 * taste:
 *
 *   Objects preserve INSERTION ORDER, because JSON key order is observable and
 *   the reference's order is reproducible only by keeping ours.
 *
 *   Numbers stay tagged int-vs-real, because `reward` may be null, true, 3 or
 *   3.0 and a peer can tell all four apart. A parser that widens 3 to a double
 *   can only ever re-emit 3.0, and it will re-emit the wrong one for half the
 *   traffic it sees.
 * ========================================================================== */

#ifndef OE_KIND_DEFINED
#define OE_KIND_DEFINED
typedef enum {                  /* [WIRE] */
    OE_NULL = 0,
    OE_BOOL,
    OE_INT,   /* a number written with no fraction and no exponent */
    OE_REAL,  /* a number written with either                      */
    OE_STR,
    OE_ARR,
    OE_OBJ
} oe_kind;
#endif

#ifndef OE_JSON_DEFINED
#define OE_JSON_DEFINED
typedef struct oe_json oe_json;                                    /* [SDK] */
#endif

/* --- reading ---------------------------------------------------------------
 * Every getter tolerates NULL and a wrong tag, and every one that could fail
 * takes the answer to give instead. There is deliberately no error path here:
 * code that reads a message should read like the message, and a missing key is
 * a fact about the message, not an exception. So environment code contains no
 * null checks at all. */
oe_kind        oe_kind_of(const oe_json *v);                       /* [SDK] */
/* [SDK] NULL when the key is absent, when `obj` is not an object, or when it
 * is NULL. A duplicate key resolves to the LAST one, because CPython builds a
 * dict and that is what produced the bytes on the wire. */
const oe_json *oe_obj_get(const oe_json *obj, const char *key);
size_t         oe_len(const oe_json *arr_or_obj);                  /* [SDK] */
const oe_json *oe_at(const oe_json *arr, size_t i);                /* [SDK] */
const char    *oe_key_at(const oe_json *obj, size_t i);            /* [SDK] */
const oe_json *oe_val_at(const oe_json *obj, size_t i);            /* [SDK] */

/* [SDK] oe_as_str returns `fallback` when the string contains an interior NUL,
 * because a const char * cannot represent one and a TRUNCATED string is worse
 * than none: the validator would have seen `safe ; rm -rf /` and you would act
 * on `safe`. Use oe_as_slice when you must be faithful to the bytes. */
const char *oe_as_str(const oe_json *v, const char *fallback);     /* [SDK] */
bool        oe_as_slice(const oe_json *v, const char **p, size_t *n); /* [SDK] */
int64_t     oe_as_int(const oe_json *v, int64_t fallback);         /* [SDK] */
double      oe_as_real(const oe_json *v, double fallback);         /* [SDK] */
bool        oe_as_bool(const oe_json *v, bool fallback);           /* [SDK] */

const char *oe_obj_get_str(const oe_json *o, const char *k, const char *fb);  /* [SDK] */
int64_t     oe_obj_get_int(const oe_json *o, const char *k, int64_t fb);      /* [SDK] */
double      oe_obj_get_real(const oe_json *o, const char *k, double fb);      /* [SDK] */
bool        oe_obj_get_bool(const oe_json *o, const char *k, bool fb);        /* [SDK] */

/* --- writing ---------------------------------------------------------------
 * Containers remember the arena they were born in, so an environment author
 * never types one. These return void and CANNOT FAIL from your point of view:
 * on an exhausted arena they write nothing and the library turns the poisoned
 * arena into one error frame at the encode boundary. */
void     oe_obj_set_null(oe_json *obj, const char *key);                     /* [SDK] */
void     oe_obj_set_bool(oe_json *obj, const char *key, bool v);             /* [SDK] */
void     oe_obj_set_int(oe_json *obj, const char *key, int64_t v);           /* [SDK] */
void     oe_obj_set_real(oe_json *obj, const char *key, double v);           /* [SDK] */
void     oe_obj_set_str(oe_json *obj, const char *key, const char *v);  /* [SDK] copies */
/* [SDK] Like oe_obj_set_str, for bytes that may contain an interior NUL. A
 * NULL `v` writes an empty string whatever `n` says. */
void     oe_obj_set_strn(oe_json *obj, const char *key, const char *v, size_t n);
/* [SDK] Deep-copies `v`, bytes and all, into the arena `obj` was born in — so
 * the source may die immediately afterwards. */
void     oe_obj_set_json(oe_json *obj, const char *key, const oe_json *v);
oe_json *oe_obj_set_obj(oe_json *obj, const char *key);                 /* [SDK] nested */
oe_json *oe_obj_set_arr(oe_json *obj, const char *key);                      /* [SDK] */
void     oe_arr_add_bool(oe_json *arr, bool v);                              /* [SDK] */
void     oe_arr_add_int(oe_json *arr, int64_t v);                            /* [SDK] */
void     oe_arr_add_real(oe_json *arr, double v);                            /* [SDK] */
void     oe_arr_add_str(oe_json *arr, const char *v);                        /* [SDK] */
oe_json *oe_arr_add_obj(oe_json *arr);                                       /* [SDK] */
oe_json *oe_arr_add_arr(oe_json *arr);                                       /* [SDK] */

/* The arena-taking forms exist for the protocol layer and for advanced callers.
 * They are spelled with a visible `oe_arena *` on purpose: `grep -rn 'oe_arena
 * \*' src/` then enumerates every allocation site in the program. */
oe_json *oe_json_obj(oe_arena *a);                                           /* [SDK] */
oe_json *oe_json_arr(oe_arena *a);                                           /* [SDK] */
oe_json *oe_json_parse(oe_arena *a, const char *doc, size_t n, oe_err *st);   /* [SDK] */
/* [SDK] THE ONE ESCAPE FROM THE MEMORY RULE. A deep copy of `v` in `dst` —
 * bytes and all, so the source may die immediately afterwards, which is the
 * whole point. NULL if `dst` refused or if the value is nested deeper than the
 * parser would have accepted. */
oe_json *oe_json_dup(const oe_json *v, oe_arena *dst);
oe_err   oe_json_write(const oe_json *v, oe_buf *out);       /* [SDK] compact bytes */

/* --- the tagged reward ------------------------------------------------------
 * WART-03: one wire field, four JSON types, and the two transports disagree.
 * claim:       a reward is a number.
 * reference:   src/openenv/core/env_server/serialization.py:137-175 (WS) vs
 *              http_server.py's float() coercion (HTTP).
 * observed:    WS   {"observation":{...},"reward":true,"done":false}
 *              WS   {"observation":{...},"reward":3,"done":true}
 *              HTTP {"observation":{...},"reward":1.0,"done":false,"metadata":null}
 * honoured-by: this tagged union, and the two encoders in src/proto/encode.c
 *              that read it, which share no body.
 *
 * A double-only field loses both `true` and `3`; it would also silently turn
 * every integer reward into `x.0` on a transport that does not do that. */
typedef struct {                /* [WIRE] */
    enum { OE_R_NULL = 0, OE_R_BOOL, OE_R_INT, OE_R_REAL } tag;
    union { bool b; int64_t i; double d; } as;
} oe_reward;

/* Compound-literal macros rather than header-scope objects: a `static const` in
 * an installed header trips -Wunused-const-variable in every downstream
 * translation unit that builds with -Werror, and we do not get to choose our
 * consumer's flags. Written for ASSIGNMENT — `out->reward = OE_REWARD_INT(3);`
 * — which is where an environment actually needs them; the zeroed oe_obs the
 * server hands you already reads as OE_R_NULL, so the common case types
 * nothing at all. */
#define OE_REWARD_NULL    ((oe_reward){ OE_R_NULL, { 0 } })          /* [SDK] */
#define OE_REWARD_BOOL(x) ((oe_reward){ OE_R_BOOL, { .b = (x) } })   /* [SDK] */
#define OE_REWARD_INT(x)  ((oe_reward){ OE_R_INT, { .i = (x) } })    /* [SDK] */
#define OE_REWARD_REAL(x) ((oe_reward){ OE_R_REAL, { .d = (x) } })   /* [SDK] */

/* =============================================================================
 * 4. The envelope
 *
 * THIS STRUCT IS THE PROTOCOL PAYLOAD. Four keys, and that is all of it:
 *
 *     {"observation": {...}, "reward": <any>, "done": <bool>, "metadata": {...}}
 *
 * `reward` and `done` are HOISTED OUT of the observation by the framework, and
 * `metadata` is emitted twice — always nested inside `observation`, and again
 * at the top level only when it is non-empty.
 *
 * Note what is ABSENT: no terminated/truncated pair (there is one `done`), no
 * info dict, no episode object, no action mask, no observation space, no
 * protocol version, no correlation id. The negative space teaches as much as
 * the fields do; every one of those is something OpenEnv genuinely does not
 * have, and adding it here would be inventing protocol.
 *
 * The server zeroes this and pre-creates `fields` and `metadata` as empty
 * objects before each call, so oe_obj_set_*(out->fields, ...) is always safe
 * and an environment never sees a NULL. */
typedef struct {                /* [WIRE] */
    oe_json  *fields;    /* your observation's own fields                      */
    oe_json  *metadata;  /* empty means: key omitted on WS, null on HTTP       */
    oe_reward reward;    /* defaults to OE_R_NULL                              */
    bool      done;      /* the only terminal flag there is                    */
} oe_obs;

/* =============================================================================
 * 5. Describing your shapes
 *
 * C has no reflection. This four-member const table is our ENTIRE substitute
 * for Pydantic, and it has exactly three consumers: GET /schema,
 * GET /openapi.json, and the request validator.
 *
 * THE TABLE IS NOT ON THE WIRE AND THREE OF ITS FOUR MEMBERS ARE, which is a
 * more interesting fact than either half alone. `oe_field` itself is ours —
 * rename the type, reorder the struct, and no Python client can tell. But
 * src/proto/schema.c copies `name` out verbatim as a JSON-Schema property key,
 * `description` verbatim as a `description` string, and `json_default` through
 * the parser and back out as a `default` keyword (and derives `required` from
 * whether it is NULL). So renaming a field to something nicer silently changes
 * a published schema. Hence a tag per member rather than one on the struct: the
 * boundary runs THROUGH this type, and a tag that averaged over it would be
 * telling a reader the opposite of what is true.
 *
 * `required` is DERIVED from json_default == NULL, exactly as pydantic derives
 * it. One fact, one encoding, no way for the table to contradict itself.
 *
 * The protocol-owned base fields are NOT yours to declare: the framework
 * injects `metadata` into every action schema and `done`/`reward`/`metadata`
 * into every observation schema, because those belong to OpenEnv rather than to
 * you. Watching them materialise out of framework code is the lesson.
 * ========================================================================== */
/* GAP-05: how binary data crosses an OpenEnv wire.
 * unspecified: there are six JSON Schema `type` keywords here and none of them
 *              is bytes, because JSON has no binary scalar. Nothing upstream
 *              says what an environment whose observation is an image or an
 *              audio buffer should publish, and MUST 8.B.4 forbids the obvious
 *              alternative outright: a client sends TEXT frames only, never
 *              binary, so the transport cannot carry it either.
 * we chose:    nothing. There is no bytes kind, and an author who needs one
 *              base64s into an OE_F_STR field and says so in its
 *              `description`. That keeps the schema honest — the wire really
 *              does carry a string — at the cost of a third more bytes.
 * a different implementer might: publish `{"type":"string","format":"binary"}`
 *              or JSON Schema 2020-12's `contentEncoding: "base64"`, which is
 *              the keyword that exists for exactly this. Either is legal and
 *              neither is agreed, so two servers that both "support images"
 *              would need a client written for one of them.
 */
typedef enum {                  /* [SDK] */
    OE_F_STR = 0,
    OE_F_INT,
    OE_F_REAL,
    OE_F_BOOL,
    OE_F_OBJ,
    OE_F_ARR
} oe_fkind;

typedef struct {
    /* [WIRE] The JSON-Schema property key, and the key the validator matches a
     * request's members against, both verbatim. Its Title Case form is on the
     * wire too: `last_note` publishes a title of "Last Note". */
    const char *name;

    /* [SDK] Which of the six `type` keywords the field publishes and which
     * coercion the validator applies. The KEYWORD is on the wire; this enum is
     * our spelling of it and reordering it changes nothing a peer sees. */
    oe_fkind    kind;

    /* [WIRE] JSON TEXT, e.g. "0" / "\"\"" / "false", emitted as the schema's
     * `default` keyword. NULL means: no default, therefore REQUIRED — and
     * `required` is a wire key, so this member decides two of them.
     * Parsed by our own parser inside `oe_server_new`, before the port is
     * taken: a malformed literal is a construction failure that logs the
     * environment, the field and our parser's own message with its byte offset,
     * and `oe_server_new` returns NULL. Never a silent 200 with broken JSON at
     * GET /schema, and never a server that passes `GET /health` while one of
     * its own routes answers 500. (An embedder that builds the document itself
     * with `oe__schema_build` gets the same fault report; the check is that
     * call, made once.) */
    const char *json_default;

    /* [WIRE] The schema's `description` string, verbatim. NULL omits the key.
     * A client that renders a form from GET /schema shows this to a human. */
    const char *description;
} oe_field;

/* [SDK] The sentinel that ends a field table. A table is an array, not a count,
 * so the two can never disagree. */
#define OE_FIELDS_END { NULL, OE_F_STR, NULL, NULL }

/* [SDK] One tool, declared here and DEFINED in section 9. A tool table is the
 * second thing an environment can declare and the shape of one takes a page to
 * teach, so the type is named early — `oe_env` below has to be able to point at
 * it — and taught late, where the doors that publish it can be described in one
 * place. It is a forward declaration and not an opaque handle: section 9 spells
 * the struct out and an author writes one as a `static const` array. */
typedef struct oe_tool oe_tool;

/* =============================================================================
 * 6. Writing an environment
 *
 * One struct and two required functions. That is the whole author contract: an
 * environment is a table and two callbacks, with zero arena tokens, zero
 * malloc, zero free and zero error branches. tests/counter_env.h is the shape,
 * written out in full, and it is a literal port of the Python environment the
 * captured corpus was recorded against.
 *
 * The claim in that sentence is enforced rather than asserted: `tools/check.sh`
 * greps envs/echo.c — the smallest complete environment in the tree — for an
 * allocator token or an arena token and fails the build on either.
 *
 * You declare state_size; the server allocates and ZEROES that many bytes per
 * session and hands you the pointer as `self`. You never malloc and never free,
 * so N concurrent sessions cost you no thought at all. A design where the
 * obvious code is the broken code is a bad design.
 *
 * Callbacks return oe_err. Returning non-OK is how the protocol's
 * EXECUTION_ERROR frame is produced; a void-returning step() would make that
 * frame unreachable and a whole branch of the protocol untestable.
 * ========================================================================== */
typedef struct {                                                  /* [SDK] */
    const char *name;         /* [WIRE] GET /metadata .name — the reference
                               * reports the Python CLASS name here, not the
                               * manifest name, so "CounterEnvironment" is the
                               * right answer and "counter_env" is not. */
    const char *description;  /* [WIRE] GET /metadata .description        */

    /* [WIRE] The name the TASK API answers to: the single element of
     * GET /list_environments, and the name `/{env_name}/splits` is matched
     * against, case-insensitively. NULL means "use `name`".
     *
     * It is a second name and not a second spelling of the first. The reference
     * takes it as an argument to create_app and defaults it to the environment
     * factory's class name, so a server registered as `counter_env` reports
     * `/metadata.name` "CounterEnvironment" and `/list_environments`
     * ["counter_env"] at the same time — and `GET /CounterEnvironment/splits`
     * 404s on that server. Two shipped upstream environments declare a manifest
     * name that disagrees with the one their server registers, which is what
     * makes this worth a member instead of a derivation. */
    const char *task_env_name;

    const char *version;      /* [WIRE] NULL => "1.0.0"                   */
    const char *readme_content;    /* [WIRE] NULL => JSON null            */
    const char *author;            /* [WIRE] NULL => JSON null            */
    const char *documentation_url; /* [WIRE] NULL => JSON null            */

    const oe_field *action_fields;      /* [SDK] OE_FIELDS_END-terminated   */
    const oe_field *observation_fields; /* [SDK] schema only; the bytes we
                                         * emit come from oe_obs, not here  */
    const char     *action_schema_json;      /* [SDK] the one escape hatch: */
    const char     *observation_schema_json; /* [SDK] a literal schema, sent
                                              * verbatim. What it CONTAINS is
                                              * of course [WIRE].            */

    /* [WIRE] The tool table, OE_TOOLS_END-terminated — section 9. NULL means
     * this environment has no tool surface, and every tool method on every door
     * answers exactly what it answered before tools existed. Opt-in per
     * environment is the reference's own model: `mcp_handler`'s -32603
     * "Environment does not support MCP" is a legitimate terminal answer
     * (http_server.py:919-923 for tools/list, :997-1001 for tools/call), it is
     * what envs/echo.c, envs/counter.c and envs/rewards.c say today, and it is
     * what they will keep saying. */
    const oe_tool *tools;

    size_t state_size;        /* [SDK] zeroed per session; may be 0        */

    oe_err (*init)(void *self);                                   /* [SDK] optional */
    oe_err (*reset)(void *self, const oe_json *params, oe_obs *out); /* [WIRE] */
    oe_err (*step)(void *self, const oe_json *action, oe_obs *out);  /* [WIRE] */

    /* [WIRE] YOU write episode_id and step_count here; they are base `State`
     * fields the reference's environments construct too. The two transports
     * then disagree about what a client is shown: GET /state whitelists exactly
     * those two keys and defaults them to null and 0, while the WebSocket
     * `state` message emits everything you wrote. Optional. */
    oe_err (*state)(void *self, oe_json *out);

    void (*fini)(void *self);                                     /* [SDK] optional */

    /* [WIRE] Set this before returning non-OK from a callback. It goes on the
     * wire verbatim as the EXECUTION_ERROR frame's `message`. Borrowed: it must
     * outlive the call, which a string literal or a buffer inside your own
     * `self` block both do. */
    const char *last_error;
} oe_env;

/* =============================================================================
 * 7. Serving
 *
 * EVERY NAME IN SECTIONS 7 AND 8 LINKS. It did not always, and how that was
 * kept honest is worth a paragraph: both sections were declared in full one
 * phase before the socket layer existed, and tools/check.sh rule 18 held the
 * list of names that were declared and not yet defined. Every declared function
 * must either resolve against libopenenv.a or be on that explicit list — and a
 * name that starts resolving while still ON the list fails the build too, so
 * the promise could not go stale in either direction. The list is empty today,
 * which is a line `make check` prints rather than a claim this comment makes.
 *
 * <openenv/embed.h> is the same protocol with no serving layer at all — which
 * is what tests/t_replay.c drives the whole captured corpus through.
 * ========================================================================== */

/* [POLICY] Where our diagnostics go. Levels are ours; nothing here is on the
 * wire. NULL means silence. */
typedef void (*oe_log_fn)(void *ctx, int level, const char *msg);

/* Tagged per member and not at the type level, because the boundary runs
 * THROUGH this struct: nine of the ten members are ours to choose and the
 * tenth is read off the wire by any peer we refuse. A single [POLICY] on the
 * type would average over that, which is the one thing a tag must never do. */
typedef struct {
    /* [POLICY] 0 => 8000. Every container provider maps the container side to
     * 8000 and several refuse any other value, so this default is the
     * deployment contract rather than a preference. */
    uint16_t    port;

    const char *host;   /* [POLICY] NULL => "0.0.0.0" (the observed value)   */

    /* [POLICY] false => simulation mode, the default and what every corpus
     * server but one was captured in. true selects PRODUCTION mode, and the
     * WORD is the reference's own — `ServerMode.PRODUCTION`, an argument to its
     * create_app. It is a deployment selector like `port` above, ours to spell
     * as a bool where a different implementer might pick an enum or an env var;
     * what it SELECTS is not ours at all. Production mode removes /reset, /step
     * and /state — the three `simulation_only` rows of src/proto/routes.c — so
     * that a request to one is the generic 404, decided before the method check
     * (a POST /reset, the correct verb, is still a 404 and not a 405), and
     * GET /openapi.json omits those three from `paths`. WS /ws is untouched, so
     * the transport an episode runs on survives and only the stateless HTTP
     * mirror goes. It is a PARAMETER and never a field on oe_env or a global:
     * two servers in one process may run different modes. */
    bool        production;

    /* [WIRE] 0 => 8. It is not merely a budget: the number is interpolated into
     * the CAPACITY_REACHED frame's message AND emitted as its `max_sessions`
     * key, so a peer refused by a full server reads this value off the wire.
     * Change it and Python notices — which is exactly what the tag means. */
    int         max_sessions;

    /* [POLICY] 0 => 64. Deliberately distinct from and larger than
     * max_sessions: an idle socket that never sent a byte is not a session.
     * Unlike its neighbour above, this number appears in no frame. */
    int         max_connections;

    bool        trace;   /* [POLICY] dump every frame, both directions       */
    oe_log_fn   log;     /* [POLICY] NULL means silence                      */
    void       *log_ctx; /* [POLICY] handed back to `log` untouched          */

    /* [POLICY] default true for the shipped binaries; false leaves
     * SIGTERM/SIGINT/SIGPIPE untouched, which an embedder needs.
     *
     * AT MOST ONE SERVER PER PROCESS MAY ARM THE HANDLERS. A signal handler
     * takes no argument, so the pipe it writes to is a single file-scope
     * descriptor; a second server asking for handlers is REFUSED rather than
     * quietly taking them over, and simply runs without them. oe_serve_stop()
     * needs no signal and works for every server in the process, so that is the
     * portable way to stop the second one. */
    bool        install_signals;

    /* [POLICY] NULL => we use our own self-pipe. A plain int and not
     * sig_atomic_t, because that type needs <signal.h> and an installed header
     * may not include one.
     *
     * SO IT IS POLLED, NOT SIGNALLED, and the type is the reason: C99 7.14.1.1
     * permits a signal handler to assign only to a `volatile sig_atomic_t`, and
     * this is not one. Set it from the thread that calls oe_server_poll — it is
     * read once per loop pass, and the loop wakes at least every 200 ms while
     * this is non-NULL so that it is noticed promptly. To stop the server FROM
     * a signal handler, call oe_serve_stop(), which is async-signal-safe and
     * exists for exactly that. */
    const volatile int *stop;
} oe_serve_opts;

typedef struct oe_server oe_server;                               /* [SDK] */

oe_err oe_serve(const oe_env *env, const oe_serve_opts *opts);    /* [SDK] blocks */

/* [SDK] Async-signal-safe. It takes the handle rather than nothing, because a
 * void-parameter stop() implies a file-scope pipe, which breaks the moment an
 * embedder runs two servers in one process. */
void oe_serve_stop(oe_server *s);

/* The parts oe_serve is made of, for a caller who already owns a main loop.
 * Plain ints and shorts, never `struct pollfd`: naming an undeclared struct in
 * a prototype introduces a NEW incomplete type at prototype scope and breaks
 * every caller that passes a real one. */
/* [SDK] Build a server without running it. One of the three things you own. */
oe_server *oe_server_new(const oe_env *env, const oe_serve_opts *opts, oe_err *st);
int    oe_server_fds(oe_server *s, int *fds, short *events, int cap);          /* [SDK] */
/* [SDK] Advance the server by whatever the descriptors above just reported. */
oe_err oe_server_tick(oe_server *s, const int *fds, const short *revents, int n);
oe_err oe_server_poll(oe_server *s, int timeout_ms);          /* [SDK] polls internally */
void   oe_server_free(oe_server *s);                              /* [SDK] */

/* [SDK] main() for an environment binary: four flags plus a `healthcheck`
 * subcommand, so a FROM-scratch container with no shell can still HEALTHCHECK
 * itself by re-executing its own binary. */
int oe_main(int argc, char **argv, const oe_env *env);

/* =============================================================================
 * 8. The client
 *
 * Deliberately a mirror of section 4: oe_result is oe_obs with const pointers,
 * the same four keys read instead of written.
 *
 * STRICT LOCK-STEP, which is the whole shape of it: one request frame, then
 * exactly one response frame. There is no pipelining, no correlation id and no
 * server-initiated message in OpenEnv, so there is nothing here to poll, no
 * callback to register and no state machine to drive. Every call below is that
 * one sentence with a different `type` in it, and it blocks until the answer
 * arrives or the deadline in oe_client_opts expires.
 *
 * AN ERROR FRAME IS NOT A FAILED CALL. The server answered, so the return is
 * OE_OK and `out->error` is which of the seven codes it said. Branch on that
 * code, never on the message, and treat CAPACITY_REACHED, FACTORY_ERROR and
 * SESSION_ERROR as terminal: the socket is already closing, and every later
 * call on this handle answers OE_EOF rather than dialling again behind your
 * back. src/client/README.md is the two-page version.
 *
 * A HANDLE LEFT IDLE IS DROPPED, AND THIS IS THE FAILURE YOU WILL ACTUALLY HIT.
 * The reference server pings at 20 s and closes at 40 s (uvicorn's stock
 * `ws_ping_interval` and `ws_ping_timeout`; measured against it — a step at 30 s
 * idle is OE_OK, the same step at 42 s is OE_EOF with "keepalive ping timeout").
 * The Pong this client owes is written only while a call is in flight, because
 * lock-step means there is no background task to write it. And OpenEnv has no
 * session id, so a reconnect is a NEW environment instance: the rollout is lost,
 * not delayed.
 *
 * So call something inside forty seconds. If your think time is longer than
 * that — an LLM in the loop, an optimiser step between episodes — put
 * oe_client_pump() in it; that is the whole of what it is for.
 *
 * ONE HANDLE, ONE THREAD. An oe_client is single-thread-confined: every call on
 * a given handle must come from one thread, and two calls on one handle must
 * never overlap. This is not a lock that could be added later — the handle IS a
 * single socket fd, three arenas reset out from under you at the top of almost
 * every call, one read buffer grown and moved between reads, and a `dead` latch
 * (src/client/client.c:379), all mutated with no synchronisation. Two threads
 * sharing one handle interleave read/write on the same fd and reset an arena
 * while the other is still reading its result: a data race, not a slow path.
 * What IS safe is a handle PER thread — the library keeps no process-global
 * mutable state, so N threads each holding their own oe_client, each dialled to
 * their own server, run without interference. That is the shape for parallel
 * rollouts: one connection, one environment instance, one thread, N times over.
 * ========================================================================== */
typedef struct oe_client oe_client;                               /* [SDK] */

typedef struct {                                                  /* [POLICY] */
    int connect_timeout_ms;   /* 0 => 10000 */
    int call_timeout_ms;      /* 0 => 60000 */
    int health_wait_ms;       /* 0 => 30000 */
} oe_client_opts;

typedef struct {                /* [WIRE] */
    const oe_json *observation; /* the INNER object                          */
    oe_reward      reward;      /* TOP LEVEL. Never inside observation — two
                                 * shipped upstream environments read it from
                                 * the wrong place and always see the default. */
    bool           done;        /* top level, same reason                     */
    const oe_json *metadata;    /* NULL when the server omitted the key       */
    oe_wserr       error;       /* != OE_WSERR_NONE when the frame was an
                                 * error frame; branch on this, not on the
                                 * message, which is prose.                   */
    const char    *message;
} oe_result;

/* [SDK] WHY A URL WILL NOT BE DIALLED, WHICH IS NOT THE SAME QUESTION AS
 * WHETHER THE SERVER IS UP. Both refusals arrive at `oe_client_open` and
 * `oe_client_wait_healthy` as OE_EUSAGE, and one of them is permanent: this
 * library links no TLS library and never will silently downgrade to `http://`,
 * so `https://` and `wss://` are a LIMIT OF OURS and not a fact about the peer.
 * A caller that cannot tell the two apart reports "the server never became
 * healthy" for a URL nothing ever dialled, which is what this enum exists to
 * stop. Ask before dialling, or after any OE_EUSAGE; it opens no socket, reads
 * no clock and answers the same thing every time. */
typedef enum {                  /* [SDK] */
    OE_URL_OK = 0,     /* oe_client_open will attempt it                     */
    OE_URL_NO_TLS,     /* https:// or wss://: no TLS here. Put a reverse
                        * proxy in front — docs/PACKAGING.md section 5, and
                        * the reference's own Spaces provider does exactly
                        * this (hf_sandbox_provider.py:286-292)              */
    OE_URL_MALFORMED   /* every other reason: a query string, credentials,
                        * a control byte, no host, a port out of range       */
} oe_url_verdict;

/* [SDK] Never OE_URL_OK for a URL `oe_client_open` would answer OE_EUSAGE for,
 * and never anything else for one it would dial. NULL is OE_URL_MALFORMED. */
oe_url_verdict oe_client_url_verdict(const char *base_url);

/* [WIRE] Poll GET {base}/health until it answers 200. The body is NOT
 * inspected: the one dependency-free reference server in the upstream tree
 * answers {"status":"ok"} rather than {"status":"healthy"} and real clients
 * still drive it, which is evidence about what the contract actually is.
 *
 * OE_EUSAGE here means NOTHING WAS EVER DIALLED — the URL was refused before a
 * socket was opened — and oe_client_url_verdict() says which refusal it was.
 * A server that is merely down is OE_ETIMEDOUT. */
oe_err oe_client_wait_healthy(const char *base_url, int timeout_ms);

/* [WIRE] base -> ws: strip trailing '/', http->ws, https->wss, a bare host
 * becomes ws://, then append the literal "/ws". No query parameters, ever.
 *
 * On failure *out is NULL and everything the attempt allocated is already
 * released, so `if (e != OE_OK) return;` leaks nothing — which also means there
 * is no handle to carry a sentence, and the return value is the whole
 * diagnosis: OE_EUSAGE for a base URL this client will not dial, OE_EIO for a
 * connection that failed, OE_ETIMEDOUT for a peer that did not finish the
 * handshake, OE_EPROTO for an answer that was not a valid 101.
 *
 * OE_EUSAGE IS THE ONE THAT NEEDS A SECOND QUESTION, because it covers both a
 * URL that is wrong and a URL this library is not able to speak to at all:
 * oe_client_url_verdict() separates them, and it is the whole reason that
 * function exists. */
oe_err oe_client_open(const char *base_url, const oe_client_opts *opts, oe_client **out);

/* The four episode calls. An ERROR FRAME IS NOT A FAILED CALL: the return is
 * OE_OK and `out->error` says which of the seven codes arrived. A non-OK return
 * means no answer arrived at all, and oe_client_error() carries the sentence.
 * The two `_raw` forms take the `data` object as JSON text; it is parsed and
 * re-encoded, so it must be valid JSON. */
oe_err oe_client_reset(oe_client *c, const oe_json *params, oe_result *out); /* [WIRE] */
oe_err oe_client_step(oe_client *c, const oe_json *action, oe_result *out);  /* [WIRE] */
oe_err oe_client_reset_raw(oe_client *c, const char *json, oe_result *out);  /* [SDK] */
oe_err oe_client_step_raw(oe_client *c, const char *json, oe_result *out);   /* [SDK] */

/* [WIRE] `{"type":"state"}` — no data key, and the WebSocket answers the FULL
 * state dump where GET /state whitelists two fields (WART-05). These two have
 * no oe_result to report a code in, so a server that answers with an error
 * frame is OE_EVALID with the code and message in oe_client_error(). */
oe_err oe_client_state(oe_client *c, const oe_json **out);
/* [SDK] One of the thirteen HTTP routes, on a connection of its own — the
 * WebSocket is upgraded and is no longer an HTTP connection. Only a 200 is
 * parsed: a non-2xx is not assumed to be JSON (MUST 8.B.19) and is OE_EVALID
 * with the status in oe_client_error(). */
oe_err oe_client_get(oe_client *c, const char *path, const oe_json **out);

/* [WIRE] Answer the peer's heartbeat without making a call. Wait up to
 * `timeout_ms` for an inbound frame (0 = look at what has already arrived and
 * return), reply to every Ping in it, and return.
 *
 *   OE_OK      nothing was owed, or everything owed has been said
 *   OE_EOF     the peer closed while we were idle; the handle is finished
 *   OE_EPROTO  the peer sent a DATA frame, which in a lock-step protocol with
 *              no server-initiated messages means this is not an OpenEnv server
 *   OE_EIO / OE_ETIMEDOUT / OE_ENOMEM as everywhere else
 *
 * IT IS THE ONE CALL THAT DOES NOT OBEY THE MEMORY RULE, deliberately: the last
 * result is still live afterwards, because a keepalive that invalidated the
 * observation you are thinking about would be unusable in the loop it exists
 * for. See the idle paragraph in this section's banner for why you need it. */
oe_err oe_client_pump(oe_client *c, int timeout_ms);

/* [WIRE] Sends {"type":"close"} and awaits nothing: it is the single message
 * the reference answers with silence. */
void oe_client_close(oe_client *c);

/* [SDK] Results are borrowed and die at your next call on this handle. Strings
 * are copied out of the socket buffer at parse time, so holding this arena is
 * enough to hold a result.
 *
 * IT IS ALSO WHERE YOU MAY BUILD THE NEXT REQUEST. A request is composed and
 * sent before this arena is reclaimed, so
 *
 *     oe_json *a = oe_json_obj(oe_client_arena(c));
 *     oe_obj_set_int(a, "amount", 1);
 *     oe_client_step(c, a, &res);
 *
 * is correct, and so is passing part of the last observation straight back. The
 * value dies with everything else the moment the answer arrives — which is the
 * memory rule, unchanged: everything this library hands you dies at your next
 * call on that handle. Need it to outlive that? oe_json_dup(v, your_arena). */
oe_arena   *oe_client_arena(oe_client *c);
const char *oe_client_error(const oe_client *c);

/* =============================================================================
 * 9. Tools: the agent half of the dual API boundary
 *
 * A tool table is the second thing an environment can declare, and it is the
 * SAME const-table trick as oe_field: no registry, no decorator, no
 * reflection. Declaring two tools costs a dozen lines and writes no arena
 * token — the bar `tools/check.sh` rule 10 already holds envs/echo.c to, and
 * the one an environment with tools is written to meet. `envs/echo_tools.c` is
 * that environment, whole and runnable, and it is the answer to "what does this
 * look like all together": two tools, 88 lines, zero arena tokens.
 *
 * WHAT IS ABSENT, and the absence is the lesson: no capability negotiation, no
 * initialize, no session, no cursor, no outputSchema, no annotations, no
 * content blocks, no pagination. The whole of a tool is a name, a sentence, an
 * argument schema and a function. A reader who has been told for years that MCP
 * is a large protocol meets ELEVEN wire keys, and here they are — three for a
 * row, one for the array, two for a call's request, three for its answer, two
 * for its failure:
 *
 *     name  description  input_schema/inputSchema      a row
 *     tools                                            the array
 *     tool_name  arguments                             the request
 *     result  error                                    the answer
 *     error_type  message                              inside `error`
 *
 * That is the whole vocabulary; `grep -n OE_TK_ src/proto/tool.h` in the source
 * tree is the same list and is where the definition lives. It is the same
 * lesson section 4 teaches about Gym, applied to the thing everyone assumes is
 * complicated.
 *
 * WHAT AN AUTHOR TYPES TO EXERCISE THE TRAINER HALF, since the routes alone are
 * not enough to build a request. The two actions and their answers:
 *
 *     {"action":{"type":"list_tools"}}
 *       -> {"observation":{"metadata":{},"tools":[ …the rows above… ]},…}
 *     {"action":{"type":"call_tool","tool_name":"echo_message",
 *                "arguments":{"message":"hi"}}}
 *       -> {"observation":{"metadata":{},"tool_name":"echo_message",
 *            "result":"hi","error":null},"reward":…,"done":…,…}
 *
 * A failure replaces `result` with null and fills `error` with
 * `{"error_type":…,"message":…}`. The agent door asks the same two questions as
 * JSON-RPC `tools/list` and `tools/call`, and answers `result` bare.
 *
 * ONE SPELLING PER DOOR, AND IT IS A MEASUREMENT RATHER THAN A PREFERENCE.
 * The trainer door — `{"type":"step"}` on /ws, POST /step — publishes a tool's
 * argument schema under `input_schema`; the agent door — POST /mcp, WS /mcp,
 * `{"type":"mcp"}` on /ws — publishes the same schema under `inputSchema`.
 * Both spellings are the reference's own, from code with no third-party library
 * in it: `mcp_types.py:179-195` is the model the step door serialises, and
 * `http_server.py:945-958` hand-writes the camelCase one.
 *
 * What makes the distinction load-bearing is the reference's own agent-side
 * converter. `llm_client.py:462-463` reads `inputSchema` and has NO snake_case
 * fallback, so an agent handed the trainer door's payload is told
 * `parameters: {"type":"object","properties":{},"required":[]}` — that every
 * tool takes no arguments — and the model then calls them with none. Spell it
 * for the door you are answering, or the agent never learns the arguments.
 * ========================================================================== */

/* [WIRE] ToolErrorType — five strings, a CLOSED set, from OpenEnv's own
 * `mcp_types.py:198-205` and not from any library it imports. A conforming
 * client may switch on it exhaustively. */
typedef enum {                  /* [WIRE] */
    OE_TOOLERR_NONE = 0,       /* not a failure; no error object is emitted   */
    OE_TOOLERR_EXECUTION,      /* "execution_error"  the tool ran and failed  */
    OE_TOOLERR_INVALID_ARGS,   /* "invalid_args"     YOURS ALONE: the
                                *                    framework never raises it,
                                *                    because nothing here
                                *                    validates `arguments`
                                *                    (GAP-21). The reference
                                *                    emits it from pydantic on
                                *                    a path we do not have; if
                                *                    you want those bytes, your
                                *                    handler must check and
                                *                    call oe_tool_fail         */
    OE_TOOLERR_TRANSPORT,      /* "transport_error"  we never emit this       */
    OE_TOOLERR_NOT_FOUND,      /* "tool_not_found"   the framework's, not
                                *                    yours: it is the answer
                                *                    for a name that is not in
                                *                    the table, and no handler
                                *                    ever ran                 */
    OE_TOOLERR_TIMEOUT         /* "timeout"          we never emit this       */
} oe_toolerr;

/* [WIRE] The five spellings, verbatim, as the `error_type` member of a
 * ToolError object. OE_TOOLERR_NONE answers "" — it is not a sixth string, it
 * is the absence of the whole object — and a value from outside the enum
 * answers "" too, because a logger must not be the thing that crashes. */
const char *oe_toolerr_name(oe_toolerr type);

/* What a tool handler fills in. It mirrors `oe_obs`: the framework zeroes it
 * and pre-creates the result before your handler runs, every setter is safe on
 * an exhausted arena, and there is no error branch in author code.
 *
 * A NOTE ON THE THREE MEMBERS YOU DO NOT ASSIGN. `result`, `error` and
 * `message` are what the eight functions below write, and they are visible
 * rather than hidden because the host reads them out of here the instant your
 * handler returns — an opaque handle would only be this struct with a lookup in
 * front of it. Read them if you like; write them through the setters, which is
 * the only way that keeps the copy and the arena straight. */
typedef struct {                /* [WIRE] */
    /* READ-ONLY, set by the framework before your handler runs.
     *
     * THIS BOOL IS THE DUAL API BOUNDARY, AND IT IS MEASURED. On the trainer
     * door a tool call is a step: step_count moves and the answer carries
     * `reward` and `done`. On the agent door it is not.
     *
     * THE NUMBERS THAT FOLLOW ARE THE REFERENCE'S, NOT THIS LIBRARY'S. One
     * WebSocket, one environment instance, eleven frames with `episode_id`
     * constant across all of them: two tool calls on the trainer door moved
     * step_count 0->1->2, and two more on the agent door left it at 2. The
     * agent door's answer is a bare JSON-RPC result with nowhere to put a
     * reward, which is the reference's shape and not our omission.
     *
     * OURS READS 0, 0, 1, 1, 1 OVER THE SAME SCRIPT, and the difference is not
     * this bool. Discovery runs no handler here — `list_tools` is answered from
     * the const table without ever reaching `env->step` — so asking what tools
     * exist advances nothing, where on the reference it is a step like any
     * other. That is divergence 7 in docs/NOT-THE-PROTOCOL.md and the only
     * place the tool vocabulary makes a trainer's number differ. The asymmetry
     * this bool describes is identical on both. */
    bool stepwise;

    /* You fill these. HONOURED ONLY WHEN `stepwise`. */
    oe_reward reward;
    bool      done;

    /* The tool's return value, JSON null until a setter replaces it. Any JSON
     * value is legal, because the reference's is: `{"jsonrpc":"2.0","id":2,
     * "result":42}` is a complete tools/call answer. */
    oe_json *result;

    /* The failure channel. `error != OE_TOOLERR_NONE` is what makes a call a
     * failure — on the agent door it becomes a JSON-RPC `error` member, on the
     * trainer door the observation's `error` object. `message` is the copy
     * oe_tool_fail took, or NULL if the arena had nothing left to copy into:
     * the CODE is what a client branches on, and the sentence is prose. */
    oe_toolerr  error;
    const char *message;
} oe_tool_out;

/* The result setters. Seven functions, one value: each REPLACES whatever the
 * result was, and the default is null. Count them below — the failure channel
 * is `oe_tool_fail`, documented separately, and it is not one of these because
 * it never touches `result` at all. Containers come back empty and remember
 * their arena, so an author still never types one — and a container returned on
 * an exhausted arena is NULL, which every setter in section 3 already
 * tolerates, so there is still no error branch to write. */
void     oe_tool_null(oe_tool_out *out);                          /* [SDK] */
void     oe_tool_bool(oe_tool_out *out, bool v);                  /* [SDK] */
void     oe_tool_int(oe_tool_out *out, int64_t v);                /* [SDK] */
void     oe_tool_real(oe_tool_out *out, double v);                /* [SDK] */
void     oe_tool_str(oe_tool_out *out, const char *v);       /* [SDK] copies */
oe_json *oe_tool_obj(oe_tool_out *out);    /* [SDK] empty object, fill and
                                            *       forget                   */
oe_json *oe_tool_arr(oe_tool_out *out);                           /* [SDK] */

/* [SDK] The failure channel. `message` is COPIED — so a buffer on your stack is
 * fine — and goes on the wire verbatim. A handler that calls this and then
 * returns OE_OK still fails: the error wins, because a tool that reports a
 * failure and a value has reported a failure. Calling it with OE_TOOLERR_NONE
 * is how you take a failure back, and it is the only way. */
void     oe_tool_fail(oe_tool_out *out, oe_toolerr type, const char *message);

/* One tool. Terminate the table with OE_TOOLS_END.
 *
 * Tagged per member, because the boundary runs THROUGH this type exactly as it
 * runs through `oe_field`: two of the five are copied onto the wire verbatim,
 * two exist to build a third thing that is, and the last is the function whose
 * return value the peer receives. A tag on the type would average over that,
 * which is the one thing a tag must never do.
 *
 * A COMPLETE TOOL, WHICH IS THE WHOLE API IN ONE SCREEN:
 *
 *     static oe_err t_echo(void *self, const oe_json *args, oe_tool_out *out)
 *     {
 *         (void) self;
 *         oe_tool_str(out, oe_obj_get_str(args, "message", ""));
 *         return OE_OK;
 *     }
 *     static const oe_field ECHO_ARGS[] = {
 *         { "message", OE_F_STR, NULL, "The message to echo back" },
 *         OE_FIELDS_END
 *     };
 *     static const oe_tool ECHO_TOOLS[] = {
 *         { "echo_message", "Echo back the provided message.",
 *           ECHO_ARGS, NULL, t_echo },
 *         OE_TOOLS_END
 *     };
 *
 * `args` is the raw arguments object and NOTHING VALIDATED IT. We publish an
 * `inputSchema` and enforce none of it, because that is what the branch we
 * emit does: a declared `integer` accepted `"seven"` on the reference and the
 * tool ran. Every getter in section 3 takes a fallback, so the author-facing
 * cost of that is zero. GAP-21 argues it and names the four inputs the
 * reference refuses and we accept.
 *
 * WHAT BOOT REFUSES, since it is the only place a tool table is checked: a row
 * with a `name` and no `call` (it would publish a tool no peer can call without
 * getting a 500), and two rows with the same `name` (the second is published
 * and unreachable). `oe_serve` logs the tool by name and returns OE_EUSAGE for
 * either, because the table is const and neither will fix itself later. */
struct oe_tool {
    /* [WIRE] as published, exact bytes.
     *
     * THE REFERENCE RESERVES FOUR NAMES AND WE DO NOT. `RESERVED_TOOL_NAMES =
     * {reset, step, state, close}` (`mcp_types.py:316`) is checked when a
     * Python environment is CONSTRUCTED (`mcp_environment.py:336-340, :365-368`)
     * and never by the dispatcher that serves it, so it is an SDK rule rather
     * than a wire one and a tool called `step` is refused there and accepted
     * here. Nothing on any door collides — the four are HTTP routes and
     * WebSocket message types, and a tool name is a value inside an action or
     * inside `params`, never a route — so the difference costs a peer nothing.
     * It is recorded because it is the one upstream tool-table rule this
     * implementation skips, and an unmarked skip is indistinguishable from an
     * oversight. */
    const char *name;
    const char *description;       /* [WIRE] NULL => "", never an omitted key
                                    * — http_server.py:951 `or ""`           */
    const oe_field *args;          /* [SDK] the SAME table an action uses;
                                    * it generates the argument schema. NULL
                                    * publishes `{}`, the schema that says
                                    * nothing, which is what the reference
                                    * publishes for a tool with no parameters */
    const char *args_schema_json;  /* [SDK] the per-tool escape hatch, and the
                                    * only way to publish a schema this
                                    * generator cannot produce. It wins over
                                    * `args` when both are set.              */
    oe_err (*call)(void *self, const oe_json *args, oe_tool_out *out); /* [WIRE] */
};

/* [SDK] The sentinel that ends a tool table, exactly as OE_FIELDS_END ends a
 * field table: an array, not a count, so the two can never disagree. */
#define OE_TOOLS_END { NULL, NULL, NULL, NULL, NULL }

#ifdef __cplusplus
}
#endif

#endif /* OPENENV_OPENENV_H */
