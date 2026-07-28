/* =============================================================================
 * schema.c — the field table, rendered as pydantic renders it.
 *
 * WHAT THIS IS      Six parts, in the order the document is built: the two
 *                   ordering regimes and the Title Case derivation; the
 *                   protocol's own injected fields; the author's fields; the
 *                   model that wraps them — four of them now, because a tool's
 *                   argument schema is the same model with a different
 *                   envelope; the constant `state`; and the three-key
 *                   document.
 * WHAT THIS IS NOT  A schema library. Every keyword this file can emit is
 *                   written out below in sorted order at the one site that
 *                   emits it, which is also how the sort is implemented: there
 *                   is no sorter, because there is no set of keywords that is
 *                   not known at compile time.
 * READ THIS AFTER   src/proto/schema.h, whose KEY FACT is the two regimes.
 * KEY FACT          Nothing here allocates for its own sake and nothing here
 *                   caches. The arena parameter exists for exactly one purpose
 *                   — parsing the `json_default` literals — and the result of
 *                   that parse is written out as bytes before the function
 *                   returns.
 * EVIDENCE          Corpus case 2, and corpus case 74 for the tool envelope's
 *                   four keywords. Every literal string in this file was copied
 *                   out of one of them; none was copied out of a Python source
 *                   file, and the tool envelope added no string that case 2 had
 *                   not already pinned.
 * ========================================================================== */

#include "proto/schema.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* =============================================================================
 * PART 1 — the two regimes, and the one derivation
 *
 * THE SORTED KEYWORDS. Every schema object below emits its keywords in this
 * order and no other, because this is ASCII order and pydantic sorts:
 *
 *     additionalProperties  anyOf  default  description  items  minimum
 *     properties  required  title  type
 *
 * Read that list against any of the functions in this file and the "sorting"
 * is visible as a straight line of `if`s in one fixed sequence. That is the
 * whole implementation of the first regime: a sort of a set known at compile
 * time is an ordering of the statements that write it.
 *
 * THE UNSORTED MEMBERS. Exactly one loop in this file walks a table and emits
 * whatever order it finds — the `properties` loop — and it is the second
 * regime. `oe_jw_key` writes a key where the caller writes it and there is no
 * "set" operation that could reorder anything (see wire/json_write.h), so
 * declaration order survives by construction.
 *
 * WART-09: one document, two key-ordering regimes.
 * claim:       a generated document has one ordering rule, whatever it is.
 * reference:   pydantic's JSON-Schema generator sorts the KEYWORDS of a schema
 *              object and preserves the DECLARATION ORDER of a model's fields,
 *              because the two come from different places — a fixed keyword set
 *              it owns, and a member list the author wrote. Neither half is
 *              wrong; they simply never met.
 * observed:    GET /schema (corpus case 2) contains
 *              {"additionalProperties":false,"properties":{...},"title":
 *              "CounterAction","type":"object"} — a, p, t, t, ASCII order —
 *              whose `properties` reads
 *              {"metadata":{...},"amount":{...},"note":{...}}, which is
 *              declaration order and is not sorted by anything.
 * honoured-by: this file's two halves. The straight line of keyword writes in
 *              every function below IS the sort, and the single `properties`
 *              loop is the regime that does not sort. No proposal in the design
 *              phase noticed the split; fixture 2 is what settled it.
 * ========================================================================== */

/* Python's `str.title()` cases a letter by what precedes it, so the classifier
 * has to be the same one it uses. wire/str.h has no is-a-letter test because
 * nothing below this layer classifies a byte as a letter — HTTP tokens and
 * JSON structure do not care — so it is three lines here. */
static bool is_ascii_letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* The six bytes Python's `str.strip()` removes when it is given no argument.
 * Spelled out because <ctype.h> is banned here: isspace() on a plain char is
 * undefined for bytes >= 0x80 and every byte in this program came off a wire. */
static bool is_ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
        || c == '\v';
}

/* THE RULE, VERBATIM, from pydantic/json_schema.py:2170:
 *
 *     def get_title_from_name(self, name: str) -> str:
 *         return name.title().replace('_', ' ').strip()
 *
 * Three steps, not two, and the third one only shows itself on a name with a
 * leading or trailing underscore — which is a legal Python identifier and the
 * conventional way to spell a reserved word, so `class_` is a field name an
 * author will really write. pydantic titles it "Class"; a generator that stops
 * after `.replace()` titles it "Class " and differs from the reference by one
 * byte in a published schema. Probed against pydantic 2.13.4: 'trailing_' ->
 * "Trailing", 'a_' -> "A", and 'a__b' -> "A  B" — the INTERIOR run survives,
 * because strip only touches the ends. */
