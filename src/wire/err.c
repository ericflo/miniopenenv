/* err.c — the fourteen error names as text. Not protocol; see docs/TOUR.md. */

#include "wire/err.h"

/* One switch, no table: -Wswitch-enum then makes the compiler name any value
 * someone adds to the enum and forgets here. A lookup array indexed by the enum
 * would compile silently and return garbage for the new value, which is exactly
 * the failure a logger must not have. */
const char *oe_err_name(oe_err e)
{
    switch (e) {
    case OE_OK:        return "OE_OK";
    case OE_EOF:       return "OE_EOF";
    case OE_EAGAIN:    return "OE_EAGAIN";
    case OE_ETIMEDOUT: return "OE_ETIMEDOUT";
    case OE_EIO:       return "OE_EIO";
    case OE_EPROTO:    return "OE_EPROTO";
    case OE_EJSON:     return "OE_EJSON";
    case OE_EVALID:    return "OE_EVALID";
    case OE_ETOOBIG:   return "OE_ETOOBIG";
    case OE_ENOMEM:    return "OE_ENOMEM";
    case OE_EDEPTH:    return "OE_EDEPTH";
    case OE_EUTF8:     return "OE_EUTF8";
    case OE_EENV:      return "OE_EENV";
    case OE_EUSAGE:    return "OE_EUSAGE";
    }
    return "OE_E?";   /* a value from outside the enum: still a valid string */
}
