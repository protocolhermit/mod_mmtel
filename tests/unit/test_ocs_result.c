#include <assert.h>
#include "../../src/mm_ocs_result.h"

int main(void)
{
	assert(mm_ocs_classify(2001) == MM_OCS_GRANT);
	assert(mm_ocs_classify(4012) == MM_OCS_DENY);
	assert(mm_ocs_classify(4010) == MM_OCS_DENY);
	assert(mm_ocs_classify(5003) == MM_OCS_DENY);
	assert(mm_ocs_classify(4011) == MM_OCS_NA);
	assert(mm_ocs_classify(3002) == MM_OCS_FAIL);   /* unable to deliver: OCS unreachable */
	assert(mm_ocs_classify(3004) == MM_OCS_FAIL);
	assert(mm_ocs_classify(5012) == MM_OCS_FAIL);
	assert(mm_ocs_classify(0) == MM_OCS_FAIL);      /* no code in answer */
	return 0;
}
