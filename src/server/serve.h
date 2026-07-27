/* serve.h — the two pieces of the serving layer that the entry point needs and
 * should not own. Not the protocol; see src/server/README.md.
 *
 * WHAT THIS IS NOT. The server's interface. `oe_serve`, `oe_server_new` and
 * their four companions are declared in <openenv/openenv.h> and are public,
 * because a poll loop with nothing hidden in it is the point of this design;
 * there is no private server API and this header does not invent one.
 *
 * WHAT IT IS. Two functions that make system calls and are therefore not
 * `main`'s to write. `oe_main` in main.c is argument parsing and one call —
 * the moment it grows a socket of its own, the claim that everything touching
 * a descriptor in this program lives in three files stops being true.
 */
#ifndef OE_SERVER_SERVE_H
#define OE_SERVER_SERVE_H

#include "wire/err.h"

#include <stdint.h>

/* [POLICY] The log sink the shipped binaries install: one line per record on
 * stderr, prefixed with its level, and nothing at all when tracing is off.
 * `ctx` is ignored. It is a default and not a policy: an embedder passes their
 * own `log` in oe_serve_opts and never sees this. */
void oe__serve_log_stderr(void *ctx, int level, const char *msg);

/* [POLICY] One HTTP request against a running server, for the `healthcheck`
 * subcommand: connect, GET /health, read the status line, hang up.
 *
 * It exists because a container built FROM scratch has no shell and no curl,
 * so the only program available to a HEALTHCHECK is the server's own binary
 * (PROTOCOL.md 5.1 records the reference image's `curl -f .../health`, which is
 * exactly what a scratch image cannot run). The BODY is not inspected — the
 * readiness contract every provider implements is `status_code == 200` and
 * nothing more (MUST 8.B.2), and one dependency-free server in the reference
 * tree answers a different body while real clients still drive it.
 *
 * *out_status is the status code, or 0 when nothing that parses as a status
 * line came back. The return value is OE_OK only for 200. */
oe_err oe__serve_probe_health(const char *host, uint16_t port, int timeout_ms,
                              int *out_status);

#endif /* OE_SERVER_SERVE_H */
