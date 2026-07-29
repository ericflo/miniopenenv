/* =============================================================================
 * client_codec.c — READ:8b — the client direction, and it is fifty lines
 * shorter than the server's because a client has less to decide.
 *
 * WHAT THIS IS      The executable form of REFERENCE-NOTES.md section 8.B: the
 *                   five messages a client may send, the four it may receive,
 *                   the two fields it must read from the right place, and the
 *                   URL it must dial. Four public functions and no state.
 * WHAT THIS IS NOT  Symmetric with decode.c. A server DECIDES what an invalid
 *                   message is and owes the peer a named code for it; a client
 *                   is a reader of one trusted-by-choice peer and owes nobody
 *                   anything, so the failures here are `oe_err` values for the
 *                   caller rather than frames for the wire.
 * READ THIS AFTER   src/proto/client_codec.h, which carries the three rules
 *                   this file exists to keep, and src/proto/decode.c, which is
 *                   the same conversation from the other chair.
 * KEY FACT          Every function here is a pure function of its arguments,
 *                   which is why tests/t_client.c can drive the whole client
 *                   protocol — the URL table, every message it writes, every
 *                   frame the corpus recorded coming back — with no socket at
 *                   all. The socket is one file away in src/client/client.c and
 *                   it contains no protocol.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 8.B; corpus cases
 *                   55-78; `env_client.py:552,578` and `utils.py:48-55` for the
 *                   two reference behaviours named below.
 *
 * ONE OBSERVED DIFFERENCE THAT IS NOT REPRODUCED, RECORDED HERE SO THAT A
 * READER DIFFING TWO CAPTURES IS NOT SURPRISED. The reference client serialises
 * its frames with `json.dumps(message)` (`env_client.py:578`), whose default
 * separators put a space after every `:` and `,` — so a capture of the real
 * Python client shows `{"type": "reset", "data": {}}` and a capture of this one
 * shows `{"type":"reset","data":{}}`. Nothing on the receiving side can tell:
 * both are the same JSON document, and the server hands the bytes to a parser
 * before it looks at them. The spacing is only ever load-bearing in the other
 * direction, on WS /mcp, where this program reproduces it exactly (WART-13).
 * ========================================================================== */

#include "proto/client_codec.h"

#include "openenv/openenv.h"
#include "proto/types.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* =============================================================================
 * 1. CLIENT -> SERVER
 * ========================================================================== */

/* The `data` column of the table in client_codec.h, as code. It is a function
 * rather than four `if`s at the call site so that "which messages carry data"
 * is stated once, in the order the enum states the five types, and so that
 * -Wswitch-enum fails the build if a sixth type is ever added above it. */
typedef enum {
    DATA_FORBIDDEN = 0, /* state, close: the key must be ABSENT      */
    DATA_OPTIONAL,      /* reset: with or without, both conformant   */
    DATA_REQUIRED       /* step, mcp: absent is a VALIDATION_ERROR   */
} data_policy;

static bool policy_of(oe_msg_kind kind, data_policy *out)
{
    switch (kind) {
    case OE_MSG_RESET:
        *out = DATA_OPTIONAL;
        return true;
    case OE_MSG_STEP:
        *out = DATA_REQUIRED;
        return true;
    case OE_MSG_STATE:
        *out = DATA_FORBIDDEN;
        return true;
    case OE_MSG_CLOSE:
        *out = DATA_FORBIDDEN;
        return true;
    case OE_MSG_MCP:
        *out = DATA_REQUIRED;
        return true;
    case OE_MSG_UNKNOWN:
        break;
    }
    /* OE_MSG_UNKNOWN is a decoder's answer for a `type` it did not recognise,
     * never a message anybody may send. There is no wire spelling for it. */
    return false;
}

oe_err oe__client_encode(oe_buf *out, oe_msg_kind kind, const oe_json *data)
{
    data_policy policy = DATA_FORBIDDEN;
    oe_jw       w;

    if (out == NULL || !policy_of(kind, &policy)) {
        return OE_EUSAGE;
    }
    if (data == NULL && policy == DATA_REQUIRED) {
        return OE_EUSAGE;
    }
    if (data != NULL) {
        if (policy == DATA_FORBIDDEN) {
            return OE_EUSAGE;
        }
        /* Every `data` this protocol has is an object: the reset params, the
         * bare action, the JSON-RPC request. A server answers a scalar there
         * with a VALIDATION_ERROR, so sending one costs a round trip to be told
         * what is knowable here. */
        if (!oe_json_is_obj(data)) {
            return OE_EUSAGE;
        }
    }

    /* Compact, and the same real-number spelling the rest of this program
     * writes: a client sends floats inside actions, and a client that spelled
     * 1e-06 where the server spells 1e-6 would be the only thing in the
     * repository doing so. */
    oe_jw_init(&w, out, OE_JSON_COMPACT_LEAN_EXP);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR(OE_K_TYPE));
    oe_jw_str(&w, oe_str_cstr(oe_msg_kind_name(kind)));
    if (data != NULL) {
        /* WART-16: the action is BARE here. `POST /step` wraps the same object
         * under an "action" key and this transport does not, so a client that
         * sends {"action":{...}} as its data gets `extra_forbidden` on the key
         * `action` (corpus case 71).
         * claim:      one action has one encoding.
         * reference:  ws_server.py reads `message.data` as the action model;
         *             http_server.py reads `body.action`.
         * observed:   WS   {"type":"step","data":{"amount":1}}
         *             HTTP {"action":{"amount":1}}
         * honoured-by: this line, which writes `data` and nothing around it,
         *             and the twin marker in src/proto/decode.c. */
        oe_jw_key(&w, OE_STR(OE_K_DATA));
        oe_jw_json(&w, data);
    }
    oe_jw_obj_close(&w);
    return oe_jw_finish(&w);
}

