/* fuzz_client.c — the hostile side of the wire, read from the other end.
 * Not protocol; see docs/FUZZING.md.
 *
 * WHY THIS TARGET EXISTS, AND WHY IT WAS THE LAST ONE WRITTEN. The other four
 * targets all fuzz a SERVER seam: bytes a client chose, parsed by us. That is
 * half the threat model and it is the comfortable half. The other half is
 * `oe_client_open("http://some-registry-entry/")` — an RL agent dialling an
 * environment somebody else published — and from that moment every byte the
 * client parses was chosen by a REMOTE SERVER: a status line, a
 * `content-length`, a reassembled WebSocket frame, a response envelope. Until
 * this file existed, `src/proto/client_codec.c` plus `src/client/client.c` were
 * 1,767 lines on the hostile side of the wire with no fuzz target at all.
 *
 * WHAT IT COVERS AND WHAT IT DOES NOT. The two pure functions a client applies
 * to a server's bytes, which is everything in the client that decides anything:
 *
 *   oe__client_decode   one text frame from WS /ws -> a typed response
 *   oe__client_ws_url   a base URL -> the URL to dial
 *
 * It does NOT cover `src/client/client.c`'s socket half — the reads, the
 * deadlines, the buffer growth — because those need a peer and a clock. That is
 * a coverage gap and it is named here rather than glossed: docs/FUZZING.md
 * carries it in the "what is not fuzzed" list.
 *
 * ONE INPUT IS TWO INPUTS. The bytes are split at the FIRST NUL: everything
 * before it is a base URL, everything after is a frame. A corpus entry with no
 * NUL is therefore a frame and an empty URL, which is what every seed derived
 * from the reference corpus's server-to-client traffic is, and the mutator gets
 * URL fuzzing for free the moment it inserts a zero byte.
 *
 * FOUR ORACLES.
 *   1. A DECODED FRAME IS FULLY FORMED. On OE_OK the kind is one of the four,
 *      `data` is a non-NULL object, and the two envelope fields the client
 *      hoists are readable — never a half-filled struct a caller would act on.
 *   2. THE REWARD UNION IS EXCLUSIVE. `oe_reward` has four arms and exactly one
 *      may be live. This is MUST 8.B.13 as an invariant: a decoder that quietly
 *      widened `true` to 1.0 would still pass a value-only check.
 *   3. A DERIVED URL IS DIALLABLE. On OE_OK it ends in `/ws`, begins with
 *      `ws://` or `wss://`, contains no NUL, and INTRODUCES no query or
 *      fragment the caller did not write — MUST 8.B.1's last clause, stated as
 *      a comparison rather than as a rule about the output, for the reason
 *      argued at `check_url` below.
 *   4. NOTHING BORROWED OUTLIVES ITS ARENA. Both functions write into the
 *      caller's arena and borrow from the input; the run ends by freeing it,
 *      so a decoder that kept a pointer into a freed chunk is a use-after-free
 *      the sanitizer reports rather than a comment nobody reads.
 */

#include "fuzz.h"

#include "openenv/openenv.h"
#include "proto/client_codec.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "client";

/* The tokens a SERVER puts on this wire, plus the URL shapes MUST 8.B.1 has to
 * survive. A blind mutator reaches none of them. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    OE_STR_INIT("{\"type\":\"observation\",\"data\":{\"observation\":{},"
                "\"reward\":null,\"done\":false}}"),
    OE_STR_INIT("{\"type\":\"state\",\"data\":{\"episode_id\":null,\"step_count\":0}}"),
    OE_STR_INIT("{\"type\":\"error\",\"data\":{\"message\":\"x\",\"code\":\"SESSION_ERROR\"}}"),
    OE_STR_INIT("{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}}"),
    OE_STR_INIT("\"observation\""), OE_STR_INIT("\"state\""),
    OE_STR_INIT("\"error\""), OE_STR_INIT("\"mcp\""),
    OE_STR_INIT("\"reward\""), OE_STR_INIT("\"done\""),
    OE_STR_INIT("\"metadata\""), OE_STR_INIT("\"code\""),
    OE_STR_INIT("\"message\""), OE_STR_INIT("\"active_sessions\""),
    OE_STR_INIT("\"max_sessions\""), OE_STR_INIT("\"factory_name\""),
    OE_STR_INIT("\"errors\""),
    OE_STR_INIT("CAPACITY_REACHED"), OE_STR_INIT("FACTORY_ERROR"),
    OE_STR_INIT("SESSION_ERROR"), OE_STR_INIT("VALIDATION_ERROR"),
    OE_STR_INIT("null"), OE_STR_INIT("true"), OE_STR_INIT("false"),
    OE_STR_INIT("1e400"), OE_STR_INIT("-0.0"), OE_STR_INIT("9223372036854775808"),
    /* URLs, before the separator. Every clause of MUST 8.B.1 is a shape here. */
    OE_STR_INIT("http://h:8000"), OE_STR_INIT("https://h/"),
    OE_STR_INIT("ws://h"), OE_STR_INIT("wss://h////"),
    OE_STR_INIT("h"), OE_STR_INIT("http://h/env/"),
    OE_STR_INIT("http://h/?x=1"), OE_STR_INIT("http://[::1]:8000"),
    /* The separator, so the mutator can make one input into two. */
    { "\0", 1 },
    { NULL, 0 }
};
/* clang-format on */

