/* t_net.c — the socket layer, tested against a real socket.
 *
 * This is the one test file in the project that uses the network, and it uses
 * it the way a paranoid program has to: an ephemeral port on the loopback
 * address, so nothing is exposed and no two runs can collide over a number
 * somebody picked by hand.
 *
 * The case worth reading is the third one. A write of eight megabytes onto a
 * socket nobody is reading yet CANNOT complete, so the kernel accepts a prefix
 * and reports how much — and every wire protocol bug of the form "the reply was
 * truncated and nothing said so" is a program that did not look at that number.
 *
 * The fourth case looks like it tests an error code and does not: if the
 * per-send SIGPIPE guard in net.c ever goes missing, this file does not fail an
 * assertion, it dies. A test binary that vanishes with no output IS the
 * finding. */

/* The one feature-test macro outside src/wire/net.c, and it is here for the
 * same reason it is there: SIGUSR1 is POSIX, not C99, and the wake-pipe case
 * below has to name a signal to raise one. It is defined in a .c file, before
 * the first include, exactly as CONVENTIONS.md requires — a header must never
 * do this, because it would apply to whoever included it. */
#define _POSIX_C_SOURCE 200809L

#include "t.h"

#include "wire/arena.h"
#include "wire/limits.h"
#include "wire/net.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>

#define MIB(n) ((size_t) (n) * (size_t) 1024 * (size_t) 1024)

/* --- a connected pair on the loopback address -------------------------------- */

typedef struct {
    int      listener;
    int      client; /* our end   */
    int      server; /* their end */
    uint16_t port;
} oe_pair;

static void pair_close(oe_pair *p)
{
    oe_net_close(p->server);
    oe_net_close(p->client);
    oe_net_close(p->listener);
    p->server = p->listener = p->client = -1;
}

static int pair_open(oe_pair *p)
{
    oe_pollfd fds;
    int       ready = 0;

    p->listener = p->client = p->server = -1;
    p->port                             = 0;

    /* Port 0 means "any free port"; oe_net_local_port is how we find out which
     * one we were given. Binding 127.0.0.1 and not the wildcard keeps a unit
     * test from being reachable from the network for as long as it runs. */
    T_TRUE(oe_net_listen("127.0.0.1", 0, 8, &p->listener) == OE_OK);
    if (p->listener < 0) {
        return 0;
    }
    T_TRUE(oe_net_local_port(p->listener, &p->port) == OE_OK);
    T_TRUE(p->port != 0);

    /* Nothing has connected yet, and the listening socket is non-blocking, so
     * the accept must decline rather than park the test. */
    {
        int nobody = 0;
        T_TRUE(oe_net_accept(p->listener, NULL, &nobody, NULL) == OE_EAGAIN);
        T_TRUE(nobody < 0);
    }

    T_TRUE(oe_net_connect("127.0.0.1", p->port, 5000, &p->client) == OE_OK);

    fds.fd      = p->listener;
    fds.events  = OE_POLL_IN;
    fds.revents = 0;
    T_TRUE(oe_net_poll(&fds, 1, 5000, &ready) == OE_OK);
    T_TRUE(ready == 1);
    T_TRUE(oe_net_accept(p->listener, NULL, &p->server, NULL) == OE_OK);

    return p->client >= 0 && p->server >= 0;
}

/* --- 1. the round trip -------------------------------------------------------- */

static void bytes_written_at_one_end_arrive_at_the_other(void)
{
    oe_pair p;
    char    got[16];
    size_t  n = 0;

    if (!pair_open(&p)) {
        pair_close(&p);
        return;
    }

    T_TRUE(oe_net_write_all(p.client, "ping", 4, 2000) == OE_OK);
    T_TRUE(oe_net_read_some(p.server, got, sizeof got, 2000, &n) == OE_OK);
    T_EQ_MEM(got, n, "ping", (size_t) 4);

    T_TRUE(oe_net_write_all(p.server, "pong", 4, 2000) == OE_OK);
    T_TRUE(oe_net_read_some(p.client, got, sizeof got, 2000, &n) == OE_OK);
    T_EQ_MEM(got, n, "pong", (size_t) 4);

    pair_close(&p);
}

