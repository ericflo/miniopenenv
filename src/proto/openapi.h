/* =============================================================================
 * openapi.h — GET /openapi.json: the route table, as a document.
 *
 * WHAT THIS IS      The smallest well-formed OpenAPI 3.1 document that answers
 *                   the two questions the official conformance validator asks
 *                   of this endpoint, generated from the one route table in
 *                   src/proto/routes.c so that a route cannot exist without
 *                   being published and cannot be published without existing.
 * WHAT THIS IS NOT  A description of this server's types, and not a
 *                   reproduction of the reference's own document. The
 *                   reference emits seventeen kilobytes: five tag groups, a
 *                   contact, a licence, a workflow narrative in Markdown, a
 *                   `requestBody` and a 422 response per operation, and a
 *                   `components.schemas` section holding FastAPI's internal
 *                   `HTTPValidationError` and `ValidationError` models. Not
 *                   one byte of that is read by anything. Reproducing it would
 *                   mean inventing summaries out of Python function names this
 *                   program does not have, so this file emits what is read and
 *                   says so — which is the same refusal, and the same reason,
 *                   as docs/NOT-THE-PROTOCOL.md's other rows.
 * READ THIS AFTER   src/proto/routes.h, which is the table this file walks.
 *                   Everything interesting about the output is a property of
 *                   that table's rows and their order.
 * KEY FACT          THE VALIDATOR READS EXACTLY TWO THINGS: `info.version`,
 *                   from which it derives the profile string
 *                   "openenv-http/1.x", and the KEYS of `paths`, from which it
 *                   infers the server's mode. Nothing else in the document is
 *                   inspected by any consumer that has ever been observed —
 *                   and the second of those two is load-bearing, because the
 *                   mode inference is itself a required criterion.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.0 (the probed
 *                   `paths` enumeration) and 3.1 (`info.version` = "1.0.0");
 *                   corpus cases 4 and 47 in
 *                   tests/fixtures/reference-corpus.json — the second being
 *                   the same endpoint on a production-mode server, which is
 *                   what makes the mode inference observable.
 *
 * WHAT THE TWO CRITERIA ACTUALLY SAY.
 *
 *   openapi_version_available   `info.version` is a string. Its first segment
 *                               becomes the profile: "1.0.0" -> the profile
 *                               "openenv-http/1.x". Every OpenEnv server ever
 *                               shipped reports "1.0.0", because the framework
 *                               hardcodes it — see the note in
 *                               include/openenv/openenv.h about why this
 *                               project exports no oe_protocol_version().
 *
 *   mode_endpoint_consistency   If `/reset` is in `paths` then `/step` and
 *                               `/state` must be too, and if it is not then
 *                               neither may be. That is the whole of it: the
 *                               validator infers "simulation" from the first
 *                               and checks the other two.
 *
 * WHERE THE ONE RUNTIME FLAG ENTERS. The route table carries a
 * `simulation_only` column and exactly three rows have it set — the same three
 * the criterion is about. In simulation mode, the default, all three are
 * published and the criterion's simulation arm holds. In production mode the
 * walk skips them, so `paths` loses /reset, /step and /state together and the
 * criterion's production arm holds instead — the mode consistency is a property
 * of the one column rather than of two pieces of code agreeing. `production` is
 * the only thing this generator asks of its caller, and it asks it for exactly
 * this reason.
 *
 * NO WEBSOCKET ROUTE APPEARS. `WS /ws` and `WS /mcp` are absent from `paths`
 * and their absence is not an omission: OpenAPI 3.1 has no way to describe a
 * WebSocket route, so the reference's document does not contain them either
 * (corpus case 4, thirteen paths for sixteen routes). A validator that
 * inferred the protocol's surface from this document would conclude that
 * OpenEnv has no episode transport at all, which is worth knowing about
 * OpenAPI as a discovery mechanism.
 * ========================================================================== */
#ifndef OE_PROTO_OPENAPI_H
#define OE_PROTO_OPENAPI_H

#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json_write.h"

#include <stdbool.h>

/* [WIRE] The version string every OpenEnv server reports, and the only version
 * number anywhere in this protocol. It is here as a constant rather than as a
 * literal in the writer because the conformance validator parses it, and a
 * value a peer parses is a wire constant. */
#define OE_OPENAPI_INFO_VERSION "1.0.0"

/* [WIRE] The OpenAPI dialect the reference declares. */
#define OE_OPENAPI_SPEC_VERSION "3.1.0"

/* [WIRE] The document's title, as the reference emits it. Not validated by
 * anything; reproduced because it costs nine words and it is what a human
 * pointing a Swagger UI at this server expects to read. */
#define OE_OPENAPI_TITLE "OpenEnv Environment HTTP API"

/* [WIRE] Append the whole document as one JSON value to a writer the caller
 * opened. It takes no environment — the answer is a function of the route table
 * alone — but it does take `production`, the one bit that changes which rows the
 * walk publishes: false leaves /reset, /step and /state in `paths`, true removes
 * them together. Nothing else about the document depends on anything.
 *
 * Like every builder in this directory it returns void and is safe on an
 * exhausted arena; one oe_jw_finish is the whole error surface. */
void oe__openapi_write(oe_jw *w, bool production);

/* [WIRE] The whole `GET /openapi.json` body, appended to `out`. This is the
 * call the server makes once per mode, at startup, with the permanent arena —
 * the answer cannot change while the process runs, so it is built into `perm`
 * and memcpy'd forever afterwards. `production` selects the mode, exactly as it
 * does for oe__openapi_write.
 *
 * Returns whatever oe_jw_finish returns: OE_OK, or OE_ENOMEM for an arena that
 * refused. On any non-OK return `out` holds a prefix and must be discarded. */
oe_err oe__openapi_build(oe_buf *out, bool production);

#endif /* OE_PROTO_OPENAPI_H */
