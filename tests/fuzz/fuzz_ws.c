/* fuzz_ws.c — RFC 6455 framing, and the property that no cut changes the answer.
 * Not protocol; see docs/FUZZING.md.
 *
 * THE INPUT IS A BYTE STREAM, NOT A FRAME. That distinction is the target. A
 * frame parser is easy to get right when it is handed exactly one frame; what
 * breaks is the reader that has to hold a two-byte header, then fourteen, then
 * a masked payload arriving four bytes at a time, with a Ping spliced into the
 * middle of a fragmented text message and half a UTF-8 character straddling the
 * boundary. So the first byte of the input picks the reader's ROLE and the rest
 * is the stream that reader is fed.
 *
 * THREE ORACLES.
 *
 *   1. NO CUT CHANGES THE ANSWER. The same bytes are read twice: once with the
 *      whole stream resident, once revealed one byte per call. The sequence of
 *      events, the reassembled payloads, the close code and the bytes written
 *      back to the peer must be IDENTICAL. This is the only oracle here that
 *      does not need a specification to state what the right answer is — it
 *      only needs the two answers to agree — and it is the one that finds
 *      buffer-boundary bugs, which is the entire bug class of a frame reader.
 *
 *      It runs for the SERVER role only, because a client's replies carry a
 *      fresh random mask per frame and two runs would differ by construction.
 *
 *   2. THE FRAME PARSER'S ARITHMETIC. On OE_OK the header and payload are both
 *      resident, so header_len + payload_len <= n, with the addition done in a
 *      form that cannot itself overflow.
 *
 *   3. THE REPLIES ARE FRAMES. Everything oe_ws_read writes back — a Pong, a
 *      Close echo, the Close carrying a failure — is parsed again as a frame,
 *      by us, in the peer's role. A reader that emits something its own parser
 *      would refuse has broken the closing handshake for every peer.
 */

#include "fuzz.h"

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "ws";

/* Frame headers, as literal bytes. A mutator that has to discover that 0x88 is
 * a Close and that 0x7e introduces a 16-bit length never gets past the first
 * rule of the parser; with these it starts inside the state machine.
 *
 * Half of them contain a zero byte, which is why oe_fz_dict is a table of
 * lengths and not of C strings: a Close with no payload IS `88 00`, and a
 * dictionary that stopped at the terminator would offer the mutator one byte
 * of it. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    /* text, in the three length forms */
    OE_STR_INIT("\x81\x05"), OE_STR_INIT("\x81\x00"),
    OE_STR_INIT("\x81\x7e"), OE_STR_INIT("\x81\x7f"),
    /* binary, a continuation, and a first fragment */
    OE_STR_INIT("\x82\x05"), OE_STR_INIT("\x80\x05"),
    OE_STR_INIT("\x01\x05"), OE_STR_INIT("\x00\x05"),
    /* close: 1000, no code at all, the maximum control payload */
    OE_STR_INIT("\x88\x02\x03\xe8"), OE_STR_INIT("\x88\x00"),
    OE_STR_INIT("\x88\x7d"),
    /* ping, pong, and a control frame one byte over the limit */
    OE_STR_INIT("\x89\x00"), OE_STR_INIT("\x8a\x00"),
    OE_STR_INIT("\x89\x7d"), OE_STR_INIT("\x89\x7e"),
    /* the three reserved bits, alone and together */
    OE_STR_INIT("\xc1\x00"), OE_STR_INIT("\xa1\x00"),
    OE_STR_INIT("\x91\x00"), OE_STR_INIT("\xf1\x00"),
    /* opcodes RFC 6455 reserves */
    OE_STR_INIT("\x83\x00"), OE_STR_INIT("\x8b\x00"),
    OE_STR_INIT("\x8f\x00"), OE_STR_INIT("\x03\x00"),
    /* masked headers: a real key, and the identity key */
    OE_STR_INIT("\x81\x85\x37\xfa\x21\x3d"),
    OE_STR_INIT("\x81\x80\x00\x00\x00\x00"),
    /* 64-bit lengths: 65536, 2^64-1, and one with the MUST-be-zero bit set */
    OE_STR_INIT("\x7f\x00\x00\x00\x00\x00\x01\x00\x00"),
    OE_STR_INIT("\x7f\xff\xff\xff\xff\xff\xff\xff\xff"),
    OE_STR_INIT("\x7f\x80\x00\x00\x00\x00\x00\x00\x00"),
    /* close codes, valid and reserved */
    OE_STR_INIT("\x03\xe8"), OE_STR_INIT("\x03\xe9"), OE_STR_INIT("\x03\xea"),
    OE_STR_INIT("\x03\xed"), OE_STR_INIT("\x03\xf3"), OE_STR_INIT("\x03\xec"),
    OE_STR_INIT("\x03\xf4"), OE_STR_INIT("\x0b\xb8"), OE_STR_INIT("\x13\x88"),
    OE_STR_INIT("\x00\x00"),
    /* payloads: ASCII, the three well-formed UTF-8 widths, and the refusals */
    OE_STR_INIT("Hello"), OE_STR_INIT("\xc2\xb5"), OE_STR_INIT("\xe2\x82\xac"),
    OE_STR_INIT("\xf0\x9f\x92\xa9"), OE_STR_INIT("\xc0\x80"),
    OE_STR_INIT("\xed\xa0\x80"), OE_STR_INIT("\xf4\x90\x80\x80"),
    OE_STR_INIT("\x80"), OE_STR_INIT("\xfe"), OE_STR_INIT("\xff"),
    { NULL, 0 }
};
/* clang-format on */

