/* t_hash.c — SHA-1 and base64, tested together because they exist together.
 *
 * Neither file has any reason to be in this program except the last case in
 * this file: the RFC 6455 handshake, whose published example key and answer
 * pin both primitives at once with bytes anybody can look up. The RFC 3174 and
 * RFC 4648 vectors above it are what makes a failure of that case diagnosable
 * — without them, one wrong constant in the round function and one wrong
 * character in the alphabet look identical from the accept value. */

#include "t.h"
#include "wire/base64.h"
#include "wire/sha1.h"

#include <string.h>

/* Digests are compared as lowercase hex so a failure prints the value you can
 * paste into the RFC's own text, rather than forty escaped bytes. */
static const char *hex20(const unsigned char *d)
{
    static const char digits[] = "0123456789abcdef";
    static char out[2 * 20 + 1];
    size_t i;

    for (i = 0; i < 20; i++) {
        out[2 * i] = digits[(d[i] >> 4) & 0x0fu];
        out[2 * i + 1] = digits[d[i] & 0x0fu];
    }
    out[40] = '\0';
    return out;
}

static const char *sha1_hex(const char *s, size_t n)
{
    unsigned char d[OE_SHA1_DIGEST_LEN];

    oe_sha1(s, n, d);
    return hex20(d);
}

/* --- SHA-1 ----------------------------------------------------------------- */

