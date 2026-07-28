/* =============================================================================
 * schema.h — GET /schema: a const field table in, one JSON Schema document out.
 *
 * WHAT THIS IS      The whole of OpenEnv's typing story. `GET /schema` is the
 *                   only machine-readable channel by which a non-Python client
 *                   can learn what an action looks like, and this file is what
 *                   produces it: three sub-objects — `action`, `observation`,
 *                   `state` — built from `oe_env.action_fields` and
 *                   `oe_env.observation_fields`, which are this project's
 *                   entire substitute for Pydantic. A FOURTH model comes out
 *                   of the same generator and goes somewhere else entirely: a
 *                   tool's argument schema, published as `input_schema` on the
 *                   trainer door and `inputSchema` on the agent door. The
 *                   second consumer cost four parameters and no new field
 *                   code, which is the last section of this header.
 * WHAT THIS IS NOT  A JSON Schema library, and not a validator. It emits one
 *                   dialect — the subset pydantic 2.13 emits for a flat model
 *                   of scalars — and it checks nothing about a request. The
 *                   validator that turns the SAME table into pydantic-shaped
 *                   422 bodies is validate.c; the two read one table so they
 *                   cannot describe different types.
 * READ THIS AFTER   include/openenv/openenv.h section 5, which is the field
 *                   table as an environment author meets it, and
 *                   src/proto/encode.c, which is the other half of the
 *                   question: that file says what a value looks like on the
 *                   wire, this one says what its TYPE looks like.
 * KEY FACT          A pydantic schema object obeys TWO key-ordering regimes at
 *                   once, and reproducing one of them is not enough:
 *
 *                     schema KEYWORDS are ASCII-sorted
 *                         additionalProperties < anyOf < default < description
 *                         < minimum < properties < required < title < type
 *                     object MEMBERS are in DECLARATION order
 *                         inside `properties`, and nowhere else
 *
 *                   pydantic's `_sort_recursive` sorts the keys of every dict
 *                   it walks EXCEPT the one whose parent key is "properties".
 *                   So `{"additionalProperties":...,"properties":...,"title":
 *                   ...,"type":...}` is sorted while `{"metadata":...,"total":
 *                   ...,"last_note":...}` inside it is not. A generator that
 *                   sorts everything and a generator that sorts nothing are
 *                   both wrong, and both look right.
 * EVIDENCE          Corpus case 2 (`GET /schema`, 1468 bytes) in
 *                   tests/fixtures/reference-corpus.json is the oracle, and
 *                   tests/t_schema.c diffs this file's output against it one
 *                   sub-object at a time. docs/evidence/REFERENCE-NOTES.md
 *                   records the probes behind the two shapes the corpus does
 *                   not contain (a required field, and the `$defs`/`const`
 *                   forms we do not emit).
 *
 * THE DOCUMENT, WHOLE, SO THE FUNCTIONS BELOW HAVE SOMETHING TO POINT AT:
 *
 *     {"action":      { ...the environment's action model...      },
 *      "observation": { ...the environment's observation model... },
 *      "state":       { ...the base State, always, for every env... }}
 *
 * and one model looks like this — the corpus's `action`, re-wrapped:
 *
 *     {"additionalProperties":false,
 *      "properties":{"metadata":{...},      <- the PROTOCOL's field, injected
 *                    "amount":{"default":1,"title":"Amount","type":"integer"},
 *                    "note":{"default":"","title":"Note","type":"string"}},
 *      "title":"CounterAction",
 *      "type":"object"}
 *
 * Three things in that shape are decisions and not formatting:
 *
 *   `required` IS ABSENT, not empty. pydantic omits the keyword entirely when
 *   every field has a default, and `"required":[]` is a different document. The
 *   set is DERIVED from `json_default == NULL` — one fact, one encoding, no way
 *   for a table to contradict itself.
 *
 *   `metadata` LEADS, and the author did not declare it. It belongs to OpenEnv,
 *   it is declared on the reference's base `Action`, and a pydantic dump puts
 *   base-class fields before subclass fields. The observation model gets three
 *   such fields — `done`, `reward`, `metadata` — for the same reason and in
 *   that order.
 *
 *   `title` is the MODEL CLASS name, which is the only place a type name
 *   reaches the wire, and C has no class names. See GAP-13 at the derivation.
 *
 * BUILD IT ONCE. The answer depends only on a const table, so it can never
 * change while the process runs: the server builds it at startup into the
 * permanent arena and memcpy's the same bytes forever. This file has no cache
 * of its own and cannot have one — src/proto/ owns no writable file-scope
 * memory (tools/check.sh rule 14), so "once" is the caller's word, not ours.
 *
 * WHY THESE FUNCTIONS RETURN oe_err WHEN encode.c's RETURN void. An encoder's
 * input is an oe_obs the server just built, so the only thing that can go wrong
 * is memory, and one oe_jw_finish reports it. This file's input includes
 * `json_default` — JSON written by a human, in a string literal, that nothing
 * has ever parsed. A bad escape in it would otherwise produce a 200 with a
 * broken body at GET /schema, which is the worst possible failure mode: the
 * conformance validator reports "not JSON" and the author has no idea which
 * field. So every literal is parsed by our own parser here, the fault names the
 * environment and the field, and the server refuses to bind.
 * ========================================================================== */
