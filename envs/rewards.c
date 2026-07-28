/* rewards.c — the environment that makes the reward divergence visible from a
 * shell. Not protocol; see docs/TOUR.md.
 *
 * WHY A THIRD ENVIRONMENT EXISTS. `reward` is one wire field with four JSON
 * types and the transports disagree about it: HTTP coerces it through
 * `StepResponse.reward: Optional[float]`, the WebSocket passes
 * `Observation.reward: bool|int|float|None` through untouched. The counter
 * environment always returns `float(total)`, so nothing it produces can show
 * that. This one returns a reward of each type, on request.
 *
 * THE RECIPE, about thirty seconds:  ./build/rel/bin/rewards &
 *     curl -s localhost:8000/step -H 'content-type: application/json' \
 *          -d '{"action":{"kind":"bool_true"}}'
 *     -> {"observation":{…,"kind":"bool_true"},"reward":1.0,"done":false,"metadata":null}
 *
 * Now send that same step over WS /ws — the stdlib-only client under THE
 * WEBSOCKET HALF below is one paste — and the same environment answers:
 *
 *     -> {"type":"observation","data":{"observation":{…},"reward":true,…}}
 *
 * `1.0` against `true`, one step, one server, one line of environment code. That
 * is WART-03, and it is why src/proto/encode.c has two reward writers sharing no
 * body. A port of interop/reward_env.py; tests/reward_env.h is its twin without
 * the `main`, and the corpus holds eight exchanges captured against it.
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* clang-format off */
static const oe_field REWARDS_ACTION[] = {
    { "kind", OE_F_STR, "\"null\"", NULL },
    OE_FIELDS_END
};

static const oe_field REWARDS_OBS[] = {
    { "kind", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

/* The Python dict, in declaration order:
 *
 *     REWARDS = {"null": None, "bool_true": True, "bool_false": False,
 *                "int": 3, "int_zero": 0, "float": 1.5, "float_int": 2.0}
 *
 * and what each one is observed to do, captured from the live reference:
 *
 *     kind         HTTP reward      WS reward
 *     null         null             null
 *     bool_true    1.0              true      <-- diverges
 *     bool_false   0.0              false     <-- diverges
 *     int          3.0              3         <-- diverges
 *     int_zero     0.0              0         <-- diverges
 *     float        1.5              1.5
 *     float_int    2.0              2.0
 *
 * `int_zero` is here because 0, 0.0 and false print differently and a naive
 * encoder collapses them; `float_int` is here because 2.0 must not print as `2`,
 * and the forced trailing `.0` in src/wire/json_write.c is the only reason that
 * row is not a fifth divergence.
 *
 * The environment writes ONE value and the transport decides how it reads. This
 * function is the whole of the environment's opinion about rewards.
 *
 * THE WEBSOCKET HALF of the recipe in the banner, with no dependencies:
 *
 *     python3 - <<'PY'
 *     import socket, base64, os, json
 *     s = socket.create_connection(("127.0.0.1", 8000))
 *     s.sendall(b"GET /ws HTTP/1.1\r\nHost: h\r\nUpgrade: websocket\r\n"
 *               b"Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
 *               b"Sec-WebSocket-Key: " + base64.b64encode(os.urandom(16)) + b"\r\n\r\n")
 *     s.recv(4096)                                  # the 101 handshake
 *     m = os.urandom(4)                             # a client frame is masked
 *     p = json.dumps({"type": "step", "data": {"kind": "bool_true"}}).encode()
 *     s.sendall(bytes([0x81, 0x80 | len(p)]) + m
 *               + bytes(b ^ m[i % 4] for i, b in enumerate(p)))
 *     print(s.recv(4096)[2:].decode())              # 2 bytes of frame header
 *     PY
 *
 * Note the other divergence it prints for free: the WS step takes the BARE
 * action object, where POST /step wraps it under "action" — PROTOCOL.md
 * section 3, stated exactly as MUST 8.B.8, and marked WART-16 at the line that
 * honours it.
 *
 * A `kind` that is not a key here is Python's `REWARDS.get(kind)` returning
 * None — .get and not [], so an unknown kind is a null reward and not an error.
 */
static oe_reward reward_for(const char *kind)
{
    if (strcmp(kind, "bool_true") == 0) {
        return OE_REWARD_BOOL(1);
    }
    if (strcmp(kind, "bool_false") == 0) {
        return OE_REWARD_BOOL(0);
    }
    if (strcmp(kind, "int") == 0) {
        return OE_REWARD_INT(3);
    }
    if (strcmp(kind, "int_zero") == 0) {
        return OE_REWARD_INT(0);
    }
    if (strcmp(kind, "float") == 0) {
        return OE_REWARD_REAL(1.5);
    }
    if (strcmp(kind, "float_int") == 0) {
        return OE_REWARD_REAL(2.0);
    }
    return OE_REWARD_NULL; /* "null", and every unknown kind */
}

/* A step count and nothing else. That is deliberate: this environment isolates
 * the reward question from the state-truncation question envs/counter.c already
 * carries, so a reader diffing two transports here sees one difference. */
typedef struct {
    int64_t steps;
} rewards;

static oe_err rewards_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params; /* seed and episode_id are ignored, as in the Python */
    ((rewards *) self)->steps = 0;
    oe_obj_set_str(out->fields, "kind", "reset");
    /* reward null, done false: a reset reports no reward on either transport,
     * which is the one row of the table above the two agree on trivially. */
    return OE_OK;
}

static oe_err rewards_step(void *self, const oe_json *action, oe_obs *out)
{
    rewards    *r    = (rewards *) self;
    const char *kind = oe_obj_get_str(action, "kind", "null");

    if (r->steps < INT64_MAX) {
        r->steps++;
    }

    oe_obj_set_str(out->fields, "kind", kind);
    out->reward = reward_for(kind);
    out->done   = false; /* it never terminates; the reward is the only variable */
    return OE_OK;
}

/* `episode_id` is the literal "rw" no matter what a reset was given, because the
 * Python class constructs `RewardState(episode_id="rw", step_count=self._n)`.
 * It is a constant so that a client can tell this state apart from the counter's
 * at a glance while diffing two servers. */
static oe_err rewards_state(void *self, oe_json *out)
{
    oe_obj_set_str(out, "episode_id", "rw");
    oe_obj_set_int(out, "step_count", ((rewards *) self)->steps);
    return OE_OK;
}

static const oe_env REWARDS = {
    .name          = "RewardEnvironment",
    .description   = "RewardEnvironment environment",
    .task_env_name = "reward_env",

    .action_fields      = REWARDS_ACTION,
    .observation_fields = REWARDS_OBS,

    .state_size = sizeof(rewards),
    .reset      = rewards_reset,
    .step       = rewards_step,
    .state      = rewards_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &REWARDS);
}
