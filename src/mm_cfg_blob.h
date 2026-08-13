#ifndef MM_CFG_BLOB_H
#define MM_CFG_BLOB_H
#include <stddef.h>

/* Line-oriented codec for the Redis last-good configuration copy.
 *
 * Deliberately free of any FreeSWITCH dependency so it can be unit tested by
 * the test-unit rules, which compile without FS_CFLAGS. It knows nothing about
 * mm_cfg_rows_t: callers push fields in and a callback gets them back out.
 *
 * Format, one record per line, tab-separated:
 *   R <revision>
 *   S <section> <enabled>
 *   P <section> <name> <value>
 *   L <list-id> <seq> <col0> [col1] [col2] [col3]
 *
 * A tab or newline inside a value would shift every field after it, so the
 * writers refuse such values rather than emit an ambiguous line. */

/* kind + list_id + seq + up to 4 list columns = 7 tab-separated fields for
 * the widest record ('L'). mm_cfg_db.h defines the authoritative column
 * count as MM_CFG_LIST_COLS (currently 4), but that header pulls in
 * switch.h and this codec is deliberately FreeSWITCH-free, so the field cap
 * is mirrored here as a plain constant instead of an #include. Keep this in
 * sync with MM_CFG_LIST_COLS if that ever changes. */
#define MM_CFG_BLOB_MAXF 7

/* kind is one of 'R', 'S', 'P', 'L'; f holds nf parsed fields. */
typedef void (*mm_cfg_blob_sink_t)(char kind, int nf, char f[][256], void *user);

/* Each writer appends one line and returns the bytes written, or -1 when the
 * buffer is too small or a value contains a separator. */
int mm_cfg_blob_put_revision(char *out, size_t outlen, long long revision);
int mm_cfg_blob_put_section (char *out, size_t outlen, const char *section, int enabled);
int mm_cfg_blob_put_param   (char *out, size_t outlen, const char *section,
                             const char *name, const char *value);
int mm_cfg_blob_put_list    (char *out, size_t outlen, int list_id, int seq,
                             const char *cols[], int ncols);

/* Returns 0 on success, -1 on a malformed record. An empty string is valid. */
int mm_cfg_blob_read(const char *in, mm_cfg_blob_sink_t sink, void *user);

#endif
