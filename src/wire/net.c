/* net.c — THE ONE FILE WITH #ifdefs. Not protocol; see docs/PORTING.md.
 *
 * Everything the operating system disagrees with itself about is here, and it
 * amounts to less than a screen: how to suppress SIGPIPE, and how to ask for
 * entropy. Everything else below is plain POSIX, spelled the portable way even
 * where a shorter Linux-only spelling exists — accept() followed by two fcntl
 * calls rather than accept4(), because one extra system call per connection is
 * not worth a second version of this file.
 *
 * The feature-test macro is defined HERE and not in the Makefile. In CFLAGS it
 * works right up until somebody vendors this directory into a project with
 * flags of their own, at which point <netdb.h> quietly stops declaring
 * getaddrinfo and the build fails in a way that reads like our bug. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "wire/net.h"

#include "wire/bytes.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* --- the SIGPIPE decision, which is the whole portability story -------------
 * Writing to a socket whose peer has gone raises SIGPIPE, and the default
 * disposition of SIGPIPE is to terminate the process. One RST from one peer
 * would otherwise end every other connection this server is holding.
 *
 * The process-wide answer, signal(SIGPIPE, SIG_IGN), is not available to us:
 * this code is meant to be embedded, and a library that changes a signal
 * disposition its caller never mentioned has taken something it was not
 * offered. So it is suppressed one call or one socket at a time:
 *
 *   MSG_NOSIGNAL   a send() flag.        Linux, and POSIX.1-2008 generally.
 *   SO_NOSIGPIPE   a socket option.      macOS and the BSDs.
 *
 * These are detected by name rather than by platform, because the question is
 * which one exists and not which vendor shipped it. A target with neither is a
 * target where this cannot be done safely, and that is a porting decision for a
 * person, not a default for a compiler to pick. */
#if defined(MSG_NOSIGNAL)
#define OE_SEND_FLAGS MSG_NOSIGNAL
#else
#define OE_SEND_FLAGS 0
#endif

#if !defined(MSG_NOSIGNAL) && !defined(SO_NOSIGPIPE)
#error "this target offers neither MSG_NOSIGNAL nor SO_NOSIGPIPE; a per-send \
SIGPIPE guard is required and a process-wide one is not an acceptable \
substitute. See docs/PORTING.md."
#endif

/* --- small shared helpers ------------------------------------------------ */

/* EAGAIN and EWOULDBLOCK are the same number on Linux and different numbers on
 * some others, so both are always tested. Asking the question in one place also
 * keeps the four call sites below down to one line each. */
static bool oe_would_block(int e)
{
    return e == EAGAIN || e == EWOULDBLOCK;
}

/* SAFETY: read() and write() take a size_t but return a signed ssize_t, and a
 * transfer larger than SSIZE_MAX is undefined behaviour rather than an error.
 * Our own caps make this unreachable; it is here because "unreachable" is a
 * property of today's callers and this is a property of the function. */
static size_t oe_clamp_iolen(size_t n)
{
    const size_t max = (size_t) SSIZE_MAX;
    return (n > max) ? max : n;
}

int64_t oe_net_now_ms(void)
{
    struct timespec ts;

    /* CLOCK_MONOTONIC and not the wall clock: an operator setting the system
     * time backwards by an hour must not extend every timeout in the program
     * by an hour. The fallback exists because a clock read has no sensible
     * failure behaviour, and a deadline computed from a clock that always
     * answers zero would never expire. */
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0
        && clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0;
    }
    return (int64_t) ts.tv_sec * 1000 + (int64_t) ts.tv_nsec / 1000000;
}

/* A deadline of -1 means "no deadline" and stays -1 forever. */
static int64_t oe_deadline_from(int timeout_ms)
{
    return (timeout_ms < 0) ? -1 : oe_net_now_ms() + (int64_t) timeout_ms;
}

static int oe_remaining_ms(int64_t deadline)
{
    int64_t left;

    if (deadline < 0) {
        return -1;
    }
    left = deadline - oe_net_now_ms();
    if (left < 0) {
        left = 0;
    }
    if (left > (int64_t) INT_MAX) {
        left = INT_MAX;
    }
    return (int) left;
}