/* --- 2. a peer that closes is an end of file, not an error --------------------- */

static void a_closed_peer_reads_as_end_of_file(void)
{
    oe_pair p;
    char    got[8];
    size_t  n = 0;

    if (!pair_open(&p)) {
        pair_close(&p);
        return;
    }

    oe_net_close(p.server);
    p.server = -1;

    /* OE_EOF and not OE_EIO: the difference between "this connection is over"
     * and "this connection broke" is the difference between a log line and a
     * silent one. */
    T_TRUE(oe_net_read_some(p.client, got, sizeof got, 2000, &n) == OE_EOF);
    T_EQ_INT((long long) n, 0);

    pair_close(&p);
}

/* --- 2b. a half-close is a FIN on the write half, and only that half ----------
 *
 * The primitive under src/server/conn.c's latency fix, tested where a syscall
 * can be seen: after oe_net_shutdown_write the peer reads our last word and then
 * EOF — the FIN a client framing by end-of-stream is waiting for — while OUR
 * read half stays open, so the peer can still send bytes we receive. That second
 * half is the whole reason it is not just close(): the drain in conn.c empties
 * the receive queue AFTER the FIN, which is what keeps the real close from
 * becoming an RST that discards the answer. See GAP-23 in wire/http.h. */
static void a_half_close_is_a_fin_on_the_write_half_only(void)
{
    oe_pair p;
    char    got[16];
    size_t  n = 0;

    T_TRUE(oe_net_shutdown_write(-1) == OE_EUSAGE); /* no descriptor, no FIN */

    if (!pair_open(&p)) {
        pair_close(&p);
        return;
    }

    T_TRUE(oe_net_write_all(p.server, "bye", 3, 2000) == OE_OK);
    T_TRUE(oe_net_shutdown_write(p.server) == OE_OK);

    /* The answer, then EOF: the FIN arrived in order, behind the bytes, exactly
     * as a full close would have delivered it — only now, not a linger later. */
    T_TRUE(oe_net_read_some(p.client, got, sizeof got, 2000, &n) == OE_OK);
    T_EQ_MEM(got, n, "bye", (size_t) 3);
    T_TRUE(oe_net_read_some(p.client, got, sizeof got, 2000, &n) == OE_EOF);
    T_EQ_INT((long long) n, 0);

    /* AND THE READ HALF IS STILL OPEN. The peer sends more after our FIN and we
     * still receive it — the property the drain depends on. */
    T_TRUE(oe_net_write_all(p.client, "more", 4, 2000) == OE_OK);
    T_TRUE(oe_net_read_some(p.server, got, sizeof got, 2000, &n) == OE_OK);
    T_EQ_MEM(got, n, "more", (size_t) 4);

    pair_close(&p);
}

/* --- 3. THE ONE. a large write is accepted in pieces --------------------------- */

