/* t_client.c — the client, mostly without a socket. Not protocol; see
 * docs/TOUR.md.
 *
 * WHAT THIS PROVES, AND WHY MOST OF IT NEEDS NO NETWORK. src/client/ is split
 * the same way src/server/ is: everything that DECIDES is a pure function in
 * src/proto/client_codec.c — the URL a base URL derives to, the bytes of each
 * of the five messages, the rules for reading each of the four responses — and
 * only the waiting is in src/client/client.c. So parts 1 to 5 below open no
 * port, take no wall clock and would pass on a machine with no networking at
 * all, and every server frame in the captured reference corpus is decoded here
 * with no Python and no socket.
 *
 * PART 6 IS THE EXCEPTION AND IT EARNS IT. It forks, runs our own server in the
 * child, and drives a whole episode through the real client against a real
 * socket — because a lock-step client is a claim about TIME as much as about
 * bytes, and the two things it must get right there (a ping answered mid-call,
 * a frame that is larger than the buffer it started with) cannot be observed in
 * a pure function. If the fork or the port is unavailable the case prints a
 * loud SKIP: a skip you cannot see is the one thing that would make this file
 * worthless.
 *
 * THE SHARPEST CASE IN THE FILE is the last one. It builds an observation of
 * 400,000 bytes — larger than OE_WS_MAX_FRAME, the cap a server applies to what
 * IT will accept — and shows the client receiving it whole in a single
 * unfragmented frame. That is the asymmetric-cap decision, resolved and
 * demonstrated: a server chooses what it will accept, a client must accept what
 * the peer sends, and the two numbers live beside each other in wire/limits.h,
 * which carries the whole argument at the constant.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "client/client.h"
#include "cov.h"
#include "openenv/openenv.h"
#include "proto/client_codec.h"
#include "proto/types.h"
#include "t.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* One arena for the whole file, reset between cases. Nothing here is long-lived
 * except the corpus, which gets its own. */
static oe_arena *A;

static oe_str S(const char *z)
{
    return oe_str_cstr(z);
}

/* =============================================================================
 * 1. THE URL — MUST 8.B.1, which is five lines of Python and one of ours
 * ========================================================================== */

static void the_url_derivation_table(void)
{
    /* clang-format off */
    static const struct { const char *base; const char *want; } rows[] = {
        /* the ordinary case, and the one every provider produces */
        { "http://127.0.0.1:8000",     "ws://127.0.0.1:8000/ws"     },
        /* rstrip("/") strips ALL of them, not one */
        { "http://127.0.0.1:8000/",    "ws://127.0.0.1:8000/ws"     },
        { "http://127.0.0.1:8000///",  "ws://127.0.0.1:8000/ws"     },
        { "https://example.org",       "wss://example.org/ws"       },
        /* already a WebSocket URL: left alone but for the route */
        { "ws://h:1",                  "ws://h:1/ws"                },
        { "wss://h",                   "wss://h/ws"                 },
        /* a bare host is legal input and becomes ws:// */
        { "127.0.0.1:8000",            "ws://127.0.0.1:8000/ws"     },
        { "localhost",                 "ws://localhost/ws"          },
        /* a base PATH survives, which is how a path-prefixing proxy works */
        { "http://h/prefix",           "ws://h/prefix/ws"           },
        { "http://h/prefix/",          "ws://h/prefix/ws"           },
        { "http://[::1]:8000",         "ws://[::1]:8000/ws"         },
        /* str.startswith is case-SENSITIVE in Python and so is this: the
         * uppercase scheme takes the bare-host arm, exactly as it does in the
         * reference, and produces a URL that will fail to dial. Reproducing the
         * failure is the point — folding the case would accept a base URL the
         * reference rejects. */
        { "HTTP://h",                  "ws://HTTP://h/ws"           }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        oe_str got = oe_str_empty();

        T_EQ_INT(oe__client_ws_url(A, S(rows[i].base), &got), OE_OK);
        T_EQ_MEM(got.p, got.n, rows[i].want, strlen(rows[i].want));
    }
}

static void no_derived_url_ever_carries_a_query(void)
{
    static const char *bases[] = { "http://h:8000", "h", "ws://h/p" };
    size_t             i;

    /* MUST 8.B.1's last clause. There is no session id, no token and no
     * protocol version in OpenEnv to put in a query string, so a client that
     * added one would be inventing protocol. */
    for (i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        oe_str got = oe_str_empty();
        size_t at  = 0;

        T_EQ_INT(oe__client_ws_url(A, S(bases[i]), &got), OE_OK);
        T_TRUE(!oe_str_chr(got, '?', &at));
        T_TRUE(!oe_str_chr(got, '#', &at));
    }
}

static void a_base_url_that_is_only_slashes_is_a_usage_error(void)
{
    oe_str got = oe_str_empty();

    T_EQ_INT(oe__client_ws_url(A, S(""), &got), OE_EUSAGE);
    T_EQ_INT(oe__client_ws_url(A, S("/"), &got), OE_EUSAGE);
    T_EQ_INT(oe__client_ws_url(A, S("////"), &got), OE_EUSAGE);
}

/* =============================================================================
 * 2. THE DIAL — the part that is nobody's protocol
 * ========================================================================== */

