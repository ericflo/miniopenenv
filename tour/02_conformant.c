/* 02_conformant.c — READ:8 — the SAME environment as tour/01_minimal.c, written the way
 * you would actually ship it. Step 8 of docs/TOUR.md.
 *
 * IT IS THE SAME COUNTER, AND THE WIRE SAYS SO: the action's `amount`
 * accumulates, the episode is done at three, and the reward is the running total
 * as a float. Drive the two programs through the same episode and the server
 * frames are byte for byte identical.
 *
 *     $ ./build/rel/bin/01_minimal    --port 8948 &
 *     $ ./build/rel/bin/02_conformant --port 8947 &
 *     $ for p in 8948 8947; do ./build/rel/bin/oe_probe http://127.0.0.1:$p \
 *         --episode --steps 3 --action '{"amount":1,"note":"step"}' \
 *         | grep '^<< {' > /tmp/frames.$p; done
 *     $ diff /tmp/frames.8948 /tmp/frames.8947 && echo IDENTICAL
 *     IDENTICAL
 *
 * Five frames each, the last two of them (wrapped here; one line on the wire):
 *
 *     << {"type":"observation","data":{"observation":{"metadata":{"steps":3},
 *        "total":3,"last_note":"step"},"reward":3.0,"done":true,"metadata":
 *        {"steps":3}}}
 *     << {"type":"state","data":{"episode_id":"ep-fixed","step_count":3,"total":3}}
 *
 * Nothing about the protocol changed between the two files. What changed is who
 * writes the bytes.
 *
 * READ THE COUNT BEFORE YOU READ THE CODE, exactly as in 01. `make lines`
 * measures both stops on the tour, so the comparison below is a measurement and
 * not a paragraph (statements only — comments and blank lines are excluded from
 * every row, because comment density is not the comparison):
 *
 *     $ make lines
 *     tour                            331     689
 *       of which: THE PROTOCOL         64
 *       of which: the socket          177
 *       the Python: PROTOCOL           78
 *       the Python: the socket          0
 *       02_conformant: WHOLE FILE      77
 *
 * 77 against 254: this file is a third the size of 01_minimal.c and there is no
 * fence in it, because there is no socket half to fence off. Every one of the
 * 77 is the environment — the state, the two shapes, the three callbacks, the
 * arithmetic — and not one of them is transport.
 *
 * READ THE COMPARISON THE OTHER WAY TOO, because it is the more honest one and
 * it is less flattering: 77 is MORE than 01's 64 protocol statements. Writing
 * two endpoints for one connection by hand really is about as short as writing
 * an environment against a library, and anyone who tells you a framework makes
 * the small case smaller is selling something. What the 77 buy is the other
 * column: sixteen routes instead of two, eight concurrent sessions instead of
 * one, and the 177 socket statements gone.
 *
 * WHAT IT GAINED OVER 01, AND EVERY ITEM IS SOMETHING YOU CAN GO AND CHECK:
 *   Sixteen routes where 01 serves two. `GET /health /metadata /schema
 *     /openapi.json /state`, `POST /reset /step /mcp`, the six Task API rows
 *     (`/list_environments` and the five templated ones), `WS /ws` and
 *     `WS /mcp` — plus Starlette's leaked defaults, so `/health/` is a 307 to
 *     `/health` and `DELETE /health` is a 405 carrying `allow: GET`. Run it
 *     with `--help` and the usage text lists all sixteen.
 *   Validation. `{"action":{"amount":"x"}}` is a 422 carrying pydantic's
 *     `int_parsing` here; 01 reads no types at all and would have silently
 *     stepped by the default 1.
 *   A published schema. The two tables below are the whole of it: `GET /schema`
 *     and `GET /openapi.json` are derived from them, `required` is derived from
 *     which entries have no default, and `description` is what a client renders
 *     to a human. examples/oe_agent drives this program having never heard of
 *     it, using `GET /schema` alone.
 *   The peer's own bytes, echoed. `last_note` is the note the action carried,
 *     where 01 must write the literal "step" — escaping a stranger's string
 *     needs a JSON writer, which is the one file 01 is not allowed to use.
 *     `{"action":{"amount":2,"note":"say \"hi\"\n"}}` comes back out of
 *     POST /step as `"last_note":"say \"hi\"\n"`, correctly re-escaped.
 *   Concurrency. It says so as it starts — `listening on: 0.0.0.0:8901
 *     max_sessions=8 max_connections=64` — and that 8 is on the wire, in the
 *     CAPACITY_REACHED frame. 01 serves ONE peer at a time.
 *   Everything a deployed program needs: 0.0.0.0 rather than the loopback, a
 *     clean SIGTERM, and a `healthcheck` subcommand for a FROM-scratch image
 *     with no curl in it.
 *   And one correctness fix: `episode_id` is null until a reset, where 01's
 *     `state` message says "ep-fixed" to a client that never reset anything.
 *
 * WHAT IT GAVE UP: nothing, except the ability to read every byte in one file.
 * That is the entire trade, and it is worth saying plainly because the usual
 * trade is not this one. THE LIBRARY IS NOT HIDING THE PROTOCOL. It is hiding
 * the plumbing: 177 of 01_minimal's 254 statements were an accept loop, partial
 * reads, buffer compaction and a closing handshake, none of it OpenEnv.
 * Those are gone from this file and did not get smaller — they became
 * src/server/ and src/wire/, which `make lines` prints too and which you can
 * still point at. The 64 statements of protocol did not vanish either: they are
 * src/proto/, and they got BIGGER, because they got right.
 *
 * ITS RELATION TO envs/counter.c, WHICH IT NEARLY IS. That file is this
 * environment plus the episode_id a reset asks for, and it is pinned: sixty-one
 * exchanges in tests/fixtures/reference-corpus.json were captured against its
 * Python original, so it may not be improved. The `description` strings below
 * are the visible edge of that: the captured GET /schema publishes `amount` as
 * `{"default":1,"title":"Amount","type":"integer"}` and nothing more, because
 * the Python model declares no help text — so counter.c may not add any, and
 * this file, pinned to nothing, does. Being editable by a reader is what a tour
 * stop is for.
 *
 *     ./build/rel/bin/02_conformant --port 8901 &
 *     curl -s localhost:8901/schema
 *     curl -s -XPOST localhost:8901/step -H 'content-type: application/json' \
 *          -d '{"action":{"amount":"x"}}'   # 422, and read the `type`
 *     ./build/rel/bin/oe_probe http://127.0.0.1:8901 --episode
 *     ./build/rel/bin/oe_agent http://127.0.0.1:8901
 *     ./build/rel/bin/02_conformant healthcheck --port 8901; echo $? */