#ifndef OE_PROTO_SCHEMA_H
#define OE_PROTO_SCHEMA_H

#include "openenv/openenv.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* [SDK] The longest field name, and the longest environment name, this
 * generator will render a title for. A name is a C string literal in the
 * author's own binary, not bytes off a socket, so this is not a defence
 * against an attacker — it is what lets the Title Case derivation run in a
 * fixed stack buffer instead of an allocation, and it is what turns a
 * pathological name into one named boot failure rather than a silent
 * truncation on the wire. */
#define OE_SCHEMA_NAME_MAX ((size_t) 128)

/* =============================================================================
 * When a field table is wrong
 *
 * Six ways, and every one of them is a mistake in an environment author's
 * source rather than anything a peer did. None of them can happen after boot:
 * the table is const, so a table that built one document builds it forever.
 * The last two are about the TOOL table rather than a field table, and they are
 * here because `oe_serve` refuses to bind for any of the six.
 * ========================================================================== */
typedef enum {                  /* [SDK] */
    OE_SCHEMA_FAULT_NONE = 0,

    /* `json_default` is not JSON. `diag` carries our parser's CPython-shaped
     * message and the byte offset within the literal. */
    OE_SCHEMA_FAULT_BAD_DEFAULT,

    /* `action_schema_json` / `observation_schema_json` — the escape hatch — is
     * not JSON at all (`diag` says where), or is JSON that is not an object
     * (`diag` is empty, because nothing is wrong with the SYNTAX). */
    OE_SCHEMA_FAULT_BAD_LITERAL,

    /* A name is longer than OE_SCHEMA_NAME_MAX. */
    OE_SCHEMA_FAULT_NAME_TOO_LONG,

    /* An environment with no `name`, or a field row with an empty one. The
     * table ends at the first row whose `name` is NULL (OE_FIELDS_END), so an
     * EMPTY name is a typo and not a terminator. */
    OE_SCHEMA_FAULT_NO_NAME,

    /* A tool row with a `name` and no `call`. This one is not about a document
     * at all, which is why it arrived last: writing a `tools/list` row needs
     * the name, the description and the schema, so a half-declared tool builds
     * both documents perfectly and publishes itself on all five doors. The
     * first peer to CALL it then gets a non-OK return out of the middle of the
     * protocol — `SESSION_ERROR` on `/ws`, which is terminal, or a 500 — from
     * one unauthenticated frame, repeatably. It is a boot fault because the
     * table is const: a row with no handler will never grow one. */
    OE_SCHEMA_FAULT_NO_HANDLER,

    /* Two tool rows with the same `name`. The quiet version of the one above:
     * `oe__tool_find` returns the first match, so the second row is published
     * by `tools/list` and can never be reached by `tools/call`. Nothing
     * crashes and no peer sees an error — which is exactly why it is worth
     * refusing at boot, where the author is still looking. */
    OE_SCHEMA_FAULT_DUPLICATE_NAME
} oe_schema_fault_kind;