static void the_dial_table(void)
{
    oe_dial d;

    T_EQ_INT(oe__client_dial_parse(A, S("ws://127.0.0.1:8000/ws"), &d), OE_OK);
    T_EQ_STR(d.host, "127.0.0.1");
    T_EQ_INT(d.port, 8000);
    T_EQ_MEM(d.authority.p, d.authority.n, "127.0.0.1:8000", 14);
    T_EQ_MEM(d.path.p, d.path.n, "/ws", 3);
    T_EQ_INT(d.base.n, 0);
    T_TRUE(!d.tls);

    /* No port in the URL means the SCHEME's default, not the container
     * contract's 8000: a URL that named no port is asking for the standard
     * one, and guessing 8000 would dial somewhere nobody wrote down. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h/ws"), &d), OE_OK);
    T_EQ_INT(d.port, 80);
    T_EQ_INT(oe__client_dial_parse(A, S("wss://h/ws"), &d), OE_OK);
    T_EQ_INT(d.port, 443);
    T_TRUE(d.tls);

    /* An IPv6 literal keeps its brackets in the Host header and loses them for
     * the resolver, because those are two different strings. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://[::1]:8000/ws"), &d), OE_OK);
    T_EQ_STR(d.host, "::1");
    T_EQ_INT(d.port, 8000);
    T_EQ_MEM(d.authority.p, d.authority.n, "[::1]:8000", 10);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://[::1]/ws"), &d), OE_OK);
    T_EQ_STR(d.host, "::1");
    T_EQ_INT(d.port, 80);

    /* The base path every HTTP route hangs off: the derived path without the
     * `/ws` the protocol layer appended. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h/prefix/ws"), &d), OE_OK);
    T_EQ_MEM(d.base.p, d.base.n, "/prefix", 7);
    T_EQ_MEM(d.path.p, d.path.n, "/prefix/ws", 10);
}

static void a_url_that_could_forge_a_header_is_refused(void)
{
    oe_dial d;

    /* SAFETY: these two spans are written into the request line and the Host
     * header by src/wire/ws.c, which does not inspect them. Every one of the
     * URLs below would otherwise put a header of the caller's choosing into our
     * upgrade request. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h\r\nX-Evil: 1/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h\nX-Evil: 1/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h /ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h/w s"), &d), OE_EUSAGE);
}

static void a_url_this_client_will_not_dial(void)
{
    oe_dial d;

    /* Credentials: OpenEnv has no authentication of any kind (MUST 8.B.3). */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://user:pw@h/ws"), &d), OE_EUSAGE);
    /* A query or a fragment. The reference appends `/ws` after them and dials a
     * target no router matches; refusing names the problem where it was made. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h/x?a=1/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h/x#f/ws"), &d), OE_EUSAGE);
    /* Ports that are not ports. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h:0/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h:70000/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h:abc/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h:/ws"), &d), OE_EUSAGE);
    /* No host, no scheme, no path. */
    T_EQ_INT(oe__client_dial_parse(A, S("ws:///ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("http://h/ws"), &d), OE_EUSAGE);
    T_EQ_INT(oe__client_dial_parse(A, S("ws://h"), &d), OE_EUSAGE);
}

/* THE SAME TABLE, ASKED THROUGH THE PUBLIC SURFACE, because a caller of the
 * installed header cannot see `oe_dial` and every one of the rows above reaches
 * it as one flat OE_EUSAGE. The distinction this case pins is the one an example
 * got wrong for as long as it existed: `https://` is a limit of OURS and is
 * permanent, while everything else here is a typo, and a program that cannot
 * tell them apart reports "the server never became healthy" about a host it
 * never dialled. */
static void the_two_shapes_of_a_refused_url_are_told_apart(void)
{
    /* The one permanent refusal, in both spellings a caller can write it. */
    T_EQ_INT(oe_client_url_verdict("https://example.org"), OE_URL_NO_TLS);
    T_EQ_INT(oe_client_url_verdict("wss://example.org"), OE_URL_NO_TLS);
    T_EQ_INT(oe_client_url_verdict("https://example.org:8443/base"), OE_URL_NO_TLS);
    /* Uppercase is the same scheme (RFC 3986 §3.1) and the derivation lowercases
     * nothing, so this row is here to record what the answer actually is rather
     * than what it ought to be: it is not recognised as TLS, and it is refused
     * anyway — never dialled, never downgraded. */
    T_EQ_INT(oe_client_url_verdict("HTTPS://example.org"), OE_URL_MALFORMED);

    /* Everything else the dial parser refuses, which is the caller's to fix. */
    T_EQ_INT(oe_client_url_verdict("http://user:pw@h"), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict("http://h/x?a=1"), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict("http://h:70000"), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict("http://h/a b"), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict("/"), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict(""), OE_URL_MALFORMED);
    T_EQ_INT(oe_client_url_verdict(NULL), OE_URL_MALFORMED);

    /* And the URLs it will dial, including the bare host the derivation turns
     * into `ws://`. A verdict that answered NO_TLS or MALFORMED here would send
     * a caller to a proxy it does not need. */
    T_EQ_INT(oe_client_url_verdict("http://127.0.0.1:8000"), OE_URL_OK);
    T_EQ_INT(oe_client_url_verdict("http://127.0.0.1:8000/"), OE_URL_OK);
    T_EQ_INT(oe_client_url_verdict("http://h/prefix"), OE_URL_OK);
    T_EQ_INT(oe_client_url_verdict("127.0.0.1:8000"), OE_URL_OK);
    T_EQ_INT(oe_client_url_verdict("ws://h"), OE_URL_OK);

    /* THE VERDICT AND THE CALL AGREE, which is the property that keeps this
     * function from becoming a second opinion. `oe_client_open` answers
     * OE_EUSAGE for exactly the URLs above that are not OE_URL_OK, and it
     * answers it WITHOUT OPENING A SOCKET — the deadlines are 200 ms, so a row
     * that dialled anything would take longer than the whole case does. */
    {
        static const char *const refused[] = { "https://example.invalid",
                                               "wss://example.invalid",
                                               "http://user:pw@h",
                                               "http://h/x?a=1",
                                               "/",
                                               "" };
        oe_client_opts           o;
        size_t                   i;

        memset(&o, 0, sizeof o);
        o.connect_timeout_ms = 200;
        o.health_wait_ms     = 200;
        for (i = 0; i < sizeof refused / sizeof refused[0]; i++) {
            oe_client *c = NULL;

            T_TRUE(oe_client_url_verdict(refused[i]) != OE_URL_OK);
            T_EQ_INT(oe_client_open(refused[i], &o, &c), OE_EUSAGE);
            T_TRUE(c == NULL);
            T_EQ_INT(oe_client_wait_healthy(refused[i], 200), OE_EUSAGE);
        }
    }
}

/* =============================================================================
 * 3. WHAT A CLIENT WRITES — five messages, exact bytes
 * ========================================================================== */

static oe_str encoded(oe_msg_kind kind, const oe_json *data, oe_err *st)
{
    oe_buf b;

    oe_buf_init(&b, A);
    *st = oe__client_encode(&b, kind, data);
    return oe_buf_str(&b);
}

static void the_five_messages_a_client_may_send(void)
{
    oe_json *params;
    oe_json *action;
    oe_json *rpc;
    oe_str   got;
    oe_err   st = OE_OK;

    got = encoded(OE_MSG_RESET, NULL, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"reset\"}", 16);

    /* `data` present but empty is a DIFFERENT message from `data` absent, and
     * both are conformant on reset. The reference client sends this one. */
    params = oe_json_obj(A);
    got    = encoded(OE_MSG_RESET, params, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"reset\",\"data\":{}}", 26);

    oe_obj_set_int(params, "seed", 7);
    got = encoded(OE_MSG_RESET, params, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"reset\",\"data\":{\"seed\":7}}", 34);

    /* WART-16 from the sending side: the action is BARE. `{"action":{...}}` is
     * the HTTP spelling and is an extra key here (corpus case 71). */
    action = oe_json_obj(A);
    oe_obj_set_int(action, "amount", 1);
    got = encoded(OE_MSG_STEP, action, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"step\",\"data\":{\"amount\":1}}", 35);

    got = encoded(OE_MSG_STATE, NULL, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"state\"}", 16);

    got = encoded(OE_MSG_CLOSE, NULL, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n, "{\"type\":\"close\"}", 16);

    rpc = oe_json_obj(A);
    oe_obj_set_str(rpc, "jsonrpc", "2.0");
    oe_obj_set_str(rpc, "method", "tools/list");
    oe_obj_set_int(rpc, "id", 1);
    got = encoded(OE_MSG_MCP, rpc, &st);
    T_EQ_INT(st, OE_OK);
    T_EQ_MEM(got.p, got.n,
             "{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\","
             "\"method\":\"tools/list\",\"id\":1}}",
             68);
}

static void a_message_this_protocol_cannot_spell_costs_no_round_trip(void)
{
    oe_json *obj = oe_json_obj(A);
    oe_json *arr = oe_json_arr(A);
    oe_str   got;
    oe_err   st = OE_OK;

    /* `state` and `close` take NO data key: sending one is extra_forbidden at
     * loc ["data"] (corpus cases 68 and 69), and the close does not even
     * close. Every one of these is knowable here, so none of them is worth a
     * frame and an answer. */
    got = encoded(OE_MSG_STATE, obj, &st);
    T_EQ_INT(st, OE_EUSAGE);
    T_EQ_INT(got.n, 0);
    got = encoded(OE_MSG_CLOSE, obj, &st);
    T_EQ_INT(st, OE_EUSAGE);

    /* `step` and `mcp` REQUIRE it (corpus case 65). */
    got = encoded(OE_MSG_STEP, NULL, &st);
    T_EQ_INT(st, OE_EUSAGE);
    got = encoded(OE_MSG_MCP, NULL, &st);
    T_EQ_INT(st, OE_EUSAGE);

    /* Every `data` this protocol has is an object. */
    got = encoded(OE_MSG_STEP, arr, &st);
    T_EQ_INT(st, OE_EUSAGE);

    /* OE_MSG_UNKNOWN is a decoder's answer for a type it did not recognise; it
     * has no wire spelling and cannot be sent. */
    got = encoded(OE_MSG_UNKNOWN, NULL, &st);
    T_EQ_INT(st, OE_EUSAGE);
    T_EQ_INT(got.n, 0);
}

/* =============================================================================
 * 4. WHAT A CLIENT READS
 * ========================================================================== */

static oe_err decode(const char *frame, oe_res_msg *out)
{
    return oe__client_decode(A, S(frame), out);
}

static void reward_arrives_as_four_json_types_and_all_four_survive(void)
{
    oe_res_msg m;

    /* MUST 8.B.13, and these five frames are corpus case 55 verbatim — a
     * Python environment returning None, True, False, 3 and 1.5, over a
     * transport that coerces none of them. A client whose reward field is a
     * double reports 1.0 for the `true` and loses the distinction between an
     * integer 3 and a float 3.0 that the same server draws. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":null,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_NULL);

    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":true,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_BOOL);
    T_TRUE(m.result.reward.as.b);

    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":false,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_BOOL);
    T_TRUE(!m.result.reward.as.b);

    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":3,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_INT);
    T_EQ_INT(m.result.reward.as.i, 3);

    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":1.5,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_REAL);
    T_TRUE(m.result.reward.as.d > 1.49 && m.result.reward.as.d < 1.51);

    /* `2.0` is a REAL and not an integer: the tag follows how the number was
     * WRITTEN, which is the whole reason this program has two number kinds. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                    "\"reward\":2.0,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_REAL);

    /* An absent reward is a null one, and so is a shape no reward has had. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":{}}}", &m),
             OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_NULL);
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"reward\":\"3\"}}", &m), OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_NULL);
}

/* Corpus case 56, frame 2, byte for byte: the step that ends an episode, from a
 * real server. It is the fixture for the two cases below, and the load-bearing
 * thing about it is what it does NOT contain — search it for a `done` inside
 * `observation` and there is not one. */
static const char *const RECORDED_OBSERVATION =
    "{\"type\":\"observation\",\"data\":{"
    "\"observation\":{\"metadata\":{\"steps\":2},\"total\":6,\"last_note\":\"b\"},"
    "\"reward\":6.0,\"done\":true,\"metadata\":{\"steps\":2}}}";

static void reward_and_done_are_read_from_the_top_level(void)
{
    oe_res_msg m;

    /* MUST 8.B.12, and the single most common client bug in this protocol. The
     * two values are MOVED to the top of `data`, not copied: the reference
     * takes the inner dump with exclude={"reward","done"}
     * (serialization.py:155-160), so the keys are ABSENT from `observation`.
     * The frame is recorded, not invented, and this case is built so that a
     * client reading the wrong place gets the opposite answer to every
     * question. */
    T_EQ_INT(decode(RECORDED_OBSERVATION, &m), OE_OK);
    T_EQ_INT(m.result.reward.tag, OE_R_REAL);
    T_TRUE(m.result.reward.as.d > 5.9);
    T_TRUE(m.result.done);

    /* ABSENT, and that is the correction. `oe_json_get` answers NULL for a key
     * that is not there, and both of these are not there — an earlier revision
     * of this file pinned `{"reward":null,"done":false}` inside the observation
     * and called it "what a real server sends", which no server has ever sent.
     * The values a naive reader reports are its own defaults. */
    T_TRUE(oe_json_get(m.result.observation, S("done")) == NULL);
    T_TRUE(oe_json_get(m.result.observation, S("reward")) == NULL);

    /* The naive read, in C. `oe_obj_get_bool(o, k, fb)` is the exact shape of
     * Python's `obs_data.get("done", False)` — the fallback is the CALLER's,
     * supplied by the call and not by the wire — and it is what
     * envs/chess_env/client.py:73 does in the reference tree. It answers false
     * about an episode that has ended, and nothing anywhere reports an error. */
    T_TRUE(!oe_obj_get_bool(m.result.observation, "done", false));
    T_TRUE(oe_obj_get_bool(m.result.observation, "done", true)); /* same key! */

    /* And the observation is handed back whole: it is the environment's object
     * and this layer does not edit it. */
    T_EQ_INT(oe_obj_get_int(m.result.observation, "total", 0), 6);

    /* A shape NO SERVER HAS BEEN OBSERVED TO SEND, kept because the decoder's
     * correctness must not depend on the myth being false: even if a nested
     * copy did arrive, and even if it contradicted the truth, this decoder
     * reads the top level and nothing else. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{"
                    "\"observation\":{\"reward\":null,\"done\":false,\"total\":6},"
                    "\"reward\":6.0,\"done\":true}}",
                    &m),
             OE_OK);
    T_TRUE(m.result.done);
    T_EQ_INT(m.result.reward.tag, OE_R_REAL);
}

static void unknown_keys_inside_an_observation_are_normal(void)
{
    oe_res_msg m;

    /* MUST 8.B.15. An observation is whatever the environment declared, so a
     * client that refused a key it had not heard of would work against exactly
     * one environment. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":"
                    "{\"pixels\":[1,2],\"mystery\":{\"deep\":true}},"
                    "\"reward\":1,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(oe_len(oe_obj_get(m.result.observation, "pixels")), 2);
    T_TRUE(oe_obj_get_bool(oe_obj_get(m.result.observation, "mystery"), "deep", false));
}

static void metadata_is_optional_and_falls_back_to_the_observation(void)
{
    oe_res_msg m;

    /* MUST 8.B.14 and WART-02: on this transport the top-level `metadata` is
     * emitted only when it has a member, and the copy nested inside the
     * observation is always there. Three shapes, one answer. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":"
                    "{\"metadata\":{\"steps\":2}},\"reward\":1,\"done\":false,"
                    "\"metadata\":{\"steps\":2}}}",
                    &m),
             OE_OK);
    T_EQ_INT(oe_obj_get_int(m.result.metadata, "steps", 0), 2);

    /* Hoisted key omitted — the empty-metadata case, which is what a reset
     * returns. The nested copy is empty too, so there is nothing to report. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":"
                    "{\"metadata\":{}},\"reward\":null,\"done\":false}}",
                    &m),
             OE_OK);
    T_EQ_INT(oe_len(m.result.metadata), 0);

    /* HTTP spells the same absence as `null` (WART-04). A client that has to
     * read both transports must treat that as "no metadata" rather than as a
     * value, and the fallback finds the nested copy. */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":{\"observation\":"
                    "{\"metadata\":{\"steps\":1}},\"metadata\":null}}",
                    &m),
             OE_OK);
    T_EQ_INT(oe_obj_get_int(m.result.metadata, "steps", 0), 1);
}

static void an_error_frame_is_a_code_a_client_branches_on(void)
{
    oe_res_msg m;

    /* MUST 8.B.11. Corpus case 63: a recoverable code, and the socket stays. */
    T_EQ_INT(decode("{\"type\":\"error\",\"data\":{\"message\":"
                    "\"Unknown message type: bogus\",\"code\":\"UNKNOWN_TYPE\"}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.kind, OE_RES_ERROR);
    T_EQ_INT(m.result.error, OE_WSERR_UNKNOWN_TYPE);
    T_TRUE(!oe_wserr_terminal(m.result.error));
    T_EQ_STR(m.result.message, "Unknown message type: bogus");

    /* Corpus case 72: a TERMINAL code. A client that retried here would spin. */
    T_EQ_INT(decode("{\"type\":\"error\",\"data\":{\"message\":"
                    "\"'int' object has no attribute 'get'\","
                    "\"code\":\"SESSION_ERROR\"}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.error, OE_WSERR_SESSION_ERROR);
    T_TRUE(oe_wserr_terminal(m.result.error));

    /* CAPACITY_REACHED carries two extra keys, and they are in `data` rather
     * than in the message, so a client can act on them without parsing prose. */
    T_EQ_INT(decode("{\"type\":\"error\",\"data\":{\"message\":\"Server at capacity: "
                    "8/8 sessions active. Cannot accept new connections.\","
                    "\"code\":\"CAPACITY_REACHED\",\"active_sessions\":8,"
                    "\"max_sessions\":8}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.result.error, OE_WSERR_CAPACITY_REACHED);
    T_TRUE(oe_wserr_terminal(m.result.error));
    T_EQ_INT(oe_obj_get_int(m.data, "max_sessions", 0), 8);

    /* A code from a future server is survivable: the frame still decodes, the
     * message is still prose a human can read, and the code reads NONE rather
     * than being guessed at. */
    T_EQ_INT(decode("{\"type\":\"error\",\"data\":{\"message\":\"?\","
                    "\"code\":\"SOMETHING_NEW\"}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.kind, OE_RES_ERROR);
    T_EQ_INT(m.result.error, OE_WSERR_NONE);
}

static void the_other_two_response_types_are_data_and_nothing_else(void)
{
    oe_res_msg m;

    /* WS `state` is the FULL dump, including the environment's own fields —
     * GET /state whitelists two of them (WART-05), and this is the transport
     * that does not. */
    T_EQ_INT(decode("{\"type\":\"state\",\"data\":{\"episode_id\":\"ep-fixed\","
                    "\"step_count\":3,\"total\":6}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.kind, OE_RES_STATE);
    T_EQ_INT(oe_obj_get_int(m.data, "total", 0), 6);
    T_EQ_INT(m.result.error, OE_WSERR_NONE);

    T_EQ_INT(decode("{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1,"
                    "\"error\":{\"code\":-32603,\"message\":"
                    "\"Environment does not support MCP\",\"data\":null}}}",
                    &m),
             OE_OK);
    T_EQ_INT(m.kind, OE_RES_MCP);
    T_EQ_INT(oe_obj_get_int(oe_obj_get(m.data, "error"), "code", 0), -32603);
}

static void a_frame_that_is_not_a_server_frame_is_refused(void)
{
    oe_res_msg m;

    /* STRICT AT THE ENVELOPE, because lock-step leaves nowhere to resynchronise
     * to: the next frame on the socket answers the NEXT request. */
    T_EQ_INT(decode("not json", &m), OE_EJSON);
    T_EQ_INT(decode("", &m), OE_EJSON);
    T_EQ_INT(decode("5", &m), OE_EVALID);            /* valid JSON, not an object */
    T_EQ_INT(decode("{}", &m), OE_EVALID);           /* no type                   */
    T_EQ_INT(decode("{\"type\":\"nope\",\"data\":{}}", &m), OE_EVALID);
    T_EQ_INT(decode("{\"type\":\"observation\"}", &m), OE_EVALID); /* no data     */
    T_EQ_INT(decode("{\"type\":\"observation\",\"data\":5}", &m), OE_EVALID);
    /* A bare JSON-RPC response, which is what WS /mcp carries. It is not an
     * envelope and this decoder is for the envelope route. */
    T_EQ_INT(decode("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":null}", &m), OE_EVALID);
}

/* --- the corpus, every server frame in it --------------------------------- */

static bool slurp(const char *path, oe_arena *a, oe_str *out)
{
    FILE  *f = fopen(path, "rb");
    char  *p;
    long   end;
    size_t n;

    if (f == NULL) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (end = ftell(f)) < 0
        || fseek(f, 0, SEEK_SET) != 0) {
        (void) fclose(f);
        return false;
    }
    n = (size_t) end;
    p = oe_arena_alloc(a, n + 1);
    if (p == NULL || fread(p, 1, n, f) != n) {
        (void) fclose(f);
        return false;
    }
    (void) fclose(f);
    *out = oe_str_of(p, n);
    return true;
}

static void every_server_frame_the_reference_sent_decodes(void)
{
    oe_arena *corpus = oe_arena_new(0, (size_t) 4194304);
    oe_str    text   = oe_str_empty();
    oe_json  *doc;
    const oe_json *cases;
    size_t         i;
    int            seen = 0;
    oe_err         st   = OE_OK;

    if (corpus == NULL
        || !slurp("tests/fixtures/reference-corpus.json", corpus, &text)) {
        printf("  SKIP  the corpus is not readable from this directory — run "
               "`make test` from the repository root\n");
        oe_arena_free(corpus);
        return;
    }
    doc   = oe_json_parse(corpus, text.p, text.n, &st);
    cases = oe_json_get(doc, S("cases"));

    for (i = 0; i < oe_json_len(cases); i++) {
        const oe_json *c      = oe_json_at(cases, i);
        const oe_json *frames = oe_json_get(c, S("frames"));
        oe_str         path   = oe_str_empty();
        size_t         j;

        (void) oe_json_str(oe_json_get(c, S("path")), &path);
        /* WS /mcp carries bare JSON-RPC with no envelope — a different framing
         * of the same dialect, and not this decoder's route. */
        if (!oe_str_eq(path, S("/ws"))) {
            continue;
        }
        for (j = 0; j < oe_json_len(frames); j++) {
            const oe_json *f   = oe_json_at(frames, j);
            oe_str         res = oe_str_empty();
            oe_res_msg     m;

            /* Opcode 8 is the close frame, whose recorded "response" is the
             * close payload rather than a text message (t_replay.c compares it
             * as silence, for the same reason). */
            if (oe_json_int(oe_json_get(f, S("opcode")), 1) != 1
                || !oe_json_str(oe_json_get(f, S("response")), &res)) {
                continue;
            }
            oe_arena_reset(A);
            if (oe__client_decode(A, res, &m) != OE_OK) {
                oe_t_true(__FILE__, __LINE__, "a recorded frame did not decode", 0);
                printf("      case %lu frame %lu\n", (unsigned long) i,
                       (unsigned long) j);
                continue;
            }
            seen++;
        }
    }
    /* The count is asserted, not just the absence of failures: a walk that
     * silently visited nothing is the way this kind of test dies quietly. */
    T_TRUE(seen >= 30);
    if (oe_t_is_verbose()) {
        printf("      %d recorded server frames decoded\n", seen);
    }
    oe_arena_free(corpus);
}

/* --- the census, and the two readers -------------------------------------- */

/* The body of a recorded HTTP response: everything after the blank line. There
 * is no memmem in C99 and a four-byte scan over a few kilobytes does not need
 * a cleverer one. */
static oe_str recorded_body(oe_str msg)
{
    size_t i;

    for (i = 0; i + 4 <= msg.n; i++) {
        if (msg.p[i] == '\r' && msg.p[i + 1] == '\n' && msg.p[i + 2] == '\r'
            && msg.p[i + 3] == '\n') {
            return oe_str_of(msg.p + i + 4, msg.n - (i + 4));
        }
    }
    return oe_str_empty();
}

/* Both keys, looked for inside one recorded `observation` object. Returns the
 * number found, which is the number that must be zero. */
static int nested_reward_or_done(const oe_json *obs, size_t case_i)
{
    int found = 0;

    if (oe_json_get(obs, S("reward")) != NULL) {
        found++;
    }
    if (oe_json_get(obs, S("done")) != NULL) {
        found++;
    }
    if (found != 0) {
        printf("      corpus case %lu carries %d of them\n",
               (unsigned long) case_i, found);
    }
    return found;
}

/* MUST 8.B.12 as a fact about the captured bytes rather than as a sentence.
 *
 * WHY THIS CASE EXISTS AT ALL. Four files of this repository used to say that
 * the copies inside `observation` "are the class defaults and always read null
 * and false". They are not there. The reference takes the inner dump with
 * exclude={"reward","done"} (serialization.py:155-160), so both keys are
 * ABSENT, and the false and null a naive client reports are the fallbacks IT
 * passed to its own lookup. The claim was checkable and nothing checked it, so
 * this walks every observation payload in the corpus — both transports — and
 * asserts the zero.
 *
 * THE TOTALS ARE EQUALITIES AND NOT FLOORS. A recapture that changes them
 * should stop the build and make somebody look, because a capture with fewer
 * observation payloads in it is a capture that tested less, and this is exactly
 * the kind of number that goes quietly stale. The failure prints both figures.
 *
 * It also prints the two readers, which is what `make demo-two-readers` shows:
 * the same recorded frame, read the way a client should and the way two shipped
 * upstream clients do. */
static void the_nested_keys_are_absent_from_every_recorded_observation(void)
{
    oe_arena *corpus = oe_arena_new(0, (size_t) 4194304);
    oe_str    text   = oe_str_empty();
    oe_json  *doc;
    const oe_json *cases;
    size_t         i;
    int            n_ws        = 0;
    int            n_http      = 0;
    int            nested      = 0;
    int            verbatim    = 0;
    long           verbatim_at = -1;
    oe_err         st          = OE_OK;
    oe_res_msg     m;

    if (corpus == NULL
        || !slurp("tests/fixtures/reference-corpus.json", corpus, &text)) {
        printf("  SKIP  the corpus is not readable from this directory — run "
               "`make test` from the repository root\n");
        oe_arena_free(corpus);
        return;
    }
    doc   = oe_json_parse(corpus, text.p, text.n, &st);
    cases = oe_json_get(doc, S("cases"));

    for (i = 0; i < oe_json_len(cases); i++) {
        const oe_json *c    = oe_json_at(cases, i);
        oe_str         path = oe_str_empty();
        oe_str         kind = oe_str_empty();

        (void) oe_json_str(oe_json_get(c, S("path")), &path);
        (void) oe_json_str(oe_json_get(c, S("kind")), &kind);

        if (oe_str_eq(path, S("/ws"))) {
            /* The envelope route. Every text frame that decodes as an
             * observation is one payload. (WS /mcp is bare JSON-RPC and
             * carries no observation at all.) */
            const oe_json *frames = oe_json_get(c, S("frames"));
            size_t         j;

            for (j = 0; j < oe_json_len(frames); j++) {
                const oe_json *f   = oe_json_at(frames, j);
                oe_str         res = oe_str_empty();

                if (oe_json_int(oe_json_get(f, S("opcode")), 1) != 1
                    || !oe_json_str(oe_json_get(f, S("response")), &res)) {
                    continue;
                }
                /* The fixture the two cases in this file are built on says
                 * "corpus case 56, frame 2, byte for byte" — so check it. A
                 * hand-copied fixture that drifts from the capture it names is
                 * the same defect as a hand-typed count that drifts from the
                 * command that produces it. */
                if (oe_str_eq(res, S(RECORDED_OBSERVATION))) {
                    verbatim++;
                    verbatim_at = (long) i;
                }
                oe_arena_reset(A);
                if (oe__client_decode(A, res, &m) != OE_OK
                    || m.kind != OE_RES_OBSERVATION
                    || !oe_json_is_obj(m.result.observation)) {
                    continue;
                }
                n_ws++;
                nested += nested_reward_or_done(m.result.observation, i);
            }
        } else if (oe_str_eq(kind, S("http"))) {
            /* HTTP has no envelope: the observation payload IS the body, and
             * the four keys are at its top level. `done` beside the nested
             * object is what tells an observation body apart from the two
             * bodies that carry an `observation` and are not one — `/schema`
             * and `/openapi.json`, which describe it rather than send it, and
             * which are where the trap is set. */
            oe_str         raw = oe_str_empty();
            oe_str         body;
            const oe_json *root;
            const oe_json *obs;

            if (!oe_json_str(oe_json_get(c, S("response")), &raw)) {
                continue;
            }
            body = recorded_body(raw);
            if (body.n == 0) {
                continue;
            }
            oe_arena_reset(A);
            st   = OE_OK;
            root = oe_json_parse(A, body.p, body.n, &st);
            if (st != OE_OK) {
                continue;
            }
            obs = oe_json_get(root, S("observation"));
            if (!oe_json_is_obj(obs) || oe_json_get(root, S("done")) == NULL) {
                continue;
            }
            n_http++;
            nested += nested_reward_or_done(obs, i);
        }
    }

    /* The whole point, in one line. */
    T_EQ_INT(nested, 0);
    T_EQ_INT(n_ws, 23);
    T_EQ_INT(n_http, 13);
    /* And the fixture is the capture it claims to be, in the case it names. */
    T_EQ_INT(verbatim, 1);
    T_EQ_INT(verbatim_at, 56);

    /* --- the demonstration, printed every run -------------------------- */
    oe_arena_reset(A);
    T_EQ_INT(decode(RECORDED_OBSERVATION, &m), OE_OK);
    /* Written back out rather than quoted, so the line below cannot become a
     * second copy of the fixture that drifts from the first. */
    {
        oe_buf shown;
        oe_jw  w;
        oe_str obs;

        oe_buf_init(&shown, A);
        oe_jw_init(&w, &shown, OE_JSON_COMPACT);
        oe_jw_json(&w, m.result.observation);
        obs = oe_buf_str(&shown);
        printf("\n  TWO READERS OF ONE RECORDED OBSERVATION"
               "  (corpus case 56, frame 2)\n");
        printf("  observation  %.*s\n", (int) obs.n, obs.p);
        printf("               ^ the whole of it. No reward. No done.\n");
    }
    printf("  reader A   data.observation.done, defaulting to false  ->  %s\n",
           oe_obj_get_bool(m.result.observation, "done", false) ? "true" : "false");
    printf("             the same key, defaulting to true            ->  %s\n",
           oe_obj_get_bool(m.result.observation, "done", true) ? "true" : "false");
    printf("             two answers, one wire: the key is ABSENT, so what came\n");
    printf("             back was the argument. envs/chess_env/client.py:73.\n");
    printf("  reader B   data.done                                   ->  %s\n",
           m.result.done ? "true" : "false");
    printf("             data.reward                                 ->  %.1f\n",
           m.result.reward.as.d);
    printf("  census     %d observation payloads recorded (%d ws, %d http);\n",
           n_ws + n_http, n_ws, n_http);
    printf("             %d of them carry a nested reward or done\n\n", nested);

    /* Asserted here too, so the two lines above are not merely printed: the
     * episode has ended and reader A says it has not. */
    T_TRUE(m.result.done);
    T_TRUE(!oe_obj_get_bool(m.result.observation, "done", false));

    oe_arena_free(corpus);
}

/* =============================================================================
 * 5. THE ASYMMETRIC CAP — wire/limits.h's two frame caps, with no socket
 * ========================================================================== */

/* One unfragmented text frame of `n` bytes, written by `sender`. This is the
 * shape uvicorn puts an observation in — a SINGLE frame, because nothing in the
 * protocol asks a sender to fragment and the reference sender does not. That is
 * the fact the whole asymmetry turns on: "a large message can arrive as
 * continuation fragments" is only a mitigation if some sender fragments. */
static oe_str big_frame(oe_arena *a, size_t n, oe_ws_role sender)
{
    oe_buf frame;
    oe_buf payload;
    char  *p;
    size_t i;

    oe_buf_init(&payload, a);
    p = oe_buf_extend(&payload, n);
    if (p == NULL) {
        return oe_str_empty();
    }
    for (i = 0; i < n; i++) {
        p[i] = 'x';
    }
    oe_buf_init(&frame, a);
    if (oe_ws_send(&frame, sender, OE_WS_OP_TEXT, true, oe_buf_str(&payload))
        != OE_OK) {
        return oe_str_empty();
    }
    return oe_buf_str(&frame);
}

static void one_frame_two_caps_and_the_reader_decides_which(void)
{
    size_t      big = OE_WS_MAX_FRAME + 1024;
    oe_str      from_client;
    oe_str      from_server;
    oe_ws_frame parsed;
    oe_ws_fail  fail;

    /* Larger than the cap a SERVER applies to what it will accept, and far
     * under the one a CLIENT applies to what it must accept. `envs/atari_env`
     * ships 100,800 integers per observation, so this is not a synthetic size:
     * it is smaller than the first frame of a real environment. */
    from_client = big_frame(A, big, OE_WS_CLIENT); /* masked, as §5.1 requires */
    from_server = big_frame(A, big, OE_WS_SERVER); /* unmasked, likewise       */
    T_TRUE(from_client.n > OE_WS_MAX_FRAME);
    T_TRUE(from_server.n > OE_WS_MAX_FRAME);

    /* A SERVER reading a client's frame refuses it, and tells the peer why with
     * 1009. That is the memory-exhaustion budget in wire/limits.h — sixty-four
     * unauthenticated connections, two buffers each — and it is unchanged. */
    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe_ws_frame_parse(from_client.p, from_client.n, OE_WS_SERVER, &parsed,
                               &fail),
             OE_ETOOBIG);
    T_EQ_INT(fail.code, OE_WS_CLOSE_TOO_BIG);

    /* A CLIENT reading a server's frame accepts it, whole, in one frame. Before
     * this change a C client would have closed 1009 on the first observation of
     * a real Atari environment while the reference client — whose own inbound
     * limit is 100 MB — read it without noticing. */
    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe_ws_frame_parse(from_server.p, from_server.n, OE_WS_CLIENT, &parsed,
                               &fail),
             OE_OK);
    T_EQ_INT(fail.code, 0);
    T_EQ_INT(parsed.payload_len, (long long) big);
    T_TRUE(!parsed.masked); /* a server never masks */

    /* And through the reader a client actually uses, which is where reassembly
     * and UTF-8 validation live. */
    {
        oe_ws_reader r;
        oe_ws_msg    ev;
        oe_buf       msg;
        size_t       used = 0;

        oe_buf_init(&msg, A);
        oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, NULL);
        T_EQ_INT(oe_ws_read(&r, from_server.p, from_server.n, &ev, &used), OE_OK);
        T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
        T_EQ_INT(ev.payload.n, (long long) big);
        T_EQ_INT(used, (long long) from_server.n);
    }

    /* The client's own ceiling is still a ceiling: a length claim past it is
     * refused by the same rule, on the same line. */
    T_TRUE(OE_WS_MAX_FRAME_CLIENT > OE_WS_MAX_FRAME);
    T_TRUE(OE_WS_MAX_FRAME_CLIENT <= OE_WS_MAX_MESSAGE);
}

/* THE OTHER SIDE OF THAT CAP, PROVEN AND NOT JUST DOCUMENTED. one_frame_two_caps
 * shows a client accepting an observation UNDER its 512 KiB ceiling; this shows
 * the ceiling itself refusing one OVER it, by name. 600 KiB is not a synthetic
 * size — it is half again a real Atari first observation (~400 KB) — so this is
 * the shape of a peer whose observation simply grew, and the client's answer is
 * a named OE_ETOOBIG with the peer owed 1009, not a silent truncation and not an
 * out-of-memory. Both halves of the cap are exercised: the single-frame limit
 * OE_WS_MAX_FRAME_CLIENT, and the reassembly limit OE_WS_MAX_MESSAGE that the
 * message arena is sized from. */
static void an_observation_over_the_client_cap_is_refused_by_name(void)
{
    size_t      over = (size_t) 600 * 1024; /* 600 KiB, past the 512 KiB cap */
    oe_str      frame;
    oe_ws_frame parsed;
    oe_ws_fail  fail;

    T_TRUE(over > OE_WS_MAX_FRAME_CLIENT);

    /* A client reads SERVER frames, so the frame is unmasked, as §5.1 requires
     * of a server and as a client therefore expects. */
    frame = big_frame(A, over, OE_WS_SERVER);
    T_TRUE(frame.n > OE_WS_MAX_FRAME_CLIENT);

    /* THE NAMED REFUSAL at the frame parser: OE_ETOOBIG, close code 1009, and a
     * reason that is a literal — never a slice of the 600 KiB the peer sent. */
    memset(&fail, 0, sizeof fail);
    T_EQ_INT(oe_ws_frame_parse(frame.p, frame.n, OE_WS_CLIENT, &parsed, &fail),
             OE_ETOOBIG);
    T_EQ_INT(fail.code, OE_WS_CLOSE_TOO_BIG);
    T_EQ_MEM(fail.reason.p, fail.reason.n, "frame over the cap",
             sizeof("frame over the cap") - 1);

    /* And through the reader a client actually uses — the same call that took a
     * 400 KB observation whole two cases up returns the same verdict here. */
    {
        oe_ws_reader r;
        oe_ws_msg    ev;
        oe_buf       msg;
        size_t       used = 0;

        oe_buf_init(&msg, A);
        oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, NULL);
        T_EQ_INT(oe_ws_read(&r, frame.p, frame.n, &ev, &used), OE_ETOOBIG);
    }

    /* THE MESSAGE-ARENA HALF. Two 400 KiB fragments are each UNDER the frame cap,
     * so nothing above catches them; their reassembly is 800 KiB, over
     * OE_WS_MAX_MESSAGE, and the reader refuses on the append that tips it —
     * "message over the cap", the bound that stops a thousand legal fragments
     * from parking gigabytes of reassembly per socket. */
    {
        size_t    frag = (size_t) 400 * 1024;
        oe_buf    pay;
        oe_buf    f1;
        oe_buf    f2;
        char     *p;
        size_t    i;
        oe_ws_reader r;
        oe_ws_msg    ev;
        oe_buf       msg;
        size_t       used = 0;

        oe_buf_init(&pay, A);
        p = oe_buf_extend(&pay, frag);
        T_TRUE(p != NULL);
        for (i = 0; i < frag; i++) {
            p[i] = 'x';
        }
        oe_buf_init(&f1, A);
        T_EQ_INT(oe_ws_send(&f1, OE_WS_SERVER, OE_WS_OP_TEXT, false,
                            oe_buf_str(&pay)),
                 OE_OK);
        oe_buf_init(&f2, A);
        T_EQ_INT(oe_ws_send(&f2, OE_WS_SERVER, OE_WS_OP_CONT, true,
                            oe_buf_str(&pay)),
                 OE_OK);
        T_TRUE(oe_buf_str(&f1).n < OE_WS_MAX_FRAME_CLIENT); /* each frame is legal */

        oe_buf_init(&msg, A);
        oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, NULL);
        /* First fragment: absorbed, no message yet. */
        T_EQ_INT(oe_ws_read(&r, oe_buf_str(&f1).p, oe_buf_str(&f1).n, &ev, &used),
                 OE_OK);
        T_EQ_INT(ev.kind, OE_WS_EV_NONE);
        /* Second fragment: the reassembled 800 KiB is over the message cap. */
        used = 0;
        T_EQ_INT(oe_ws_read(&r, oe_buf_str(&f2).p, oe_buf_str(&f2).n, &ev, &used),
                 OE_ETOOBIG);
    }

    /* The name, spelled, so the failure a reader sees carries it. */
    T_EQ_STR(oe_err_name(OE_ETOOBIG), "OE_ETOOBIG");
}

/* AN ARRAY OF `[` CHAINS, `depth` LEVELS DEEP, filled to exactly `want` bytes
 * with the closing bracket included.
 *
 * The depth is a parameter because it is the whole finding. The worst shape was
 * believed for a while to be an array of ONE-ELEMENT ARRAYS — `[[1],[1],…]`,
 * this generator at depth 1 — on the reasoning that four source bytes buy two
 * nodes and a slot in each of two vectors where a dense array's two bytes buy
 * one of each. That reasoning is right and its conclusion was wrong, because
 * the same argument applies AGAIN at every further level: at depth d an element
 * is 2d+1 source bytes and buys d+1 nodes. Measured, budget per source byte at
 * the 512 KiB cap climbs 93.25 (d=1), 109.00 (d=2), 121.33 (d=8), 126.83
 * (d=32), 128.23 (d=62) — and 128.23 is above the 128 that OE_JSON_ARENA_PER_BYTE
 * used to be, which is how a cap this project advertised turned out not to be
 * deliverable. wire/limits.h carries the sweep.
 *
 * The separator goes BEFORE the element rather than after it, because a trailing
 * comma is not JSON — an earlier version of this helper emitted one and the
 * parser said so. */
static oe_str chain_doc(oe_arena *a, size_t want, size_t depth)
{
    oe_buf b;
    size_t elem  = 2 * depth + 1; /* '[' x d, '1', ']' x d */
    bool   first = true;

    oe_buf_init(&b, a);
    oe_buf_put_char(&b, '[');
    /* Room for this element, its separator AND the closing bracket. */
    while (oe_buf_len(&b) + (first ? 0u : 1u) + elem + 1u <= want) {
        size_t k;

        if (!first) {
            oe_buf_put_char(&b, ',');
        }
        for (k = 0; k < depth; k++) {
            oe_buf_put_char(&b, '[');
        }
        oe_buf_put_char(&b, '1');
        for (k = 0; k < depth; k++) {
            oe_buf_put_char(&b, ']');
        }
        first = false;
    }
    while (oe_buf_len(&b) + 1 < want) { /* whitespace between values is legal */
        oe_buf_put_char(&b, ' ');
    }
    oe_buf_put_char(&b, ']');
    return oe_buf_ok(&b) ? oe_buf_str(&b) : oe_str_empty();
}

/* The deepest chain the outer array can hold and still leave the whole document
 * one level clear of OE_JSON_MAX_DEPTH — and, measured, the most expensive
 * document shape known to this project. `OE_JSON_MAX_DEPTH - 1` is legal too and
 * measures very slightly cheaper (127.85 against 128.23), because the element
 * length divides the document differently there. */
#define WORST_SHAPE_DEPTH (OE_JSON_MAX_DEPTH - 2)

/* THE SAME QUESTION ONE LAYER DOWN, AND IT WAS ALSO ANSWERED WRONG. A cap the
 * buffer cannot grow to is as false as a cap the parser cannot honour, and this
 * one was false by ten bytes: OE_CLIENT_SOCK_ARENA_MAX was two times
 * OE_CLIENT_IN_MAX when the growth path needs three — the abandoned doublings
 * sum to under twice their largest, and then the buffer they were abandoned for
 * has to be paid for as well. The symptom was a client answering OE_ENOMEM at
 * 524,278 bytes of payload against the 524,288 it advertises, the difference
 * being the frame header that must be resident beside the payload.
 *
 * This replays `in_reserve`'s loop exactly — same start, same doubling, same
 * clamp — because that function is static and the arithmetic is the whole bug.
 * A socket cannot be part of this case: the failure is a budget, and reaching
 * it over a real connection needs a peer willing to send half a megabyte. */
static void a_read_buffer_can_actually_reach_its_own_ceiling(void)
{
    oe_arena *sock = oe_arena_new(OE_CLIENT_IN_START, OE_CLIENT_SOCK_ARENA_MAX);
    size_t    cap  = OE_CLIENT_IN_START;
    int       steps = 0;

    T_TRUE(sock != NULL);
    if (sock == NULL) {
        return;
    }
    /* Every size the buffer takes on its way up, each one abandoned in the
     * arena the moment the next is taken, exactly as a growing read buffer
     * abandons them. */
    T_TRUE(oe_arena_alloc(sock, cap) != NULL);
    while (cap < OE_CLIENT_IN_MAX && steps < 64) {
        cap = (cap > OE_CLIENT_IN_MAX / 2) ? OE_CLIENT_IN_MAX : cap * 2;
        T_TRUE(oe_arena_alloc(sock, cap) != NULL);
        steps++;
    }
    T_EQ_INT(cap, (long long) OE_CLIENT_IN_MAX);
    T_TRUE(oe_arena_ok(sock));
    /* And the ceiling is one whole maximal frame, header included — which is
     * the reason the last step above has to fit rather than nearly fit. */
    T_TRUE(OE_CLIENT_IN_MAX >= OE_WS_MAX_FRAME_CLIENT + 14);
    oe_arena_free(sock);
}

/* THE ASSERTION THE STATIC ASSERTION CANNOT MAKE. src/client/client.c proves at
 * compile time that OE_WS_MAX_MESSAGE and OE_CLIENT_HTTP_MAX are both
 * OE_CLIENT_MSG_ARENA_MAX divided by OE_JSON_ARENA_PER_BYTE. That is arithmetic
 * over a constant that was MEASURED, and arithmetic over a measurement is only
 * as good as the measurement — so this parses a maximal document of the worst
 * shape found, in an arena of exactly the size a client gives one call, and
 * asserts that it fits.
 *
 * IT IS HERE BECAUSE IT ONCE PASSED WHILE THE PROMISE FAILED. The generator it
 * called emitted `[[1],[1],…]`, the SHALLOWEST member of the family that turned
 * out to be the expensive one, at 93.00 bytes of arena per source byte against
 * a real worst case of 128.23 — so it cleared the old 128 by 27% while a
 * maximal document of the real worst shape was refused with OE_ENOMEM at
 * 523,404 bytes. Both shapes are run now, in the same arena and at the same
 * length, and the CONTRAST is the point: the cheap one is what a naive sweep
 * finds and the expensive one is what a caller can actually send.
 *
 * The day somebody finds a shape that costs more than OE_JSON_ARENA_PER_BYTE
 * bytes of arena per byte of source, or changes sizeof(oe_json), or changes how
 * the member vector grows, this fails — which is a test failing instead of a
 * caller meeting an OE_ENOMEM the headline promised it would not. Verified
 * load-bearing by reverting the constant to 128: this case fails and the build's
 * static assertions still pass, which is exactly the gap it exists to close. */
static void a_maximal_document_of_one_shape(size_t depth, const char *label)
{
    oe_arena *build = oe_arena_new(0, 4 * OE_WS_MAX_MESSAGE);
    oe_arena *msg   = oe_arena_new(0, OE_CLIENT_MSG_ARENA_MAX);
    oe_str    doc;
    oe_buf    reassembled;
    oe_json  *v;
    oe_err    st;

    T_TRUE(build != NULL && msg != NULL);
    if (build == NULL || msg == NULL) {
        oe_arena_free(build);
        oe_arena_free(msg);
        return;
    }
    doc = chain_doc(build, OE_WS_MAX_MESSAGE, depth);
    T_EQ_INT(doc.n, (long long) OE_WS_MAX_MESSAGE);

    /* Through the same two allocations a real call makes, in the same arena and
     * in the same order: the message is reassembled INTO the message arena and
     * the tree is then built over it, so the copy is charged to the budget too.
     * Measuring the parse alone would understate it by the length of the
     * document, which at this size is not a rounding error. */
    oe_buf_init(&reassembled, msg);
    oe_buf_put(&reassembled, (const char *) doc.p, doc.n);
    T_TRUE(oe_buf_ok(&reassembled));

    v = oe_json_parse(msg, (const char *) oe_buf_str(&reassembled).p,
                      oe_buf_str(&reassembled).n, &st);
    T_TRUE(v != NULL);
    T_EQ_INT(st, OE_OK);
    T_TRUE(oe_arena_ok(msg));
    if (oe_t_is_verbose()) {
        /* `used` is what the tree and the copy actually cost; `reserved` is what
         * the arena is holding, and it is always the larger of the two because
         * chunks double and the last one is taken as large as the budget still
         * allows. Both are printed so neither is mistaken for the other. */
        printf("      %-22s depth %2lu: %lu bytes, used %lu (%.2f/byte), "
               "reserved %lu, budget %lu\n",
               label, (unsigned long) depth, (unsigned long) doc.n,
               (unsigned long) oe_arena_used(msg),
               (double) oe_arena_used(msg) / (double) doc.n,
               (unsigned long) oe_arena_reserved(msg),
               (unsigned long) OE_CLIENT_MSG_ARENA_MAX);
    }
    oe_arena_free(msg);
    oe_arena_free(build);
}

static void the_advertised_cap_is_a_document_this_client_can_actually_parse(void)
{
    /* The shape a sweep over inner LENGTH finds, kept so the contrast is
     * visible... */
    a_maximal_document_of_one_shape(1, "[[1],[1],...]");
    /* ...and the shape a sweep over DEPTH finds, which is the one that binds. */
    a_maximal_document_of_one_shape(WORST_SHAPE_DEPTH, "array of [ chains");
}

/* AND THE OTHER TRANSPORT, WHICH WAS NOT RECONCILED UNTIL NOW. A client's HTTP
 * describing routes parse into the SAME arena, so OE_CLIENT_HTTP_MAX is subject
 * to the same division — and it used to be the server's two caps added together,
 * 1,081,344 bytes, which the arena cannot parse at any shape. Same document,
 * same arena, at the HTTP cap rather than the WebSocket one; today they are the
 * same number, and this case is what notices if they stop being. */
static void the_http_cap_is_also_a_document_this_client_can_parse(void)
{
    oe_arena *build = oe_arena_new(0, 4 * OE_CLIENT_HTTP_MAX);
    oe_arena *msg   = oe_arena_new(0, OE_CLIENT_MSG_ARENA_MAX);
    oe_str    doc;
    oe_buf    body;
    oe_json  *v;
    oe_err    st;

    T_TRUE(build != NULL && msg != NULL);
    if (build == NULL || msg == NULL) {
        oe_arena_free(build);
        oe_arena_free(msg);
        return;
    }
    doc = chain_doc(build, OE_CLIENT_HTTP_MAX, WORST_SHAPE_DEPTH);
    T_EQ_INT(doc.n, (long long) OE_CLIENT_HTTP_MAX);

    oe_buf_init(&body, msg);
    oe_buf_put(&body, (const char *) doc.p, doc.n);
    T_TRUE(oe_buf_ok(&body));
    v = oe_json_parse(msg, (const char *) oe_buf_str(&body).p,
                      oe_buf_str(&body).n, &st);
    T_TRUE(v != NULL);
    T_EQ_INT(st, OE_OK);
    T_TRUE(oe_arena_ok(msg));
    oe_arena_free(msg);
    oe_arena_free(build);
}

/* =============================================================================
 * 6. A REAL SOCKET
 *
 * The environment below exists for one reason the pure cases cannot cover: on
 * `{"big":true}` it returns an observation of 400,000 bytes, which the server
 * sends as ONE unfragmented frame — larger than OE_WS_MAX_FRAME, exactly as a
 * real environment's first observation is.
 * ========================================================================== */

#define BIG_N ((size_t) 400000)

static char big_blob[BIG_N];

/* clang-format off */
static const oe_field TEST_ACTION_FIELDS[] = {
    { "amount", OE_F_INT,  "1",     NULL },
    { "big",    OE_F_BOOL, "false", NULL },
    OE_FIELDS_END
};
static const oe_field TEST_OBS_FIELDS[] = {
    { "total", OE_F_INT, "0",    NULL },
    { "blob",  OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

typedef struct {
    int64_t total;
    int64_t steps;
} test_state;

static oe_err test_reset(void *self, const oe_json *params, oe_obs *out)
{
    test_state *s = (test_state *) self;

    (void) params; /* WS reset validates nothing at all (WART-08) */
    s->total = 0;
    s->steps = 0;
    oe_obj_set_int(out->fields, "total", 0);
    return OE_OK;
}

static oe_err test_step(void *self, const oe_json *action, oe_obs *out)
{
    test_state *s = (test_state *) self;

    s->total += oe_obj_get_int(action, "amount", 1);
    s->steps += 1;
    oe_obj_set_int(out->fields, "total", s->total);
    if (oe_obj_get_bool(action, "big", false)) {
        oe_obj_set_strn(out->fields, "blob", big_blob, BIG_N);
    }
    oe_obj_set_int(out->metadata, "steps", s->steps);
    out->reward = OE_REWARD_INT(s->total);
    out->done   = (s->total >= 3);
    return OE_OK;
}

static oe_err test_state_fn(void *self, oe_json *out)
{
    test_state *s = (test_state *) self;

    oe_obj_set_str(out, "episode_id", "ep-client");
    oe_obj_set_int(out, "step_count", s->steps);
    oe_obj_set_int(out, "total", s->total);
    return OE_OK;
}

static const oe_env TEST_ENV = {
    .name               = "ClientTestEnvironment",
    .description        = "ClientTestEnvironment environment",
    .action_fields      = TEST_ACTION_FIELDS,
    .observation_fields = TEST_OBS_FIELDS,
    .state_size         = sizeof(test_state),
    .reset              = test_reset,
    .step               = test_step,
    .state              = test_state_fn
};

static pid_t    g_srv;
static uint16_t g_port;
static char     g_url[64];

/* "http://127.0.0.1:<port>", written without a format string because there is
 * none in this repository that a byte from outside could reach. */
static void write_url(char *buf, size_t cap, uint16_t port)
{
    static const char head[] = "http://127.0.0.1:";
    char              digits[8];
    size_t            n = 0;
    size_t            d = 0;
    unsigned          v = port;

    while (n + 1 < cap && head[n] != '\0') {
        buf[n] = head[n];
        n++;
    }
    do {
        digits[d++] = (char) ('0' + (v % 10u));
        v /= 10u;
    } while (v > 0 && d < sizeof digits);
    while (d > 0 && n + 1 < cap) {
        buf[n++] = digits[--d];
    }
    buf[n] = '\0';
}

/* A port nobody else is using: bind zero, ask which one that was, let it go.
 * The window between the release and the child's bind is the reason
 * SO_REUSEADDR exists, and src/wire/net.c sets it. */
static bool pick_port(uint16_t *out)
{
    int fd = -1;

    if (oe_net_listen("127.0.0.1", 0, 0, &fd) != OE_OK) {
        return false;
    }
    if (oe_net_local_port(fd, out) != OE_OK) {
        oe_net_close(fd);
        return false;
    }
    oe_net_close(fd);
    return true;
}

static bool start_server(void)
{
    if (!pick_port(&g_port)) {
        return false;
    }
    write_url(g_url, sizeof g_url, g_port);

    g_srv = fork();
    if (g_srv < 0) {
        return false;
    }
    if (g_srv == 0) {
        oe_serve_opts o;
        oe_server    *s = NULL;
        oe_err        e = OE_OK;
        int           ticks;

        memset(&o, 0, sizeof o);
        o.host            = "127.0.0.1";
        o.port            = g_port;
        o.install_signals = false; /* the parent kills this child directly */

        s = oe_server_new(&TEST_ENV, &o, &e);
        if (s == NULL) {
            oe_cov_flush_exit(70);
        }
        oe_cov_child_arm(); /* coverage build only: let SIGTERM end the loop */
        /* A bounded loop, so that a parent which dies without killing us leaves
         * no server behind: thirty seconds is far longer than this file needs
         * and far shorter than a stray process is tolerable. */
        for (ticks = 0; ticks < 300; ticks++) {
            if (oe_cov_stop_requested()) {
                break; /* coverage build: the parent asked us to flush and go */
            }
            if (oe_server_poll(s, 100) != OE_OK) {
                break;
            }
        }
        oe_server_free(s);
        oe_cov_flush_exit(0);
    }
    return true;
}

static void stop_server(void)
{
    int status = 0;

    if (g_srv > 0) {
        (void) kill(g_srv, oe_cov_kill_sig());
        (void) waitpid(g_srv, &status, 0);
        g_srv = 0;
    }
}

static void a_whole_episode_over_a_real_socket(void)
{
    oe_client     *c    = NULL;
    const oe_json *doc  = NULL;
    oe_result      res;
    oe_json       *action;
    oe_err         e;

    /* The readiness contract first, and the body is never inspected
     * (MUST 8.B.2). */
    T_EQ_INT(oe_client_wait_healthy(g_url, 5000), OE_OK);
    e = oe_client_open(g_url, NULL, &c);
    T_EQ_INT(e, OE_OK);
    if (e != OE_OK) {
        return;
    }

    /* An HTTP route, on a connection of its own: the WebSocket is upgraded and
     * is no longer an HTTP connection. */
    T_EQ_INT(oe_client_get(c, "/schema", &doc), OE_OK);
    T_EQ_STR(oe_obj_get_str(oe_obj_get(doc, "action"), "title", ""), "ClientTestAction");

    /* A route that does not exist is not assumed to be JSON (MUST 8.B.19): the
     * status is the answer, and oe_client_error() carries it. */
    T_EQ_INT(oe_client_get(c, "/nope", &doc), OE_EVALID);
    T_TRUE(doc == NULL);
    T_EQ_STR(oe_client_error(c), "/nope: HTTP 404");
    /* And a route that could rewrite the request line is refused before the
     * socket is opened at all. */
    T_EQ_INT(oe_client_get(c, "schema", &doc), OE_EUSAGE);
    T_EQ_INT(oe_client_get(c, "/a b", &doc), OE_EUSAGE);
    T_EQ_INT(oe_client_get(c, "/a\r\nX: y", &doc), OE_EUSAGE);

    memset(&res, 0, sizeof res);
    T_EQ_INT(oe_client_reset(c, NULL, &res), OE_OK);
    T_EQ_INT(res.error, OE_WSERR_NONE);
    T_TRUE(!res.done);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 0);

    /* The `_raw` twin of the same call, over the same socket, because until the
     * close-out sweep nothing in this tree called oe_client_reset_raw at all —
     * it linked, and that was the whole of the evidence for it. `data` on a
     * reset is forwarded and NOT validated (WART-08), so an unrecognised key is
     * accepted here where POST /reset would answer 422. */
    T_EQ_INT(oe_client_reset_raw(c, "{\"seed\":7,\"unheard_of\":true}", &res), OE_OK);
    T_EQ_INT(res.error, OE_WSERR_NONE);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 0);
    /* And text that is not JSON never reaches the socket. It is OE_EUSAGE and
     * not OE_EJSON on purpose: OE_EJSON is what a PEER did, and this string
     * came from the caller, so it is the one code that means "your bug". */
    T_EQ_INT(oe_client_reset_raw(c, "{not json", &res), OE_EUSAGE);
    T_EQ_STR(oe_client_error(c), "that text is not a JSON document");
    T_EQ_INT(oe_client_reset_raw(c, NULL, &res), OE_EUSAGE);

    /* Two steps in one connection, and the second sees the first: WS /ws is
     * the only place in OpenEnv where an episode can exist (MUST 8.A.15). */
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 1);
    T_EQ_INT(res.reward.tag, OE_R_INT); /* raw, uncoerced: WART-03 */
    T_EQ_INT(res.reward.as.i, 1);
    T_TRUE(!res.done);

    /* The action is rebuilt in the client's arena AFTER the previous call,
     * because everything that arena held died at that call. That is the memory
     * rule, and this line is what it looks like in a caller. */
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 2);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 3);
    T_TRUE(res.done);
    T_EQ_INT(oe_obj_get_int(res.metadata, "steps", 0), 2);

    /* `state` carries no data key, and the WS answer is the FULL dump. */
    T_EQ_INT(oe_client_state(c, &doc), OE_OK);
    T_EQ_STR(oe_obj_get_str(doc, "episode_id", ""), "ep-client");
    T_EQ_INT(oe_obj_get_int(doc, "step_count", 0), 2);
    T_EQ_INT(oe_obj_get_int(doc, "total", 0), 3);

    /* A server error is an OE_OK with a code in it, not a failed call. */
    T_EQ_INT(oe_client_step_raw(c, "{\"nope\":1}", &res), OE_OK);
    T_EQ_INT(res.error, OE_WSERR_VALIDATION_ERROR);
    T_TRUE(!oe_wserr_terminal(res.error));

    /* ...and the session survives it, which is what "recoverable" means. */
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 4);

    oe_client_close(c);
}

static void an_observation_over_the_server_frame_cap_arrives_whole(void)
{
    oe_client     *c = NULL;
    const oe_json *blob;
    oe_result      res;
    oe_json       *action;
    const char    *p = NULL;
    size_t         n = 0;

    T_EQ_INT(oe_client_open(g_url, NULL, &c), OE_OK);
    if (c == NULL) {
        return;
    }
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    oe_obj_set_bool(action, "big", true);

    memset(&res, 0, sizeof res);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(res.error, OE_WSERR_NONE);

    /* THE DEMONSTRATION. 400,000 bytes of observation, sent by our own server
     * as one unfragmented text frame — over the 256 KiB a server accepts and
     * under the 512 KiB a client does — received whole, parsed, and handed back
     * as a string of exactly the length the environment wrote. The read buffer
     * started at 64 KiB and doubled its way there. It is deliberately close to
     * the client's cap now rather than comfortably inside it: 400,000 of
     * 524,288 is the same 23% of margin the real Atari observation has, so this
     * case would notice the cap moving down. */
    blob = oe_obj_get(res.observation, "blob");
    T_TRUE(oe_as_slice(blob, &p, &n));
    T_EQ_INT(n, (long long) BIG_N);
    T_TRUE(n > OE_WS_MAX_FRAME);
    T_TRUE(p != NULL && p[0] == 'x' && p[n - 1] == 'x');

    /* And the connection is still usable afterwards: the buffer that grew is
     * released the next time it stands empty, not held for the life of the
     * handle. */
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 2);

    oe_client_close(c);
}

/* =============================================================================
 * 6b. THE SEAM A REVERSE PROXY GOES IN, WHICH IS THE WHOLE OF WHAT "NO TLS"
 *     COSTS
 *
 * `oe_client_url_verdict` refuses `https://` by name and every document in this
 * repository answers "put a reverse proxy in front" (docs/PACKAGING.md section 5).
 * The reference's own Spaces provider does exactly this —
 * `hf_sandbox_provider.py:286-292` starts `_LocalAuthProxy`, which listens on
 * the loopback in plaintext and forwards. That answer is a CLAIM, and until
 * this case it was only a paragraph.
 *
 * What is proved here is the seam and not TLS, deliberately: a TLS terminator
 * this repository cannot link is a claim it cannot check, so the proxy below is
 * plaintext both sides. What it establishes is the only thing the workaround
 * actually depends on — that this client's requirement on its peer is a
 * PLAINTEXT TCP ENDPOINT AND NOTHING ELSE. It does not care what is on the far
 * side of the forwarder, which is why substituting a TLS-terminating one
 * changes nothing here. Everything a real proxy adds (a certificate, SNI, a
 * header rewrite) happens on the side of it this client cannot see.
 *
 * The forwarder is deliberately the dumbest one that can exist: one connection
 * at a time, bytes copied, no parsing. It never looks at a request, so it cannot
 * accidentally be the thing that makes the exchange work.
 * ========================================================================== */

static pid_t    g_relay;
static uint16_t g_relay_port;
static char     g_relay_url[64];

/* Copy in both directions until either end is finished. Bounded twice — by an
 * idle timeout and by an iteration ceiling — because this runs in a forked child
 * inside a test suite, and a proxy that can hang is a suite that can hang. */
static void relay_pump(int a, int b)
{
    int i;

    for (i = 0; i < 100000; i++) {
        oe_pollfd p[2];
        char      buf[16384];
        int       ready = 0;
        int       k;

        p[0].fd = a;
        p[1].fd = b;
        for (k = 0; k < 2; k++) {
            p[k].events  = OE_POLL_IN;
            p[k].revents = 0;
        }
        if (oe_net_poll(p, 2, 5000, &ready) != OE_OK || ready == 0) {
            return; /* five seconds with nothing said: the exchange is over */
        }
        for (k = 0; k < 2; k++) {
            size_t got = 0;
            oe_err e;

            if (p[k].revents == 0) {
                continue;
            }
            e = oe_net_read(p[k].fd, buf, sizeof buf, &got);
            if (e == OE_EAGAIN) {
                continue;
            }
            if (e != OE_OK || got == 0) {
                return; /* OE_EOF: one side is done, so both are */
            }
            if (oe_net_write_all(k == 0 ? b : a, buf, got, 5000) != OE_OK) {
                return;
            }
        }
    }
}

static bool start_relay(void)
{
    if (!pick_port(&g_relay_port)) {
        return false;
    }
    write_url(g_relay_url, sizeof g_relay_url, g_relay_port);

    g_relay = fork();
    if (g_relay < 0) {
        return false;
    }
    if (g_relay == 0) {
        int lfd = -1;
        int tick;

        if (oe_net_listen("127.0.0.1", g_relay_port, 0, &lfd) != OE_OK) {
            oe_cov_flush_exit(71);
        }
        oe_cov_child_arm(); /* coverage build only: let SIGTERM end the loop */
        /* Thirty seconds, for the same reason the server child has a ceiling: a
         * parent that dies without killing us must not leave a listener behind. */
        for (tick = 0; tick < 300; tick++) {
            oe_pollfd p;
            int       ready = 0;
            int       cfd   = -1;
            int       ufd   = -1;

            if (oe_cov_stop_requested()) {
                break; /* coverage build: the parent asked us to flush and go */
            }
            p.fd      = lfd;
            p.events  = OE_POLL_IN;
            p.revents = 0;
            if (oe_net_poll(&p, 1, 100, &ready) != OE_OK) {
                break;
            }
            if (ready == 0) {
                continue;
            }
            if (oe_net_accept(lfd, NULL, &cfd, NULL) != OE_OK) {
                continue;
            }
            if (oe_net_connect("127.0.0.1", g_port, 2000, &ufd) != OE_OK) {
                oe_net_close(cfd);
                continue;
            }
            relay_pump(cfd, ufd);
            oe_net_close(cfd);
            oe_net_close(ufd);
        }
        oe_net_close(lfd);
        oe_cov_flush_exit(0);
    }
    return true;
}

static void stop_relay(void)
{
    int status = 0;

    if (g_relay > 0) {
        (void) kill(g_relay, oe_cov_kill_sig());
        (void) waitpid(g_relay, &status, 0);
        g_relay = 0;
    }
}

static void an_episode_through_a_proxy_is_an_episode(void)
{
    oe_client     *c = NULL;
    oe_client_opts o;
    oe_result      res;
    oe_json       *action;
    oe_err         e;

    memset(&o, 0, sizeof o);
    o.connect_timeout_ms = 5000;
    o.call_timeout_ms    = 5000;
    o.health_wait_ms     = 5000;

    /* The URL the caller writes down is the PROXY's, and it is an ordinary
     * `http://` one — which is the point. A real deployment differs from this
     * line in one character. */
    T_EQ_INT(oe_client_url_verdict(g_relay_url), OE_URL_OK);
    T_EQ_INT(oe_client_wait_healthy(g_relay_url, 5000), OE_OK);

    e = oe_client_open(g_relay_url, &o, &c);
    T_EQ_INT(e, OE_OK);
    if (e != OE_OK) {
        return;
    }
    /* One connection, forwarded byte for byte: the RFC 6455 upgrade, a reset and
     * two steps to `done`. The masking, the accept token and the frame headers
     * all crossed a process that understands none of them. */
    memset(&res, 0, sizeof res);
    T_EQ_INT(oe_client_reset(c, NULL, &res), OE_OK);
    T_EQ_INT(res.error, OE_WSERR_NONE);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 0);

    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 1);
    T_TRUE(!res.done);

    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 2);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 3);
    T_TRUE(res.done);

    oe_client_close(c);
}

