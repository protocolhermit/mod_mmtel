#ifndef MM_PCV_H
#define MM_PCV_H
#include <stddef.h>

/* Build a P-Charging-Vector value (RFC 3455 / TS 24.229) for a leg mod_mmtel itself
 * originates: icid identifies this leg's own dialog (fresh per leg -- it's a new SIP
 * dialog, not a relayed one); domain is this network's own SIP domain (orig-ioi) --
 * never a literal "mmtel" token. Pure string construction, no FreeSWITCH dependency,
 * so it's unit-testable in isolation (see tests/unit/test_pcv.c). */
void mm_pcv_format(const char *icid, const char *domain, char *out, size_t len);

#endif
