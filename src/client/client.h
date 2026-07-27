/* client.h — where a derived WebSocket URL says to dial. Not the protocol; see
 * src/client/README.md.
 *
 * WHAT THIS IS. One struct and one function, split out of client.c for the
 * same reason src/server/conn.h is split out of the poll loop: the part that
 * DECIDES is a pure function of a string and can be tested exhaustively, while
 * the part that CONNECTS cannot be tested without a network. tests/t_client.c
 * drives the table below and never opens a socket.
 *
 * WHAT THIS IS NOT. Protocol. The protocol step — base URL to WebSocket URL,
 * MUST 8.B.1 — happens one layer down in src/proto/client_codec.c, where it is
 * pure and where the whole client codec lives. What is left here is the part
 * that is nobody's protocol: which host the resolver is asked about, which TCP
 * port, and which bytes go in the request line and the Host header.
 *
 * THE ONE RULE THIS FILE KEEPS. Every byte that reaches the request line or a
 * header value is checked here, at the parse, against a printable-ASCII
 * alphabet — because src/wire/ws.c writes the upgrade request without looking
 * at what it was given, and a base URL containing a CR would otherwise write a
 * header of the caller's choosing into our request.
 */
#ifndef OE_CLIENT_CLIENT_H
#define OE_CLIENT_CLIENT_H

#include "wire/arena.h"
#include "wire/err.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stdint.h>

/* Every member points into the URL that was parsed or into the arena it was
 * parsed with, so all of it dies when that arena is reset. Nothing is owned. */
typedef struct {
    /* [SDK] The name or numeric address to resolve: no brackets, no port, and
     * NUL-terminated because the resolver is a C library function and takes a C
     * string. It is the one member that is a copy rather than a slice, and that
     * is why the parser needs an arena. */
    const char *host;

    /* [WIRE] The authority exactly as it was written, brackets and port
     * included, which is the Host header's value. It is not composed from
     * `host` and `port` because a peer that wrote `[::1]:8000` must see
     * `[::1]:8000` back, and because a URL that named no port must not gain
     * one: `Host: h` and `Host: h:80` are different bytes and the second is
     * what a proxy will route on. */
    oe_str authority;

    /* [WIRE] The request target for the upgrade — always ending in the literal
     * `/ws`, because oe__client_ws_url appended it. */
    oe_str path;

    /* [WIRE] The same path without that trailing `/ws`: the prefix every HTTP
     * route hangs off, so that a server behind a path-prefixing proxy is
     * reachable at `{base}/health` as well as at `{base}/ws`. Empty for the
     * ordinary case of a server at the root of its host. */
    oe_str base;

    /* [SDK] The TCP port: the one in the URL, or the scheme's default (80 for
     * ws, 443 for wss). */
    uint16_t port;

    /* [SDK] The URL said `wss://`. This client speaks no TLS, so this is a
     * refusal with an explanation rather than a capability — see the limits
     * section of README.md and PROTOCOL.md 9.1, which records that the
     * reference's own HF provider answers the same problem by running a local
     * plaintext proxy. */
    bool tls;
} oe_dial;

/* [SDK] A `ws://` or `wss://` URL — the output of oe__client_ws_url — into the
 * four things a socket needs.
 *
 *   OE_OK      *out is filled in
 *   OE_EUSAGE  not a WebSocket URL, no host, a port that is not 1..65535,
 *              credentials in the authority (this protocol has no
 *              authentication and a client that sent some would be inventing
 *              one), a query or a fragment, or a byte outside printable ASCII
 *   OE_ENOMEM  the arena would not hold the terminated host
 *
 * A query string is refused rather than forwarded, and that is a deliberate
 * divergence: the reference appends `/ws` to whatever it was given, so a base
 * URL of `http://h/x?a=1` becomes the target `/x?a=1/ws`, which no router
 * matches and which fails as a 404 three steps later. The refusal names the
 * problem at the call that caused it. */
oe_err oe__client_dial_parse(oe_arena *a, oe_str url, oe_dial *out);

#endif /* OE_CLIENT_CLIENT_H */
