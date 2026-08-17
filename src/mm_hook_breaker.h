#ifndef MM_HOOK_BREAKER_H
#define MM_HOOK_BREAKER_H

/* Consecutive-failure circuit breaker, one per hook point.
 *
 * Without this, a hung handler makes every call pay the full timeout. Time is
 * a parameter rather than read internally so the cooldown is testable without
 * sleeping. FreeSWITCH-free for the same reason as mm_hook_plan.c. */

typedef enum {
	MM_BRK_CLOSED = 0,   /* normal: requests flow */
	MM_BRK_OPEN,         /* tripped: skip the network entirely */
	MM_BRK_HALF_OPEN     /* one probe in flight */
} mm_brk_state_t;

typedef struct {
	mm_brk_state_t state;
	int      threshold;       /* consecutive failures to trip; 0 disables */
	int      cooldown_secs;
	int      consecutive;
	long     opened_at;       /* epoch seconds when we last opened */
	unsigned trips;           /* lifetime, for mmtel status */
} mm_hook_breaker_t;

void        mm_hook_breaker_init(mm_hook_breaker_t *b, int threshold, int cooldown_secs);
/* 1 = send the request. Transitions OPEN -> HALF_OPEN when the cooldown has
 * elapsed, admitting exactly one probe. */
int         mm_hook_breaker_allow(mm_hook_breaker_t *b, long now);
void        mm_hook_breaker_record(mm_hook_breaker_t *b, int success, long now);
const char *mm_hook_breaker_state_name(mm_brk_state_t s);

#endif
