/* consumer.c — a third-party project that has never read our Makefile.
 *
 * This is the subject of tests/embed/ cases (a) and (b). ONE file, compiled
 * TWICE, by two routes that share nothing:
 *
 *   (a)  cc $(pkg-config --cflags openenv) consumer.c $(pkg-config --libs openenv)
 *        against a real `make install` into a temporary DESTDIR.
 *   (b)  a Makefile of its own that includes ../../openenv.mk and compiles our
 *        sources from source with a flag set chosen to be hostile to us.
 *
 * It includes <openenv/openenv.h> and <openenv/embed.h> by ANGLE BRACKETS and
 * names no path into this repository, because that is the difference between a
 * consumer and a subdirectory.
 *
 * WHAT IT ASSERTS, AND WHY EACH ONE IS HERE.
 *   1. Five symbols that a real project already has — sha1_update,
 *      base64_encode, json_parse, http_parse, buf_new — are DEFINED HERE, at
 *      file scope, and the library still links. That is what tools/check.sh
 *      rule 8 ("nm -g shows only oe_") buys, stated as a program instead of as
 *      a grep.
 *   2. The exact bytes of GET /health and of two WebSocket frames. A link test
 *      that does not run the code proves that the archive has symbols in it,
 *      not that a consumer gets the protocol.
 *   3. oe_serve and oe_client_open have their addresses taken. Neither is
 *      called — a test that opens a socket is a test that fails on somebody
 *      else's network — but taking the address forces the socket half of the
 *      archive to link, so case (a) and case (b) cover the WHOLE library and
 *      case (c) can then prove the opposite about itself.
 *
 * See tests/embed/README.md and docs/PACKAGING.md. */

#include <openenv/embed.h>
#include <openenv/openenv.h>

#include <stdio.h>
#include <string.h>

/* --- 1. The collision proof --------------------------------------------------
 * Five names any C project of a certain age already owns. If one byte of this
 * library exported an unprefixed symbol, this file would not link — which is
 * the point, and it is why the namespace rule is worth a build failure. */
void   sha1_update(void);
size_t base64_encode(void);
int    json_parse(void);
int    http_parse(void);
void  *buf_new(void);

void   sha1_update(void) { }
size_t base64_encode(void) { return 0; }
int    json_parse(void) { return 0; }
int    http_parse(void) { return 0; }
void  *buf_new(void) { return NULL; }

/* --- 2. The environment ------------------------------------------------------
 * The smallest thing that still produces a reward and a `done`, so that the
 * frame assertions below have something in them to be wrong about. */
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

/* --- 3. Assertions -----------------------------------------------------------
 * No assert(): -DNDEBUG is in the hostile flag set of case (b), and a check
 * that a consumer's flags can delete is not a check. */
static int failures = 0;

static void expect(const char *what, const char *got, size_t got_len,
                   const char *want)
{
    size_t want_len = strlen(want);

    if (got_len == want_len && memcmp(got, want, want_len) == 0) {
        printf("  ok    %s\n", what);
        return;
    }
    printf("  FAIL  %s\n", what);
    printf("        want: %s\n", want);
    printf("        got : %.*s\n", (int) got_len, got);
    failures++;
}

static void expect_buf(const char *what, const oe_buf *b, const char *want)
{
    const char *p = NULL;
    size_t      n = 0;

    if (!oe_buf_ok(b)) {
        printf("  FAIL  %s (the arena refused; nothing was written)\n", what);
        failures++;
        return;
    }
    oe_buf_bytes(b, &p, &n);
    expect(what, p, n, want);
}