static void sha1_rfc3174_vectors(void)
{
    /* The four test cases printed in RFC 3174 §7.3, plus the empty message,
     * which the RFC omits and every implementation gets wrong at least once
     * (an empty input still produces one padded block). */
    T_EQ_STR(sha1_hex("", 0), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    T_EQ_STR(sha1_hex("abc", 3), "a9993e364706816aba3e25717850c26c9cd0d89d");

    /* 56 bytes: the padding boundary. One byte of 0x80 leaves no room for the
     * eight-byte length, so this message pads out to TWO extra blocks. */
    T_EQ_STR(sha1_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56),
             "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    /* 320 bytes: "0123456701234567..." — an exact multiple of the block size,
     * so the padding is a whole block of its own. */
    {
        oe_sha1_ctx c;
        unsigned char d[OE_SHA1_DIGEST_LEN];
        int i;

        oe_sha1_init(&c);
        for (i = 0; i < 10; i++) {
            oe_sha1_update(&c, "01234567012345670123456701234567"
                               "01234567012345670123456701234567", 64);
        }
        oe_sha1_final(&c, d);
        T_EQ_STR(hex20(d), "dea356a2cddd90c7a7ecedc5ebb563934f460452");
    }

    /* One million 'a'. Fed a thousand bytes at a time, which is the point: the
     * streaming interface means a large message never needs a large buffer. */
    {
        oe_sha1_ctx c;
        unsigned char d[OE_SHA1_DIGEST_LEN];
        unsigned char chunk[1000];
        int i;

        memset(chunk, 'a', sizeof chunk);
        oe_sha1_init(&c);
        for (i = 0; i < 1000; i++) {
            oe_sha1_update(&c, chunk, sizeof chunk);
        }
        oe_sha1_final(&c, d);
        T_EQ_STR(hex20(d), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    }
}

static void sha1_ignores_how_you_chunk_it(void)
{
    /* 200 bytes, so the message spans three blocks and the split points below
     * land inside, on and after a block boundary. A digest that changes when
     * the caller changes its buffer size is the single most common defect in a
     * hand-written hash, and it survives every one-shot vector. */
    static const char msg[] =
        "The quick brown fox jumps over the lazy dog. Pack my box with five dozen "
        "liquor jugs. How vexingly quick daft zebras jump! Sphinx of black quartz, "
        "judge my vow. Jackdaws love my big sphinx of quartz!!";
    const size_t n = sizeof msg - 1;
    char want[41];
    size_t splits[6];
    size_t s;
    size_t i;

    T_EQ_INT(n, 200);
    /* hex20 hands back a static buffer, so the reference has to be COPIED —
     * comparing that buffer against itself is a test that cannot fail. */
    memcpy(want, sha1_hex(msg, n), sizeof want);
    T_EQ_STR(want, "1fb6c440d5bb9993fdb842feeff3ef6f9b56974b");

    splits[0] = 0;
    splits[1] = 1;
    splits[2] = 63;
    splits[3] = 64;
    splits[4] = 65;
    splits[5] = 199;
    for (s = 0; s < 6; s++) {
        oe_sha1_ctx c;
        unsigned char d[OE_SHA1_DIGEST_LEN];

        oe_sha1_init(&c);
        oe_sha1_update(&c, msg, splits[s]);
        oe_sha1_update(&c, msg + splits[s], n - splits[s]);
        oe_sha1_final(&c, d);
        T_EQ_STR(hex20(d), want);
    }

    /* And the extreme case: one byte per call, two hundred calls. */
    {
        oe_sha1_ctx c;
        unsigned char d[OE_SHA1_DIGEST_LEN];

        oe_sha1_init(&c);
        for (i = 0; i < n; i++) {
            oe_sha1_update(&c, msg + i, 1);
        }
        oe_sha1_final(&c, d);
        T_EQ_STR(hex20(d), want);
    }

    /* A zero-length update is a no-op, including with a null pointer: "hash
     * nothing" is an ordinary thing for a caller to ask. */
    {
        oe_sha1_ctx c;
        unsigned char d[OE_SHA1_DIGEST_LEN];

        oe_sha1_init(&c);
        oe_sha1_update(&c, NULL, 0);
        oe_sha1_update(&c, msg, n);
        oe_sha1_update(&c, msg, 0);
        oe_sha1_final(&c, d);
        T_EQ_STR(hex20(d), want);
    }
}

/* --- base64 ---------------------------------------------------------------- */

/* The seven vectors of RFC 4648 §10, which between them exercise all three
 * lengths modulo 3 twice over. */
static const struct {
    const char *raw;
    const char *enc;
} b64_vectors[] = {
    { "",       ""         },
    { "f",      "Zg=="     },
    { "fo",     "Zm8="     },
    { "foo",    "Zm9v"     },
    { "foob",   "Zm9vYg==" },
    { "fooba",  "Zm9vYmE=" },
    { "foobar", "Zm9vYmFy" }
};

static void base64_rfc4648_vectors(void)
{
    size_t v;

    for (v = 0; v < sizeof b64_vectors / sizeof b64_vectors[0]; v++) {
        const char *raw = b64_vectors[v].raw;
        const char *enc = b64_vectors[v].enc;
        size_t rawn = strlen(raw);
        size_t encn = strlen(enc);
        char text[16];
        unsigned char bytes[16];
        size_t n = 0;

        T_TRUE(oe_base64_encode(raw, rawn, text, sizeof text, &n));
        T_EQ_MEM(text, n, enc, encn);

        n = 0;
        T_TRUE(oe_base64_decode(enc, encn, bytes, sizeof bytes, &n));
        T_EQ_MEM((const char *) bytes, n, raw, rawn);
    }
}

static void base64_sizes_are_exact(void)
{
    /* The macros are how a caller declares a fixed buffer, so they are worth an
     * assertion of their own: 20 bytes is exactly 28 characters, which is the
     * length of the one header value this whole pair of files exists for. */
    T_EQ_INT(OE_BASE64_ENC_LEN(OE_SHA1_DIGEST_LEN), 28);
    T_EQ_INT(OE_BASE64_ENC_LEN(16), 24);
    T_EQ_INT(OE_BASE64_ENC_LEN(0), 0);
    T_EQ_INT(OE_BASE64_DEC_MAX(24), 18);
}

static void base64_refuses_a_short_buffer(void)
{
    char text[8];
    unsigned char bytes[8];
    size_t n = 12345;

    memset(text, '#', sizeof text);
    memset(bytes, '#', sizeof bytes);

    /* "foobar" needs 8 characters. Seven is not enough, and a codec that
     * answered with seven of them would be handing the caller a truncated
     * header value it had no way to notice. */
    T_TRUE(!oe_base64_encode("foobar", 6, text, 7, &n));
    T_EQ_INT(n, 12345);  /* the count is untouched */
    T_EQ_INT(text[0], '#'); /* and so is the buffer */
    T_TRUE(oe_base64_encode("foobar", 6, text, 8, &n));
    T_EQ_INT(n, 8);

    /* Same on the way back: "Zm9vYmFy" is 6 bytes and 5 is not enough. */
    n = 12345;
    T_TRUE(!oe_base64_decode("Zm9vYmFy", 8, bytes, 5, &n));
    T_EQ_INT(n, 12345);
    T_EQ_INT(bytes[0], '#');
    T_TRUE(oe_base64_decode("Zm9vYmFy", 8, bytes, 6, &n));
    T_EQ_INT(n, 6);

    /* A zero-length decode into a zero-capacity buffer is legal and produces
     * nothing. The null destination is deliberate: the loop must not run. */
    n = 12345;
    T_TRUE(oe_base64_decode("", 0, NULL, 0, &n));
    T_EQ_INT(n, 0);
}

static void base64_rejects_malformed_input(void)
{
    /* Everything a peer can put in a header that is not a base64 string. Each
     * of these came off a socket in the shape of a `Sec-WebSocket-Key`, so each
     * is a real input this decoder will be handed. */
    static const char *bad[] = {
        "Zg=",       /* length is not a multiple of four                     */
        "Zg",        /* the padding is not optional in this dialect          */
        "Zm9vYmFy=", /* nine characters                                      */
        "Zg$=",      /* '$' is not in the alphabet                           */
        "Zg =",      /* nor is a space; whitespace is not skipped            */
        "Zg-=",      /* '-' and '_' are the URL-safe alphabet, a different   */
        "Zg_=",      /* encoding that this program never speaks              */
        "Z===",      /* three '=' cannot end a group                         */
        "====",      /* four of them cannot either                           */
        "=Zm9",      /* padding is not a prefix                              */
        "Zm=9",      /* nor an interior character                            */
        "Zg==Zg==",  /* nor a separator between two groups                   */
        "Zh==",      /* canonical: 'h' leaves four bits set that padding     */
        "Zm9=",      /* removed — likewise '9' and its low two bits          */
        "\x80\x80\x80\x80" /* a high byte is not a character                 */
    };
    unsigned char bytes[16];
    size_t i;

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t n = 12345;
        bool got = oe_base64_decode(bad[i], strlen(bad[i]), bytes, sizeof bytes, &n);

        if (got) {
            /* The name of the case is the whole diagnosis, and T_TRUE below
             * can only print the loop condition. */
            printf("      accepted malformed input: \"%s\"\n", bad[i]);
        }
        T_TRUE(!got);
        T_EQ_INT(n, 12345);
    }

    /* The canonical rule is a rule about the discarded bits and nothing else:
     * the neighbours of the two rejects above are accepted. */
    {
        size_t n = 0;
        T_TRUE(oe_base64_decode("Zg==", 4, bytes, sizeof bytes, &n));
        T_EQ_INT(n, 1);
        T_TRUE(oe_base64_decode("Zm8=", 4, bytes, sizeof bytes, &n));
        T_EQ_INT(n, 2);
    }
}

/* --- the reason both files exist ------------------------------------------- */

static void rfc6455_handshake_example(void)
{
    /* RFC 6455 §1.3 prints this exchange in full: the client offers this key,
     * and the server must answer with this accept value. The GUID belongs to
     * wire/ws.c, which owns the handshake; it appears here so that the two
     * primitives are pinned by a third party's published bytes and not only by
     * each other.
     *
     * Note what is hashed: the key as TEXT, exactly as it arrived in the header,
     * concatenated with the GUID. The decoded nonce plays no part. */
    static const char key[] = "dGhlIHNhbXBsZSBub25jZQ==";
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char digest[OE_SHA1_DIGEST_LEN];
    char accept[OE_BASE64_ENC_LEN(OE_SHA1_DIGEST_LEN)];
    oe_sha1_ctx c;
    size_t n = 0;

    /* Two updates and no concatenation buffer: that is what the streaming
     * interface is for. */
    oe_sha1_init(&c);
    oe_sha1_update(&c, key, sizeof key - 1);
    oe_sha1_update(&c, guid, sizeof guid - 1);
    oe_sha1_final(&c, digest);

    T_EQ_STR(hex20(digest), "b37a4f2cc0624f1690f64606cf385945b2bec4ea");
    T_TRUE(oe_base64_encode(digest, sizeof digest, accept, sizeof accept, &n));
    T_EQ_MEM(accept, n, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", 28);

    /* The server also checks the key is what RFC 6455 §4.1 says it is: sixteen
     * bytes, base64-encoded. This one decodes to sixteen bytes of ASCII, which
     * is the joke in the RFC's example and a useful demonstration that a nonce
     * is only bytes. */
    {
        unsigned char nonce[16];
        size_t nn = 0;

        T_TRUE(oe_base64_decode(key, sizeof key - 1, nonce, sizeof nonce, &nn));
        T_EQ_INT(nn, 16);
        T_EQ_MEM((const char *) nonce, nn, "the sample nonce", 16);
    }
}

int main(void)
{
    T_RUN(sha1_rfc3174_vectors);
    T_RUN(sha1_ignores_how_you_chunk_it);
    T_RUN(base64_rfc4648_vectors);
    T_RUN(base64_sizes_are_exact);
    T_RUN(base64_refuses_a_short_buffer);
    T_RUN(base64_rejects_malformed_input);
    T_RUN(rfc6455_handshake_example);
    return T_SUMMARY("t_hash");
}
