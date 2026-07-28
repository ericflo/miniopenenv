/* ws.h — RFC 6455, entire, in both directions. Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. The framing layer that `import websockets` hides. An upgrade
 * handshake (server side and client side), a frame parser that every path goes
 * through, a frame writer, and a reader that reassembles fragments, validates
 * text incrementally, answers pings and performs the closing handshake.
 *
 * WHAT THIS IS NOT. A socket, a loop, or a session. Nothing here reads or
 * writes a descriptor: bytes come in as a span the caller already holds and go
 * out into an oe_buf the caller already owns. There is no permessage-deflate,
 * no subprotocol negotiation and no extension of any kind, which is why the
 * three reserved bits below are always a protocol error and why this program
 * does not link zlib.
 *
 * THE ONE RULE WORTH LEARNING FROM THIS FILE. A frame header is up to fourteen
 * bytes of pure attacker input containing a 64-bit length. Every field in it is
 * examined in exactly one function — oe_ws_frame_parse, whose body is the rule
 * list — and no other code in this program is allowed to look at a frame's
 * bytes. That is what makes "did you handle a fragmented control frame" a
 * question you answer by pointing rather than by searching.
 */
#ifndef OE_WIRE_WS_H
#define OE_WIRE_WS_H

#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/utf8.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- who is speaking ------------------------------------------------------------
 * The single most consequential asymmetry in RFC 6455, and the one a
 * hand-rolled implementation gets wrong first: §5.1 says a client MUST mask
 * every frame it sends and a server MUST NOT mask any. So a role is not a
 * configuration flag, it is which half of the specification applies, and it
 * decides both what we write and what we are willing to read. */
typedef enum {
    OE_WS_SERVER = 0, /* writes unmasked, requires masked input */
    OE_WS_CLIENT      /* writes masked, requires unmasked input */
} oe_ws_role;

/* --- opcodes (RFC 6455 §11.8) ---------------------------------------------------
 * Six defined values out of sixteen. The other ten are reserved, which in a
 * protocol with no extension negotiation means they are errors — see rule 2 in
 * ws.c. A control frame is exactly one whose high bit is set, which is why the
 * numbering is what it is. */
typedef enum {
    OE_WS_OP_CONT  = 0x0, /* a continuation of the message already in progress */
    OE_WS_OP_TEXT  = 0x1, /* UTF-8, and the peer may hang up if it is not      */
    OE_WS_OP_BIN   = 0x2,
    OE_WS_OP_CLOSE = 0x8,
    OE_WS_OP_PING  = 0x9,
    OE_WS_OP_PONG  = 0xA
} oe_ws_opcode;

const char *oe_ws_opcode_name(oe_ws_opcode op); /* for logs and frame dumps */

/* §5.6: the high bit of the opcode is the control bit — which is why CLOSE,
 * PING and PONG are 0x8, 0x9 and 0xA and not 0x3, 0x4 and 0x5. Public because a
 * caller that wants to treat control frames differently from data frames must
 * not re-derive that rule; this file is the one place it is written down. */
bool oe_ws_opcode_is_control(oe_ws_opcode op);

/* --- close codes (RFC 6455 §7.4.1) ----------------------------------------------
 * A close code is a number, not a status: it says why the transport is ending,
 * never what an application thought of a message. Two of the constants below
 * can never appear IN a frame and are marked NEVER SENT; oe_ws_close_code_valid
 * below is the full permitted set, and it is wider than this list. */
#define OE_WS_CLOSE_NORMAL       ((uint16_t) 1000) /* the work is finished       */
#define OE_WS_CLOSE_GOING_AWAY   ((uint16_t) 1001) /* the endpoint is shutting down */
#define OE_WS_CLOSE_PROTOCOL     ((uint16_t) 1002) /* you broke the framing rules */
#define OE_WS_CLOSE_UNSUPPORTED  ((uint16_t) 1003) /* a kind of data we do not take */
#define OE_WS_CLOSE_NONE         ((uint16_t) 1005) /* NEVER SENT: "no code given" */
#define OE_WS_CLOSE_ABNORMAL     ((uint16_t) 1006) /* NEVER SENT: the socket died */
#define OE_WS_CLOSE_BAD_PAYLOAD  ((uint16_t) 1007) /* a text frame was not UTF-8  */
#define OE_WS_CLOSE_POLICY       ((uint16_t) 1008)
#define OE_WS_CLOSE_TOO_BIG      ((uint16_t) 1009) /* over a cap in limits.h      */
#define OE_WS_CLOSE_NEED_EXT     ((uint16_t) 1010) /* client-only                 */
#define OE_WS_CLOSE_INTERNAL     ((uint16_t) 1011) /* our fault, not the peer's   */