int main(int argc, char **argv)
{
    const char *label = (argc > 1) ? argv[1] : "consumer";
    oe_arena   *msg;
    oe_arena   *sess;
    oe_session *s    = NULL;
    bool        stop = false;
    oe_buf     *out;

    /* Two arenas, two lifetimes, exactly as <openenv/embed.h> describes them.
     * The consumer chooses both budgets; the library never allocates outside
     * them and there is nothing else in this program to free. */
    msg  = oe_arena_new(16 * 1024, 256 * 1024);
    sess = oe_arena_new(4 * 1024, 64 * 1024);
    if (msg == NULL || sess == NULL) {
        printf("consumer: out of memory before we started\n");
        return 1;
    }

    printf("consumer[%s]: openenv %s\n", label, oe_version());

    /* (i) HTTP, with no server: one complete request in, one complete
     * response out. `date` and `server` are the two headers this layer cannot
     * produce — it has no clock, and `server: uvicorn` would be false. */
    {
        static const char REQ[] = "GET /health HTTP/1.1\r\n"
                                  "Host: consumer\r\n"
                                  "\r\n";
        out = oe_buf_new(msg);
        if (oe_http_handle(&TICKS, REQ, sizeof REQ - 1, false, msg, out)
            != OE_OK) {
            printf("  FAIL  GET /health returned non-OK\n");
            failures++;
        } else {
            expect_buf("GET /health",
                       out,
                       "HTTP/1.1 200 OK\r\n"
                       "content-length: 20\r\n"
                       "content-type: application/json\r\n"
                       "connection: close\r\n"
                       "\r\n"
                       "{\"status\":\"healthy\"}");
        }
        oe_arena_reset(msg);
    }

    /* (ii) The WebSocket half: a session in the session arena, frames in the
     * message arena, and not a socket anywhere. */
    {
        oe_buf *greeting = oe_buf_new(msg);

        if (oe_session_open(&TICKS, 0, 4, sess, &s, greeting, &stop) != OE_OK
            || s == NULL) {
            printf("  FAIL  oe_session_open refused\n");
            oe_arena_free(msg);
            oe_arena_free(sess);
            return 1;
        }
        oe_arena_reset(msg);
    }
    {
        static const char RESET[] = "{\"type\":\"reset\",\"data\":{}}";
        out = oe_buf_new(msg);
        if (oe_session_frame(s, RESET, sizeof RESET - 1, out, &stop) != OE_OK) {
            printf("  FAIL  reset returned non-OK\n");
            failures++;
        } else {
            expect_buf("WS reset",
                       out,
                       "{\"type\":\"observation\",\"data\":{\"observation\":"
                       "{\"metadata\":{},\"ticks\":0},"
                       "\"reward\":null,\"done\":false}}");
        }
        oe_arena_reset(msg);
    }
    {
        static const char STEP[] = "{\"type\":\"step\",\"data\":{\"n\":7}}";
        out = oe_buf_new(msg);
        if (oe_session_frame(s, STEP, sizeof STEP - 1, out, &stop) != OE_OK) {
            printf("  FAIL  step returned non-OK\n");
            failures++;
        } else {
            expect_buf("WS step {\"n\":7}",
                       out,
                       "{\"type\":\"observation\",\"data\":{\"observation\":"
                       "{\"metadata\":{},\"ticks\":7},"
                       "\"reward\":7,\"done\":true}}");
        }
        oe_arena_reset(msg);
    }
    oe_session_free(s);

    /* (iii) The socket half of the archive links too. Addresses only: this
     * program must not need a port to be a valid consumer test.
     *
     * Held in variables rather than compared in place, because `&f == NULL` is
     * a constant the compiler is entitled to fold and to warn about, and a
     * check the optimiser deletes is not a check. Held as their real types
     * rather than as void*, because converting a function pointer to void* is
     * not something C99 defines and this file is compiled with
     * -pedantic-errors by `make check-portability`. */
    {
        oe_err (*const serve)(const oe_env *, const oe_serve_opts *) = oe_serve;
        oe_err (*const open)(const char *, const oe_client_opts *, oe_client **)
            = oe_client_open;

        if (serve == NULL || open == NULL) {
            printf("  FAIL  the serving API did not link\n");
            failures++;
        } else {
            printf("  ok    oe_serve and oe_client_open link\n");
        }
    }

    oe_arena_free(msg);
    oe_arena_free(sess);

    if (failures != 0) {
        printf("consumer[%s]: %d FAILED\n", label, failures);
        return 1;
    }
    printf("consumer[%s]: OK\n", label);
    return 0;
}