/* =============================================================================
 * 2. SERVER -> CLIENT
 * ========================================================================== */

oe_reward oe__reward_of(const oe_json *v)
{
    oe_reward r = OE_REWARD_NULL;

    /* Four arms and no default value anywhere: `reward` is the one field in
     * OpenEnv whose JSON TYPE is information, and a client that folded these
     * into a double would report 1.0 for a `true` the server never coerced.
     * WART-03 is the encoder that does the folding, and it is the other
     * transport. */
    switch (oe_json_kind_of(v)) {
    case OE_BOOL:
        r = OE_REWARD_BOOL(oe_json_bool(v, false));
        break;
    case OE_INT:
        r = OE_REWARD_INT(oe_json_int(v, 0));
        break;
    case OE_REAL:
        r = OE_REWARD_REAL(oe_json_real(v, 0.0));
        break;
    case OE_NULL:
    case OE_STR:
    case OE_ARR:
    case OE_OBJ:
        break; /* absent, null, or a shape no reward has ever had */
    }
    return r;
}

oe_wserr oe__wserr_of_name(oe_str name)
{
    int i;

    /* Read out of the same table that writes them, rather than a second list:
     * a reverse mapping that can disagree with its forward mapping is a bug
     * waiting for the day somebody fixes a spelling in one of them. */
    for (i = 1; i < OE_WSERR_COUNT; i++) {
        oe_wserr code = (oe_wserr) i;

        if (oe_str_eq(name, oe_str_cstr(oe_wserr_name(code)))) {
            return code;
        }
    }
    return OE_WSERR_NONE;
}

static bool res_kind_of(oe_str type, oe_res_kind *out)
{
    int i;

    for (i = 0; i <= (int) OE_RES_MCP; i++) {
        oe_res_kind kind = (oe_res_kind) i;

        if (oe_str_eq(type, oe_str_cstr(oe_res_kind_name(kind)))) {
            *out = kind;
            return true;
        }
    }
    return false;
}

/* MUST 8.B.14: `metadata` is optional at the top level of a WebSocket envelope
 * — it is emitted only when it has a member (WART-02) — and a client falls back
 * to the copy inside `observation`, which is always there. Both spellings mean
 * the same thing and neither is an error; NULL here means the server sent
 * neither, which is also not an error. */
static const oe_json *metadata_of(const oe_json *data, const oe_json *obs)
{
    const oe_json *m = oe_json_get(data, OE_STR(OE_K_METADATA));

    if (m != NULL && !oe_json_is_null(m)) {
        return m;
    }
    m = oe_json_get(obs, OE_STR(OE_K_METADATA));
    if (m != NULL && !oe_json_is_null(m)) {
        return m;
    }
    return NULL;
}