bool oe__schema_title(oe_str name, char *out, size_t cap, size_t *out_n)
{
    size_t i;
    size_t lo = 0;
    size_t hi;
    bool   after_letter = false;

    if (out == NULL || name.n == 0 || name.n > cap) {
        return false;
    }
    for (i = 0; i < name.n; i++) {
        char c = name.p[i];

        /* `.replace('_', ' ')` runs after `.title()` in pydantic, and the two
         * orders agree: an underscore is uncased either way, so it separates
         * words before it becomes a space. */
        if (c == '_') {
            out[i]       = ' ';
            after_letter = false;
            continue;
        }
        if (is_ascii_letter(c)) {
            out[i] = after_letter ? oe_ascii_lower(c) : oe_ascii_upper(c);
        } else {
            out[i] = c; /* a digit or a byte >= 0x80: uncased, and a separator */
        }
        after_letter = is_ascii_letter(c);
    }

    /* `.strip()`, in place. The only bytes it can ever remove are the spaces
     * the step above made out of underscores — nothing else in a field name
     * becomes whitespace — so this is the third step of the rule and not a
     * tidy-up of our own. */
    hi = name.n;
    while (lo < hi && is_ascii_space(out[lo])) {
        lo++;
    }
    while (hi > lo && is_ascii_space(out[hi - 1])) {
        hi--;
    }
    if (lo > 0 && hi > lo) {
        memmove(out, out + lo, hi - lo);
    }
    if (out_n != NULL) {
        *out_n = hi - lo;
    }
    return true;
}

/* Append one slice to a fixed buffer. False if it would not fit, and nothing is
 * written — never a truncation, because a truncated class name is a wrong type
 * name on the wire and looks exactly like a right one. */
static bool append(char *out, size_t cap, size_t *n, oe_str s)
{
    size_t i;

    if (s.n > cap - *n) {
        return false;
    }
    for (i = 0; i < s.n; i++) {
        out[*n + i] = s.p[i];
    }
    *n += s.n;
    return true;
}

/* GAP-13: the model title — the only place a TYPE name reaches the wire.
 * unspecified: the reference puts the Python class name here
 *              ("CounterAction"), and C has no class names. `oe_env` has one
 *              name, the environment's, and nothing that names an action.
 * we chose:    strip a trailing "Environment" from `oe_env.name` and append
 *              "Action" or "Observation" — which is the naming convention every
 *              environment in the reference repository follows, so
 *              "CounterEnvironment" yields the captured "CounterAction" and
 *              "CounterObservation" exactly.
 * a different implementer might: add two more `const char *` members to oe_env,
 *              or emit the environment name unchanged. Nothing on the wire
 *              depends on this string — no client parses it, the conformance
 *              validator checks only that the three sub-objects are objects —
 *              which is why a derivation is enough and why an author who needs
 *              a specific name has `action_schema_json` instead. */
static bool model_title(const char *env_name, bool is_action, char *out,
                        size_t cap, size_t *out_n)
{
    oe_str base = oe_str_cstr(env_name);
    oe_str env  = OE_STR("Environment");
    size_t n    = 0;

    if (base.n > env.n) {
        oe_str tail = oe_str_of(base.p + (base.n - env.n), env.n);

        if (oe_str_eq(tail, env)) {
            base = oe_str_of(base.p, base.n - env.n);
        }
    }
    if (!append(out, cap, &n, base)) {
        return false;
    }
    if (!append(out, cap, &n, is_action ? OE_STR("Action")
                                        : OE_STR("Observation"))) {
        return false;
    }
    *out_n = n;
    return true;
}

/* The six `type` keywords, one per oe_fkind. -Wswitch-enum makes the mapping
 * exhaustive by construction: a seventh field kind could not be added to the
 * enum without this switch refusing to compile. */
static oe_str type_keyword(oe_fkind kind)
{
    switch (kind) {
    case OE_F_STR:  return OE_STR("string");
    case OE_F_INT:  return OE_STR("integer");
    case OE_F_REAL: return OE_STR("number");
    case OE_F_BOOL: return OE_STR("boolean");
    case OE_F_OBJ:  return OE_STR("object");
    case OE_F_ARR:  return OE_STR("array");
    }
    return OE_STR("string"); /* not reachable through the enum */
}