/* =============================================================================
 * 7. A SERVER THAT PINGS AND FRAGMENTS
 *
 * Our own server does neither, so neither can be observed against it — and both
 * are things the reference does that a client must survive: uvicorn pings every
 * twenty seconds and drops a peer after twenty seconds of silence, and any
 * sender is free to fragment a message at any boundary it likes.
 *
 * So this case is a fake server written straight onto src/wire/, which does
 * three things a real one would not do in this order: it answers a `step` with
 * a PING first, then sends the observation as TWO fragments, and then reads
 * what came back. The assertion it makes lives in ITS exit status — the peer
 * that asked for the pong is the one that checks it arrived, and with the same
 * payload, which is what RFC 6455 §5.5.2 actually requires.
 * ========================================================================== */

#define PING_BODY "hb"

/* The whole fake server. Return values are exit codes, so that the parent's one
 * assertion — `waitpid` reported 0 — is the whole verdict. */
static int rude_server(uint16_t port)
{
    static const char *OBS_HEAD = "{\"type\":\"observation\",\"data\":{\"observation\""
                                  ":{\"total\":1},\"reward\":";
    static const char *OBS_TAIL = "1,\"done\":false}}";
    oe_arena     *a  = oe_arena_new(0, (size_t) 1048576);
    oe_ws_reader  r;
    oe_http_req   req;
    oe_buf        msg;
    oe_buf        out;
    oe_str        key   = oe_str_empty();
    char          in[8192];
    size_t        have  = 0;
    size_t        head  = 0;
    size_t        scan  = 0;
    int           status = 0;
    int           listen_fd = -1;
    int           fd    = -1;
    int           i;
    bool          answered = false;

    if (a == NULL || oe_net_listen("127.0.0.1", port, 0, &listen_fd) != OE_OK) {
        return 71;
    }
    for (i = 0; i < 100 && fd < 0; i++) {
        oe_pollfd p;
        int       ready = 0;

        p.fd      = listen_fd;
        p.events  = OE_POLL_IN;
        p.revents = 0;
        (void) oe_net_poll(&p, 1, 100, &ready);
        (void) oe_net_accept(listen_fd, NULL, &fd, NULL);
    }
    if (fd < 0) {
        return 72;
    }

    /* The handshake, by hand: read a head, check it, answer 101. */
    while (oe_http_head_scan(in, have, &scan, &head) != OE_HTTP_HEAD_COMPLETE) {
        size_t got = 0;

        if (have >= sizeof in
            || oe_net_read_some(fd, in + have, sizeof in - have, 2000, &got) != OE_OK) {
            return 73;
        }
        have += got;
    }
    if (oe_http_parse(in, have, &req, &status) != OE_OK
        || oe_ws_server_check(&req, &key, &status) != OE_OK) {
        return 74;
    }
    oe_buf_init(&out, a);
    oe_ws_server_write_accept(&out, key);
    if (oe_net_write_all(fd, out.p, out.n, 2000) != OE_OK) {
        return 75;
    }
    have = 0;

    oe_buf_init(&msg, a);
    oe_buf_init(&out, a);
    oe_ws_reader_init(&r, OE_WS_SERVER, &msg, &out);

    for (i = 0; i < 200; i++) {
        oe_ws_msg ev;
        size_t    used = 0;
        oe_err    e    = oe_ws_read(&r, in, have, &ev, &used);

        if (used > 0) {
            memmove(in, in + used, have - used);
            have -= used;
        }
        if (oe_buf_len(&out) > 0) {
            (void) oe_net_write_all(fd, out.p, out.n, 2000);
            oe_buf_clear(&out);
        }
        if (e == OE_EAGAIN) {
            size_t got = 0;

            if (have >= sizeof in
                || oe_net_read_some(fd, in + have, sizeof in - have, 2000, &got)
                       != OE_OK) {
                return 76;
            }
            have += got;
            continue;
        }
        if (e != OE_OK) {
            return 77;
        }
        if (ev.kind == OE_WS_EV_PONG) {
            /* THE ASSERTION. §5.5.2: "A Pong frame sent in response to a Ping
             * frame must have identical Application data." */
            return oe_str_eq(ev.payload, S(PING_BODY)) ? 0 : 78;
        }
        if (ev.kind != OE_WS_EV_TEXT || answered) {
            continue;
        }
        answered = true;

        /* A PING first, so the client meets a control frame while it is waiting
         * for the answer to the message it just sent. */
        oe_buf_clear(&out);
        (void) oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_PING, true, S(PING_BODY));
        /* Then the observation in TWO fragments: a TEXT with FIN clear and a
         * CONTINUATION with FIN set. One message, two frames, and the client
         * must not deliver it until the second arrives. */
        (void) oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_TEXT, false, S(OBS_HEAD));
        (void) oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_CONT, true, S(OBS_TAIL));
        if (oe_net_write_all(fd, out.p, out.n, 2000) != OE_OK) {
            return 79;
        }
        oe_buf_clear(&out);
    }
    return 80; /* the pong never came */
}