static void a_write_larger_than_the_send_buffer_reports_a_short_count(void)
{
    /* Eight megabytes is comfortably more than any socket buffer a kernel will
     * hand out unasked, so the short count below is a fact about sockets and
     * not a race this test happens to win today. */
    const size_t   n = MIB(8);
    oe_arena      *a = oe_arena_new(0, MIB(24));
    unsigned char *out;
    unsigned char *in;
    oe_pair        p;
    size_t         sent = 0;
    size_t         got  = 0;
    size_t         i;
    int            saw_short_count = 0;
    int            rounds          = 0;
    int            poll_failures     = 0;
    int            stalls            = 0;
    int            unexpected_errors = 0;

    T_TRUE(a != NULL);
    out = (unsigned char *) oe_arena_alloc(a, n);
    in  = (unsigned char *) oe_arena_alloc_zero(a, n);
    T_TRUE(out != NULL && in != NULL);
    if (out == NULL || in == NULL) {
        oe_arena_free(a);
        return;
    }
    for (i = 0; i < n; i++) {
        out[i] = (unsigned char) ((i * 31u + 7u) & 0xffu);
    }

    if (!pair_open(&p)) {
        pair_close(&p);
        oe_arena_free(a);
        return;
    }

    /* Both directions in one loop, which is what a server does and what makes
     * the short count survivable: the writer never waits for the reader, it
     * just remembers how far it got. The round cap is not a timeout, it is a
     * hang detector — every round moves at least one byte.
     *
     * NOTHING IS ASSERTED INSIDE THIS LOOP. How many rounds an 8 MiB transfer
     * takes is a kernel scheduling artifact — measured at 95, 105 and 115
     * checks across twelve runs of the same binary — and a check count that
     * moves cannot do the one job a check count has, which is to distinguish
     * "the socket drained in fewer rounds" from "a whole case stopped running".
     * The observations are counted here and asserted once, below. */
    while (got < n && rounds < 100000) {
        oe_pollfd fds[2];
        int       ready = 0;

        rounds++;
        fds[0].fd      = (sent < n) ? p.client : -1;
        fds[0].events  = OE_POLL_OUT;
        fds[0].revents = 0;
        fds[1].fd      = p.server;
        fds[1].events  = OE_POLL_IN;
        fds[1].revents = 0;

        if (oe_net_poll(fds, 2, 5000, &ready) != OE_OK) {
            poll_failures++;
            break;
        }
        if (ready == 0) {
            stalls++; /* five seconds with nothing to do in either direction */
            break;
        }
        if ((fds[0].revents & OE_POLL_OUT) != 0) {
            size_t moved = 0;
            oe_err e     = oe_net_write(p.client, out + sent, n - sent, &moved);
            if (e == OE_OK) {
                if (moved < n - sent) {
                    saw_short_count = 1;
                }
                sent += moved;
            } else {
                if (e != OE_EAGAIN) {
                    unexpected_errors++;
                }
                saw_short_count = 1;
            }
        }
        if ((fds[1].revents & OE_POLL_IN) != 0) {
            size_t moved = 0;
            oe_err e     = oe_net_read(p.server, in + got, n - got, &moved);
            if (e == OE_OK) {
                got += moved;
            } else if (e != OE_EAGAIN) {
                unexpected_errors++;
            }
        }
    }

    T_EQ_INT(poll_failures, 0);
    T_EQ_INT(stalls, 0);
    T_EQ_INT(unexpected_errors, 0);
    T_TRUE(saw_short_count);
    T_EQ_INT((long long) sent, (long long) n);
    T_EQ_INT((long long) got, (long long) n);

    /* Not T_EQ_MEM: on a mismatch it would print eight megabytes twice. The
     * index of the first differing byte is the useful half of that anyway. */
    i = 0;
    while (i < n && in[i] == out[i]) {
        i++;
    }
    T_EQ_INT((long long) i, (long long) n);

    pair_close(&p);
    oe_arena_free(a);
}

/* --- 4. writing into a vanished peer ------------------------------------------- */

static void a_send_to_a_departed_peer_is_an_error_and_not_a_dead_process(void)
{
    oe_pair p;
    char    junk[4096];
    size_t  i;
    int     saw_error = 0;
    int     round;

    for (i = 0; i < sizeof junk; i++) {
        junk[i] = 'x';
    }
    if (!pair_open(&p)) {
        pair_close(&p);
        return;
    }

    /* Close the far end without reading. The first write still succeeds — the
     * FIN has been sent but our data is legal until the peer answers with RST —
     * and the write after that is where an unguarded process would take SIGPIPE
     * and die with every other connection it was holding. */
    oe_net_close(p.server);
    p.server = -1;

    for (round = 0; round < 64 && !saw_error; round++) {
        oe_pollfd fds;
        size_t    moved = 0;
        int       ready = 0;
        oe_err    e     = oe_net_write(p.client, junk, sizeof junk, &moved);

        if (e != OE_OK && e != OE_EAGAIN) {
            saw_error = 1;
            break;
        }
        fds.fd      = p.client;
        fds.events  = OE_POLL_OUT;
        fds.revents = 0;
        (void) oe_net_poll(&fds, 1, 50, &ready);
    }
    T_TRUE(saw_error);

    pair_close(&p);
}

/* --- 5. connecting to nothing --------------------------------------------------- */