/* True for a code a peer is permitted to put in a Close frame: 1000..1003,
 * 1007..1014, and the private range 3000..4999. Everything else is a framing
 * violation, because a code neither side can interpret is a code that means
 * whatever the reader guesses:
 *
 *   1004        registered to nothing, ever
 *   1005, 1006  local-API values (see the two NEVER SENT lines above)
 *   1015        "the TLS handshake failed", which no frame can report
 *   1016..2999  unassigned
 *
 * Three of the accepted codes are not in the RFC's own §7.4.1 list and are in
 * the IANA registry: 1012 Service Restart, 1013 Try Again Later, 1014 Bad
 * Gateway. Accepting them is not generosity — a load-shedding proxy really does
 * send 1013, and the reference server echoes all three. */
bool oe_ws_close_code_valid(uint16_t code);

/* --- the opening handshake ------------------------------------------------------
 * RFC 6455 §4. An HTTP request that is really a request to stop speaking HTTP.
 * The magic string below is printed in §1.3 and is public; the SHA-1 of the
 * peer's nonce concatenated with it proves only that the responder has read the
 * specification, which is exactly all it is meant to prove. It authenticates
 * nobody — see wire/sha1.h. */
#define OE_WS_GUID       "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define OE_WS_VERSION    "13"
#define OE_WS_ACCEPT_LEN ((size_t) 28) /* base64 of a 20-byte digest, exactly */

/* base64(SHA1(key + GUID)), written to `out` without a terminator. False, and
 * nothing written, if `cap` is under OE_WS_ACCEPT_LEN. `key` is used as the
 * bytes the peer sent it as, not as bytes it decodes to: the RFC concatenates
 * the header VALUE, so a re-encoding would produce a different digest. */
bool oe_ws_accept_token(oe_str key, char *out, size_t cap);

/* SERVER SIDE. Decide whether a parsed request is a valid upgrade, and if it is,
 * hand back the nonce to answer.
 *
 *   OE_OK      *out_key is the Sec-WebSocket-Key to answer; *out_status is 101
 *   OE_EPROTO  not an upgrade, or a malformed one; answer *out_status
 *
 * *out_status is always written, so a caller cannot answer with an
 * uninitialised number. 426 means "the version you asked for is not the one I
 * speak" and obliges us to name the one we do; everything else is a 400.
 *
 * The METHOD and the PATH are not checked here. RFC 6455 requires GET, and this
 * function enforces that, but WHICH path accepts an upgrade is a routing
 * decision and routing is not in this layer.
 *
 * A REQUEST THAT IS NOT AN UPGRADE AT ALL IS A ROUTING OUTCOME, NOT A 400.
 * *out_status is 400 for a malformed upgrade, and a caller is free to answer it
 * — but a plain GET, with none of the four fields, on a path that only speaks
 * WebSocket is a ROUTING outcome, and the reference stack answers 404 there
 * (Starlette never matches an HTTP request against a WebSocket route). A caller
 * that hands every OE_EPROTO to oe_ws_server_write_refusal will emit 400 where
 * the reference emits 404; deciding between them needs the route table, which
 * is one layer up.
 *
 * THE HANDSHAKE MUST DECLARE NO BODY, and this function enforces it: any
 * Content-Length at all, including `0`, is OE_EPROTO. That is why *out_head_len
 * — req->head_len, in the caller's oe_http_req — is the WHOLE request. Resume
 * WebSocket framing at exactly that offset; there is nothing between the blank
 * line and the first frame byte, and anything a peer put there was an attempt
 * to make us and a proxy disagree about which. */
oe_err oe_ws_server_check(const oe_http_req *req, oe_str *out_key, int *out_status);

/* The 101, header order and capitalisation transcribed from captured reference
 * traffic. Two headers the reference also sends are absent on purpose: `Date`,
 * which needs a wall clock this layer does not have, and `server: uvicorn`,
 * which would be a lie. */
void oe_ws_server_write_accept(oe_buf *out, oe_str key);

