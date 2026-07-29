/* =============================================================================
 * types.h — READ:6 — the whole vocabulary of OpenEnv, and nothing else.
 *
 * WHAT THIS IS      Half of the shortest complete statement of the protocol
 *                   available in any language: THE MESSAGE VOCABULARY. Five
 *                   client message types, four server response types, seven
 *                   error strings, one four-key envelope, one tagged reward,
 *                   six JSON-RPC codes, two transports and two error origins.
 *                   The other half is the ROUTE SURFACE, and it is a table in
 *                   src/proto/routes.h — sixteen paths, listed at the end of
 *                   this banner so that this file is complete as a vocabulary
 *                   even though the matcher lives elsewhere. Read both and you
 *                   know what a conforming implementation owes a peer.
 * WHAT THIS IS NOT  Machinery. Nothing here parses, encodes, validates or
 *                   dispatches; every function in this directory takes these
 *                   types and every one of them lives in another file. There is
 *                   also nothing here about HTTP, WebSocket framing, sockets or
 *                   allocation — that is src/wire/, one layer down, and it has
 *                   never heard of any of these words.
 * READ THIS AFTER   include/openenv/openenv.h, which is the same protocol
 *                   stated for someone who wants to USE it. This file states it
 *                   for someone who wants to IMPLEMENT it.
 * KEY FACT          Two transports carry the same observation and they do not
 *                   agree about its bytes. That is not a defect in this
 *                   implementation; it is a property of the protocol, it is
 *                   observable from Python, and reproducing it is the single
 *                   most important thing this directory does. The divergence
 *                   is tabulated at section 2 and executed in encode.c.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.9, 3.10, 3.11
 *                   and 4; docs/evidence/OBSERVED-WIRE.md for the bytes.
 *
 * THE SIXTEEN ROUTES, AS A BARE COLUMN. Nothing below this line matches them,
 * decides them, or knows they exist — that is routes.h — but a reader who
 * finishes this file believing OpenEnv is a WebSocket protocol with an HTTP
 * shadow has learned the wrong shape. THIRTEEN of the sixteen are HTTP-only,
 * and they are published in an OpenAPI document that the official validator
 * reads to decide what mode the server is in.
 *
 *     GET  /health                 GET  /metadata          GET  /schema
 *     GET  /openapi.json           POST /mcp               WS   /mcp
 *     POST /reset                  POST /step              GET  /state
 *     WS   /ws                     GET  /list_environments
 *     GET  /{env_name}/splits      POST /{env_name}/tasks
 *     POST /{env_name}/num_tasks   POST /{env_name}/task
 *     POST /{env_name}/task_range
 *
 * Only the last three of the first column — `/reset`, `/step`, `/state` — plus
 * `WS /ws` carry an episode. Everything else describes the server rather than
 * driving it.
 *
 * WHERE THE OTHER FOUR TYPES LIVE.
 *   oe_obs, oe_reward, oe_wserr and oe_err are declared in the INSTALLED header
 *   <openenv/openenv.h>, which this file includes, because an environment
 *   author writes an oe_obs and a client switches on an oe_wserr. They are
 *   documented again below rather than merely cited: this is the file you read
 *   to learn the protocol, and a vocabulary with four words missing is not one.
 * ========================================================================== */
#ifndef OE_PROTO_TYPES_H
#define OE_PROTO_TYPES_H

#include "openenv/openenv.h"
#include "wire/json.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* =============================================================================
 * 1. THE ENVELOPE — four keys, in this order, and that is the whole payload
 *
 *   {"observation": {...}, "reward": <any>, "done": <bool>, "metadata": {...}}
 *
 * One function in the reference produces it, and every client parses exactly
 * these keys. Two things happen on the way out that a reader who has only seen
 * the environment's own return value will not expect:
 *
 *   HOISTING.    `reward` and `done` are lifted OUT of the observation and put
 *                at the top level. There are no copies left behind: the nested
 *                dump excludes both keys, so `observation` does not have them
 *                at all, and a client that looks there gets whatever default it
 *                asked its own lookup for — a working episode that never
 *                terminates. `GET /schema` still advertises both, which is
 *                where clients learn to look in the wrong place.
 *
 *   DUPLICATION. `metadata` is emitted TWICE: always nested inside
 *                `observation`, and again at the top level — but only when it
 *                is non-empty. Emptiness is Python truthiness, so `{}` is
 *                falsy; in C that is an explicit "has at least one member"
 *                test, spelled out because C has no falsy dict.
 *
 * The C form is `oe_obs` in <openenv/openenv.h>:
 *
 *     typedef struct {
 *         oe_json  *fields;    // your observation's own fields
 *         oe_json  *metadata;  // empty => omitted on WS, null on HTTP
 *         oe_reward reward;    // null | bool | int | real
 *         bool      done;      // the only terminal flag there is
 *     } oe_obs;
 *
 * Four members, and the absences matter as much: there is no terminated /
 * truncated pair, no info dict, no episode object, no action mask, no
 * observation space, no protocol version and no correlation id. Every one of
 * those is a thing OpenEnv does not have.
 * ========================================================================== */