/* --- one keyword, one line --------------------------------------------------
 * A schema is a list of keywords, and the claim every function below makes is
 * about their ORDER. Two lines per keyword — a key call and a value call —
 * doubles the length of that claim and halves how much of it fits on a screen,
 * so the three keyword shapes that occur more than twice get a name. There is
 * no dispatch here and no table: these are the writer's own calls, paired. */

static void kw_str(oe_jw *w, oe_str keyword, oe_str value)
{
    oe_jw_key(w, keyword);
    oe_jw_str(w, value);
}

static void kw_bool(oe_jw *w, oe_str keyword, bool value)
{
    oe_jw_key(w, keyword);
    oe_jw_bool(w, value);
}

static void kw_int(oe_jw *w, oe_str keyword, int64_t value)
{
    oe_jw_key(w, keyword);
    oe_jw_int(w, value);
}

/* One branch of an `anyOf`: `{"type":"..."}`, the whole of what a union member
 * looks like when the member is a scalar type. */
static void any_of_branch(oe_jw *w, oe_str type)
{
    oe_jw_obj_open(w);
    kw_str(w, OE_STR("type"), type);
    oe_jw_obj_close(w);
}

/* --- reporting a mistake in the table -------------------------------------- */

void oe__schema_fault_init(oe_schema_fault *f)
{
    if (f == NULL) {
        return;
    }
    f->kind       = OE_SCHEMA_FAULT_NONE;
    f->env_name   = NULL;
    f->tool_name  = NULL;
    f->field_name = NULL;
    oe_json_diag_init(&f->diag);
}

const char *oe__schema_fault_name(oe_schema_fault_kind kind)
{
    switch (kind) {
    case OE_SCHEMA_FAULT_NONE:          return "none";
    case OE_SCHEMA_FAULT_BAD_DEFAULT:   return "malformed json_default";
    case OE_SCHEMA_FAULT_BAD_LITERAL:   return "malformed schema literal";
    case OE_SCHEMA_FAULT_NAME_TOO_LONG: return "name too long";
    case OE_SCHEMA_FAULT_NO_NAME:       return "missing name";
    case OE_SCHEMA_FAULT_NO_HANDLER:    return "tool declared with no call";
    case OE_SCHEMA_FAULT_DUPLICATE_NAME: return "two tools with one name";
    }
    return "?"; /* not reachable through the enum; a logger must not crash */
}

static void set_fault(oe_schema_fault *f, oe_schema_fault_kind kind,
                      const oe_env *env, const char *field_name,
                      const oe_json_diag *diag)
{
    if (f == NULL) {
        return;
    }
    f->kind       = kind;
    f->env_name   = env->name;
    f->field_name = field_name;
    if (diag != NULL) {
        f->diag = *diag;
    }
}

/* One author-written JSON literal, parsed by our own parser at build time.
 *
 * This is the function the header's last paragraph is about. The alternative —
 * copying `json_default` into the output as bytes and trusting it — costs one
 * memcpy and produces a 200 response with a broken body for the rest of the
 * process's life, diagnosed by the conformance validator as "the server does
 * not return JSON" and by nothing else. Parsing it here costs one parse per
 * field per boot and names the field. */
static oe_err parse_literal(oe_arena *a, const char *text, oe_json **out,
                            const oe_env *env, const char *field_name,
                            oe_schema_fault_kind kind, oe_schema_fault *fault)
{
    oe_str       s = oe_str_cstr(text);
    oe_json_diag diag;
    oe_err       e;

    oe_json_diag_init(&diag);
    e = oe_json_parse_diag(a, s.p, s.n, out, &diag);
    if (e != OE_OK) {
        set_fault(fault, kind, env, field_name, &diag);
        return e;
    }
    return OE_OK;
}

/* =============================================================================
 * PART 2 — the protocol's own fields, which the author did not declare
 *
 * `metadata` on every action; `done`, `reward` and `metadata` on every
 * observation, in that order. They come first because in the reference they are
 * declared on the base `Action` and `Observation` classes and a pydantic model
 * lists base-class fields before subclass fields — the same rule that puts
 * `metadata` in front of an environment's own keys inside a serialised
 * observation (encode.c, write_observation_member).
 *
 * The six description strings in this part and the next are pinned verbatim
 * from corpus case 2. They are protocol text: a client that renders a form from
 * this schema shows them to a human.
 * ========================================================================== */

/* `metadata` carries NO `default`, and its absence is not an omission here.
 * pydantic emits a `default` keyword for a plain default and emits nothing at
 * all for a `default_factory`, which is what `metadata: dict = Field(
 * default_factory=dict)` is — the schema cannot name a value that does not
 * exist until an instance does. Observed: the captured object is exactly the
 * four keys below. */