/* The refusal, for the OE_EPROTO case above. A 426 carries
 * `Sec-WebSocket-Version: 13`, which is the entire point of answering 426
 * rather than 400: it tells a client with a different version what to retry
 * with. That header is why this is not just oe_http_res_write.
 *
 * DIVERGENCE, chosen. The reference answers a version mismatch with
 * `400 Bad Request`, `content-type: text/plain; charset=utf-8` and the body
 * `Failed to open a WebSocket connection: invalid Sec-WebSocket-Version
 * header: 7.`, and answers a missing key the same shape. RFC 6455 §4.4 says
 * 426 and naming the version we speak is the difference between a refusal a
 * client can act on and a dead end, so we answer 426 — but the bytes are ours,
 * not a reproduction, and this paragraph is where that is admitted. */
void oe_ws_server_write_refusal(oe_buf *out, int status);

/* CLIENT SIDE. Sixteen bytes from the kernel, base64-encoded into the 24
 * characters §4.1 requires. Fallible, and OE_EIO is a hard failure with nothing
 * usable written: a nonce from a predictable source is not a nonce, and the
 * fallback that "just uses the clock" is the bug this signature exists to make
 * impossible. `cap` must be at least OE_WS_KEY_B64_LEN. */
oe_err oe_ws_client_key(char *out, size_t cap);

/* The upgrade request. `target` is the request target as the caller wants it
 * sent; this layer does not know which paths mean anything. No
 * Sec-WebSocket-Protocol and no Sec-WebSocket-Extensions are offered, and both
 * absences are deliberate: nothing is negotiated, so nothing can be negotiated
 * away from underneath the frame parser. */
void oe_ws_client_write_request(oe_buf *out, oe_str host, oe_str target, oe_str key);

/* Verify the answer. `key` is the nonce that was sent.
 *
 *   OE_OK      the upgrade succeeded; *out_head_len bytes are the response head
 *              and everything after them is already frame data
 *   OE_EAGAIN  the head has not fully arrived; read more
 *   OE_EPROTO  not a 101, or a 101 that fails any of the four checks
 *
 * The accept token is compared in full. A server that echoes the wrong digest
 * is a server that never read the request — most often a cache or a plain HTTP
 * server that answered 101 by accident — and continuing to frame bytes at it
 * would turn a misconfiguration into a parser fed by an unrelated protocol. */
oe_err oe_ws_client_check(const char *p, size_t n, oe_str key, size_t *out_head_len);

/* --- one frame ------------------------------------------------------------------
 *
 *    0                   1                   2                   3
 *    0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
 *   +-+-+-+-+-------+-+-------------+-------------------------------+
 *   |F|R|R|R| op    |M| len (7)     |   extended length, 16 or 64    |
 *   |I|S|S|S| code  |A|             |   present only for 126 / 127   |
 *   |N|V|V|V|       |S|             |                               |
 *   | |1|2|3|       |K|             |                               |
 *   +-+-+-+-+-------+-+-------------+ - - - - - - - - - - - - - - - +
 *   |            masking key, 4 bytes, present only if MASK          |
 *   +---------------------------------------------------------------+
 *   |                        payload, len bytes                      |
 *   +---------------------------------------------------------------+
 *
 * Two to fourteen bytes, of which the peer chooses every bit. */
typedef struct {
    bool          fin;
    unsigned      rsv;         /* the three reserved bits, as a 0..7 value  */
    oe_ws_opcode  opcode;
    bool          masked;
    unsigned char mask[4];     /* meaningful only when masked               */
    unsigned      len_bits;    /* 7, 16 or 64: WHICH length form was used   */
    size_t        payload_len; /* validated, narrowed, and under the cap    */
    size_t        header_len;  /* 2..14; payload begins here                */
} oe_ws_frame;

/* Why a frame was refused, and what the peer is owed for it. Carried out of the
 * parser rather than logged, because the close code IS the diagnosis: a peer
 * that gets 1002 knows it broke the framing and a peer that gets 1009 knows it
 * was merely too loud. `reason` is always a string literal — never anything
 * derived from the input, which is what keeps our own error frames free of the
 * peer's bytes. */
typedef struct {
    uint16_t code;   /* 0 until something has failed */
    oe_str   reason; /* a literal; may be empty      */
} oe_ws_fail;

