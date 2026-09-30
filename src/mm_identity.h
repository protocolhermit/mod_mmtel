#ifndef MM_IDENTITY_H
#define MM_IDENTITY_H
#include <stddef.h>

/* Wrap a raw identity (bare user, user@host, or an already-schemed sip:/sips:/tel: URI)
 * into a URI. domain is appended only when raw is a bare user with no scheme and no '@'.
 * No FreeSWITCH dependency — pure string logic. */
void mm_wrap_identity_uri(const char *raw, const char *domain, char *out, size_t outlen);

/* Format the ATIS/3GPP outbound R-URI splice: <dialled-DN>;rn=<rn>;npdi.
 * No FreeSWITCH dependency — pure string logic. */
void mm_resolve_splice_ruri(const char *dialed_dn, const char *rn, char *out, size_t outlen);

#endif