/* The other half: a server that pings a client which is NOT in a call. This is
 * what uvicorn does every twenty seconds, and without oe_client_pump the Pong
 * is written only when the caller next calls — which is why an idle handle is
 * dropped at forty seconds. Exit codes are the verdict, as above. */
static int ping_first_server(uint16_t port)
{
    oe_arena    *a = oe_arena_new(0, (size_t) 262144);
    oe_ws_reader r;
    oe_http_req  req;
    oe_buf       msg;
    oe_buf       out;
    oe_str       key    = oe_str_empty();
    char         in[4096];
    size_t       have   = 0;
    size_t       head   = 0;
    size_t       scan   = 0;
    int          status = 0;
    int          listen_fd = -1;
    int          fd     = -1;
    int          i;

    if (a == NULL || oe_net_listen("127.0.0.1", port, 0, &listen_fd) != OE_OK) {
        return 71;
    }
    for (i = 0; i < 100 && fd < 0; i++) {
        oe_pollfd p;
        int       ready = 0;

        p.fd      = listen_fd;
        p.events  = OE_POLL_IN;
        p.revents = 0;
        (void) oe_net_poll(&p, 1, 100, &ready);
        (void) oe_net_accept(listen_fd, NULL, &fd, NULL);
    }
    if (fd < 0) {
        return 72;
    }
    while (oe_http_head_scan(in, have, &scan, &head) != OE_HTTP_HEAD_COMPLETE) {
        size_t got = 0;

        if (have >= sizeof in
            || oe_net_read_some(fd, in + have, sizeof in - have, 2000, &got) != OE_OK) {
            return 73;
        }
        have += got;
    }
    if (oe_http_parse(in, have, &req, &status) != OE_OK
        || oe_ws_server_check(&req, &key, &status) != OE_OK) {
        return 74;
    }
    oe_buf_init(&out, a);
    oe_ws_server_write_accept(&out, key);
    /* THE PING, IMMEDIATELY, WITH NOTHING ASKED OF THE CLIENT. Nothing is in
     * flight; the only thing that can answer this is a caller who pumps. */
    (void) oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_PING, true, S(PING_BODY));
    if (oe_net_write_all(fd, out.p, out.n, 2000) != OE_OK) {
        return 75;
    }
    have = 0;

    oe_buf_init(&msg, a);
    oe_buf_init(&out, a);
    oe_ws_reader_init(&r, OE_WS_SERVER, &msg, &out);
    for (i = 0; i < 200; i++) {
        oe_ws_msg ev;
        size_t    used = 0;
        oe_err    e    = oe_ws_read(&r, in, have, &ev, &used);

        if (used > 0) {
            memmove(in, in + used, have - used);
            have -= used;
        }
        if (e == OE_EAGAIN) {
            size_t got = 0;

            if (have >= sizeof in
                || oe_net_read_some(fd, in + have, sizeof in - have, 2000, &got)
                       != OE_OK) {
                return 76;
            }
            have += got;
            continue;
        }
        if (e != OE_OK) {
            return 77;
        }
        if (ev.kind == OE_WS_EV_PONG) {
            return oe_str_eq(ev.payload, S(PING_BODY)) ? 0 : 78;
        }
    }
    return 80;
}