/* Non-blocking is the property the entire I/O design rests on; close-on-exec is
 * the one that stops a descriptor from turning up inside somebody's subprocess.
 * Both are set with fcntl on a descriptor that already exists, rather than with
 * the Linux-only atomic forms (accept4, SOCK_CLOEXEC, pipe2), so that this file
 * says the same thing on every target. The race those forms close needs a fork
 * between the two calls, and this program never forks. */
static oe_err oe_set_nonblock_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);

    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        return OE_EIO;
    }
    fl = fcntl(fd, F_GETFD, 0);
    if (fl < 0 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) < 0) {
        return OE_EIO;
    }
    return OE_OK;
}

/* Everything an accepted or connected stream socket needs before anybody is
 * allowed to write to it. */
static oe_err oe_prepare_stream(int fd)
{
    int on = 1;

    if (oe_set_nonblock_cloexec(fd) != OE_OK) {
        return OE_EIO;
    }
#if defined(SO_NOSIGPIPE)
    /* The macOS and BSD half of the SIGPIPE decision. Set once per socket
     * instead of once per send; the effect is identical. */
    (void) setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, (socklen_t) sizeof on);
#endif
    /* This protocol is a sequence of small messages, each one an answer
     * somebody is waiting for. Nagle's algorithm exists to coalesce small
     * writes from a program that has more to say, and holds each of ours for up
     * to 40 ms waiting for company that never comes. A failure here costs
     * latency and nothing else, so it is not worth refusing the connection. */
    (void) setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, (socklen_t) sizeof on);

    /* THE OTHER HALF OF "HOW DOES A CONNECTION END", and the half nothing above
     * this layer can supply. A peer that closes politely sends FIN and every
     * timeout in this program is about a peer that is merely SLOW. A peer whose
     * machine loses power, or whose NAT entry is dropped, sends nothing at all
     * — and to TCP a silent connection is indistinguishable from a healthy idle
     * one, so without this the kernel holds the socket open forever and the
     * slot with it. The application-level deadlines in src/server/conn.c cover a
     * server; a client blocked in oe_net_read_some has only this. Best effort:
     * the intervals are the system's (Linux defaults to two hours before the
     * first probe), which is why it is a backstop and not the mechanism. */
#if defined(SO_KEEPALIVE)
    (void) setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, (socklen_t) sizeof on);
#endif
    return OE_OK;
}

/* getaddrinfo wants the port as text and there is no formatter in this program
 * yet — and there would be no sprintf in it if there were. Six bytes hold
 * "65535" and its terminator. */
static void oe_port_to_text(uint16_t port, char *out)
{
    char   tmp[6];
    size_t n = 0;
    size_t i;

    if (port == 0) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (port != 0) {
        tmp[n++] = (char) ('0' + (port % 10));
        port     = (uint16_t) (port / 10);
    }
    for (i = 0; i < n; i++) {
        out[i] = tmp[n - 1 - i];
    }
    out[n] = '\0';
}

/* --- listening ----------------------------------------------------------- */

oe_err oe_net_listen(const char *host, uint16_t port, int backlog, int *out_fd)
{
    struct addrinfo  hints;
    struct addrinfo *list = NULL;
    struct addrinfo *ai;
    char             service[6];
    int              fd   = -1;
    int              on   = 1;

    *out_fd = -1;
    if (backlog <= 0) {
        backlog = OE_MAX_CONNECTIONS;
    }
    oe_port_to_text(port, service);

    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_UNSPEC; /* whatever the host string turns out to be */
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_PASSIVE | AI_NUMERICSERV;
    if (getaddrinfo(host, service, &hints, &list) != 0) {
        return OE_EIO;
    }

    for (ai = list; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        /* Without this, restarting the server inside the two-minute TIME_WAIT
         * window left by the connections the previous one was serving fails
         * with "address already in use". Note what is NOT here: SO_REUSEPORT,
         * which lets an unrelated process bind the same port and quietly take
         * half the traffic. */
        (void) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, (socklen_t) sizeof on);

        if (oe_set_nonblock_cloexec(fd) == OE_OK
            && bind(fd, ai->ai_addr, ai->ai_addrlen) == 0
            && listen(fd, backlog) == 0) {
            break;
        }
        /* Keep errno from the call that failed, not from the cleanup. */
        {
            int saved = errno;
            oe_net_close(fd);
            errno = saved;
        }
        fd = -1;
    }
    /* `freeaddrinfo` is a library call and may set errno for reasons of its
     * own, so the one this function's caller cares about is carried across it
     * by hand. `oe_net_listen_why` is what reads it. */
    {
        int saved = errno;
        freeaddrinfo(list);
        errno = saved;
    }

    if (fd < 0) {
        return OE_EIO;
    }
    *out_fd = fd;
    return OE_OK;
}