#include <openenv/openenv.h>

#include <stdint.h>

/* The whole substitute for pydantic. `amount` and `note` both carry a default,
 * so neither is required and `GET /schema` publishes exactly that. */
/* clang-format off */
static const oe_field COUNTER_ACTION[] = {
    { "amount", OE_F_INT, "1",    "How much to add to the running total" },
    { "note",   OE_F_STR, "\"\"", "Echoed back as the next observation's last_note" },
    OE_FIELDS_END
};

static const oe_field COUNTER_OBS[] = {
    { "total",     OE_F_INT, "0",    "The running total" },
    { "last_note", OE_F_STR, "\"\"", "The note the last action carried" },
    OE_FIELDS_END
};
/* clang-format on */

/* One session's state, and the server zeroes it — so `total` and `steps` start
 * at 0 and `reset_seen` starts false without this file saying so. 01 kept these
 * in two file-scope globals, which is the honest shape of "one connection at a
 * time"; here there are eight of these blocks and the environment never learns
 * how many. */
typedef struct {
    int64_t total;
    int64_t steps;
    bool    reset_seen;
} counter;

/* THE ANSWER TO 01's SAFETY NOTE, and it is a small one on purpose. `amount` is
 * a stranger's number and signed overflow is undefined behaviour, so 01 clamps
 * the ADDEND — which only moves the overflow about 9.2e12 steps away, because
 * the running total is what actually grows. Validation does not fix this: the
 * field table publishes a TYPE, not a bound, and `{"amount": 9223372036854775807}`
 * is a perfectly valid int. Saturating the ACCUMULATOR does fix it, and this is
 * the whole of it. */