static void an_idle_client_answers_a_ping_when_it_is_pumped(void)
{
    oe_client *c      = NULL;
    uint16_t   port   = 0;
    pid_t      pid;
    int        status = 0;

    if (!pick_port(&port)) {
        printf("  SKIP  no port\n");
        return;
    }
    pid = fork();
    if (pid < 0) {
        printf("  SKIP  no fork\n");
        return;
    }
    if (pid == 0) {
        _exit(ping_first_server(port));
    }

    {
        char   url[64];
        oe_err e = OE_EIO;
        int    i;

        write_url(url, sizeof url, port);
        for (i = 0; i < 100 && e != OE_OK; i++) {
            e = oe_client_open(url, NULL, &c);
            if (e != OE_OK) {
                (void) oe_net_sleep_ms(20);
            }
        }
        T_EQ_INT(e, OE_OK);
    }
    if (c != NULL) {
        /* NO CALL IS MADE. The whole point: the Pong the RFC obliges us to send
         * goes out because the caller pumped, and for no other reason. */
        T_EQ_INT(oe_client_pump(c, 1000), OE_OK);
        oe_client_close(c);
    }

    (void) waitpid(pid, &status, 0);
    T_TRUE(WIFEXITED(status));
    T_EQ_INT(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
}

static void a_ping_is_answered_and_a_fragmented_answer_is_reassembled(void)
{
    oe_client *c = NULL;
    oe_result  res;
    oe_json   *action;
    uint16_t   port   = 0;
    pid_t      pid;
    int        status = 0;

    if (!pick_port(&port)) {
        printf("  SKIP  no port\n");
        return;
    }
    pid = fork();
    if (pid < 0) {
        printf("  SKIP  no fork\n");
        return;
    }
    if (pid == 0) {
        _exit(rude_server(port));
    }

    {
        char   url[64];
        oe_err e = OE_EIO;
        int    i;

        write_url(url, sizeof url, port);
        /* This server publishes no `/health`, so there is no readiness contract
         * to poll — which is exactly why every real one does. Retrying the dial
         * is the test's substitute for the thing MUST 8.B.2 exists to replace. */
        for (i = 0; i < 100 && e != OE_OK; i++) {
            int ready = 0;

            e = oe_client_open(url, NULL, &c);
            if (e != OE_OK) {
                (void) oe_net_poll(NULL, 0, 20, &ready);
            }
        }
        T_EQ_INT(e, OE_OK);
    }
    if (c != NULL) {
        memset(&res, 0, sizeof res);
        action = oe_json_obj(oe_client_arena(c));
        oe_obj_set_int(action, "amount", 1);

        /* One call, and everything above happened inside it: a ping answered, a
         * message reassembled from two frames, and one observation returned. */
        T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
        T_EQ_INT(res.error, OE_WSERR_NONE);
        T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 1);
        T_EQ_INT(res.reward.tag, OE_R_INT);
        oe_client_close(c);
    }

    (void) waitpid(pid, &status, 0);
    /* The peer's verdict on our pong. Anything but zero is its complaint, and
     * the numbers are in rude_server above. */
    T_TRUE(WIFEXITED(status));
    T_EQ_INT(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
}

/* AND THE MAPPING THAT USED TO BLAME THE PEER. A document that is perfectly good
 * JSON and larger than this handle's arena is our budget, not their bytes:
 * oe_client_get answers OE_ENOMEM and not OE_EJSON, and parse_raw answers
 * OE_ENOMEM and not OE_EUSAGE. This drives the second of those, which is the
 * one that needs nothing of the peer but a handle — the first is the same three
 * lines in the same file, and src/proto/client_codec.c is the third.
 *
 * It is in this section rather than among the pure cases for one reason:
 * oe_client_open dials and upgrades before it returns a handle, so there is no
 * such thing as an unconnected client to hand a document to. The server below
 * never sees a byte of this one — parse_raw refuses before anything is sent. */
static void an_over_budget_document_is_our_fault_and_says_so(void)
{
    /* Four times the cap on a 64-bit build; the multiplier DOUBLES on a 32-bit
     * one, because the worst shape's per-byte parse cost is pointer-scaled and
     * halves with the word (wire/limits.h, beside OE_JSON_ARENA_PER_BYTE). At the
     * fixed 4x it clears this handle's fixed byte budget by 2x at 64-bit but only
     * a percent at 32-bit — where the parse then FITS, no OE_ENOMEM is raised,
     * and the document reaches the send path to be refused as OE_EUSAGE instead.
     * 8 / sizeof(void*) restores the 2x margin on both, so the same source is
     * past budget by the same wide margin whatever the word size. */
    const size_t too_big = 4 * OE_WS_MAX_MESSAGE * 8 / sizeof(void *);
    oe_arena    *build   = oe_arena_new(0, 8 * too_big);
    oe_client   *c       = NULL;
    oe_result    res;
    oe_str       doc;
    char        *text;

    T_TRUE(build != NULL);
    if (build == NULL) {
        return;
    }
    T_EQ_INT(oe_client_wait_healthy(g_url, 5000), OE_OK);
    T_EQ_INT(oe_client_open(g_url, NULL, &c), OE_OK);
    T_TRUE(c != NULL);
    if (c == NULL) {
        oe_arena_free(build);
        return;
    }
    /* Legal JSON by construction, of the worst shape, and past this handle's
     * budget by the same wide margin on either word size (see too_big above). */
    doc  = chain_doc(build, too_big, WORST_SHAPE_DEPTH);
    text = oe_arena_alloc(build, doc.n + 1);
    T_TRUE(doc.n == too_big && text != NULL);
    if (text == NULL) {
        oe_client_close(c);
        oe_arena_free(build);
        return;
    }
    memcpy(text, doc.p, doc.n);
    text[doc.n] = '\0';

    T_EQ_INT(oe_client_step_raw(c, text, &res), OE_ENOMEM);
    /* And the sentence names this program rather than the document. */
    T_TRUE(strstr(oe_client_error(c), "ran out of room") != NULL);
    oe_client_close(c);
    oe_arena_free(build);
}

/* =============================================================================
 * 7b. THE KEEPALIVE, WHICH IS THE FAILURE A CALLER ACTUALLY MEETS
 *
 * The reference server pings at 20 s and closes at 40 s. This client owes the
 * Pong and writes it only while a call is in flight, because lock-step leaves
 * no background task — so an RL policy that thinks for a minute between steps
 * loses its session, and OpenEnv has no session id to resume with.
 * oe_client_pump is that Pong, on demand. Two things are asserted: it costs
 * nothing when nothing is owed, and it does not disturb the call around it.
 * ========================================================================== */

static void pumping_an_idle_handle_costs_nothing_and_keeps_the_result(void)
{
    oe_client     *c = NULL;
    oe_result      res;
    oe_json        *action;
    const oe_json *obs_before;

    T_EQ_INT(oe_client_open(g_url, NULL, &c), OE_OK);
    if (c == NULL) {
        return;
    }
    memset(&res, 0, sizeof res);
    T_EQ_INT(oe_client_reset(c, NULL, &res), OE_OK);

    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 2);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 2);
    obs_before = res.observation;

    /* Our own server sends no Ping, so there is nothing owed and nothing
     * resident: the honest answer is OE_OK, immediately, with a zero window. */
    T_EQ_INT(oe_client_pump(c, 0), OE_OK);
    T_EQ_INT(oe_client_pump(c, 5), OE_OK);

    /* AND THE PREVIOUS RESULT IS STILL THERE. This is the one call on the
     * handle that does not obey the memory rule, deliberately — a keepalive
     * that invalidated the observation a caller is thinking about would be
     * unusable in the only loop it exists for. */
    T_TRUE(res.observation == obs_before);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 2);

    /* And the session is unchanged: the next step continues the episode rather
     * than answering something pump swallowed. */
    action = oe_json_obj(oe_client_arena(c));
    oe_obj_set_int(action, "amount", 1);
    T_EQ_INT(oe_client_step(c, action, &res), OE_OK);
    T_EQ_INT(oe_obj_get_int(res.observation, "total", -1), 3);

    oe_client_close(c);

    /* A finished handle answers OE_EOF rather than dialling again. */
    T_EQ_INT(oe_client_pump(NULL, 0), OE_EUSAGE);
}