const char *oe_net_listen_why(void)
{
    /* The four that a person can act on, and a fallback for everything else.
     * Deliberately not strerror(): its text is locale-dependent and its return
     * is not required to be thread-safe, and a diagnostic that varies with the
     * environment is a diagnostic nobody can grep for in a bug report. */
    switch (errno) {
    case EADDRINUSE:
        return "address already in use";
    case EACCES:
        return "permission denied (a port below 1024 needs privilege)";
    case EADDRNOTAVAIL:
        return "that address is not one of this machine's";
    case EAFNOSUPPORT:
        return "that address family is not available here";
    default:
        return "the socket could not be bound";
    }
}

oe_err oe_net_local_port(int fd, uint16_t *out_port)
{
    struct sockaddr_storage ss;
    socklen_t               len = (socklen_t) sizeof ss;

    *out_port = 0;
    memset(&ss, 0, sizeof ss);
    if (getsockname(fd, (struct sockaddr *) &ss, &len) != 0) {
        return OE_EIO;
    }
    /* The port sits in the address in network byte order, which is big-endian,
     * which is what wire/bytes.h already reads without help from <arpa/inet.h>
     * and without assuming anything about this machine. */
    if (ss.ss_family == AF_INET) {
        struct sockaddr_in *v4 = (struct sockaddr_in *) &ss;
        *out_port = oe_rd_be16((const unsigned char *) &v4->sin_port);
        return OE_OK;
    }
    if (ss.ss_family == AF_INET6) {
        struct sockaddr_in6 *v6 = (struct sockaddr_in6 *) &ss;
        *out_port = oe_rd_be16((const unsigned char *) &v6->sin6_port);
        return OE_OK;
    }
    return OE_EIO;
}

/* --- the descriptor reserve ---------------------------------------------- */

oe_err oe_net_reserve_open(oe_net_reserve *r)
{
    /* Any descriptor would do; this one is chosen because opening it cannot
     * fail for a reason that is interesting, and holding it open costs nothing
     * anywhere in the system. */
    r->fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    return (r->fd < 0) ? OE_EIO : OE_OK;
}

void oe_net_reserve_close(oe_net_reserve *r)
{
    if (r->fd >= 0) {
        oe_net_close(r->fd);
        r->fd = -1;
    }
}

/* Descriptor exhaustion, handled: spend the reserve on taking the pending
 * connection off the queue and immediately dropping it, then take the reserve
 * back. The peer learns at once that it is not being served; the listening
 * socket stops being readable; the loop goes back to sleep instead of spinning.
 * The connection is refused either way — the difference is whether refusing it
 * costs the server 100% of a core for as long as the pressure lasts. */
static oe_err oe_accept_under_pressure(int listen_fd, oe_net_reserve *spare,
                                       bool *out_backoff)
{
    int victim;

    if (spare == NULL || spare->fd < 0) {
        /* No reserve, so nothing can be spent and nothing comes off the queue.
         * The listening socket stays readable and the next accept fails
         * identically, so this is the spin the whole reserve exists to prevent
         * — and the caller is told, because it is the only one that can now do
         * anything about it. Measured, with the reserve denied by an LD_PRELOAD
         * shim: 398 CPU ticks in 4 s, one full core, and not one log line. */
        *out_backoff = true;
        return OE_EAGAIN;
    }
    oe_net_reserve_close(spare);

    victim = accept(listen_fd, NULL, NULL);
    if (victim >= 0) {
        oe_net_close(victim);
    }
    /* If reopening fails the reserve stays spent, and the next exhaustion is
     * merely survived rather than handled. That is worth no error path here:
     * the caller asked to accept a connection, and there is still none to give
     * it either way. */
    (void) oe_net_reserve_open(spare);
    return OE_EAGAIN;
}

