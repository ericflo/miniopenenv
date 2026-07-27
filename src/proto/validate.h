/* =============================================================================
 * validate.h — one action, one field table, seventeen ways to say no.
 *
 * WHAT THIS IS      The request-checking half of OpenEnv. It answers two
 *                   questions about one JSON object — is it acceptable, and if
 *                   not, which of pydantic's seventeen `type` slugs does the
 *                   peer get told — and it answers a third that is easy to miss:
 *                   what does the environment actually receive, given that the
 *                   string "42" is a valid integer to this protocol.
 * WHAT THIS IS NOT  A JSON Schema engine, and not the thing that WRITES an
 *                   error. The item shape, the `loc` path, the `ctx` object and
 *                   the `url` rule all live in src/proto/errors.h, which owns
 *                   `oe_diag`; this file decides WHAT is wrong and fills one in.
 *                   Nor does it know the protocol's own constrained fields:
 *                   `seed >= 0`, `timeout_s > 0` and the 255-character ids
 *                   belong to the envelope, so their slugs and messages are
 *                   below and the decision to raise them is the envelope's.
 * READ THIS AFTER   src/proto/types.h section 6 (the `url` rule) and
 *                   src/proto/errors.h section 3 (`oe_diag`, the carrier this
 *                   file fills). Then read src/proto/validate.c, which is in
 *                   four parts of which only the third is interesting.
 * KEY FACT          LAX COERCION IS NOT OPTIONAL. The corpus pins the slug
 *                   `int_parsing`, and `int_parsing` is the report of a
 *                   conversion that was ATTEMPTED and failed. A strict validator
 *                   never attempts one, so it can never emit that slug, so it
 *                   can never replay the corpus. The coercion is reproduced in
 *                   part 3, one function per field kind, from a probe of
 *                   pydantic 2.13.4 — the reference's own version.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 4.5 and section 9.1
 *                   with its CORRECTION appendix; corpus cases 20, 21, 22 and 25
 *                   (HTTP) and 57, 58, 59 (WebSocket) in
 *                   tests/fixtures/reference-corpus.json.
 * ========================================================================== */
#ifndef OE_PROTO_VALIDATE_H
#define OE_PROTO_VALIDATE_H

#include "openenv/openenv.h"
#include "proto/errors.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* =============================================================================
 * 1. THE SEVENTEEN SLUGS
 *
 * A closed set. Each is a string on the wire — it is the item's `type` and the
 * last segment of its `url` — and each has exactly one `msg`. Together they are
 * every way this program can tell a peer that its message was unacceptable.
 *
 * They fall into four groups, and the grouping says which layer raises which:
 *
 *   SHAPE     missing, extra_forbidden
 *             A key is absent, or is one the model does not declare. Raised by
 *             the field loop and by extra="forbid".
 *
 *   TYPE      string_type, int_type, float_type, bool_type, dict_type, list_type
 *             The value is the wrong kind and no conversion is defined FROM that
 *             kind. This is the whole of what a strict validator can say.
 *
 *   COERCION  int_parsing, int_from_float, float_parsing, bool_parsing
 *             A conversion was defined, was attempted, and failed. These four
 *             exist only because the reference is lax. An implementation that
 *             skips the coercion emits a TYPE slug where the reference emits a
 *             COERCION slug, and is wrong on the wire in a way no amount of
 *             care elsewhere repairs.
 *
 *   ENVELOPE  greater_than, greater_than_equal, string_too_long, json_invalid,
 *             model_attributes_type
 *             The four constrained fields the protocol declares on its own
 *             request models, and the two ways a request body can fail before
 *             any field is looked at. No environment can raise one of these,
 *             because oe_field declares no constraints and no environment owns
 *             the body.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    /* shape */
    OE_VERR_MISSING = 0,
    OE_VERR_EXTRA_FORBIDDEN,
    /* type */
    OE_VERR_STRING_TYPE,
    OE_VERR_INT_TYPE,
    OE_VERR_FLOAT_TYPE,
    OE_VERR_BOOL_TYPE,
    OE_VERR_DICT_TYPE,
    OE_VERR_LIST_TYPE,
    /* coercion — the lax path, and the reason it cannot be skipped */
    OE_VERR_INT_PARSING,
    OE_VERR_INT_PARSING_SIZE,
    OE_VERR_INT_FROM_FLOAT,
    OE_VERR_FLOAT_PARSING,
    OE_VERR_BOOL_PARSING,
    /* envelope */
    OE_VERR_GREATER_THAN,
    OE_VERR_GREATER_THAN_EQUAL,
    OE_VERR_STRING_TOO_LONG,
    OE_VERR_JSON_INVALID,
    OE_VERR_MODEL_ATTRIBUTES_TYPE
} oe_verr_slug;

