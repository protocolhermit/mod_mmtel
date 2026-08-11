#ifndef MM_IDENTITY_H
#define MM_IDENTITY_H
#include <stddef.h>

/* Wrap a raw identity (bare user, user@host, or an already-schemed sip:/sips:/tel: URI)
 * into a URI. domain is appended only when raw is a bare user with no scheme and no '@'.
 * No FreeSWITCH dependency — pure string logic. */
void mm_wrap_identity_uri(const char *raw, const char *domain, char *out, size_t outlen);

#endif