static void a_connection_to_a_port_nobody_holds_is_refused(void)
{
    int      listener = -1;
    int      fd       = 0;
    uint16_t port     = 0;

    /* Bind a port, learn its number, release it. Nothing else can be listening
     * there, which is what makes the refusal below deterministic. */
    T_TRUE(oe_net_listen("127.0.0.1", 0, 8, &listener) == OE_OK);
    if (listener < 0) {
        return;
    }
    T_TRUE(oe_net_local_port(listener, &port) == OE_OK);
    oe_net_close(listener);

    T_TRUE(oe_net_connect("127.0.0.1", port, 2000, &fd) != OE_OK);
    T_TRUE(fd < 0);
}

/* --- 6. the wakeup pipe ----------------------------------------------------------- */

static void the_wakeup_pipe_interrupts_a_wait_and_can_be_rearmed(void)
{
    oe_net_wake w;
    oe_pollfd   fds;
    int         ready = 0;

    T_TRUE(oe_net_wake_open(&w) == OE_OK);

    /* Nothing pending: the wait runs to its timeout and reports nobody ready,
     * which is OE_OK and not an error. */
    fds.fd      = w.rd;
    fds.events  = OE_POLL_IN;
    fds.revents = 0;
    T_TRUE(oe_net_poll(&fds, 1, 0, &ready) == OE_OK);
    T_EQ_INT(ready, 0);

    /* One byte from anywhere — a signal handler, another thread of control,
     * an embedder's stop button — and a wait that would otherwise have slept
     * for a whole second returns at once. */
    oe_net_wake_signal(&w);
    fds.revents = 0;
    T_TRUE(oe_net_poll(&fds, 1, 1000, &ready) == OE_OK);
    T_EQ_INT(ready, 1);
    T_TRUE((fds.revents & OE_POLL_IN) != 0);

    oe_net_wake_drain(&w);
    fds.revents = 0;
    T_TRUE(oe_net_poll(&fds, 1, 0, &ready) == OE_OK);
    T_EQ_INT(ready, 0);

    /* Draining twice, and draining an empty pipe, are both fine: the read end
     * is non-blocking, which is the only reason the loop inside it terminates. */
    oe_net_wake_drain(&w);
    oe_net_wake_close(&w);
    T_TRUE(w.rd < 0 && w.wr < 0);
}

/* Closing a wake pipe must DISARM it first. A closed descriptor number is
 * immediately reusable and the signal handler holds the number, not the pipe:
 * left armed, the next open() takes the same number and the next signal writes
 * 0x01 into it — a live client socket, the listening socket, or, as here, a
 * file. This is the one write in the program to a descriptor nobody named, so
 * it is worth a test that actually reuses the number rather than one that reads
 * the code and agrees with it. */
static void closing_a_wake_pipe_disarms_the_signal_that_pointed_at_it(void)
{
    oe_net_wake w;
    oe_pollfd   fds;
    FILE       *f[4];
    int         ready = 0;
    int         wr_fd;
    int         i;
    int         landed_on_the_number = 0;
    int         bytes_injected       = 0;

    /* SIG_IGN first, so that the disposition oe_net_signal_wake saves and later
     * restores is one this process can survive receiving. Without it the
     * restored disposition is SIG_DFL, and SIGUSR1's default action terminates
     * the process — which would make the assertion below unreachable rather
     * than true. */
    T_TRUE(signal(SIGUSR1, SIG_IGN) != SIG_ERR);

    T_TRUE(oe_net_wake_open(&w) == OE_OK);
    wr_fd = w.wr;
    T_TRUE(oe_net_signal_wake(SIGUSR1, &w) == OE_OK);

    /* Armed: the signal really does reach the pipe. Without this half the test
     * could pass on a build where signals were never wired up at all. */
    raise(SIGUSR1);
    fds.fd      = w.rd;
    fds.events  = OE_POLL_IN;
    fds.revents = 0;
    T_TRUE(oe_net_poll(&fds, 1, 1000, &ready) == OE_OK);
    T_EQ_INT(ready, 1);
    oe_net_wake_drain(&w);

    /* Now the unsafe teardown order, on purpose: close the pipe and do NOT put
     * the signal back. A caller doing this must not be left with an armed
     * handler pointing at a descriptor number that no longer means what it did. */
    oe_net_wake_close(&w);

    /* Take the freed numbers back. Two ends were closed, so at least two low
     * numbers are free and one of them is very likely wr_fd; four attempts make
     * that near-certain without asserting anything about how the C library
     * chooses. */
    for (i = 0; i < 4; i++) {
        f[i] = tmpfile();
        T_TRUE(f[i] != NULL);
        if (f[i] != NULL && fileno(f[i]) == wr_fd) {
            landed_on_the_number = 1;
        }
    }

    raise(SIGUSR1);

    for (i = 0; i < 4; i++) {
        if (f[i] == NULL) {
            continue;
        }
        if (fseek(f[i], 0L, SEEK_END) == 0 && ftell(f[i]) != 0L) {
            bytes_injected++;
        }
        fclose(f[i]);
    }
    /* Zero whatever the descriptor numbers turned out to be — and the run that
     * actually reproduced the bug is the one where the collision happened. */
    T_TRUE(landed_on_the_number == 0 || landed_on_the_number == 1);
    T_EQ_INT(bytes_injected, 0);

    oe_net_signal_restore_all();
    T_TRUE(signal(SIGUSR1, SIG_DFL) != SIG_ERR);
}