/* [WIRE] The four envelope keys and the two `state` keys, as bytes, in the
 * order the reference emits them. They are here rather than spelled at each
 * call site so that `grep -n OE_K_ src/proto/` is the complete list of keys
 * this program can ever put at the top level of a payload. */
/* clang-format off */
#define OE_K_OBSERVATION "observation"
#define OE_K_REWARD      "reward"
#define OE_K_DONE        "done"
#define OE_K_METADATA    "metadata"
#define OE_K_EPISODE_ID  "episode_id"
#define OE_K_STEP_COUNT  "step_count"
/* The two keys of the WebSocket frame that CARRIES one of the above payloads,
 * always in this order. They belong in the same list because on WS /ws they
 * are the top-level keys and the four envelope keys are one level down. */
#define OE_K_TYPE        "type"
#define OE_K_DATA        "data"
/* clang-format on */

/* =============================================================================
 * 2. THE TRANSPORT — which encoder, and the three ways they disagree
 *
 * There are TWO observation encoders in this codebase, not one, and they share
 * no body. This enum is what selects between them. It is the only argument
 * either encoder takes that is not the observation itself.
 *
 * WART-03/04/05: one observation, two transports, three divergences.
 * claim:       an encoder is a function of the value, so one value has one
 *              encoding.
 * reference:   http_server.py coerces with float() and hardcodes metadata=None;
 *              the WebSocket handler calls model_dump_json() on the same object
 *              and returns the full State subclass dump.
 * observed:    HTTP {"observation":{...},"reward":1.0,"done":false,"metadata":null}
 *              WS   {"type":"observation","data":{"observation":{...},
 *                    "reward":true,"done":false}}
 * honoured-by: the two functions in encode.c, kept adjacent so the diff is
 *              readable, and t_encoders.c, which asserts they DISAGREE.
 *
 *   +-------------------+-------------------------------+-----------------------------+
 *   |                   | OE_TX_HTTP                    | OE_TX_WS                    |
 *   +-------------------+-------------------------------+-----------------------------+
 *   | reward            | coerced to a JSON number:     | passed through RAW:         |
 *   |                   | true -> 1.0, 3 -> 3.0         | true, 3, 1.5, null all      |
 *   |                   | (a COERCION, not a cast:      | reach the peer as written   |
 *   |                   |  true becomes 1.0, not 1)     |                             |
 *   +-------------------+-------------------------------+-----------------------------+
 *   | metadata, empty   | key ALWAYS present, as null   | key OMITTED entirely        |
 *   +-------------------+-------------------------------+-----------------------------+
 *   | state             | truncated to the base State:  | the FULL dump, including    |
 *   |                   | episode_id and step_count     | every subclass field the    |
 *   |                   | only, defaulting to null / 0  | environment wrote           |
 *   +-------------------+-------------------------------+-----------------------------+
 *
 * The third row is why the project's README can say: can a non-Python client
 * drive an arbitrary environment? Yes for actions and observations, no for
 * state.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_TX_HTTP = 0, /* POST /reset, POST /step, GET /state */
    OE_TX_WS        /* WS /ws                              */
} oe_transport;

