/* pure.c — the OpenEnv protocol with no socket in the binary.
 *
 * This is tests/embed/ case (c), and it is the strongest claim this repository
 * makes, stated as a program: <openenv/embed.h> is the ONLY header of ours this
 * file includes, and the executable that comes out the other end contains no
 * system call at all — no socket, no poll, no clock, no signal handler.
 *
 * HOW THAT IS PROVED, WHICH IS THE INTERESTING PART. Not by linking a carefully
 * chosen subset of object files: a hand-maintained object list is a claim about
 * a Makefile, and it rots. This links the WHOLE archive — the same
 * libopenenv.a that contains the accept loop, the client, and src/wire/net.c,
 * the one file in the project with a #ifdef in it. A static archive is a bag
 * of translation units and the linker takes only the ones something references,
 * so if the protocol layer needed a socket, socket() would appear in the
 * finished program's undefined-symbol list.
 *
 * tools/embed.sh runs `nm -u` on the result and fails if it finds any of the
 * thirty-one names in its FORBIDDEN list. Then it prints what IS there, which
 * is the payload: a short list of libc functions — this file's own output, the
 * arena's allocator and its abort message, the string primitives, and strtod
 * for JSON numbers. No count is quoted here, because the exact set belongs to
 * whichever libc built it and a hard-coded number would be a lie on the second
 * machine. docs/PACKAGING.md accounts for every entry of one real run.
 *
 * WHY IT MATTERS TO SOMEBODY WHO IS NOT US. An embedder gets to host this
 * protocol inside a game loop, a training harness, a fuzzer, a unit test or a
 * transport nobody has invented yet, and pay nothing for a server they are not
 * running. That is also why tests/t_replay.c can drive the entire captured
 * reference corpus in under a millisecond with no port open.
 *
 * See tests/embed/README.md and docs/PACKAGING.md. */

#include <openenv/embed.h>

#include <stdio.h>
#include <string.h>

/* clang-format off */
static const oe_field TICK_ACTION[] = {
    { "n", OE_F_INT, NULL, "how many ticks to add" },
    OE_FIELDS_END
};

static const oe_field TICK_OBS[] = {
    { "ticks", OE_F_INT, "0", NULL },
    OE_FIELDS_END
};
/* clang-format on */

typedef struct {
    int64_t ticks;
} tick_state;

static oe_err tick_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    ((tick_state *) self)->ticks = 0;
    oe_obj_set_int(out->fields, "ticks", 0);
    return OE_OK;
}

static oe_err tick_step(void *self, const oe_json *action, oe_obs *out)
{
    tick_state *s = (tick_state *) self;

    s->ticks += oe_obj_get_int(action, "n", 0);
    oe_obj_set_int(out->fields, "ticks", s->ticks);
    out->reward = OE_REWARD_INT(s->ticks);
    out->done   = s->ticks >= 3;
    return OE_OK;
}

static const oe_env TICKS = {
    .name        = "TickEnvironment",
    .description = "TickEnvironment environment",

    .action_fields      = TICK_ACTION,
    .observation_fields = TICK_OBS,

    .state_size = sizeof(tick_state),
    .reset      = tick_reset,
    .step       = tick_step
};

/* The whole of the host loop: hand it a frame, print what came back. A real
 * embedder's version of this function is where their transport goes — a pipe,
 * a ring buffer, a message bus, a test fixture. */
static int drive(oe_session *s, oe_arena *msg, const char *in, const char *want)
{
    oe_buf     *out  = oe_buf_new(msg);
    bool        stop = false;
    const char *p    = NULL;
    size_t      n    = 0;

    if (oe_session_frame(s, in, strlen(in), out, &stop) != OE_OK
        || !oe_buf_ok(out)) {
        printf("  FAIL  %s -> no frame\n", in);
        return 1;
    }
    oe_buf_bytes(out, &p, &n);
    if (n != strlen(want) || memcmp(p, want, n) != 0) {
        printf("  FAIL  %s\n        want: %s\n        got : %.*s\n", in, want,
               (int) n, p);
        return 1;
    }
    printf("  ok    %s\n        -> %.*s\n", in, (int) n, p);
    return 0;
}

int main(void)
{
    oe_arena   *msg  = oe_arena_new(16 * 1024, 256 * 1024);
    oe_arena   *sess = oe_arena_new(4 * 1024, 64 * 1024);
    oe_session *s    = NULL;
    bool        stop = false;
    int         bad  = 0;

    if (msg == NULL || sess == NULL) {
        printf("pure: out of memory before we started\n");
        return 1;
    }
    if (oe_session_open(&TICKS, 0, 4, sess, &s, oe_buf_new(msg), &stop) != OE_OK
        || s == NULL) {
        printf("pure: oe_session_open refused\n");
        return 1;
    }
    oe_arena_reset(msg);

    printf("pure: no socket, no clock, no server — just frames\n");

    bad += drive(s, msg, "{\"type\":\"reset\",\"data\":{}}",
                 "{\"type\":\"observation\",\"data\":{\"observation\":"
                 "{\"metadata\":{},\"ticks\":0},\"reward\":null,"
                 "\"done\":false}}");
    oe_arena_reset(msg);

    bad += drive(s, msg, "{\"type\":\"step\",\"data\":{\"n\":7}}",
                 "{\"type\":\"observation\",\"data\":{\"observation\":"
                 "{\"metadata\":{},\"ticks\":7},\"reward\":7,"
                 "\"done\":true}}");
    oe_arena_reset(msg);

    /* A frame the protocol has a word for, so that this program exercises the
     * error path too and not only the happy one. UNKNOWN_TYPE is recoverable:
     * the socket a real host would be holding stays open. */
    bad += drive(s, msg, "{\"type\":\"teleport\"}",
                 "{\"type\":\"error\",\"data\":{\"message\":\"Unknown message "
                 "type: teleport\",\"code\":\"UNKNOWN_TYPE\"}}");
    oe_arena_reset(msg);

    oe_session_free(s);
    oe_arena_free(msg);
    oe_arena_free(sess);

    if (bad != 0) {
        printf("pure: %d FAILED\n", bad);
        return 1;
    }
    printf("pure: OK\n");
    return 0;
}