static void write_metadata_field(oe_jw *w, oe_str description)
{
    oe_jw_key(w, OE_STR(OE_K_METADATA));
    oe_jw_obj_open(w);
    kw_bool(w, OE_STR("additionalProperties"), true); /* any member is allowed */
    kw_str(w, OE_STR("description"), description);
    kw_str(w, OE_STR("title"), OE_STR("Metadata"));
    kw_str(w, OE_STR("type"), OE_STR("object"));
    oe_jw_obj_close(w);
}

static void write_done_field(oe_jw *w)
{
    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_obj_open(w);
    kw_bool(w, OE_STR("default"), false);
    kw_str(w, OE_STR("description"), OE_STR("Whether the episode has terminated"));
    kw_str(w, OE_STR("title"), OE_STR("Done"));
    kw_str(w, OE_STR("type"), OE_STR("boolean"));
    oe_jw_obj_close(w);
}

/* The one field in OpenEnv whose type is a union, and the schema says so: four
 * `anyOf` branches and NO `type` keyword, because a union has no single type.
 * This is the same fact `oe_reward` is a tagged union for — a peer may legally
 * send back `true`, `3`, `1.5` or `null` on this key, and WS /ws really does
 * (WART-03, encode.c). The branch order is pydantic's declaration order for
 * `bool | int | float | None`, and it is the order in the captured bytes. */
static void write_reward_field(oe_jw *w)
{
    oe_jw_key(w, OE_STR(OE_K_REWARD));
    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR("anyOf"));
    oe_jw_arr_open(w);
    any_of_branch(w, OE_STR("boolean"));
    any_of_branch(w, OE_STR("integer"));
    any_of_branch(w, OE_STR("number"));
    any_of_branch(w, OE_STR("null"));
    oe_jw_arr_close(w);

    oe_jw_key(w, OE_STR("default"));
    oe_jw_null(w);
    kw_str(w, OE_STR("description"), OE_STR("Reward signal from the last action"));
    kw_str(w, OE_STR("title"), OE_STR("Reward"));
    oe_jw_obj_close(w);
}

/* WHICH FIELDS THE PROTOCOL INJECTS AHEAD OF THE AUTHOR'S, which is also
 * exactly which NAMES the protocol owns in that model. One enum for both
 * questions, because they are one question: a name is the protocol's here if
 * and only if this file already wrote it.
 *
 * The third value is what a tool's arguments are, and it is not a degenerate
 * case of the other two. A `CallToolAction` carries `metadata` — the arguments
 * OBJECT INSIDE IT does not, because it is not an Action at all, it is a plain
 * JSON object of the tool's own parameters. So nothing is injected and nothing
 * is reserved: a tool argument named `metadata` is an ordinary argument. */
typedef enum {
    INJECT_ACTION = 0,  /* `metadata`                                        */
    INJECT_OBSERVATION, /* `done`, `reward`, `metadata`, in that order       */
    INJECT_NONE         /* a tool's arguments                                */
} injected;

/* An author who declares an injected name is describing a field that already
 * exists, so the protocol's declaration wins and the author's row is skipped —
 * the alternative is emitting the key twice, which is a JSON object with a
 * duplicate member and a document whose meaning depends on which parser reads
 * it.
 *
 * The observation trio is the same three names encode.c hoists out of a
 * serialised observation (is_hoisted_key), for the same reason: they are the
 * protocol's, not the environment's. */
static bool is_protocol_field(oe_str key, injected inject)
{
    switch (inject) {
    case INJECT_NONE:
        return false;
    case INJECT_ACTION:
        return oe_str_eq(key, OE_STR(OE_K_METADATA));
    case INJECT_OBSERVATION:
        return oe_str_eq(key, OE_STR(OE_K_METADATA))
            || oe_str_eq(key, OE_STR(OE_K_DONE))
            || oe_str_eq(key, OE_STR(OE_K_REWARD));
    }
    return false; /* not reachable through the enum */
}

/* =============================================================================
 * PART 3 — the author's fields
 * ========================================================================== */