oe_err oe_net_accept(int listen_fd, oe_net_reserve *spare, int *out_fd,
                     bool *out_backoff)
{
    bool ignored = false;

    if (out_backoff == NULL) {
        out_backoff = &ignored;
    }
    *out_backoff = false;
    *out_fd      = -1;
    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);

        if (fd >= 0) {
            if (oe_prepare_stream(fd) != OE_OK) {
                /* THIS one dequeued: the connection is off the queue and the
                 * descriptor is being released here. The queue moved, so the
                 * caller's retry makes progress. */
                oe_net_close(fd);
                return OE_EIO;
            }
            *out_fd = fd;
            return OE_OK;
        }
        if (errno == EINTR) {
            continue;
        }
        if (oe_would_block(errno)) {
            return OE_EAGAIN;
        }
        if (errno == EMFILE || errno == ENFILE) {
            return oe_accept_under_pressure(listen_fd, spare, out_backoff);
        }
        /* The peer hung up between the handshake and our accept, or the
         * connection failed on its way in. Neither says anything about the
         * listening socket, and there may well be a good connection queued
         * behind it, so this is a retry and not a failure. The loop still
         * terminates: the queue is finite and drains to OE_EAGAIN. */
        if (errno == ECONNABORTED || errno == EPROTO) {
            continue;
        }
        /* AND THIS ONE DEQUEUED NOTHING. ENOBUFS and ENOMEM are what a
         * memory-capped container produces under pressure; EPERM is what a
         * firewall hook produces. All three leave the connection sitting on the
         * queue, so the listening socket stays readable and an immediate retry
         * fails identically — which is a livelock and not an error, and is why
         * the caller is told rather than left to infer it from OE_EIO.
         * Measured with an LD_PRELOAD shim returning ENOBUFS: before this line
         * existed, 309 CPU ticks in 3 s, `GET /health` answered nothing at all,
         * and the once-per-iteration log line grew stderr by 560.9 MB in 4 s. */
        *out_backoff = true;
        return OE_EIO;
    }
}

/* --- connecting ---------------------------------------------------------- */

/* One address, one attempt, inside whatever is left of the caller's budget. */
static oe_err oe_connect_one(struct addrinfo *ai, int64_t deadline, int *out_fd)
{
    oe_pollfd p;
    int       ready = 0;
    int       soerr = 0;
    socklen_t len   = (socklen_t) sizeof soerr;
    int       fd    = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);

    if (fd < 0) {
        return OE_EIO;
    }
    if (oe_prepare_stream(fd) != OE_OK) {
        oe_net_close(fd);
        return OE_EIO;
    }

    if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
        *out_fd = fd;
        return OE_OK;
    }
    /* EINTR here does NOT mean "try again": POSIX says the connection attempt
     * is already under way, and calling connect a second time is an error on
     * most systems. It joins EINPROGRESS in meaning "wait for writability". */
    if (errno != EINPROGRESS && errno != EINTR) {
        oe_net_close(fd);
        return OE_EIO;
    }

    p.fd      = fd;
    p.events  = OE_POLL_OUT;
    p.revents = 0;
    if (oe_net_poll(&p, 1, oe_remaining_ms(deadline), &ready) != OE_OK) {
        oe_net_close(fd);
        return OE_EIO;
    }
    if (ready == 0) {
        oe_net_close(fd);
        return OE_ETIMEDOUT;
    }
    /* Writability alone does not mean success — a refused connection is
     * writable too. The verdict is in SO_ERROR, and reading it is the step
     * that is easy to leave out and impossible to notice leaving out, because
     * the failure looks like a connection that answers nothing. */
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) != 0 || soerr != 0) {
        oe_net_close(fd);
        errno = soerr;
        return OE_EIO;
    }
    *out_fd = fd;
    return OE_OK;
}

oe_err oe_net_connect(const char *host, uint16_t port, int timeout_ms, int *out_fd)
{
    struct addrinfo  hints;
    struct addrinfo *list = NULL;
    struct addrinfo *ai;
    char             service[6];
    int64_t          deadline = oe_deadline_from(timeout_ms);
    oe_err           last     = OE_EIO;

    *out_fd = -1;
    oe_port_to_text(port, service);

    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_NUMERICSERV;
    if (getaddrinfo(host, service, &hints, &list) != 0) {
        return OE_EIO;
    }

    /* A name can resolve to several addresses and the first one can be dead.
     * Each attempt shares the one deadline, so a caller that asked for two
     * seconds waits two seconds in total and not two seconds per address. */
    for (ai = list; ai != NULL; ai = ai->ai_next) {
        last = oe_connect_one(ai, deadline, out_fd);
        if (last == OE_OK || last == OE_ETIMEDOUT) {
            break;
        }
        if (deadline >= 0 && oe_remaining_ms(deadline) == 0) {
            last = OE_ETIMEDOUT;
            break;
        }
    }
    freeaddrinfo(list);
    return last;
}

