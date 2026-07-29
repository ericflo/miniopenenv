/* main.c — oe_main(): the `main` every environment binary ends with, and the
 * `healthcheck` subcommand a container needs. Not the protocol; see
 * src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. There is none, and that is the point: an
 * environment author writes a table, two callbacks and
 * `int main(int argc, char **argv) { return oe_main(argc, argv, &MY_ENV); }`,
 * and everything a program needs to be a program — flags, defaults, a log sink,
 * an exit code — happens here rather than in the environment. Read envs/echo.c
 * and then this file, and the whole of "what must an author write" is answered.
 *
 * THE ONE SUBCOMMAND, AND WHY IT EXISTS. `healthcheck` probes GET /health and
 * exits 0 only for 200. The reference's container image declares
 * `HEALTHCHECK ... curl -f http://localhost:8000/health`, and a container built
 * FROM scratch — which is what this program ships as, at about two megabytes —
 * has no curl and no shell to run one in. The only executable in the image is
 * the server, so the server probes itself.
 */

#include "openenv/openenv.h"
#include "server/serve.h"
#include "wire/err.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdio.h>
#include <string.h>

/* The three exit codes, named once. `2` for a usage error is the convention
 * every shell and every build script already knows. */
#define OE_EXIT_OK    0
#define OE_EXIT_FAIL  1
#define OE_EXIT_USAGE 2

static void usage(FILE *out, const char *prog, const oe_env *env)
{
    fprintf(out, "%s — an OpenEnv environment server.\n\n", env->name);
    fprintf(out, "usage: %s [--host H] [--port N] [--max-sessions N]\n", prog);
    fprintf(out, "       %s healthcheck [--host H] [--port N]\n\n", prog);
    fprintf(out,
            "  --host H           address to bind. Default 0.0.0.0, because a\n"
            "                     container that binds the loopback answers\n"
            "                     nothing from outside itself.\n"
            "  --port N           TCP port. Default 8000: every runtime provider\n"
            "                     maps the container side to 8000 and several\n"
            "                     refuse any other value.\n"
            "  --max-sessions N   concurrent WebSocket sessions. Default %d. This\n"
            "                     number is on the wire — a refused client reads\n"
            "                     it out of the CAPACITY_REACHED frame.\n"
            "  --production       serve production mode: /reset, /step and /state\n"
            "                     answer 404 (never 405) and /openapi.json omits\n"
            "                     them. WS /ws is unchanged. Default is simulation.\n"
            "  --help             this text.\n\n",
            OE_MAX_SESSIONS);
    fprintf(out,
            "  healthcheck        probe GET /health and exit 0 only for 200.\n"
            "                     For a container HEALTHCHECK: a FROM-scratch\n"
            "                     image has no shell and no curl, so the binary\n"
            "                     probes itself.\n\n");
    fprintf(out,
            "routes: GET /health /metadata /schema /openapi.json /state\n"
            "        POST /reset /step /mcp, the six Task API rows,\n"
            "        WS /ws (the episode transport) and WS /mcp.\n"
            "An episode can only exist on WS /ws: the three HTTP verbs above\n"
            "build an environment, run one call and destroy it.\n");
}

/* One flag's argument. Returns NULL when the flag was given with nothing after
 * it, which is a usage error and not a default. */
static const char *value_of(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        return NULL;
    }
    *i += 1;
    return argv[*i];
}

/* Both numeric flags are small non-negative counts, so they share one parse and
 * one bound. `oe_parse_u64` and not `atoi`: atoi cannot tell 0 from a parse
 * failure and reports no overflow, which is why it is banned outright. */
static bool parse_small_number(const char *text, uint16_t *out)
{
    uint64_t v = 0;

    if (text == NULL || !oe_parse_u64(oe_str_cstr(text), &v) || v > 65535) {
        return false;
    }
    *out = (uint16_t) v;
    return true;
}

int oe_main(int argc, char **argv, const oe_env *env)
{
    oe_serve_opts opts;
    const char   *prog  = (argc > 0 && argv[0] != NULL) ? argv[0] : "openenv";
    const char   *host  = NULL;
    uint16_t      port  = 0;
    bool          probe = false;
    int           status;
    int           i     = 1;
    oe_err        e;

    if (env == NULL) {
        return OE_EXIT_USAGE;
    }
    memset(&opts, 0, sizeof opts);

    /* The subcommand is a position and not a flag, so it is read before the
     * loop and the loop stays a loop over flags. */
    if (argc > 1 && argv[1] != NULL
        && oe_str_eq(oe_str_cstr(argv[1]), OE_STR("healthcheck"))) {
        probe = true;
        i     = 2;
    }

    for (; i < argc; i++) {
        oe_str a = oe_str_cstr(argv[i]);

        if (oe_str_eq(a, OE_STR("--help"))) {
            usage(stdout, prog, env);
            return OE_EXIT_OK;
        }
        if (oe_str_eq(a, OE_STR("--host"))) {
            host = value_of(argc, argv, &i);
            if (host == NULL) {
                fprintf(stderr, "%s: --host needs an address\n", prog);
                return OE_EXIT_USAGE;
            }
            continue;
        }
        if (oe_str_eq(a, OE_STR("--port"))) {
            if (!parse_small_number(value_of(argc, argv, &i), &port)) {
                fprintf(stderr, "%s: --port needs a number from 0 to 65535\n",
                        prog);
                return OE_EXIT_USAGE;
            }
            continue;
        }
        if (oe_str_eq(a, OE_STR("--max-sessions"))) {
            uint16_t n = 0;

            if (!parse_small_number(value_of(argc, argv, &i), &n) || n == 0) {
                fprintf(stderr, "%s: --max-sessions needs a positive number\n",
                        prog);
                return OE_EXIT_USAGE;
            }
            opts.max_sessions = (int) n;
            continue;
        }
        if (oe_str_eq(a, OE_STR("--production"))) {
            /* A boolean flag: the mode is a parameter, not a field on the
             * environment, so it lives on the opts the server is built from and
             * nowhere the environment can see it. */
            opts.production = true;
            continue;
        }
        fprintf(stderr, "%s: unknown argument\n", prog);
        usage(stderr, prog, env);
        return OE_EXIT_USAGE;
    }

    if (probe) {
        /* A probe CONNECTS, and 0.0.0.0 is an address to bind rather than one
         * to dial — Linux treats it as "this host" and other systems do not, so
         * the default is spelled out instead of inherited. */
        const char *target = (host != NULL) ? host : "127.0.0.1";

        if (oe_str_eq(oe_str_cstr(target), OE_STR("0.0.0.0"))) {
            target = "127.0.0.1";
        }
        e = oe__serve_probe_health(target, (port != 0) ? port : 8000,
                                   OE_CLIENT_CONNECT_MS, &status);
        if (e == OE_OK) {
            return OE_EXIT_OK;
        }
        fprintf(stderr, "healthcheck: %s (status %d)\n", oe_err_name(e), status);
        return OE_EXIT_FAIL;
    }

    opts.host = host;
    opts.port = port;
    opts.log  = oe__serve_log_stderr;

    /* True for a shipped binary and false for a zeroed struct, which is the
     * right way round: a program is entitled to its own signal dispositions and
     * a library embedded in somebody else's program is not. Every disposition
     * is restored before oe_serve returns. */
    opts.install_signals = true;

    e = oe_serve(env, &opts);
    if (e != OE_OK) {
        fprintf(stderr, "%s: %s\n", prog, oe_err_name(e));
        return OE_EXIT_FAIL;
    }
    return OE_EXIT_OK;
}
