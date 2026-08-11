/* Standalone unit test for plan fallback-chain cycle detection.
 * fallback[i] is the index of plan i's fallback plan, or -1 for none. */
#include <assert.h>
#include <stdio.h>
#include "../../src/mm_na_match.h"

int main(void)
{
	int bad;

	/* Every plan terminates: 0 -> 1 -> none. */
	{
		int fb[2] = { 1, -1 };
		assert(mm_na_plan_check_cycles(fb, 2, &bad) == 0);
	}

	/* No fallbacks at all. */
	{
		int fb[3] = { -1, -1, -1 };
		assert(mm_na_plan_check_cycles(fb, 3, &bad) == 0);
	}

	/* Several plans converging on one terminal plan is fine, not a cycle. */
	{
		int fb[4] = { 3, 3, 3, -1 };
		assert(mm_na_plan_check_cycles(fb, 4, &bad) == 0);
	}

	/* Direct two-plan cycle: local -> global -> local. */
	{
		int fb[2] = { 1, 0 };
		bad = -99;
		assert(mm_na_plan_check_cycles(fb, 2, &bad) == -1);
		assert(bad == 0 || bad == 1);
	}

	/* Self-reference. */
	{
		int fb[1] = { 0 };
		bad = -99;
		assert(mm_na_plan_check_cycles(fb, 1, &bad) == -1);
		assert(bad == 0);
	}

	/* Longer cycle reachable from a plan that is not itself in the cycle:
	 * 0 -> 1 -> 2 -> 3 -> 1. Plan 0 must still be reported as failing. */
	{
		int fb[4] = { 1, 2, 3, 1 };
		bad = -99;
		assert(mm_na_plan_check_cycles(fb, 4, &bad) == -1);
		assert(bad >= 0 && bad < 4);
	}

	/* A cycle in one component does not mask a clean component, but the
	 * function still reports failure overall. */
	{
		int fb[4] = { -1, 2, 1, -1 };
		assert(mm_na_plan_check_cycles(fb, 4, &bad) == -1);
	}

	/* Out-of-range fallback indices are treated as a broken chain, not a crash. */
	{
		int fb[2] = { 7, -1 };
		bad = -99;
		assert(mm_na_plan_check_cycles(fb, 2, &bad) == -1);
		assert(bad == 0);
	}

	/* NULL / empty input is vacuously fine. */
	assert(mm_na_plan_check_cycles(NULL, 0, &bad) == 0);

	/* bad_plan may be NULL. */
	{
		int fb[1] = { 0 };
		assert(mm_na_plan_check_cycles(fb, 1, NULL) == -1);
	}

	printf("test_na_plan: all assertions passed\n");
	return 0;
}
