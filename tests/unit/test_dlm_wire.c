/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/dlm.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

int main(void)
{
    /* Byte zero precedes the message to exercise an unaligned buffer. */
    uint8_t space[81] = {0};
    uint8_t *p = space + 1U;
    struct mscpd_span input = {p, 51U};
    struct mscpd_cluster_header header;
    struct mscpd_dlm_new_lock lock = {0};
    p[0] = 0xfe; p[1] = 0x34; p[2] = 0x89; p[3] = 0x67;
    p[4] = 0xef; p[5] = 0xcd; p[6] = 0xab; p[7] = 0x89;
    p[8] = 2; p[9] = 1;
    p[20] = 9; p[23] = 0xa2; p[24] = 8; p[27] = 0x91;
    p[28] = 0x10; p[29] = 0x20; p[30] = 5;
    p[36] = 7; p[39] = 0xba; p[40] = 6; p[43] = 0xca;
    p[44] = 0x34; p[45] = 0x56; p[46] = 3; p[47] = 3;
    memcpy(p + 48, "A\0B", 3);
    CHECK(mscpd_cluster_decode_header(input, &header) == MSCPD_WIRE_OK);
    CHECK(header.sequence == 0x34fe && header.acknowledged == 0x6789);
    CHECK(header.response_id == 0x89abcdefU && !header.response);
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_OK);
    CHECK(lock.process_id == 0xa2000009U && lock.process_lock == 0x91000008U);
    CHECK(lock.parent_process_lock == 0xba000007U && lock.parent_master_lock == 0xca000006U);
    CHECK(lock.flags == 0x2010 && lock.mode == 5 && lock.access_mode == 3 && lock.group == 0x5634);
    CHECK(lock.name.size == 3 && memcmp(lock.name.data, "A\0B", 3) == 0);
    for (size_t size = 0; size < 51; ++size) {
        struct mscpd_span short_input = {p, size};
        CHECK(mscpd_dlm_decode_new_lock(short_input, &lock) == MSCPD_WIRE_TRUNCATED);
    }
    p[8] |= 0x80;
    CHECK(mscpd_cluster_decode_header(input, &header) == MSCPD_WIRE_OK);
    CHECK(header.response && header.facility == 2 && header.function == 1);
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 1;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 2; p[9] = 7;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 1; p[30] = 6;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_INVALID);
    p[30] = 0; p[47] = 32;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_INVALID);
    p[47] = 31; input.size = 79;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_OK);
    CHECK(lock.name.size == 31);
    input.data = NULL;
    CHECK(mscpd_dlm_decode_new_lock(input, &lock) == MSCPD_WIRE_INVALID);
    puts("DLM wire tests passed");
    return 0;
}