/* [SDK] Everything the server needs to name the mistake in one log line:
 *
 *     counter: field "amount": default "1,": Expecting value: line 1 column 2
 *     echo_tools: tool "bump": field "amount": default "1,": Expecting value…
 *
 * All three strings are BORROWED from the const table, which outlives the
 * process, and the struct contains no pointer into anything we allocated — so
 * reporting the fault works even when the fault is that memory ran out. */
typedef struct {                /* [SDK] */
    oe_schema_fault_kind kind;
    const char          *env_name;   /* oe_env.name, or NULL if that is unset  */
    /* oe_tool.name, or NULL when the fault is not inside a tool's argument
     * schema. It is stamped by the tool writer on its way out rather than
     * threaded down: an environment with eight tools and one typo needs to be
     * told which tool, and the field writer beneath has no business knowing
     * that tools exist. */
    const char          *tool_name;
    const char          *field_name; /* NULL when the fault is not a field's   */
    oe_json_diag         diag;       /* meaningful for the two JSON faults     */
} oe_schema_fault;

void        oe__schema_fault_init(oe_schema_fault *f);          /* [SDK] */
const char *oe__schema_fault_name(oe_schema_fault_kind kind);   /* [SDK] */

/* =============================================================================
 * The document
 * ========================================================================== */

/* [WIRE] The whole `GET /schema` body, appended to `out`. This is the call the
 * server makes once, at startup, with the permanent arena:
 *
 *     oe_buf         *b = oe_buf_new(perm);
 *     oe_schema_fault f;
 *     oe_err          e = oe__schema_build(env, perm, b, &f);
 *     if (e != OE_OK) { log(f); refuse to bind; }
 *
 * `a` is where the `json_default` literals are parsed. It may be the same arena
 * `out` grew from, or a scratch one that is reset the moment this returns:
 * nothing from the parse survives the call, because every parsed default has
 * already been written out as bytes.
 *
 * Returns OE_OK, or: OE_EJSON / OE_EVALID / OE_EUSAGE with `*fault` filled in
 * (a mistake in the field table — see oe_schema_fault_kind), or whatever
 * oe_jw_finish reports (OE_ENOMEM for an exhausted arena; OE_EUTF8 for a name
 * or description that is not valid UTF-8). An arena that refuses in the middle
 * of parsing a default reports that field too, with `diag` naming memory rather
 * than syntax. On any non-OK return `out` holds a prefix and must be discarded
 * — which is what refusing to bind does anyway. `*fault` is initialised on
 * entry, and `fault` may be NULL if the caller only wants the code. */
oe_err oe__schema_build(const oe_env *env, oe_arena *a, oe_buf *out,
                        oe_schema_fault *fault);

/* =============================================================================
 * The three sub-objects
 *
 * Exported for two reasons. tests/t_schema.c diffs them against the corpus ONE
 * AT A TIME, so a failure says "the observation schema disagrees at byte 214"
 * rather than "1468 bytes disagree"; and /openapi.json needs the same two model
 * objects inside its `components.schemas`, from the same generator, so the two
 * documents cannot describe different types.
 *
 * Each appends exactly one JSON value to a writer the caller opened. Contrast
 * encode.c, whose HTTP and WebSocket halves refuse to share a body: there, the
 * reference genuinely has two code paths that disagree. Here it has ONE —
 * `self.action_cls.model_json_schema()` and
 * `self.observation_cls.model_json_schema()` are the same function called
 * twice — so this file has one function called twice too. Fidelity decides the
 * shape of the code in both places; it just decides differently.
 *
 * Both model writers initialise `*fault` on entry and report exactly what
 * oe__schema_build reports. Neither closes anything the caller opened: each
 * appends one value and returns.
 * ========================================================================== */

/* [WIRE] The `action` model: the injected `metadata` field, then the author's
 * action fields in declaration order. */
