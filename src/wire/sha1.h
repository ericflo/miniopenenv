/* sha1.h — RFC 3174, and the single reason this program contains a hash
 * function at all. Not protocol; see docs/TOUR.md.
 *
 * WHY IT IS HERE. The RFC 6455 opening handshake obliges a server to answer the
 * client's `Sec-WebSocket-Key` header with
 *
 *     Sec-WebSocket-Accept: base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
 *
 * and a client to check that the answer it gets back is that value. Twenty
 * bytes, once per connection, computed in wire/ws.c. That is the whole demand,
 * and it is why nothing in this file is optimised, unrolled or clever.
 *
 * WHAT IT IS NOT: a security primitive. SHA-1's collision resistance has been
 * dead since 2017 and none of that touches this use, because the handshake is
 * not authenticating anybody. The magic string is a public constant printed in
 * the RFC; per RFC 6455 §1.3 it is merely "unlikely to be used by network
 * endpoints that do not understand the WebSocket Protocol", so the digest is a
 * checksum with a fixed key whose job is to stop a cache, a proxy or a plain
 * HTTP server from accidentally looking like it completed a handshake. Nothing
 * here is constant-time, and nothing here should ever be reached for to protect
 * a secret. If you need that, you need a library this project does not have.
 *
 * The streaming form (init/update/final) is not decoration: it is what lets the
 * caller hash a header value and a string constant that are not adjacent in
 * memory without first copying them into one buffer. */
#ifndef OE_WIRE_SHA1_H
#define OE_WIRE_SHA1_H

#include <stddef.h>
#include <stdint.h>

/* A SHA-1 digest is always exactly this many bytes. */
#define OE_SHA1_DIGEST_LEN ((size_t) 20)

/* The state is a plain struct so a caller can put one on the stack; nothing in
 * this file allocates. The fields are the three quantities RFC 3174 §6.1 names:
 * the five-word chaining value, the count of bytes seen so far, and the partial
 * block still waiting for the 64 bytes that will complete it. */
typedef struct {
    uint32_t      h[5];      /* H0..H4                                        */
    uint64_t      nbytes;    /* total fed in, for the length field at the end */
    unsigned char block[64]; /* the partial block                             */
    size_t        used;      /* bytes valid in `block`, always < 64           */
} oe_sha1_ctx;

/* Begin a digest. A context is reusable: call this again and the previous
 * digest is gone. */
void oe_sha1_init(oe_sha1_ctx *c);

/* Feed `n` bytes. Splitting one message across any number of calls, at any
 * boundaries, gives the same digest as feeding it in one — t_hash.c asserts
 * exactly that, one byte at a time, because a hash whose result depends on how
 * the caller chunked it is the classic way this code goes wrong.
 *
 * RFC 3174 defines SHA-1 for messages shorter than 2^64 bits. Longer than that
 * is outside the function's domain, not a case to handle: the largest thing
 * this program will ever hash a length from is OE_HTTP_MAX_BODY, one
 * megabyte. */
void oe_sha1_update(oe_sha1_ctx *c, const void *data, size_t n);

/* Finish, writing OE_SHA1_DIGEST_LEN bytes to `out` most significant byte
 * first — the order the digest is always written and transmitted in. The
 * context is left finished; feeding it more bytes without a fresh init produces
 * a value that means nothing. */
void oe_sha1_final(oe_sha1_ctx *c, unsigned char *out);

/* One buffer, one digest, no context to declare. The three calls above, in
 * order. */
void oe_sha1(const void *data, size_t n, unsigned char *out);

#endif /* OE_WIRE_SHA1_H */