/* =============================================================================
 * 3. CLIENT -> SERVER: five message types
 *
 * Every frame on WS /ws is a text frame holding one JSON object with a `type`
 * and, for three of the five, a `data` object. The models are extra="forbid",
 * so an unrecognised key anywhere in the envelope is a validation error rather
 * than something ignored.
 *
 *   {"type":"reset"[,"data":{...}]}   data OPTIONAL, default {}. The params are
 *                                     forwarded as reset() keyword arguments
 *                                     and are NOT VALIDATED — {"seed":"abc"}
 *                                     succeeds here and is a 422 over HTTP.
 *   {"type":"step","data":{...}}      data REQUIRED, and it is the BARE action
 *                                     object. HTTP wraps the same action under
 *                                     an "action" key; this transport does not.
 *   {"type":"state"}                  data must be ABSENT. Sending "data":{} is
 *                                     extra_forbidden at loc ["data"].
 *   {"type":"close"}                  data must be ABSENT. The one message the
 *                                     server answers with SILENCE.
 *   {"type":"mcp","data":{...}}       data REQUIRED: a JSON-RPC request object.
 *
 * There is NO episode state machine. `step` before `reset` is legal, `step`
 * after `done` is legal, and two `reset`s in a row are legal. Nothing in the
 * reference tracks episode phase, so nothing here does either — inventing one
 * would reject traffic a conforming server accepts.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_MSG_UNKNOWN = 0, /* the `type` was absent, or was not one of the five  */
    OE_MSG_RESET,
    OE_MSG_STEP,
    OE_MSG_STATE,
    OE_MSG_CLOSE,
    OE_MSG_MCP
} oe_msg_kind;

/* [WIRE] The five wire spellings. OE_MSG_UNKNOWN has none: its spelling is
 * whatever the peer sent, and it is echoed back inside "Unknown message type:
 * <it>", which is why decode.c keeps the raw slice rather than this enum. */
const char *oe_msg_kind_name(oe_msg_kind kind);

/* [WIRE] The reverse: a `type` string to its kind, OE_MSG_UNKNOWN for anything
 * else. Exact byte match — the reference compares Python strings and folds
 * nothing, so "Reset" is an unknown type. */
oe_msg_kind oe_msg_kind_of(oe_str type);

/* [WIRE] One decoded client frame. `data` is NULL when the key was absent,
 * which is a different fact from "data was {}" for every one of the five types:
 * absent is legal on reset, an error on step, and REQUIRED on state and close.
 *
 * `raw_type` is the `type` value exactly as sent, kept because an unknown type
 * goes back to the peer verbatim inside the error message. It is a borrowed
 * slice into the frame, never a copy, and it never reaches an output buffer
 * except as a JSON string node handed to the writer. */
typedef struct {                /* [WIRE] */
    oe_msg_kind    kind;
    oe_str         raw_type;
    const oe_json *data;     /* NULL when the key was absent */
    bool           has_data; /* the key was present, even if its value was null */
} oe_msg;

/* =============================================================================
 * 4. SERVER -> CLIENT: four response types
 *
 * Strict lock-step: exactly one response frame per request frame, no
 * correlation ids and no server-initiated pushes. Any extra frame
 * desynchronises the reference client permanently, which is why `close` gets
 * silence rather than an acknowledgement.
 *
 *   {"type":"observation","data":{ ...the four-key envelope... }}
 *   {"type":"state","data":{ ...the full state dump... }}
 *   {"type":"error","data":{"message":...,"code":...[,extras]}}
 *   {"type":"mcp","data":{ ...a JSON-RPC response... }}
 *
 * `type` comes before `data` in every one, and the JSON is compact — no space
 * after ':' or ','. The one exception in the entire server is WS /mcp, which is
 * bare JSON-RPC with no envelope and SPACED separators; see section 7.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_RES_OBSERVATION = 0,
    OE_RES_STATE,
    OE_RES_ERROR,
    OE_RES_MCP
} oe_res_kind;

const char *oe_res_kind_name(oe_res_kind kind);   /* [WIRE] the four spellings */

/* =============================================================================
 * 5. THE SEVEN ERROR STRINGS
 *
 * A closed set, declared as `oe_wserr` in <openenv/openenv.h> because a client
 * branches on it. Reproduced here with the two facts a client cannot see from
 * the enum alone: which extra keys ride along in `data`, and which four leave
 * the socket open.
 *
 *   code                extra keys in `data`               socket after
 *   ------------------  ---------------------------------  ----------------
 *   "INVALID_JSON"      -                                  stays open
 *   "UNKNOWN_TYPE"      -                                  stays open
 *   "VALIDATION_ERROR"  "errors": [ ...pydantic items... ] stays open
 *   "EXECUTION_ERROR"   -                                  stays open
 *   "CAPACITY_REACHED"  "active_sessions", "max_sessions"  CLOSES
 *   "FACTORY_ERROR"     "factory_name"                     CLOSES
 *   "SESSION_ERROR"     -                                  CLOSES
 *
 * The two terminal-on-connect codes are the reason oe_session_open() exists and
 * returns a frame: the reference ACCEPTS the WebSocket upgrade and only then
 * sends CAPACITY_REACHED or FACTORY_ERROR, so those two bytes have no preceding
 * client frame to be a reply to. Refusing at the handshake would be tidier and
 * would not be the protocol.
 *
 * The message strings are fixed formats, pinned verbatim:
 *   "Invalid message"                                    (VALIDATION_ERROR)
 *   "Unknown message type: <the raw type>"               (UNKNOWN_TYPE)
 *   "Invalid JSON: <CPython's json diagnostic>"          (INVALID_JSON)
 *   "Server at capacity: <n>/<m> sessions active. Cannot accept new connections."
 *   "Environment factory '<name>' failed to create instance."
 * and for EXECUTION_ERROR, whatever the environment left in oe_env.last_error.
 * ========================================================================== */

