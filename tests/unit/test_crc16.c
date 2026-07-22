/* Standalone unit test for the Redis-Cluster CRC16 + hash-slot function.
 * Reference vectors from the Redis Cluster spec (CRC16-CCITT / XMODEM). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../src/mm_crc16.h"

int main(void)
{
	/* Canonical XMODEM check value: CRC16("123456789") == 0x31C3. */
	assert(mm_crc16("123456789", 9) == 0x31C3);

	/* Redis CLUSTER KEYSLOT reference values. */
	assert(mm_key_hash_slot("") == 0);
	assert(mm_key_hash_slot("foo") == 12182);
	assert(mm_key_hash_slot("123456789") == (0x31C3 % 16384)); /* 12739 */

	/* Hash tag: only the substring between the first '{' and the next '}' is hashed,
	 * so these two keys must map to the SAME slot as bare "foo". */
	assert(mm_key_hash_slot("{foo}.bar") == 12182);
	assert(mm_key_hash_slot("prefix:{foo}:suffix") == 12182);

	/* Empty tag "{}" is treated as no tag: the whole key is hashed. */
	assert(mm_key_hash_slot("{}foo") != 12182);
	assert(mm_key_hash_slot("{}foo") == mm_crc16("{}foo", 5) % 16384);

	/* First '}' after first '{' ends the tag; only inner substring hashed. */
	assert(mm_key_hash_slot("{user1000}.following")
	       == mm_key_hash_slot("{user1000}.followers"));

	printf("test_crc16: all assertions passed\n");
	return 0;
}