/* THE function. Every path in this program that looks at a frame's bytes —
 * server, client, test, frame dumper — reaches them through here and through
 * nothing else.
 *
 *   OE_OK       *out describes a frame whose header AND payload are resident in
 *               p[0 .. header_len + payload_len)
 *   OE_EAGAIN   fewer bytes than that; come back with more. *out is zeroed
 *   OE_EPROTO   a framing rule was broken; *fail carries the close code
 *   OE_ETOOBIG  the declared length is over this reader's cap; *fail says 1009
 *
 * `reader_role` is the role of the side CALLING this, and it decides two
 * things rather than one. The masking rule runs the opposite way for each — a
 * server rejects an unmasked frame and a client rejects a masked one — and so
 * does the size cap: a server accepts OE_WS_MAX_FRAME and a client accepts
 * OE_WS_MAX_FRAME_CLIENT, which is twice as large. A server chooses what it
 * will accept; a client must accept what the peer sends, and can only promise
 * as much as it can afford to PARSE. The argument is at the top of
 * wire/limits.h and the branch is rule 7 in ws.c. */
oe_err oe_ws_frame_parse(const char *p, size_t n, oe_ws_role reader_role,
                         oe_ws_frame *out, oe_ws_fail *fail);

/* --- writing ---------------------------------------------------------------------
 * The low-level form: `mask4` NULL writes an unmasked frame and four bytes
 * writes a masked one. It is public because a test that cannot pin the exact
 * bytes of a masked frame is not testing masking, and because the frame dumper
 * builds frames nobody would send.
 *
 * A builder, so it returns void: an exhausted arena latches the buffer and
 * writes nothing, and the caller checks oe_buf_ok() once, where the bytes would
 * have gone out. HALF A FRAME IS NEVER MISTAKEN FOR A FRAME, and that is a
 * property of the implementation and not only of the intention: the whole frame
 * — header and payload together — is reserved before one byte of either is
 * written, so a refusal cannot leave behind a header announcing a payload that
 * is not there. */
void oe_ws_write_frame(oe_buf *out, oe_ws_opcode op, bool fin, oe_str payload,
                       const unsigned char *mask4);

/* The form callers actually use. A client frame gets a FRESH four-byte key from
 * oe_net_random for every frame, which is the only reason this can fail: the
 * masking key is not a cipher and reusing one leaks nothing cryptographic, but
 * it is the RFC's defence against a proxy being taught to see a crafted payload
 * as a second HTTP request, and a predictable key defeats it. A server frame is
 * never masked and this never fails for a server. */
oe_err oe_ws_send(oe_buf *out, oe_ws_role role, oe_ws_opcode op, bool fin,
                  oe_str payload);

/* The closing handshake's outbound half. `code` of OE_WS_CLOSE_NONE (or 0)
 * writes a Close with an EMPTY payload, which is the only legal way to say "no
 * code": 1005 is a value for a local API to report, never bytes to transmit.
 * The reason is truncated on a code-point boundary to fit the 125-byte control
 * limit, because a Close frame whose reason is half a character is a Close the
 * peer must answer with 1007. It is also VALIDATED: a reason that is not
 * well-formed UTF-8 is dropped entirely and the code is sent alone, because
 * truncating on a boundary is not the same as checking there was a boundary to
 * find (wire/utf8.h is explicit that oe_utf8_truncate is not a validator). */
oe_err oe_ws_send_close(oe_buf *out, oe_ws_role role, uint16_t code, oe_str reason);

/* --- reading a message, which is not the same as reading a frame ------------------
 * A message is one or more data frames, possibly with control frames spliced
 * between them, and it is not delivered until the last of them arrives. That is
 * the whole reason this type exists: a frame reader is twenty lines and a
 * message reader has to hold state across frames, and the state it holds
 * includes a HALF-FINISHED UTF-8 CHARACTER. See wire/utf8.h for why validating
 * each fragment on its own is wrong. */
typedef enum {
    OE_WS_EV_NONE = 0, /* a fragment was absorbed; keep going */
    OE_WS_EV_TEXT,
    OE_WS_EV_BINARY,
    OE_WS_EV_PING,
    OE_WS_EV_PONG,
    OE_WS_EV_CLOSE
} oe_ws_event;

/* Everything in here dies at the next oe_ws_read on the same reader — the
 * memory rule, applied to a slice. Copy what you keep. */