static int64_t counter_add(int64_t total, int64_t amount)
{
    if (amount > 0 && total > INT64_MAX - amount) {
        return INT64_MAX;
    }
    if (amount < 0 && total < INT64_MIN - amount) {
        return INT64_MIN;
    }
    return total + amount;
}

/* `params` carries the reset kwargs. This environment has none, and ignoring
 * them is conformant — the reference filters them against reset()'s signature
 * and silently drops whatever does not fit. WART-08: over the WebSocket they
 * are not validated at all, so they are whatever the peer sent. */
static oe_err counter_reset(void *self, const oe_json *params, oe_obs *out)
{
    counter *c = (counter *) self;

    (void) params;
    c->total      = 0;
    c->steps      = 0;
    c->reset_seen = true;

    oe_obj_set_int(out->fields, "total", 0);
    oe_obj_set_str(out->fields, "last_note", "reset");
    /* reward stays null, done stays false, metadata stays empty: the zeroed
     * envelope already reads that way, so a reset with nothing to report types
     * nothing at all. */
    return OE_OK;
}

static oe_err counter_step(void *self, const oe_json *action, oe_obs *out)
{
    counter *c = (counter *) self;

    c->total = counter_add(c->total, oe_obj_get_int(action, "amount", 1));
    c->steps = counter_add(c->steps, 1);

    oe_obj_set_int(out->fields, "total", c->total);
    /* The line 01 could not write. `note` is a stranger's UTF-8 and may contain
     * a quote, a backslash or a control character; oe_obj_set_str copies it into
     * the arena and src/wire/json_write.c escapes it on the way out. */
    oe_obj_set_str(out->fields, "last_note", oe_obj_get_str(action, "note", ""));
    oe_obj_set_int(out->metadata, "steps", c->steps);

    out->done   = (c->total >= 3);
    out->reward = OE_REWARD_REAL((double) c->total);
    return OE_OK;
}

/* Write all three; the two transports disagree about how many a client is shown
 * (WART-05) and an environment is not supposed to be able to tell which one
 * asked. `episode_id` is null before the first reset because the reference's
 * attribute is `Optional[str] = None` until reset assigns it — the corpus's
 * GET /state against an environment that has never been reset reads
 * `{"episode_id":null,"step_count":0}`. 01's `state` message says "ep-fixed"
 * whether a reset happened or not, and is wrong about that. */
static oe_err counter_state(void *self, oe_json *out)
{
    counter *c = (counter *) self;

    if (c->reset_seen) {
        oe_obj_set_str(out, "episode_id", "ep-fixed");
    } else {
        oe_obj_set_null(out, "episode_id");
    }
    oe_obj_set_int(out, "step_count", c->steps);
    oe_obj_set_int(out, "total", c->total);
    return OE_OK;
}

/* `name` is the Python CLASS name, because that is what GET /metadata reports
 * (WART-07); `task_env_name` is the manifest name GET /list_environments
 * answers with. The reference has both, and on the same server they disagree. */
static const oe_env COUNTER = {
    .name          = "CounterEnvironment",
    .description   = "CounterEnvironment environment",
    .task_env_name = "counter_env",

    .action_fields      = COUNTER_ACTION,
    .observation_fields = COUNTER_OBS,

    .state_size = sizeof(counter),
    .reset      = counter_reset,
    .step       = counter_step,
    .state      = counter_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &COUNTER);
}