oe_err oe__client_decode(oe_arena *a, oe_str frame, oe_res_msg *out)
{
    const oe_json *data;
    oe_json       *root;
    oe_str         type = oe_str_empty();
    oe_err         st   = OE_OK;

    if (a == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    memset(out, 0, sizeof *out);

    root = oe_json_parse(a, frame.p, frame.n, &st);
    if (st != OE_OK) {
        /* Every way bytes fail to become a document is one answer to a client
         * — they are not JSON — with one exception that is about us and not
         * about them: our own arena refusing. A client that reported "the
         * server sent malformed JSON" because it ran out of memory would send
         * its operator looking in the wrong process. */
        return (st == OE_ENOMEM) ? OE_ENOMEM : OE_EJSON;
    }

    /* STRICT AT THE ENVELOPE. A frame whose `type` this program does not know
     * cannot be skipped and hoped past: the transport is lock-step, so the next
     * frame on the socket is the answer to the NEXT request, and a client that
     * silently discards one response is a client that answers every subsequent
     * call with the previous call's data. */
    if (!oe_json_is_obj(root)
        || !oe_json_str(oe_json_get(root, OE_STR(OE_K_TYPE)), &type)
        || !res_kind_of(type, &out->kind)) {
        return OE_EVALID;
    }
    data = oe_json_get(root, OE_STR(OE_K_DATA));
    if (!oe_json_is_obj(data)) {
        return OE_EVALID;
    }
    out->data = data;

    switch (out->kind) {
    case OE_RES_OBSERVATION:
        /* MUST 8.B.12, and the single most common client bug in this protocol:
         * `reward` and `done` come off the TOP LEVEL of `data`. They are MOVED
         * there and not copied — the reference takes the inner dump with
         * exclude={"reward","done"} (`serialization.py:155-160`) — so THE KEYS
         * ARE ABSENT FROM THE NESTED `observation` OBJECT. Not one of the
         * observation payloads in the captured corpus carries them, on either
         * transport; tests/t_client.c walks every one and asserts the zero.
         *
         * WHICH MAKES THE SCHEMA THE TRAP, NOT THE WIRE. `GET /schema`
         * publishes `done` and `reward` as properties OF THE OBSERVATION, with
         * defaults `false` and `null`, because it is generated from the model
         * that declares them and the exclusion happens later, at dump time. A
         * client written from that document looks inside the observation and
         * finds nothing there — and what it reports is its own lookup default,
         * not a value any server sent. Two shipped upstream environments do
         * exactly this: `envs/chess_env/client.py:73-74` in the reference tree
         * reads both with `obs_data.get("done", False)` / `.get("reward", 0.0)`
         * and returns them as the step's own result, and
         * `envs/sumo_rl_env/client.py:107-108` does the same into its
         * observation object (its StepResult reads the top level, so only half
         * of that one is wrong). An episode that never ends and a reward that
         * is never paid, both supplied by a default argument.
         *
         * MUST 8.B.15 is the line under it: everything else inside
         * `observation` belongs to the environment and is handed back whole. */
        out->result.observation = oe_json_get(data, OE_STR(OE_K_OBSERVATION));
        out->result.reward = oe__reward_of(oe_json_get(data, OE_STR(OE_K_REWARD)));
        out->result.done   = oe_json_bool(oe_json_get(data, OE_STR(OE_K_DONE)), false);
        out->result.metadata = metadata_of(data, out->result.observation);
        break;

    case OE_RES_ERROR:
        /* MUST 8.B.11: branch on the CODE. The message beside it is prose for a
         * human — the reference composes some of it from a Python exception —
         * and three of the seven codes mean the socket is already closing. */
        out->result.error =
            oe__wserr_of_name(oe_str_cstr(oe_obj_get_str(data, "code", "")));
        out->result.message = oe_obj_get_str(data, "message", NULL);
        break;

    case OE_RES_STATE:
    case OE_RES_MCP:
        /* Both are `data` and nothing else: a state dump is whatever the
         * environment's State subclass holds (WART-05) and an mcp response is a
         * JSON-RPC object. Neither has an envelope for this layer to read. */
        break;
    }
    return OE_OK;
}

/* =============================================================================
 * 3. THE URL
 * ========================================================================== */

oe_err oe__client_ws_url(oe_arena *a, oe_str base_url, oe_str *out)
{
    oe_buf b;

    if (a == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    *out = oe_str_empty();

    /* rstrip("/"), and it strips ALL of them. `http://h//` and `http://h` are
     * the same base URL to the reference and must be the same one here. */
    while (base_url.n > 0 && base_url.p[base_url.n - 1] == '/') {
        base_url.n--;
    }
    if (base_url.n == 0) {
        /* The reference would render "/" as `ws:///ws`, which resolves to no
         * host and fails at the socket. Refusing it here is our one divergence
         * in this function, and it turns a connection error into a usage
         * error, which is what it is. */
        return OE_EUSAGE;
    }

    oe_buf_init(&b, a);
    /* The comparisons are case-SENSITIVE, exactly as Python's str.startswith
     * is. `HTTP://h` therefore takes the last arm and becomes `ws://HTTP://h`,
     * which fails to dial — the same outcome the reference produces, reached
     * the same way. A client that quietly folded the case would accept a base
     * URL the reference rejects and hide the difference. */
    if (oe_str_starts_with(base_url, OE_STR("http://"))) {
        oe_buf_put_cstr(&b, "ws://");
        oe_buf_put_str(&b, oe_str_of(base_url.p + 7, base_url.n - 7));
    } else if (oe_str_starts_with(base_url, OE_STR("https://"))) {
        oe_buf_put_cstr(&b, "wss://");
        oe_buf_put_str(&b, oe_str_of(base_url.p + 8, base_url.n - 8));
    } else if (oe_str_starts_with(base_url, OE_STR("ws://"))
               || oe_str_starts_with(base_url, OE_STR("wss://"))) {
        oe_buf_put_str(&b, base_url); /* already a WebSocket URL; left alone */
    } else {
        oe_buf_put_cstr(&b, "ws://"); /* a bare host is legal input */
        oe_buf_put_str(&b, base_url);
    }

    /* The literal route, appended last and never with a query string. There is
     * no session id, no token and no protocol version in OpenEnv to put in one
     * (MUST 8.B.1), and a client that added `?x=1` would be inventing protocol
     * — which is the one thing this repository exists not to do. */
    oe_buf_put_cstr(&b, "/ws");

    if (!oe_buf_ok(&b)) {
        return OE_ENOMEM;
    }
    *out = oe_buf_str(&b);
    return OE_OK;
}