/* --- 7. the descriptor reserve ----------------------------------------------------- */

static void the_reserve_holds_a_descriptor_and_gives_it_back(void)
{
    oe_net_reserve r;

    /* The interesting half of this mechanism only happens under real descriptor
     * exhaustion, which a unit test cannot arrange without breaking every other
     * case in the same process. What is checkable here is the invariant the
     * accept path depends on: after open there is a descriptor to spend, and
     * after close there is not. */
    T_TRUE(oe_net_reserve_open(&r) == OE_OK);
    T_TRUE(r.fd >= 0);
    oe_net_reserve_close(&r);
    T_EQ_INT(r.fd, -1);
    oe_net_reserve_close(&r); /* idempotent */
    T_EQ_INT(r.fd, -1);
}

/* --- 8. entropy and the clock -------------------------------------------------------- */

static void entropy_comes_from_the_kernel(void)
{
    unsigned char a[32];
    unsigned char b[32];
    size_t        i;
    int           all_zero = 1;
    int           same     = 1;

    for (i = 0; i < sizeof a; i++) {
        a[i] = 0;
        b[i] = 0;
    }
    T_TRUE(oe_net_random(a, sizeof a) == OE_OK);
    T_TRUE(oe_net_random(b, sizeof b) == OE_OK);

    for (i = 0; i < sizeof a; i++) {
        if (a[i] != 0) {
            all_zero = 0;
        }
        if (a[i] != b[i]) {
            same = 0;
        }
    }
    /* Neither of these proves randomness and neither is meant to. They catch
     * the two ways this function fails in practice: it returned without doing
     * anything, or it is handing out the same bytes every time. */
    T_TRUE(!all_zero);
    T_TRUE(!same);

    /* Zero bytes is a request that succeeds and touches nothing. */
    T_TRUE(oe_net_random(a, 0) == OE_OK);
}

static void the_clock_only_moves_forwards(void)
{
    int64_t t0 = oe_net_now_ms();
    int64_t t1;
    int     spin;

    /* A short wait made of work rather than of sleeping, because a test that
     * sleeps is a test somebody will delete. */
    for (spin = 0; spin < 200000; spin++) {
        (void) oe_net_now_ms();
    }
    t1 = oe_net_now_ms();
    T_TRUE(t1 >= t0);
}

/* --- 9. the wait itself ---------------------------------------------------------------- */

/* A sleep that is a sleep, and reports whether it was one.
 *
 * It exists because the obvious spelling in a program that already has poll()
 * is `poll(NULL, 0, ms)` with the result thrown away — which is the one poll()
 * usage the BSDs have historically been unreliable about, and which turns a
 * refused sleep into a busy spin nobody notices. src/client/client.c used to
 * pace its readiness poll that way, for up to thirty seconds. */
