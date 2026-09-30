#include "mm_identity.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* Must check for an existing tel: scheme before falling back to "no '@' means bare user":
 * a tel: URI legitimately has no '@', and PAI/Request-URI on PSTN-interworked calls commonly
 * arrive as bare tel: (no angle brackets). Getting this wrong double-wraps it as
 * "sip:tel:+1234@domain". */
void mm_wrap_identity_uri(const char *raw, const char *domain, char *out, size_t outlen)
{
	if (!strncasecmp(raw, "sip:", 4) || !strncasecmp(raw, "sips:", 5) || !strncasecmp(raw, "tel:", 4))
		snprintf(out, outlen, "%s", raw);
	else if (strchr(raw, '@'))
		snprintf(out, outlen, "sip:%s", raw);
	else
		snprintf(out, outlen, "sip:%s@%s", raw, domain);
}

void mm_resolve_splice_ruri(const char *dialed_dn, const char *rn, char *out, size_t outlen)
{
	snprintf(out, outlen, "%s;rn=%s;npdi", dialed_dn, rn);
}
