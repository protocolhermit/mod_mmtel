#ifndef MM_TRANSFER_H
#define MM_TRANSFER_H
#include <switch.h>

/* ECT (TS 24.629): handle the transferor's mid-dialog REFER (event bind, spike S0b:
 * SWITCH_EVENT_CUSTOM / sofia::transferor). Blind (Refer-To only) is implemented here;
 * attended (Refer-To with Replaces) is a Task 11 stub. Re-applies outgoing barring,
 * re-runs number analysis, drives the transfer via uuid_* and keeps the charging session. */
void mm_transfer_on_refer(switch_event_t *event);

#endif
