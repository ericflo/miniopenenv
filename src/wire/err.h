/* err.h — one flat error enum for the whole program, and the only control-flow
 * macro in it. Not protocol; see docs/ERRORS.md.
 *
 * Fourteen values on one screen. A failure that begins as a byte in the frame
 * parser reaches the code that owes the peer an answer by being RETURNED,
 * unchanged, through every frame in between: no per-layer error types, no
 * negative errnos, no error objects, no out-parameter chains.
 *
 * Not one of these names ever reaches a socket. The vocabulary a peer sees is a
 * separate enum one layer up, on purpose — merging them would teach that our
 * implementation details are on the wire, which is the confusion this project
 * exists to end. Detail a peer IS owed travels in the caller-owned diagnostic
 * struct, which needs no memory and so still works when memory is what failed. */
#ifndef OE_WIRE_ERR_H
#define OE_WIRE_ERR_H

/* The installed public header spells this enum out a second time: a header we
 * ship must not reach into src/, and this directory must not see that header's
 * application vocabulary, so neither can include the other. The two spellings
 * are compared, value for value, by tools/check.sh (rule 9). This guard is what
 * lets one translation unit include both. */
#ifndef OE_ERR_DEFINED
#define OE_ERR_DEFINED

typedef enum {
    OE_OK = 0,
    OE_EOF,        /* peer closed cleanly between messages          */
    OE_EAGAIN,     /* would block; the loop will come back          */
    OE_ETIMEDOUT,  /* a deadline expired                            */
    OE_EIO,        /* socket error; we do not care which            */
    OE_EPROTO,     /* peer violated HTTP or RFC 6455 framing        */
    OE_EJSON,      /* bytes are not JSON                            */
    OE_EVALID,     /* valid JSON, invalid message                   */
    OE_ETOOBIG,    /* a declared length exceeded a cap in limits.h  */
    OE_ENOMEM,     /* arena budget exhausted                        */
    OE_EDEPTH,     /* JSON nesting exceeded OE_JSON_MAX_DEPTH       */
    OE_EUTF8,      /* invalid UTF-8 where UTF-8 is required         */
    OE_EENV,       /* the application callback reported failure     */
    OE_EUSAGE      /* a bug in our code or yours                    */
} oe_err;

#endif /* OE_ERR_DEFINED */

/* The identifier as text, for logs and test output. Never for a peer: a peer
 * that can distinguish OE_EJSON from OE_EVALID is a peer that has learned our
 * internals. Always returns a valid string, including for a value that is not
 * in the enum, because a logger must not be the thing that crashes. */
const char *oe_err_name(oe_err e);

/* OE_TRY is the one control-flow macro in the codebase and it is legal ONLY
 * under src/wire/ (tools/check.sh decides this). Down here the error checks
 * outnumber the logic and explicit `if`s bury the grammar being parsed. One
 * layer up, in src/proto/, every branch IS protocol semantics, and a branch
 * hidden inside a macro is a lesson hidden inside a macro.
 *
 * There is no `goto cleanup` for it to expand into: the arena owns every
 * allocation a function makes, so `return err;` is always complete cleanup. */
#define OE_TRY(expr)                        \
    do {                                    \
        oe_err oe_try_err_ = (expr);        \
        if (oe_try_err_ != OE_OK) {         \
            return oe_try_err_;             \
        }                                   \
    } while (0)

#endif /* OE_WIRE_ERR_H */