/* One declared field, keywords in ASCII order:
 *
 *     additionalProperties < default < description < items < title < type
 *
 * `required` is not here and cannot be: it is a keyword of the MODEL, listing
 * names, not a keyword of the field. That is JSON Schema's shape and it is why
 * the model below makes a second pass over the same table.
 *
 * GAP-14: what a container field's schema says about its MEMBERS.
 * unspecified: no captured environment declares an object- or array-typed
 *              field, so nothing pins the shape of one.
 * we chose:    the shape pydantic produces for the only two types `oe_field`
 *              can describe. OE_F_OBJ carries `"additionalProperties":true`,
 *              which is what `metadata` has and what `Dict[str, Any]` means;
 *              OE_F_ARR carries `"items":{}`, the empty schema, which is what
 *              `list[Any]` produces — and `list[Any]` is the only array shape
 *              a table with no element kind can be describing. Both verified
 *              by generating the same model through pydantic 2.13.4 and
 *              diffing the documents.
 * a different implementer might: omit `additionalProperties` (pydantic does
 *              for a bare `dict` rather than a `Dict[str, Any]`), which is a
 *              one-key difference nothing reads. An author who needs a TYPED
 *              element schema has `action_schema_json` and this generator will
 *              never grow one, because oe_field carries no element kind to
 *              build it from. */
static oe_err write_declared_field(oe_jw *w, const oe_field *f,
                                   const oe_env *env, oe_arena *a,
                                   oe_schema_fault *fault)
{
    char   title[OE_SCHEMA_NAME_MAX];
    size_t title_n = 0;
    oe_str name    = oe_str_cstr(f->name);

    if (name.n == 0) {
        set_fault(fault, OE_SCHEMA_FAULT_NO_NAME, env, f->name, NULL);
        return OE_EUSAGE;
    }
    if (!oe__schema_title(name, title, sizeof title, &title_n)) {
        set_fault(fault, OE_SCHEMA_FAULT_NAME_TOO_LONG, env, f->name, NULL);
        return OE_EUSAGE;
    }

    oe_jw_key(w, name);
    oe_jw_obj_open(w);

    if (f->kind == OE_F_OBJ) {
        kw_bool(w, OE_STR("additionalProperties"), true);
    }
    if (f->json_default != NULL) {
        oe_json *value = NULL;
        oe_err   e     = parse_literal(a, f->json_default, &value, env, f->name,
                                       OE_SCHEMA_FAULT_BAD_DEFAULT, fault);

        if (e != OE_OK) {
            return e;
        }
        /* The tag survives: a default written `0` is emitted `0` and one
         * written `0.0` is emitted `0.0`, because wire/json.h keeps the two
         * number kinds apart. A generator that reads defaults as doubles turns
         * every integer default into a real and disagrees with the reference on
         * every integer field there is. */
        oe_jw_key(w, OE_STR("default"));
        oe_jw_json(w, value);
    }
    if (f->description != NULL) {
        kw_str(w, OE_STR("description"), oe_str_cstr(f->description));
    }
    if (f->kind == OE_F_ARR) {
        /* `{}` — the schema that constrains nothing, which is what pydantic
         * emits for `list[Any]`. It sorts here, between `description` and
         * `minimum`, and the three keyword lists in this file say so. */
        oe_jw_key(w, OE_STR("items"));
        oe_jw_obj_open(w);
        oe_jw_obj_close(w);
    }
    kw_str(w, OE_STR("title"), oe_str_of(title, title_n));
    kw_str(w, OE_STR("type"), type_keyword(f->kind));

    oe_jw_obj_close(w);
    return OE_OK;
}

/* =============================================================================
 * PART 4 — the model
 * ========================================================================== */

/* The escape hatch, and the reason it is parsed rather than copied. An author
 * who needs a shape this generator cannot produce — a nested model, an enum, a
 * `const` — hands us the schema as JSON text and we hand it to the peer. What
 * we do NOT do is memcpy it: it goes through our parser and back out through
 * our writer, so a literal that is not JSON is a boot failure instead of a
 * broken 200, and a literal that is not an OBJECT is refused because
 * `{"action":42}` fails the conformance validator's fourth criterion.
 *
 * Member order and the int-vs-real distinction survive the round trip
 * (wire/json.h); insignificant whitespace does not. An author who writes
 * `{ "type": "object" }` gets `{"type":"object"}` on the wire, which is the
 * same document and not the same bytes. */
static oe_err write_literal_model(oe_jw *w, const char *literal,
                                  const oe_env *env, oe_arena *a,
                                  oe_schema_fault *fault)
{
    oe_json *v = NULL;
    oe_err   e = parse_literal(a, literal, &v, env, NULL,
                               OE_SCHEMA_FAULT_BAD_LITERAL, fault);

    if (e != OE_OK) {
        return e;
    }
    if (!oe_json_is_obj(v)) {
        set_fault(fault, OE_SCHEMA_FAULT_BAD_LITERAL, env, NULL, NULL);
        return OE_EVALID;
    }
    oe_jw_json(w, v);
    return OE_OK;
}