typedef struct {
    oe_ws_event kind;
    oe_str      payload;    /* TEXT/BINARY: reassembled. PING/PONG: as sent.
                             * CLOSE: the reason, without the two code bytes. */
    uint16_t    close_code; /* CLOSE only; OE_WS_CLOSE_NONE if none was given */
} oe_ws_msg;

/* The reader owns no memory. `msg` is where a reassembled message accumulates
 * and `out` is where the replies this layer owes the peer are appended; both
 * belong to the caller and must outlive the reader.
 *
 * INVARIANT the caller owes us: `msg` is not touched by anybody else between
 * calls, because a delivered payload is a slice of it. */
typedef struct {
    oe_ws_role role;
    oe_buf    *msg; /* the reassembly buffer; cleared at each message start */
    oe_buf    *out; /* pongs, close echoes and refusals land here; may be NULL */

    bool         in_message;  /* a fragmented message is in progress          */
    bool         msg_is_text; /* ... and it is text, so UTF-8 applies         */
    oe_utf8      utf8;        /* carried ACROSS fragment boundaries           */
    size_t       msg_len;     /* accumulated; checked before every append     */
    bool         got_close;   /* a Close has arrived; the stream is over      */
    bool         sent_close;  /* we have written one, so we write no more     */
    oe_ws_fail   fail;        /* nonzero code once anything has gone wrong    */
    unsigned char ctrl[OE_WS_MAX_CONTROL_PAYLOAD]; /* unmasked control payload */
} oe_ws_reader;

void oe_ws_reader_init(oe_ws_reader *r, oe_ws_role role, oe_buf *msg, oe_buf *out);

/* Tell the reader that a Close it did not write has gone into `out` anyway.
 *
 * WHY THIS EXISTS, WHICH IS ALSO WHY IT IS ONE LINE. `sent_close` guards two
 * obligations of §5.5.1: nothing is written after our Close, and a Close is
 * echoed at most once. A caller that composes its own Close — a server saying
 * 1000 to a `close` message, or 1001 on shutdown — bypasses the reader and
 * leaves the flag false, and the reader then cheerfully appends a Pong AFTER
 * our goodbye the moment the peer pipelines a Ping behind its data frame. That
 * is us being the non-conforming party in our own closing handshake, and it is
 * a ~1:1 amplifier besides: a buffer of two-byte Pings produces a comparable
 * volume of Pongs.
 *
 * So every oe_ws_send_close() a caller writes by hand is followed by this call,
 * and src/server/conn.c has exactly three of them. */
void oe_ws_note_close_sent(oe_ws_reader *r);

/* Consume AT MOST ONE frame from p[0..n) and report what it meant.
 *
 *   OE_OK       *consumed bytes were eaten. ev->kind may be OE_WS_EV_NONE,
 *               which means a fragment was absorbed and nothing is deliverable
 *               yet. Call again; there may be another frame in the buffer.
 *   OE_EAGAIN   no complete frame is resident. *consumed is 0
 *   OE_EOF      a Close has already been received; there is nothing more to read
 *   OE_EPROTO   a framing or state rule was broken
 *   OE_EUTF8    a text message was not UTF-8            (close 1007)
 *   OE_ETOOBIG  a frame or a reassembled message was over a cap  (close 1009)
 *   OE_ENOMEM   the reassembly arena refused            (close 1011)
 *   OE_EIO      the kernel would not give us a masking key for a reply
 *
 * *consumed is 0 unless a complete frame was resident, and once one was it
 * reports that frame's bytes whatever happened next — a caller that is hanging
 * up does not care, and a caller that is logging wants to know where it stopped.
 *
 * On every failure except OE_EAGAIN and OE_EOF, r->fail holds the close code
 * and a literal reason, and — if `out` is non-NULL — the Close frame carrying
 * them has ALREADY BEEN WRITTEN there. The caller's job is to flush `out` and
 * hang up, not to remember which code goes with which mistake.
 *
 * THREE REPLIES THIS FUNCTION SENDS FOR YOU, because RFC 6455 does not treat
 * them as optional and a caller that must remember them will one day not:
 *   a Pong echoing every Ping's payload  (§5.5.2)
 *   a Close echoing a received Close     (§5.5.1)
 *   the Close that carries r->fail       (§7.4.1)
 * All three are still reported as events, so a caller that wants to log or
 * count them can. */
oe_err oe_ws_read(oe_ws_reader *r, const char *p, size_t n, oe_ws_msg *ev,
                  size_t *consumed);

#endif /* OE_WIRE_WS_H */
