#ifndef MM_NA_SYNC_H
#define MM_NA_SYNC_H
#include <switch.h>

/* Background number-analysis synchroniser.
 *
 * One thread for the whole module. It owns no configuration: every cycle it
 * takes a reference on the current config generation, reads na_dsn and the
 * poll/debounce settings from it, and releases it. That is what keeps an
 * `mmtel reload` -- which replaces the whole generation including its
 * mm_analysis_t -- from leaving this thread holding a freed pointer. */

switch_status_t mm_na_sync_start(switch_memory_pool_t *pool);
void mm_na_sync_stop(void);

/* Wake the thread. The debounce window starts on the first kick and is not
 * extended by later ones, so a provisioning storm costs one rebuild and
 * bounded latency rather than an unbounded delay. Safe from any thread. */
void mm_na_sync_kick(void);

/* Run one synchronisation cycle inline and report the outcome. Used by
 * `mmtel na-sync` so an operator (and the test suite) can force the work
 * without waiting for the poll. */
void mm_na_sync_now(char *errbuf, size_t errlen);

void mm_na_sync_status(switch_stream_handle_t *stream);

#endif