/* --- moving bytes -------------------------------------------------------- */

oe_err oe_net_read(int fd, void *buf, size_t cap, size_t *out_n)
{
    *out_n = 0;
    if (cap == 0) {
        return OE_EUSAGE;
    }
    cap = oe_clamp_iolen(cap);
    for (;;) {
        ssize_t r = recv(fd, buf, cap, 0);

        if (r > 0) {
            *out_n = (size_t) r;
            return OE_OK;
        }
        if (r == 0) {
            return OE_EOF; /* orderly shutdown by the peer */
        }
        if (errno == EINTR) {
            continue;
        }
        if (oe_would_block(errno)) {
            return OE_EAGAIN;
        }
        return OE_EIO;
    }
}

oe_err oe_net_write(int fd, const void *buf, size_t n, size_t *out_n)
{
    *out_n = 0;
    if (n == 0) {
        return OE_OK;
    }
    n = oe_clamp_iolen(n);
    for (;;) {
        ssize_t w = send(fd, buf, n, OE_SEND_FLAGS);

        if (w > 0) {
            /* The interesting line in this file. A short count is the normal
             * behaviour of a socket whose send buffer is nearly full, it is not
             * signalled in any other way, and a caller that assumes n bytes
             * went out has silently truncated its own message. */
            *out_n = (size_t) w;
            return OE_OK;
        }
        if (w == 0) {
            /* Not a documented outcome for a non-empty buffer. Reporting it as
             * would-block keeps a drain loop from turning it into a spin. */
            return OE_EAGAIN;
        }
        if (errno == EINTR) {
            continue;
        }
        if (oe_would_block(errno)) {
            return OE_EAGAIN;
        }
        /* EPIPE arrives here rather than as a signal, which is the entire
         * purpose of MSG_NOSIGNAL / SO_NOSIGPIPE above. */
        return OE_EIO;
    }
}

oe_err oe_net_write_all(int fd, const void *buf, size_t n, int timeout_ms)
{
    const unsigned char *p        = (const unsigned char *) buf;
    int64_t              deadline = oe_deadline_from(timeout_ms);
    size_t               off      = 0;

    while (off < n) {
        oe_pollfd fds;
        size_t    moved = 0;
        int       ready = 0;
        oe_err    e     = oe_net_write(fd, p + off, n - off, &moved);

        if (e == OE_OK) {
            off += moved;
            continue;
        }
        if (e != OE_EAGAIN) {
            return e;
        }
        fds.fd      = fd;
        fds.events  = OE_POLL_OUT;
        fds.revents = 0;
        e           = oe_net_poll(&fds, 1, oe_remaining_ms(deadline), &ready);
        if (e != OE_OK) {
            return e;
        }
        if (ready == 0) {
            return OE_ETIMEDOUT;
        }
    }
    return OE_OK;
}

oe_err oe_net_read_some(int fd, void *buf, size_t cap, int timeout_ms, size_t *out_n)
{
    int64_t deadline = oe_deadline_from(timeout_ms);

    *out_n = 0;
    for (;;) {
        oe_pollfd fds;
        int       ready = 0;
        oe_err    e     = oe_net_read(fd, buf, cap, out_n);

        if (e != OE_EAGAIN) {
            return e;
        }
        fds.fd      = fd;
        fds.events  = OE_POLL_IN;
        fds.revents = 0;
        e           = oe_net_poll(&fds, 1, oe_remaining_ms(deadline), &ready);
        if (e != OE_OK) {
            return e;
        }
        if (ready == 0) {
            return OE_ETIMEDOUT;
        }
    }
}

oe_err oe_net_shutdown_write(int fd)
{
    if (fd < 0) {
        return OE_EUSAGE;
    }
    /* SHUT_WR and not close(): this sends the FIN the peer is waiting for while
     * leaving the read half open, so the drain in src/server/conn.c can still
     * empty the receive queue before the real close. A half-close is a control
     * segment, so it neither blocks nor raises SIGPIPE and needs no per-call
     * guard; a peer that has already reset the connection is the only failure,
     * and OE_EIO is all the one caller wants to hear about it. */
    if (shutdown(fd, SHUT_WR) != 0) {
        return OE_EIO;
    }
    return OE_OK;
}