/* One model object. Keywords in ASCII order:
 *
 *     additionalProperties < properties < required < title < type
 *
 * (The full sorted set this file can emit is the one at PART 1: it gains
 * `anyOf`, `default`, `description`, `items` and `minimum` at the field level.)
 *
 * `additionalProperties` is `false` because both base classes are
 * `extra="forbid"`, and that is not decoration: it is the same fact that makes
 * an unexpected key in a request a 422 with `type:"extra_forbidden"` rather
 * than something quietly ignored. The `state` schema below says `true` for the
 * opposite reason, and the two values are the difference between "this is the
 * complete list of your fields" and "this describes nothing in particular".
 *
 * FOUR THINGS ARE PARAMETERS AND NOT DERIVED FROM `env`, AND THAT IS WHAT MAKES
 * A THIRD CALLER POSSIBLE. The table, the literal hatch, the title and the
 * injected fields are the entire difference between an action model, an
 * observation model and a tool's argument schema — everything else in this
 * function, and all of write_declared_field beneath it, is common. `env` stays
 * only for the fault, exactly as it does one level down.
 *
 * AN EMPTY `title` OMITS THE KEYWORD. That is the tool case and it is
 * unambiguous rather than clever: a model title is derived from a non-empty
 * environment name and is therefore never empty ("Action" at worst), so the
 * empty slice can mean only one thing. A tool's arguments have no class to be
 * named after, and the captured bytes have no `title`. */
static oe_err write_model(oe_jw *w, const oe_field *fields, const char *literal,
                          oe_str title, injected inject, const oe_env *env,
                          oe_arena *a, oe_schema_fault *fault)
{
    size_t i;
    bool   any_required = false;

    if (literal != NULL) {
        return write_literal_model(w, literal, env, a, fault);
    }

    oe_jw_obj_open(w);

    kw_bool(w, OE_STR("additionalProperties"), false);

    oe_jw_key(w, OE_STR("properties"));
    oe_jw_obj_open(w);
    switch (inject) {
    case INJECT_ACTION:
        write_metadata_field(w, OE_STR("Additional metadata for the action"));
        break;
    case INJECT_OBSERVATION:
        write_done_field(w);
        write_reward_field(w);
        write_metadata_field(w,
                             OE_STR("Additional metadata for the observation"));
        break;
    case INJECT_NONE:
        break;
    }
    /* THE SECOND REGIME, and the only loop in this file that emits an order it
     * did not choose. The table ends at OE_FIELDS_END — a row whose name is
     * NULL — which is the author's contract from <openenv/openenv.h>. */
    for (i = 0; fields != NULL && fields[i].name != NULL; i++) {
        oe_err e;

        if (is_protocol_field(oe_str_cstr(fields[i].name), inject)) {
            continue;
        }
        e = write_declared_field(w, &fields[i], env, a, fault);
        if (e != OE_OK) {
            return e;
        }
    }
    oe_jw_obj_close(w);

    /* `required` is DERIVED, never declared: a field is required exactly when
     * it has no default, which is how pydantic derives it too. And the keyword
     * is OMITTED ENTIRELY when the list would be empty — `"required":[]` is a
     * different document, and it is not the one the reference emits for a model
     * whose every field has a default (corpus case 2 has no `required` at all).
     * Hence the second pass: the answer is not known until the first one ends,
     * and the keyword sorts after `properties`. */
    for (i = 0; fields != NULL && fields[i].name != NULL; i++) {
        if (fields[i].json_default == NULL
            && !is_protocol_field(oe_str_cstr(fields[i].name), inject)) {
            any_required = true;
        }
    }
    if (any_required) {
        oe_jw_key(w, OE_STR("required"));
        oe_jw_arr_open(w);
        for (i = 0; fields[i].name != NULL; i++) {
            oe_str name = oe_str_cstr(fields[i].name);

            if (fields[i].json_default == NULL
                && !is_protocol_field(name, inject)) {
                oe_jw_str(w, name); /* declaration order here too */
            }
        }
        oe_jw_arr_close(w);
    }

    if (title.n > 0) {
        kw_str(w, OE_STR("title"), title);
    }
    kw_str(w, OE_STR("type"), OE_STR("object"));

    oe_jw_obj_close(w);
    return OE_OK;
}