/* What one run of the reader saw, recorded so two runs can be compared. The
 * transcript is bounded: a stream that produced more events than this simply
 * stops being recorded, and both runs stop at the same place because they saw
 * the same bytes. */
#define TRACE_MAX 64

typedef struct {
    int      n;
    int      kind[TRACE_MAX];
    uint16_t code[TRACE_MAX];
    size_t   len[TRACE_MAX];
    /* A cheap order-sensitive digest of every delivered payload and of every
     * byte written back to the peer. Comparing the payloads themselves would
     * need them copied out of a buffer that is about to be reused; comparing a
     * rolling hash needs nothing and fails on the same inputs. */
    uint32_t digest;
    size_t   out_len;   /* total bytes we owed the peer      */
    oe_err   last;      /* how the read loop ended           */
    uint16_t fail_code; /* the reader's verdict, 0 if none   */
} trace;

static void trace_init(trace *t)
{
    memset(t, 0, sizeof *t);
    t->digest = 2166136261u; /* FNV-1a's offset basis */
}

static void trace_bytes(trace *t, const char *p, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        t->digest ^= (uint32_t) (unsigned char) p[i];
        t->digest = (uint32_t) (t->digest * 16777619u);
    }
}

static void trace_event(trace *t, const oe_ws_msg *ev)
{
    if (ev->kind == OE_WS_EV_NONE) {
        return; /* a fragment was absorbed; nothing was delivered */
    }
    if (t->n < TRACE_MAX) {
        t->kind[t->n] = (int) ev->kind;
        t->code[t->n] = ev->close_code;
        t->len[t->n]  = ev->payload.n;
        t->n++;
    }
    trace_bytes(t, ev->payload.p, ev->payload.n);
}

/* Oracle 3, applied to whatever the reader wrote back. `out` holds zero or more
 * complete frames in OUR direction, so the peer's role is what parses them.
 *
 * `closes` is the caller's running total and not a local, because §5.5.1 is a
 * statement about the whole connection: this function is called once per read
 * on the bytes that read produced, and a per-call counter could never see the
 * second Close it exists to forbid. */
