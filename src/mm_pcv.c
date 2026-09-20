#include "mm_pcv.h"
#include <stdio.h>

void mm_pcv_format(const char *icid, const char *domain, char *out, size_t len)
{
	snprintf(out, len, "icid-value=%s;orig-ioi=%s", icid ? icid : "", domain ? domain : "");
}