void oe_net_close(int fd)
{
    if (fd >= 0) {
        /* Called once, deliberately. On Linux the descriptor has already been
         * released when close reports EINTR, so the retry that looks like
         * diligence here closes whichever descriptor was handed out next. */
        (void) close(fd);
    }
}

/* --- waiting ------------------------------------------------------------- */

/* The two translations, written once and used three times: twice by the loop
 * below, and once by a caller that runs its own loop and therefore needs the
 * platform's own bits. Keeping them here is what lets docs/PORTING.md say that
 * moving this program means rewriting one file. */
int oe_net_poll_events(int oe_flags)
{
    int ev = 0;

    if ((oe_flags & OE_POLL_IN) != 0) {
        ev |= POLLIN;
    }
    if ((oe_flags & OE_POLL_OUT) != 0) {
        ev |= POLLOUT;
    }
    return ev;
}

int oe_net_poll_revents(int platform_bits)
{
    int rv = 0;

    if ((platform_bits & POLLIN) != 0) {
        rv |= OE_POLL_IN;
    }
    if ((platform_bits & POLLOUT) != 0) {
        rv |= OE_POLL_OUT;
    }
    /* POLLNVAL means the descriptor is not open — a mistake on our side,
     * reported as an error on that slot rather than quietly ignored, because a
     * closed descriptor that keeps being polled is a loop that never makes
     * progress. */
    if ((platform_bits & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        rv |= OE_POLL_ERR;
    }
    return rv;
}

oe_err oe_net_poll(oe_pollfd *fds, int n, int timeout_ms, int *out_ready)
{
    /* Fixed size, on the stack, checked against n below: the number of sockets
     * a peer can cause us to watch is exactly the sort of quantity that must
     * not become an array bound. */
    struct pollfd p[OE_NET_MAX_POLL];
    int64_t       deadline = oe_deadline_from(timeout_ms);
    int           i;

    *out_ready = 0;
    if (n < 0 || n > OE_NET_MAX_POLL) {
        return OE_EUSAGE;
    }
    for (i = 0; i < n; i++) {
        p[i].fd        = fds[i].fd;
        p[i].events    = (short) oe_net_poll_events(fds[i].events);
        p[i].revents   = 0;
        fds[i].revents = 0;
    }

    for (;;) {
        int r = poll(p, (nfds_t) n, oe_remaining_ms(deadline));

        if (r < 0) {
            if (errno == EINTR) {
                /* Recomputed from the deadline, never restarted from the
                 * original timeout: a program taking a signal every second
                 * would otherwise wait forever in five-second increments. */
                if (deadline >= 0 && oe_remaining_ms(deadline) == 0) {
                    return OE_OK; /* interrupted exactly at the deadline */
                }
                continue;
            }
            return OE_EIO;
        }
        for (i = 0; i < n; i++) {
            fds[i].revents = oe_net_poll_revents(p[i].revents);
        }
        *out_ready = r;
        return OE_OK;
    }
}

oe_err oe_net_sleep_ms(int ms)
{
    struct timespec want;

    if (ms <= 0) {
        return OE_OK;
    }
    want.tv_sec  = (time_t) (ms / 1000);
    want.tv_nsec = (long) (ms % 1000) * 1000000L;

    for (;;) {
        struct timespec left;

        /* EINTR hands back the REMAINDER, and sleeping it out is what makes
         * this a sleep rather than a suggestion: a caller using it to pace a
         * retry loop must not have its pause silently deleted by an unrelated
         * signal. Every other errno is EINVAL on a nanosecond field this
         * function computed itself, so it cannot happen and is still reported
         * rather than looped on. */
        left.tv_sec  = 0;
        left.tv_nsec = 0;
        if (nanosleep(&want, &left) == 0) {
            return OE_OK;
        }
        if (errno != EINTR) {
            return OE_EIO;
        }
        want = left;
        if (want.tv_sec == 0 && want.tv_nsec == 0) {
            return OE_OK;
        }
    }
}

/* --- the wakeup pipe ----------------------------------------------------- */

oe_err oe_net_wake_open(oe_net_wake *w)
{
    int p[2];

    w->rd = -1;
    w->wr = -1;
    if (pipe(p) != 0) {
        return OE_EIO;
    }
    /* Both ends non-blocking. The read end because it is polled like any other
     * descriptor; the write end because a signal handler must never block, and
     * a full pipe means a wakeup is already pending anyway. */
    if (oe_set_nonblock_cloexec(p[0]) != OE_OK
        || oe_set_nonblock_cloexec(p[1]) != OE_OK) {
        oe_net_close(p[0]);
        oe_net_close(p[1]);
        return OE_EIO;
    }
    w->rd = p[0];
    w->wr = p[1];
    return OE_OK;
}

void oe_net_wake_signal(const oe_net_wake *w)
{
    unsigned char byte = 1;
    ssize_t       r;
    int           saved;

    if (w == NULL || w->wr < 0) {
        return;
    }
    /* Async-signal-safe, and it has to be: write is on the list in POSIX
     * 2.4.3, the errno save and restore keeps the interrupted code's errno
     * intact, and a failed write needs no handling because the only failure
     * that can happen is a pipe already holding a wakeup. */
    saved = errno;
    r     = write(w->wr, &byte, 1);
    (void) r;
    errno = saved;
}

void oe_net_wake_drain(const oe_net_wake *w)
{
    unsigned char scratch[64];

    if (w == NULL || w->rd < 0) {
        return;
    }
    for (;;) {
        ssize_t r = read(w->rd, scratch, sizeof scratch);
        if (r > 0) {
            continue;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        return;
    }
}

/* The descriptor the signal handler in the next section writes to. It is
 * defined HERE, above the section that uses it, because the function below has
 * to be able to disarm it — see the SAFETY note there, which is the reason this
 * variable is not tucked away with its handler. */
static volatile sig_atomic_t oe_wake_fd = -1;

void oe_net_wake_close(oe_net_wake *w)
{
    /* SAFETY: DISARM BEFORE CLOSING. A closed descriptor number is immediately
     * reusable, and the signal handler holds the number, not the pipe. Left
     * armed, the next open() or accept() takes the same number and the next
     * SIGTERM writes 0x01 into it — reproduced: `wake write-end fd = 4 / newly
     * opened fd = 4 (SAME NUMBER) / bytes injected by the handler: 1`. In a
     * server that number is overwhelmingly likely to be a live client socket,
     * so a shutdown signal would put a stray byte into a WebSocket stream (the
     * peer reads it as a continuation-frame header and hangs up with 1002), or
     * into the listening socket, or into a log file. It is the one write in the
     * program to a descriptor nobody named.
     *
     * The natural teardown order — close the pipe you opened, then put the
     * signal dispositions back — is the unsafe one, so this function refuses to
     * depend on the order: it disarms, and if this pipe was the armed one it
     * also restores the dispositions, which is what makes "there is no window"
     * a property of the code rather than of the caller's discipline. */
    if (w == NULL) {
        return;
    }
    if (w->wr >= 0 && (int) oe_wake_fd == w->wr) {
        oe_wake_fd = -1;
        oe_net_signal_restore_all();
    }
    oe_net_close(w->rd);
    oe_net_close(w->wr);
    w->rd = -1;
    w->wr = -1;
}

/* --- signals ----------------------------------------------------------------
 * The two file-scope variables in this program, and they exist because a signal
 * handler takes no argument: there is no way to hand it a pipe except through
 * storage it can find on its own. sig_atomic_t and volatile are what the
 * language offers for a value written by ordinary code and read by a handler
 * that can arrive between any two machine instructions. (`oe_wake_fd` is the
 * other one, defined a few lines above so that oe_net_wake_close can disarm
 * it.) */
#define OE_NET_MAX_SIGNALS 4

static struct {
    struct sigaction prev;
    int              signo;
    bool             used;
} oe_sig_slots[OE_NET_MAX_SIGNALS];

static void oe_sig_to_pipe(int signo)
{
    unsigned char byte = 1;
    int           fd   = (int) oe_wake_fd;
    int           saved;

    (void) signo;
    if (fd < 0) {
        return;
    }
    saved = errno;
    {
        ssize_t r = write(fd, &byte, 1);
        (void) r;
    }
    errno = saved;
}

oe_err oe_net_signal_wake(int signo, const oe_net_wake *w)
{
    struct sigaction sa;
    int              i;
    int              slot = -1;

    if (w == NULL || w->wr < 0) {
        return OE_EUSAGE;
    }
    /* SAFETY: ONE ARMED PIPE PER PROCESS, AND THE SECOND CALLER IS REFUSED
     * RATHER THAN QUIETLY SERVED. A signal handler takes no argument, so there
     * is exactly one `oe_wake_fd` and whichever server armed last would own
     * every SIGTERM — the first server would then never learn it had been asked
     * to stop, and worse, freeing either one restores every disposition and
     * disarms the other. Refusing here is what makes that visible: oe_server_new
     * treats a failed install as non-fatal, so a second server in the same
     * process simply runs without handlers and its embedder can still call
     * oe_serve_stop(), which needs no signal at all. The alternative — taking
     * over silently — is a program that appears to work and ignores a signal. */
    if (oe_wake_fd >= 0 && (int) oe_wake_fd != w->wr) {
        return OE_EUSAGE;
    }
    for (i = 0; i < OE_NET_MAX_SIGNALS; i++) {
        if (oe_sig_slots[i].used && oe_sig_slots[i].signo == signo) {
            slot = i; /* re-registering the same signal keeps the first saved
                       * disposition, which is the one that was really there */
            break;
        }
        if (!oe_sig_slots[i].used && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        return OE_EUSAGE;
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = oe_sig_to_pipe;
    sigemptyset(&sa.sa_mask);
    /* No SA_RESTART. Every blocking wait in this program is a poll, which is
     * not restarted by that flag on Linux in any case, and every other call
     * here retries EINTR itself — so an interruption costs one retry and the
     * byte is still in the pipe when the loop comes back to it. Nothing is
     * lost either way, and saying so out loud is cheaper than a flag whose
     * behaviour differs between systems. */
    sa.sa_flags = 0;

    /* SAFETY: the global is restored if sigaction fails. Assigning it first and
     * leaving it assigned on the failure path is the same misdirected-write bug
     * oe_net_wake_close guards against, reached the other way round: the first
     * pipe's handler would still be installed and would now be writing into the
     * second pipe. */
    {
        sig_atomic_t prev_wake = oe_wake_fd;

        oe_wake_fd = (sig_atomic_t) w->wr;
        if (sigaction(signo, &sa, oe_sig_slots[slot].used
                                      ? NULL
                                      : &oe_sig_slots[slot].prev)
            != 0) {
            oe_wake_fd = prev_wake;
            return OE_EIO;
        }
    }
    oe_sig_slots[slot].signo = signo;
    oe_sig_slots[slot].used  = true;
    return OE_OK;
}

void oe_net_signal_restore_all(void)
{
    int i;

    /* Put back exactly what was there. An embedder who had a termination
     * handler of their own before calling us still has it afterwards. */
    for (i = 0; i < OE_NET_MAX_SIGNALS; i++) {
        if (oe_sig_slots[i].used) {
            (void) sigaction(oe_sig_slots[i].signo, &oe_sig_slots[i].prev, NULL);
            oe_sig_slots[i].used = false;
        }
    }
    oe_wake_fd = -1;
}

/* --- entropy ------------------------------------------------------------- */

oe_err oe_net_random(void *out, size_t n)
{
    unsigned char *p   = (unsigned char *) out;
    size_t         got = 0;
    int            fd;

    if (n == 0) {
        return OE_OK;
    }
    /* SAFETY: zeroed first, so that a caller who ignores the return value gets
     * a conspicuously wrong value instead of an interesting one assembled from
     * whatever the stack happened to be holding. */
    memset(p, 0, n);

    /* /dev/urandom rather than a syscall wrapper: getrandom and getentropy are
     * spelled differently on every system that has them, are missing on older
     * kernels, and would each need a conditional of their own. This is one line
     * and it is correct everywhere. The cost is three system calls per request,
     * paid a few times per connection. */
    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return OE_EIO;
    }
    while (got < n) {
        ssize_t r = read(fd, p + got, oe_clamp_iolen(n - got));

        if (r > 0) {
            got += (size_t) r;
            continue;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        /* No fallback, by design. A key that is not unpredictable is not a key,
         * and a program that quietly substitutes one for the other is worse
         * than a program that stops. */
        oe_net_close(fd);
        memset(p, 0, n);
        return OE_EIO;
    }
    oe_net_close(fd);
    return OE_OK;
}
