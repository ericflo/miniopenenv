/* base64.h — RFC 4648 §4, the standard alphabet, with padding. Not protocol;
 * see docs/TOUR.md.
 *
 * WHY IT IS HERE, same answer as wire/sha1.h. The RFC 6455 opening handshake
 * needs
 *
 *     Sec-WebSocket-Accept: base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
 *
 * so this file encodes a twenty-byte digest into twenty-eight characters, and
 * decodes the client's `Sec-WebSocket-Key` back into the sixteen bytes RFC 6455
 * §4.1 says it must be. Those two calls, in wire/ws.c, are every use base64 has
 * in this program. Nothing here is a general-purpose codec for large data and
 * nothing here needs to be fast: it runs twice per connection, on inputs of
 * twenty and twenty-four bytes.
 *
 * NOT AN ENCRYPTION, NOT A CHECKSUM, NOT A SECURITY BOUNDARY. Base64 is a way
 * to spell arbitrary bytes using characters an HTTP header can carry. It is
 * reversible by anyone.
 *
 * BOTH FUNCTIONS REFUSE RATHER THAN TRUNCATE. Each is told the capacity of the
 * destination and returns false, having written nothing at all, if the result
 * would not fit — a partial answer in a buffer the caller believes is complete
 * is how a length bug becomes a wire bug. They return bool rather than oe_err
 * because base64 does not know what its bytes mean: whether a malformed header
 * value is a framing violation or a validation failure is the caller's
 * judgement to make, one layer up, where the vocabulary for it exists. */
#ifndef OE_WIRE_BASE64_H
#define OE_WIRE_BASE64_H

#include <stdbool.h>
#include <stddef.h>

/* Sizes, for declaring a fixed buffer:
 *
 *     char accept[OE_BASE64_ENC_LEN(OE_SHA1_DIGEST_LEN)];   // 28
 *
 * Every three input bytes become four characters and a short final group is
 * padded out to four with '=', so the encoded length is exact. The decoded
 * length is an upper bound, since one or two '=' at the end drop a byte each.
 *
 * Use these with COMPILE-TIME CONSTANTS only. Applied to a runtime length they
 * are an unchecked multiplication by four; the encoder does that arithmetic
 * internally, overflow-checked, and refuses instead of wrapping. */
#define OE_BASE64_ENC_LEN(n) (4 * (((n) + 2) / 3))
#define OE_BASE64_DEC_MAX(n) (3 * ((n) / 4))

/* Encode `n` bytes into at most `cap` characters, writing the count to *out_n.
 * The output is NOT terminated: strings in this program travel as a pointer and
 * a length (wire/str.h), and a codec that appends a NUL has to be told about a
 * capacity that includes it. */
bool oe_base64_encode(const void *src, size_t n, char *out, size_t cap, size_t *out_n);

/* Decode `n` characters into at most `cap` bytes, writing the count to *out_n.
 *
 * Strict, and deliberately so — every byte reaching this function came off a
 * socket. The length must be a multiple of four; every character must be in the
 * standard alphabet; '=' is accepted only as the last one or two characters;
 * and the bits a padded group discards must be zero, which is the difference
 * between "the encoding of some bytes" and "a string that resembles one".
 *
 * What that last rule buys is that the mapping stays one-to-one: with it,
 * exactly one text decodes to a given byte string, and `encode(decode(s)) == s`
 * for every `s` this function accepts. Without it, sixteen different spellings
 * of a nonce that ends in "==" decode to the same sixteen bytes. */
bool oe_base64_decode(const char *src, size_t n, unsigned char *out, size_t cap,
                      size_t *out_n);

/* The same decoder with the canonical-trailing-bits rule switched off: alphabet,
 * length and padding position are still enforced, but the bits a padded group
 * discards may be anything.
 *
 * IT EXISTS BECAUSE THE STRICTNESS WAS MEASURED TO COST INTEROPERABILITY, which
 * the paragraph above used to claim it could not. Python's
 * `base64.b64decode(validate=True)` — which is what the reference stack's
 * WebSocket layer uses — validates the alphabet and not the padding bits, and
 * the live reference server completes a handshake for
 * `Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZh==` (the corpus nonce with its last
 * character changed) with a valid Sec-WebSocket-Accept. We would answer 400.
 *
 * So the strict decoder stays the default and keeps its round-trip property,
 * and this one is used at exactly one call site: proving that an upgrade's
 * nonce is twenty-four characters of base64 and therefore sixteen bytes of
 * something. Nothing about that proof needs the tail bits to be canonical. */
bool oe_base64_decode_lax(const char *src, size_t n, unsigned char *out, size_t cap,
                          size_t *out_n);

#endif /* OE_WIRE_BASE64_H */