oe_err oe__schema_write_action(oe_jw *w, const oe_env *env, oe_arena *a,
                               oe_schema_fault *fault);

/* [WIRE] The `observation` model: the injected `done`, `reward` and `metadata`
 * fields, then the author's observation fields in declaration order. */
oe_err oe__schema_write_observation(oe_jw *w, const oe_env *env, oe_arena *a,
                                    oe_schema_fault *fault);

/* [WIRE] The `state` model — a CONSTANT. It takes no environment, and that is
 * not a simplification: the reference hardcodes the base `State` class here, so
 * this object is identical for every OpenEnv server that has ever run. WART-06,
 * stated at the definition. It cannot fail, so it returns void, like an
 * encoder. */
void oe__schema_write_state(oe_jw *w);

/* =============================================================================
 * The fourth model — one tool's arguments
 *
 * THE SAME FIELD WRITER, A DIFFERENT ENVELOPE, and that sentence is the whole
 * design. A tool's argument list is described by `oe_field` rows exactly as an
 * action is, so the property objects inside this document are produced by the
 * same function that produces an action's — ASCII-sorted keywords, insertion-
 * ordered properties, `required` derived from `json_default == NULL` and
 * omitted when empty, Title Case, the int-vs-real distinction, the boot-time
 * literal parse. Only the envelope differs, in three ways, and every one of
 * them is in the captured bytes rather than in our taste:
 *
 *     NO `title`      — a tool's arguments are not a pydantic MODEL and there
 *                       is no class to name. Four keywords:
 *                       additionalProperties, properties, required, type.
 *     NO INJECTED     — `metadata` belongs to the base `Action`. A tool's
 *     FIELDS            arguments are not an Action, so a tool argument named
 *                       `metadata` is an ordinary argument.
 *     `{}` FOR NONE   — a tool with no argument table publishes the empty
 *                       schema, which is what `tool.parameters or {}`
 *                       publishes (http_server.py:952). An EMPTY table is the
 *                       different statement it looks like: a model with no
 *                       fields.
 *
 * The value goes out under two spellings — `input_schema` on the trainer door
 * and `inputSchema` on the agent door — and NEITHER IS DECIDED HERE. This
 * function writes the schema; the callers write the key.
 * ========================================================================== */

/* [WIRE] One tool's argument schema, appended to `out`. `tool->args_schema_json`
 * wins over `tool->args` when both are set, which is what makes it an escape
 * hatch rather than a hint — corpus case 74's captured `input_schema` prunes
 * `title` and orders a property's keys `type, description`, so no generator
 * here can produce it and an environment that replays it byte for byte must
 * hand the schema over as text.
 *
 * Reports exactly what the two model writers report, plus `fault->tool_name`.
 * `env` is for the fault and nothing else: two environments and one tool
 * produce the same bytes. */
oe_err oe__schema_write_tool_args(oe_jw *w, const oe_tool *tool,
                                  const oe_env *env, oe_arena *a,
                                  oe_schema_fault *fault);

/* =============================================================================
 * The one derivation
 * ========================================================================== */

/* [WIRE] Title Case, pydantic's rule: `name.title().replace('_', ' ')`. So
 * `last_note` becomes "Last Note", `episode_id` becomes "Episode Id" — Id, not
 * ID — and `total` becomes "Total". The output is exactly as long as the input,
 * because `_` becomes one space and every other byte keeps its width.
 *
 * The rule Python applies is "upper-case a cased character that follows an
 * uncased one, lower-case every other cased character", which is why `x2y`
 * titles as "X2Y": a digit is uncased. This reproduces that over ASCII and
 * passes every byte >= 0x80 through untouched, where Python would case it —
 * field names are Python identifiers in the reference and ASCII in every
 * environment anyone has written, and an author who needs otherwise has the
 * literal-schema escape hatch.
 *
 * Writes `name.n` bytes into `out` and sets `*out_n`. False, and nothing
 * written, for an empty name or one longer than `cap`. */
bool oe__schema_title(oe_str name, char *out, size_t cap, size_t *out_n);

#endif /* OE_PROTO_SCHEMA_H */