/* The environment's two models, which differ from each other in one bool and
 * from a tool's arguments in all four parameters.
 *
 * THE ORDER OF THE TWO TESTS BELOW IS THE OLD ONE AND IT IS LOAD-BEARING: the
 * literal hatch is consulted BEFORE the environment name, so an author who
 * hands us a whole schema never has to satisfy a derivation whose output would
 * be discarded. Deriving the title first — the obvious shape once the title is
 * a parameter — would turn a nameless environment with a literal schema from
 * working into a boot failure. */
static oe_err write_env_model(oe_jw *w, const oe_env *env, bool is_action,
                              oe_arena *a, oe_schema_fault *fault)
{
    const oe_field *fields  = is_action ? env->action_fields
                                        : env->observation_fields;
    const char     *literal = is_action ? env->action_schema_json
                                        : env->observation_schema_json;
    char            buf[OE_SCHEMA_NAME_MAX + 16]; /* + "Observation" */
    size_t          n     = 0;
    oe_str          title = oe_str_empty();

    if (literal == NULL) {
        if (env->name == NULL || env->name[0] == '\0') {
            set_fault(fault, OE_SCHEMA_FAULT_NO_NAME, env, NULL, NULL);
            return OE_EUSAGE;
        }
        if (oe_str_cstr(env->name).n > OE_SCHEMA_NAME_MAX
            || !model_title(env->name, is_action, buf, sizeof buf, &n)) {
            set_fault(fault, OE_SCHEMA_FAULT_NAME_TOO_LONG, env, NULL, NULL);
            return OE_EUSAGE;
        }
        title = oe_str_of(buf, n);
    }
    return write_model(w, fields, literal, title,
                       is_action ? INJECT_ACTION : INJECT_OBSERVATION, env, a,
                       fault);
}

oe_err oe__schema_write_action(oe_jw *w, const oe_env *env, oe_arena *a,
                               oe_schema_fault *fault)
{
    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }
    return write_env_model(w, env, true, a, fault);
}

oe_err oe__schema_write_observation(oe_jw *w, const oe_env *env, oe_arena *a,
                                    oe_schema_fault *fault)
{
    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }
    return write_env_model(w, env, false, a, fault);
}

/* THE FOURTH MODEL, and the whole of what a second schema consumer costs: one
 * call, with the four parameters set differently.
 *
 * `{}` for a tool with no argument table is not this function taking a
 * shortcut. It is the reference's `tool.parameters or {}` (http_server.py:952),
 * measured on a duck-typed environment whose tool declared no parameters:
 * `{"name":"cat","description":"","inputSchema":{}}`. A tool that declares an
 * EMPTY table has said something different — a model with no fields — and gets
 * `{"additionalProperties":false,"properties":{},"type":"object"}`, which is
 * what a pydantic model with no fields produces.
 *
 * The tool's name is stamped onto the fault on the way out rather than threaded
 * down through write_model and write_declared_field. Those two are the
 * generator this file already had; they describe a FIELD TABLE and know nothing
 * about tools, and the one fact only this function has is the one it adds. */
oe_err oe__schema_write_tool_args(oe_jw *w, const oe_tool *tool,
                                  const oe_env *env, oe_arena *a,
                                  oe_schema_fault *fault)
{
    oe_err e;

    oe__schema_fault_init(fault);
    if (tool == NULL || env == NULL) {
        return OE_EUSAGE;
    }
    /* A NULL name is how OE_TOOLS_END is spelled, so the host's walk stops
     * before it ever gets here; arriving with one is a mistake in the table and
     * is reported as one rather than treated as a terminator. */
    if (oe_str_cstr(tool->name).n == 0) {
        set_fault(fault, OE_SCHEMA_FAULT_NO_NAME, env, NULL, NULL);
        return OE_EUSAGE;
    }
    if (tool->args_schema_json == NULL && tool->args == NULL) {
        oe_jw_obj_open(w);
        oe_jw_obj_close(w);
        return OE_OK;
    }

    e = write_model(w, tool->args, tool->args_schema_json, oe_str_empty(),
                    INJECT_NONE, env, a, fault);
    if (e != OE_OK && fault != NULL) {
        fault->tool_name = tool->name;
    }
    return e;
}

/* =============================================================================
 * PART 5 — `state`, which is a constant
 * ========================================================================== */