static void a_client_that_cannot_dial_says_so_rather_than_hanging(void)
{
    oe_client     *c = NULL;
    oe_client_opts o;

    memset(&o, 0, sizeof o);
    o.connect_timeout_ms = 500;
    o.health_wait_ms     = 200;

    /* wss:// is a limit of this client and is named as one, immediately,
     * rather than discovered as a connection that never completes. */
    T_EQ_INT(oe_client_open("https://example.invalid", &o, &c), OE_EUSAGE);
    T_TRUE(c == NULL);

    /* A base URL with nothing in it. */
    T_EQ_INT(oe_client_open("/", &o, &c), OE_EUSAGE);

    /* A port nobody is listening on: OE_EIO or a timeout, and never a hang. */
    T_TRUE(oe_client_open("http://127.0.0.1:9", &o, &c) != OE_OK);
    T_EQ_INT(oe_client_wait_healthy("http://127.0.0.1:9", 200), OE_ETIMEDOUT);
}

/* =============================================================================
 * main
 * ========================================================================== */

int main(void)
{
    int ok;

    A = oe_arena_new(0, (size_t) 33554432); /* 32 MiB: part 5 builds a big frame */
    if (A == NULL) {
        printf("FAIL t_client: no memory\n");
        return 1;
    }
    memset(big_blob, 'x', sizeof big_blob);

    T_RUN(the_url_derivation_table);
    oe_arena_reset(A);
    T_RUN(no_derived_url_ever_carries_a_query);
    oe_arena_reset(A);
    T_RUN(a_base_url_that_is_only_slashes_is_a_usage_error);
    oe_arena_reset(A);
    T_RUN(the_dial_table);
    oe_arena_reset(A);
    T_RUN(a_url_that_could_forge_a_header_is_refused);
    oe_arena_reset(A);
    T_RUN(a_url_this_client_will_not_dial);
    oe_arena_reset(A);
    T_RUN(the_two_shapes_of_a_refused_url_are_told_apart);
    oe_arena_reset(A);
    T_RUN(the_five_messages_a_client_may_send);
    oe_arena_reset(A);
    T_RUN(a_message_this_protocol_cannot_spell_costs_no_round_trip);
    oe_arena_reset(A);
    T_RUN(reward_arrives_as_four_json_types_and_all_four_survive);
    oe_arena_reset(A);
    T_RUN(reward_and_done_are_read_from_the_top_level);
    oe_arena_reset(A);
    T_RUN(unknown_keys_inside_an_observation_are_normal);
    oe_arena_reset(A);
    T_RUN(metadata_is_optional_and_falls_back_to_the_observation);
    oe_arena_reset(A);
    T_RUN(an_error_frame_is_a_code_a_client_branches_on);
    oe_arena_reset(A);
    T_RUN(the_other_two_response_types_are_data_and_nothing_else);
    oe_arena_reset(A);
    T_RUN(a_frame_that_is_not_a_server_frame_is_refused);
    oe_arena_reset(A);
    T_RUN(every_server_frame_the_reference_sent_decodes);
    T_RUN(the_nested_keys_are_absent_from_every_recorded_observation);
    oe_arena_reset(A);
    T_RUN(one_frame_two_caps_and_the_reader_decides_which);
    oe_arena_reset(A);
    T_RUN(an_observation_over_the_client_cap_is_refused_by_name);
    oe_arena_reset(A);
    T_RUN(a_read_buffer_can_actually_reach_its_own_ceiling);
    T_RUN(the_advertised_cap_is_a_document_this_client_can_actually_parse);
    T_RUN(the_http_cap_is_also_a_document_this_client_can_parse);
    oe_arena_reset(A);

    ok = start_server() ? 1 : 0;
    if (ok) {
        T_RUN(an_over_budget_document_is_our_fault_and_says_so);
        T_RUN(a_whole_episode_over_a_real_socket);
        T_RUN(an_observation_over_the_server_frame_cap_arrives_whole);
        T_RUN(pumping_an_idle_handle_costs_nothing_and_keeps_the_result);
        T_RUN(a_client_that_cannot_dial_says_so_rather_than_hanging);
        if (start_relay()) {
            T_RUN(an_episode_through_a_proxy_is_an_episode);
            stop_relay();
        } else {
            printf("  SKIP  an_episode_through_a_proxy_is_an_episode — no port or no fork\n");
        }
        stop_server();
        T_RUN(a_ping_is_answered_and_a_fragmented_answer_is_reassembled);
        T_RUN(an_idle_client_answers_a_ping_when_it_is_pumped);
    } else {
        printf("  SKIP  a_whole_episode_over_a_real_socket — no port or no fork\n");
        printf("  SKIP  an_observation_over_the_server_frame_cap_arrives_whole\n");
    }

    oe_arena_free(A);
    return T_SUMMARY("t_client");
}