/* [WIRE] The count, so a switch over the codes can be checked against it and a
 * future eighth code cannot be added without the tables noticing. */
#define OE_WSERR_COUNT 8 /* the seven, plus OE_WSERR_NONE */

/* =============================================================================
 * 6. WHERE A VALIDATION ERROR CAME FROM — the `url` rule
 *
 * Each item in a pydantic error array looks like
 *
 *     {"type":"missing","loc":["body","action"],"msg":"Field required",
 *      "input":{...}[,"url":"https://errors.pydantic.dev/2.13/v/missing"]
 *      [,"ctx":{...}]}
 *
 * and the interesting question is when `url` is present. The obvious rule —
 * "present on field errors, absent on envelope errors" — is WRONG, and it is
 * wrong in a way that a plausible reading of the traffic supports:
 *
 *   transport  loc                  type            url?
 *   ---------  -------------------  --------------  ----
 *   http       ["amount"]           int_parsing     yes
 *   http       ["body","action"]    missing         NO
 *   http       ["bogus"]            extra_forbidden yes
 *   ws         ["amount"]           int_parsing     yes
 *   ws         ["data"]             missing         yes     <- envelope-level,
 *                                                              and it HAS url
 *
 * The discriminator is the CODE PATH, not the locality. FastAPI's request-body
 * validator calls errors(include_url=False) and is the only place in the stack
 * that strips the key; it is also the only place that prefixes `loc` with
 * "body". Every other path — including the WebSocket handler's own
 * model_validate — uses plain .errors() and keeps `url`.
 *
 * So the origin travels WITH the error and the key is stripped at exactly one
 * site. Inferring it from the shape of `loc` produces wrong bytes for
 * loc:["data"], which is fixture 57 and would fail the replay.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    /* HTTP request-body validation: a missing "action", no body at all, a
     * malformed body, the wrong Content-Type, seed:-1, timeout_s:0.
     * `loc` is prefixed with "body"; `url` is ABSENT.
     * Exactly one call site in this program passes this value. */
    OE_ERRS_HTTP_ENVELOPE = 0,

    /* Everything else: HTTP action validation, ALL WebSocket envelope
     * validation, ALL WebSocket action validation.
     * `loc` is not prefixed; `url` is PRESENT. */
    OE_ERRS_PYDANTIC
} oe_errs_origin;

/* [WIRE] The version segment of the documentation URL. It is the pydantic minor
 * the reference was running, and it is on the wire in every error item that
 * carries a url, so it is a pinned constant and not a formatting choice. */
#define OE_PYDANTIC_URL_BASE "https://errors.pydantic.dev/2.13/v/"

/* =============================================================================
 * 7. THE JSON-RPC DIALECT — four methods, six codes, three framings
 *
 * OpenEnv's /mcp is not MCP. RFC 003 declares it a deliberately non-conformant
 * custom transport: there is no `initialize`, no session header, no SSE, no
 * resources, no notifications-as-notifications. What exists is JSON-RPC 2.0
 * with four methods, reachable three ways:
 *
 *   POST /mcp             bare JSON-RPC, compact, HTTP 200 even for errors
 *   WS /mcp               bare JSON-RPC, SPACED separators (", " and ": ")
 *   {"type":"mcp"} on /ws the same object wrapped in the envelope, compact
 *
 * The spacing difference is real and is the same server: one path serialises
 * with json.dumps' default separators and the other with pydantic's compact
 * ones. Two encodings of one dialect, chosen by which socket you arrived on.
 *
 * Response key order is jsonrpc, id, then EXACTLY ONE of error or result — and
 * `result` is emitted even when it is null. An `error` always carries all three
 * of code, message and data, with data:null when there is nothing to say.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_RPC_UNKNOWN = 0,          /* -> -32601 Method not found: <m> */
    OE_RPC_TOOLS_LIST,           /* "tools/list"                    */
    OE_RPC_TOOLS_CALL,           /* "tools/call"                    */
    OE_RPC_SESSION_CREATE,       /* "openenv/session/create"        */
    OE_RPC_SESSION_CLOSE         /* "openenv/session/close"         */
} oe_rpc_method;