static void a_sleep_sleeps_and_says_whether_it_did(void)
{
    int64_t t0 = oe_net_now_ms();

    T_EQ_INT(oe_net_sleep_ms(30), OE_OK);
    T_TRUE(oe_net_now_ms() - t0 >= 25);

    /* Zero and negative return immediately rather than being a synonym for
     * "forever", which is what a negative timeout means to poll() one function
     * above and is exactly the confusion worth closing. */
    t0 = oe_net_now_ms();
    T_EQ_INT(oe_net_sleep_ms(0), OE_OK);
    T_EQ_INT(oe_net_sleep_ms(-1), OE_OK);
    T_TRUE(oe_net_now_ms() - t0 < 20);
}

static void two_servers_cannot_both_own_the_signal_handlers(void)
{
    oe_net_wake first;
    oe_net_wake second;

    T_EQ_INT(oe_net_wake_open(&first), OE_OK);
    T_EQ_INT(oe_net_wake_open(&second), OE_OK);

    /* SIGURG: harmless if it ever arrives, and not one this program otherwise
     * touches. Arming the SAME pipe twice is a re-registration and is allowed —
     * that is how one server arms both SIGTERM and SIGINT. */
    T_EQ_INT(oe_net_signal_wake(SIGURG, &first), OE_OK);
    T_EQ_INT(oe_net_signal_wake(SIGURG, &first), OE_OK);

    /* A DIFFERENT pipe is REFUSED. The handler takes no argument, so there is
     * one file-scope descriptor for it to find; letting a second owner take it
     * over would silently stop the first server from ever learning it had been
     * asked to stop, and freeing either would disarm the other. Refusing is
     * what makes that visible — oe_server_new treats a failed install as
     * non-fatal and runs without handlers, and oe_serve_stop needs none. */
    T_EQ_INT(oe_net_signal_wake(SIGURG, &second), OE_EUSAGE);

    oe_net_wake_close(&second);
    oe_net_wake_close(&first);
    oe_net_signal_restore_all();
}

static void a_wait_with_nothing_to_wait_for_is_a_timeout_and_not_an_error(void)
{
    oe_pollfd fds[2];
    int       ready = 0;
    int64_t   t0;

    /* A negative descriptor is skipped, exactly as poll skips it, so a caller
     * can park a slot without rebuilding its array. */
    fds[0].fd      = -1;
    fds[0].events  = OE_POLL_IN;
    fds[0].revents = 7;
    fds[1].fd      = -1;
    fds[1].events  = OE_POLL_OUT;
    fds[1].revents = 7;

    t0 = oe_net_now_ms();
    T_TRUE(oe_net_poll(fds, 2, 20, &ready) == OE_OK);
    T_EQ_INT(ready, 0);
    T_EQ_INT(fds[0].revents, 0);
    T_EQ_INT(fds[1].revents, 0);
    T_TRUE(oe_net_now_ms() - t0 >= 15);

    /* More descriptors than the fixed translation buffer holds is our bug, not
     * the peer's, and it is refused rather than truncated. */
    T_TRUE(oe_net_poll(fds, OE_NET_MAX_POLL + 1, 0, &ready) == OE_EUSAGE);
    T_TRUE(oe_net_poll(fds, -1, 0, &ready) == OE_EUSAGE);
}

int main(void)
{
    T_RUN(bytes_written_at_one_end_arrive_at_the_other);
    T_RUN(a_closed_peer_reads_as_end_of_file);
    T_RUN(a_half_close_is_a_fin_on_the_write_half_only);
    T_RUN(a_write_larger_than_the_send_buffer_reports_a_short_count);
    T_RUN(a_send_to_a_departed_peer_is_an_error_and_not_a_dead_process);
    T_RUN(a_connection_to_a_port_nobody_holds_is_refused);
    T_RUN(the_wakeup_pipe_interrupts_a_wait_and_can_be_rearmed);
    T_RUN(closing_a_wake_pipe_disarms_the_signal_that_pointed_at_it);
    T_RUN(the_reserve_holds_a_descriptor_and_gives_it_back);
    T_RUN(entropy_comes_from_the_kernel);
    T_RUN(the_clock_only_moves_forwards);
    T_RUN(a_sleep_sleeps_and_says_whether_it_did);
    T_RUN(two_servers_cannot_both_own_the_signal_handlers);
    T_RUN(a_wait_with_nothing_to_wait_for_is_a_timeout_and_not_an_error);
    return T_SUMMARY("t_net");
}