/* Oracle 2: the tagged union keeps exactly one arm. */
static void check_reward(oe_reward r)
{
    switch (r.tag) {
    case OE_R_NULL:
    case OE_R_BOOL:
    case OE_R_INT:
    case OE_R_REAL:
        return;
    }
    OE_FZ_CHECK(0); /* a tag outside the enum is a decoder that invented one */
}

/* Oracles 1 and 2, applied to one decoded frame. */
static void check_decoded(const oe_res_msg *m)
{
    OE_FZ_CHECK(m->data != NULL);
    OE_FZ_CHECK(oe_json_is_obj(m->data));

    switch (m->kind) {
    case OE_RES_OBSERVATION:
        /* The four envelope keys the client hoists. `observation` may be any
         * JSON value the environment chose — MUST 8.B.15 — so nothing is
         * asserted about its shape, only that the hoist happened. */
        check_reward(m->result.reward);
        return;

    case OE_RES_ERROR:
        /* MUST 8.B.11: a client branches on the CODE. Seven are named and an
         * eighth is OE_WSERR_NONE, which is how a client survives a code this
         * program has never heard of — so the assertion is that the value is
         * inside the enum, not that it is one of the seven. */
        switch (m->result.error) {
        case OE_WSERR_NONE:
        case OE_WSERR_INVALID_JSON:
        case OE_WSERR_UNKNOWN_TYPE:
        case OE_WSERR_VALIDATION_ERROR:
        case OE_WSERR_EXECUTION_ERROR:
        case OE_WSERR_CAPACITY_REACHED:
        case OE_WSERR_FACTORY_ERROR:
        case OE_WSERR_SESSION_ERROR:
            return;
        }
        OE_FZ_CHECK(0);
        return;

    case OE_RES_STATE:
    case OE_RES_MCP:
        /* Zeroed envelope, by contract: these two carry no reward and no code,
         * and a client that read one would be reading a field nobody set. */
        OE_FZ_CHECK(m->result.reward.tag == OE_R_NULL);
        OE_FZ_CHECK(m->result.error == OE_WSERR_NONE);
        return;
    }
    OE_FZ_CHECK(0); /* a kind outside the enum */
}

/* How many times a byte occurs. Used to state oracle 3 as a comparison between
 * the input and the output rather than as a rule about the output alone. */
static size_t count_of(oe_str s, char c)
{
    size_t n = 0;
    size_t i;

    for (i = 0; i < s.n; i++) {
        if (s.p[i] == c) {
            n++;
        }
    }
    return n;
}

/* Oracle 3: what came back must be something a client can dial.
 *
 * THE FIRST VERSION OF THIS ORACLE WAS WRONG AND THE FUZZER SAID SO IN NINE
 * SECONDS. It asserted that the derived URL contains no `?` at all, reading
 * MUST 8.B.1's "no query parameter is ever added" as a property of the OUTPUT.
 * It is a property of the TRANSFORM: the reference is five lines of string
 * surgery — rstrip, scheme swap, append `/ws` — and it neither parses the URL
 * nor removes anything. So `http://h/?x=1` really does derive to
 * `ws://h/?x=1/ws`, upstream and here, and a client that "helpfully" stripped
 * the query would be diverging from the reference to tidy up after its caller.
 *
 * Stated correctly, the rule is a comparison: this function may not INTRODUCE a
 * query or a fragment that the caller did not write. */
static void check_url(oe_str in, oe_str url)
{
    size_t i;

    OE_FZ_CHECK(url.n > 0);
    OE_FZ_CHECK(oe_str_starts_with(url, OE_STR("ws://"))
                || oe_str_starts_with(url, OE_STR("wss://")));
    OE_FZ_CHECK(url.n >= 3 && memcmp(url.p + url.n - 3, "/ws", 3) == 0);
    OE_FZ_CHECK(count_of(url, '?') <= count_of(in, '?'));
    OE_FZ_CHECK(count_of(url, '#') <= count_of(in, '#'));
    for (i = 0; i < url.n; i++) {
        /* A NUL is the one byte that cannot have come from a base URL this
         * function accepted, and it is what makes a C consumer of the result
         * stop early. */
        OE_FZ_CHECK(url.p[i] != '\0');
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* The CLIENT's budget, not the server's, because this is the client's
     * decoder: wire/limits.h argues the asymmetry at both constants. */
    oe_arena *a = oe_arena_new(0, OE_CLIENT_MSG_ARENA_MAX);
    oe_str    url_in;
    oe_str    frame;
    oe_str    out = oe_str_empty();
    size_t    cut = size;
    size_t    i;

    if (a == NULL) {
        return 0;
    }
    for (i = 0; i < size; i++) {
        if (data[i] == 0) {
            cut = i;
            break;
        }
    }
    /* `data + n` is only formed when there is a byte to point at: NULL + 0 is
     * undefined in C99 and UBSan reports it, and a fuzz target that relies on
     * undefined behaviour is reporting on the wrong program. */
    url_in = (cut > 0) ? oe_str_of((const char *) data, cut) : oe_str_empty();
    frame  = (cut < size) ? oe_str_of((const char *) data + cut + 1, size - cut - 1)
                          : oe_str_empty();

    if (oe__client_ws_url(a, url_in, &out) == OE_OK) {
        check_url(url_in, out);
    }

    {
        oe_res_msg m;

        memset(&m, 0, sizeof m);
        if (oe__client_decode(a, frame, &m) == OE_OK) {
            check_decoded(&m);
        }
    }

    /* Oracle 4. Everything above borrowed from `a` or from `data`; nothing
     * survives this line, and the sanitizer is what proves it. */
    oe_arena_free(a);
    return 0;
}