/* [WIRE] The slug as it appears in `type`, and as the tail of `url`. */
oe_str oe__verr_type(oe_verr_slug slug);

/* [WIRE] Its `msg`, verbatim.
 *
 * Three of the seventeen are parameterised in the reference: pydantic formats
 * the bound into the sentence, so a field declared `ge=5` reads "Input should be
 * greater than or equal to 5". oe_field declares no constraints, which means the
 * only constrained fields in this protocol are the four the envelope owns and
 * their bounds are the fixed constants 0, 0 and 255. The three sentences below
 * are therefore exact rather than approximate, and there is no bound this
 * function could be asked about that it answers wrongly. */
oe_str oe__verr_msg(oe_verr_slug slug);

/* [SDK] Append one item to a report and stamp its `type` and `msg` from the
 * slug, which is the only pair of fields that must always agree. Returns the
 * item so its `loc`, `input` and `ctx` can be attached, or NULL when the report
 * is full — and every setter in errors.h tolerates that NULL, so a caller writes
 * three straight-line statements and takes no error branch:
 *
 *     oe_diag_item *it = oe__verr_add(d, OE_VERR_MISSING);
 *     oe__diag_loc_key(it, OE_STR("action"));
 *     if (it != NULL) { it->input.json = body; }
 */
oe_diag_item *oe__verr_add(oe_diag *d, oe_verr_slug slug);

/* =============================================================================
 * 2. VALIDATING AN ACTION
 *
 * The C analogue of `action_cls.model_validate(action_data)`, and it returns
 * what that returns: a NEW object with every declared field present, every
 * default filled in and every coercible value coerced. The request tree is
 * neither modified nor aliased by the result, exactly as a pydantic model does
 * not alias the dict it was built from.
 *
 * THE NEW OBJECT IS THE POINT, not a side effect. Corpus case 25 sends
 * {"action":{"amount":"42"}} and the counter environment reaches 42, so the
 * string really does become an integer before the environment sees it. A
 * validator that only says yes or no leaves the environment holding a string,
 * reading it through oe_json_int, and getting the field's default back — a wrong
 * answer with a 200 status, which is worse than the 422 it replaced.
 *
 * `metadata` is validated first and is not the author's to declare: the
 * reference puts it on the base Action class, so it is legal on every action,
 * never required, and ahead of every field an environment declares. Watching a
 * protocol-owned field materialise out of protocol code is the lesson.
 *
 * Returns:
 *   OE_OK      no errors; *out is the validated object, never NULL
 *   OE_EVALID  at least one item was appended to `d`; *out is untouched
 *   OE_ENOMEM  the arena refused; *out is untouched
 *   OE_EUSAGE  a NULL argument, or a value that is not an object. The second is
 *              the envelope's business and not this function's: `action` is
 *              typed Dict on HTTP and `data` is typed Dict on the WebSocket, so
 *              both transports have already answered `dict_type` at their own
 *              `loc` by the time anything reaches here. Arriving with a
 *              non-object means a bug in the caller, not a fact about the peer.
 */
oe_err oe__validate_action(oe_arena *a, const oe_json *action,
                           const oe_field *fields, oe_diag *d,
                           const oe_json **out);

/* [WIRE] ONE value against ONE declared kind, by the lax rules of PART 3. True
 * with *out set to the converted value; false with *slug set to the refusal.
 * True with *out left NULL means the arena refused — the caller notices that
 * once, at the end, rather than after every call.
 *
 * It is exported for one caller: src/proto/decode.c, which validates the four
 * constrained fields the ENVELOPE declares (`seed`, `episode_id`, `timeout_s`,
 * `request_id`) and needs the same conversion an environment's own fields get.
 * `{"seed":"7"}` is a valid seed for exactly the reason `{"amount":"42"}` is a
 * valid amount, and a second implementation of that table would be a second
 * place for it to be subtly different. */
bool oe__validate_coerce(oe_arena *a, oe_fkind kind, const oe_json *v,
                         oe_json **out, oe_verr_slug *slug);

/* [SDK] Parse every json_default in a table and coerce it to its declared kind.
 * The server calls this once, before it binds, so a malformed or mistyped
 * literal is a boot failure naming the field rather than a 200 with broken JSON
 * at GET /schema. *bad is set to the offending entry on OE_EVALID.
 *
 * POLICY: the kind check is ours. The reference does not validate defaults at
 * all — pydantic's validate_default is off unless asked — so an author there can
 * write `count: int = "x"` and find out at the first request. oe_field is [SDK]
 * surface, so being stricter here costs no wire fidelity and turns a puzzling
 * runtime answer into a message at startup. */
oe_err oe__validate_check_defaults(oe_arena *a, const oe_field *fields,
                                   const oe_field **bad);

#endif /* OE_PROTO_VALIDATE_H */