static void check_replies(oe_str out, oe_ws_role our_role, int *closes)
{
    oe_ws_role peer = (our_role == OE_WS_SERVER) ? OE_WS_CLIENT : OE_WS_SERVER;
    size_t     at   = 0;

    /* Called only with bytes that were just produced, so reaching here at all
     * after a Close means something was written after our goodbye. */
    OE_FZ_CHECK(*closes == 0);

    while (at < out.n) {
        oe_ws_frame f;
        oe_ws_fail  fail;
        oe_err      e = oe_ws_frame_parse(out.p + at, out.n - at, peer, &f, &fail);

        OE_FZ_CHECK(e == OE_OK);
        if (e != OE_OK) {
            return;
        }
        /* A server never masks and a client always does — the rule that runs
         * the opposite way for each side, checked here from the peer's chair. */
        OE_FZ_CHECK(f.masked == (our_role == OE_WS_CLIENT));
        OE_FZ_CHECK(f.rsv == 0);
        if (oe_ws_opcode_is_control(f.opcode)) {
            OE_FZ_CHECK(f.fin);
            OE_FZ_CHECK(f.payload_len <= OE_WS_MAX_CONTROL_PAYLOAD);
        }
        if (f.opcode == OE_WS_OP_CLOSE) {
            (*closes)++;
        }
        at += f.header_len + f.payload_len;
        /* §5.5.1: we send at most one Close, ever, and nothing after it.
         * Anything else would make us the non-conforming party in our own
         * closing handshake — and a Pong appended after our goodbye is also a
         * ~1:1 amplifier, which is what oe_ws_note_close_sent exists for. */
        OE_FZ_CHECK(*closes == 0 || at == out.n);
    }
    OE_FZ_CHECK(at == out.n);
}

/* One run of the reader over p[0..n), revealing `step` bytes at a time (0 means
 * all of them at once). The unconsumed prefix is carried forward exactly the
 * way src/server/conn.c carries it, because the point of the exercise is that
 * the reader survives being driven by a real connection loop. */
