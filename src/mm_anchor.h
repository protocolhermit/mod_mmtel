#ifndef MM_ANCHOR_H
#define MM_ANCHOR_H
#include <switch.h>
#include "mm_profile.h"

void mm_anchor_init(switch_memory_pool_t *pool);
void mm_anchor_shutdown(void);
int  mm_anchor_needs(mmtel_session_profile_t *p);
void mm_anchor_register(const char *impu, const char *access_uuid,
                        const char *remote_uuid, const char *node_id);
switch_status_t mm_anchor_lookup(const char *impu, char *access_uuid,
                                 char *remote_uuid, size_t len);
void mm_anchor_update_access(const char *impu, const char *new_access_uuid);
void mm_anchor_evict(const char *impu);
void mm_anchor_on_hangup(switch_event_t *event);
void mm_anchor_status(switch_stream_handle_t *stream);

#endif
