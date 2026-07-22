#ifndef MM_CRC16_H
#define MM_CRC16_H
#include <stddef.h>
#include <stdint.h>

/* CRC16-CCITT (XMODEM): poly 0x1021, init 0x0000 — the Redis Cluster algorithm. */
uint16_t mm_crc16(const char *buf, size_t len);

/* Redis Cluster hash slot for key (0..16383). Honours a {hash-tag}: if key holds
 * "{...}" with a non-empty inner substring, only that substring is hashed. */
int mm_key_hash_slot(const char *key);

#endif