/* WART-06: /schema `state` describes the base State and never the environment.
 * claim:       an endpoint that publishes an environment's schemas publishes
 *              the schema of that environment's state.
 * reference:   http_server.py:1451 builds SchemaResponse with
 *              `state=State.model_json_schema()` — the base class, named
 *              literally, with no reference to the environment's own State
 *              subclass anywhere in the expression.
 * observed:    corpus case 2's `state` is the object below, byte for byte,
 *              from an environment whose CounterState declares `total: int`.
 *              The key is absent, not null: it was never described.
 * honoured-by: this function, which takes no environment argument at all — the
 *              cheapest possible proof that it cannot depend on one.
 *
 * Together with WART-05 (GET /state drops subclass fields on the way out) this
 * is the README's answer to "can a non-C client drive an arbitrary
 * environment?": yes for actions and observations, no for state. State is
 * neither discoverable here nor fully readable there; only WS `{"type":"state"}`
 * returns it, and nothing tells a client what it will contain.
 *
 * The description is the base class's docstring, which pydantic copies into the
 * schema — including the blank line between its two paragraphs, which is why
 * there is a `\n\n` in it. */
void oe__schema_write_state(oe_jw *w)
{
    oe_jw_obj_open(w);

    /* `true`, where a model says `false`: the base State is not extra="forbid",
     * so this object says "any member is allowed" — which is the closest a
     * schema can come to describing nothing. */
    kw_bool(w, OE_STR("additionalProperties"), true);
    kw_str(w, OE_STR("description"),
           OE_STR("Base class for environment state.\n"
                  "\n"
                  "Represents internal environment state, separate from "
                  "observations."));

    oe_jw_key(w, OE_STR("properties"));
    oe_jw_obj_open(w);

    /* Optional[str], so `anyOf` and no `type`, exactly as `reward` is. */
    oe_jw_key(w, OE_STR(OE_K_EPISODE_ID));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR("anyOf"));
    oe_jw_arr_open(w);
    any_of_branch(w, OE_STR("string"));
    any_of_branch(w, OE_STR("null"));
    oe_jw_arr_close(w);
    oe_jw_key(w, OE_STR("default"));
    oe_jw_null(w);
    kw_str(w, OE_STR("description"),
           OE_STR("Unique identifier for the current episode"));
    kw_str(w, OE_STR("title"), OE_STR("Episode Id")); /* "Id", not "ID" */
    oe_jw_obj_close(w);

    /* `minimum` — the one constraint keyword in the whole document. It is
     * `Field(ge=0)` on the base class, and it sorts between `description` and
     * `title`. */
    oe_jw_key(w, OE_STR(OE_K_STEP_COUNT));
    oe_jw_obj_open(w);
    kw_int(w, OE_STR("default"), 0);
    kw_str(w, OE_STR("description"),
           OE_STR("Number of steps taken in the current episode"));
    kw_int(w, OE_STR("minimum"), 0);
    kw_str(w, OE_STR("title"), OE_STR("Step Count"));
    kw_str(w, OE_STR("type"), OE_STR("integer"));
    oe_jw_obj_close(w);

    oe_jw_obj_close(w); /* properties */

    kw_str(w, OE_STR("title"), OE_STR("State"));
    kw_str(w, OE_STR("type"), OE_STR("object"));

    oe_jw_obj_close(w);
}

/* =============================================================================
 * PART 6 — the document
 * ========================================================================== */

oe_err oe__schema_build(const oe_env *env, oe_arena *a, oe_buf *out,
                        oe_schema_fault *fault)
{
    oe_jw  w;
    oe_err e;

    oe__schema_fault_init(fault);
    if (env == NULL || a == NULL || out == NULL) {
        return OE_EUSAGE;
    }

    /* The HTTP style, chosen by encode.h and not here: /schema is an HTTP body,
     * and which encoder spells a float is a property of the transport (there is
     * no float in this document today, and there is one the moment an author
     * declares a real field with a default). */
    oe__encode_begin_http(&w, out);

    /* CONF-05: GET /schema answers with `action`, `observation` and `state`,
     * each a JSON object — criterion 4 of `openenv validate --url`. */
    oe_jw_obj_open(&w);

    oe_jw_key(&w, OE_STR("action"));
    e = oe__schema_write_action(&w, env, a, fault);
    if (e != OE_OK) {
        return e;
    }

    oe_jw_key(&w, OE_STR("observation"));
    e = oe__schema_write_observation(&w, env, a, fault);
    if (e != OE_OK) {
        return e;
    }

    oe_jw_key(&w, OE_STR("state"));
    oe__schema_write_state(&w);

    oe_jw_obj_close(&w);

    /* The single error check the writer's contract promises, and the only place
     * an exhausted arena or a non-UTF-8 name is reported. */
    return oe_jw_finish(&w);
}