static void run(const char *p, size_t n, size_t step, oe_ws_role role, trace *t)
{
    oe_arena    *a = oe_arena_new(0, OE_CONN_MSG_MAX);
    oe_buf      *msg;
    oe_buf      *out;
    oe_ws_reader r;
    size_t       at       = 0; /* where the unconsumed window starts       */
    size_t       have     = 0; /* how many bytes from `at` are "readable"  */
    size_t       fed      = 0; /* how much of p has been offered; at+have  */
    size_t       reported = 0; /* bytes of `out` already checked           */
    int          closes   = 0; /* Close frames WE have written             */
    size_t       spins    = 0; /* a stream of n bytes holds under n frames */
    oe_err       last     = OE_OK;

    trace_init(t);
    if (a == NULL) {
        return;
    }
    msg = oe_buf_new(a);
    out = oe_buf_new(a);
    if (msg == NULL || out == NULL) {
        oe_arena_free(a);
        return;
    }
    oe_ws_reader_init(&r, role, msg, out);

    for (spins = 0; spins <= 2 * n + 8; spins++) {
        oe_ws_msg ev;
        size_t    used = 0;
        oe_err    e;

        if (have == 0 || last == OE_EAGAIN) {
            size_t give = (step == 0) ? n - fed : step;

            if (fed == n) {
                break; /* every byte has been offered and the answer is in */
            }
            if (give > n - fed) {
                give = n - fed;
            }
            fed += give;
            have += give;
        }

        memset(&ev, 0, sizeof ev);
        e    = oe_ws_read(&r, p + at, have, &ev, &used);
        last = e;

        OE_FZ_CHECK(used <= have);
        if (e == OE_EAGAIN) {
            OE_FZ_CHECK(used == 0);
            OE_FZ_CHECK(ev.kind == OE_WS_EV_NONE);
            if (fed == n) {
                break; /* an incomplete frame at end of stream IS the answer */
            }
            continue;
        }
        at += used;
        have -= used;
        trace_event(t, &ev);

        /* Oracle 3 runs on the new bytes only, so a long stream does not
         * re-parse the whole reply buffer once per frame. */
        if (oe_buf_len(out) > reported) {
            oe_str all = oe_buf_str(out);

            check_replies(oe_str_of(all.p + reported, all.n - reported), role,
                          &closes);
            reported = all.n;
        }
        if (e != OE_OK) {
            /* Every failure but EAGAIN, EOF and EIO carries a close code and,
             * when there is a buffer to put it in, the Close frame that says
             * it. EIO is the kernel refusing us a masking key, which is not
             * anything the peer did and earns no verdict. */
            if (e != OE_EOF && e != OE_EIO) {
                OE_FZ_CHECK(r.fail.code != 0);
                OE_FZ_CHECK(oe_ws_close_code_valid(r.fail.code));
            }
            break;
        }
        if (used == 0) {
            break; /* no progress is possible; the contract says this cannot
                    * happen, and looping forever is a worse way to find out */
        }
    }
    t->last      = last;
    t->fail_code = r.fail.code;
    t->out_len   = oe_buf_len(out);
    trace_bytes(t, oe_buf_str(out).p, oe_buf_len(out));
    oe_arena_free(a);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p = (const char *) data;
    oe_ws_role  role;
    trace       whole;
    trace       drip;
    oe_ws_frame f;
    oe_ws_fail  fail;
    oe_err      e;
    int         i;

    if (size == 0 || p == NULL) {
        return 0;
    }
    /* The first byte is the knob, not payload: bit 0 picks the role. Spending
     * one byte of the input on configuration is the standard way to fuzz two
     * code paths from one corpus, and it is why the seed corpus carries that
     * byte too. */
    role = ((unsigned char) p[0] & 1u) ? OE_WS_CLIENT : OE_WS_SERVER;
    p++;
    size--;

    /* Oracle 2, on the stream's first frame, where the arithmetic is. */
    memset(&f, 0, sizeof f);
    memset(&fail, 0, sizeof fail);
    e = oe_ws_frame_parse(p, size, role, &f, &fail);
    if (e == OE_OK) {
        OE_FZ_CHECK(f.header_len >= 2 && f.header_len <= 14);
        OE_FZ_CHECK(f.header_len <= size);
        OE_FZ_CHECK(f.payload_len <= size - f.header_len);
        OE_FZ_CHECK(f.len_bits == 7 || f.len_bits == 16 || f.len_bits == 64);
        OE_FZ_CHECK(f.rsv <= 7);
        OE_FZ_CHECK(f.masked == (role == OE_WS_SERVER));
        if (oe_ws_opcode_is_control(f.opcode)) {
            OE_FZ_CHECK(f.fin && f.payload_len <= OE_WS_MAX_CONTROL_PAYLOAD);
        }
    } else {
        OE_FZ_CHECK(e == OE_EAGAIN || e == OE_EPROTO || e == OE_ETOOBIG
                    || e == OE_EUSAGE);
        if (e == OE_EPROTO || e == OE_ETOOBIG) {
            OE_FZ_CHECK(fail.code != 0);
            OE_FZ_CHECK(oe_ws_close_code_valid(fail.code));
        }
    }

    run(p, size, 0, role, &whole);

    /* Oracle 1. Server role only: a client masks its replies with bytes from
     * the kernel, and two runs of a random generator are not a comparison. */
    if (role == OE_WS_SERVER) {
        run(p, size, 1, role, &drip);
        OE_FZ_CHECK(whole.n == drip.n);
        OE_FZ_CHECK(whole.digest == drip.digest);
        OE_FZ_CHECK(whole.out_len == drip.out_len);
        OE_FZ_CHECK(whole.fail_code == drip.fail_code);
        OE_FZ_CHECK(whole.last == drip.last);
        for (i = 0; i < whole.n && i < drip.n; i++) {
            OE_FZ_CHECK(whole.kind[i] == drip.kind[i]);
            OE_FZ_CHECK(whole.code[i] == drip.code[i]);
            OE_FZ_CHECK(whole.len[i] == drip.len[i]);
        }
    }
    return 0;
}