const char   *oe_rpc_method_name(oe_rpc_method m); /* [WIRE] the four spellings */
oe_rpc_method oe_rpc_method_of(oe_str name);       /* [WIRE] UNKNOWN otherwise  */

/* [WIRE] The six codes. Five are JSON-RPC 2.0's own; -32000 is the reference's
 * server-defined slot, and it is emitted on exactly one path here — the session
 * extension we decline, in src/server/mcp.c. (This comment said "declared but
 * never emitted" for as long as that host code has existed; the correction is
 * recorded rather than quietly made, because a header that describes the wire
 * is worth no more than its last check against it.)
 *
 * Four assignments are surprising enough to be worth pinning:
 *   - a JSON document that is not an object — a batch array, `5`, `""` — is
 *     PARSE ERROR, not Invalid Request. The catch-all wins.
 *   - a schema violation (missing "jsonrpc", an extra key, a NON-OBJECT
 *     "params") is INVALID REQUEST, not Invalid Params, because validation of
 *     the request model happens before any method is looked at.
 *   - a tools/call carrying no `name` is INVALID PARAMS "Missing 'name' in
 *     params" WHETHER OR NOT the environment has tools, because the dispatcher
 *     answers about the params before it asks the environment anything.
 *     WART-27, and it is the row the tool-table refusal got wrong.
 *   - tools/list, and a tools/call that named a tool, on an environment with no
 *     tool surface are INTERNAL ERROR with the message "Environment does not
 *     support MCP". That is not a stub: it is what the reference emits for a
 *     non-MCP environment, and it is the whole answer for three of the four
 *     environments this project ships. The fourth, envs/echo_tools.c, declares
 *     a table and answers from it. */
/* clang-format off */
#define OE_RPC_PARSE_ERROR      (-32700)
#define OE_RPC_INVALID_REQUEST  (-32600)
#define OE_RPC_METHOD_NOT_FOUND (-32601)
#define OE_RPC_INVALID_PARAMS   (-32602)
#define OE_RPC_INTERNAL_ERROR   (-32603)
#define OE_RPC_SERVER_ERROR     (-32000)
/* clang-format on */

/* [WIRE] There is no enum here for the THREE JSON spellings, and that is
 * deliberate: `oe_json_style` in wire/json_write.h already has OE_JSON_COMPACT,
 * OE_JSON_SPACED and OE_JSON_COMPACT_LEAN_EXP. A second enum that means the same
 * thing is a second thing to keep in agreement — and this comment is the proof,
 * because it said "two" and named two for as long as the third existed:
 *
 *     POST /mcp          OE_JSON_COMPACT             (src/proto/jsonrpc.c:821)
 *     WS   /mcp          OE_JSON_SPACED              (src/proto/jsonrpc.c:826)
 *     WS   /ws           OE_JSON_COMPACT_LEAN_EXP    (src/proto/encode.c:181)
 *     a client's frames  OE_JSON_COMPACT_LEAN_EXP    (client_codec.c:119)
 *     everything else    OE_JSON_COMPACT
 *
 * LEAN_EXP differs from COMPACT only in how a real's exponent is spelled, and
 * that difference is on the wire: 1e-5 is `1e-05` over HTTP and `0.00001` over
 * the WebSocket, because the reference's HTTP bodies are `json.dumps` of a dict
 * and its frames are pydantic's `model_dump_json`. That is row 4 of the
 * divergence table in src/proto/encode.c, and unlike rows 1-3 nothing in the
 * captured corpus pins it — every recorded reward is in the range where the two
 * rules agree. tests/t_encoders.c asserts it against the two libraries' rules
 * instead, and says so.
 *
 * SO IF YOU ARE IMPLEMENTING A SERVER FROM THIS FILE: the episode transport is
 * WS /ws, and it does NOT use CPython's repr. docs/PROTOCOL.md §8 splits its
 * float row by transport for the same reason.
 *
 * That is the whole protocol. Everything else in this directory is the work of
 * turning these types into bytes and back. */

#endif /* OE_PROTO_TYPES_H */
