/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/dlm.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

static int test_grant(void)
{
    static const uint8_t expected[MSCPD_DLM_GRANT_SIZE] = {
        [0] = 0xcd, 0xab, 0x86, 0x75, 0x44, 0x33, 0x22, 0x11, 2, 2,
        [12] = 2, 1, 4, 3,
        [20] = 4, 3, 2, 1, 0xd4, 0xc3, 0xb2, 0xa1, 0x96, 0x85, 3, 5,
        [36] = 0x80, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0xff,
        [52] = 8, 7, 6, 5, [86] = 0x34, 0x12, [109] = 2,
        [112] = 1, 2, 3, 4, 5, 6, 7, 8, 0x88, 0x77, 0x66, 0x55,
        0xff, 0xff, 0xff, 0xff
    };
    uint8_t space[MSCPD_DLM_GRANT_SIZE + 2U], *bytes = space + 1U;
    struct mscpd_mut_span output = {bytes, sizeof(expected)};
    struct mscpd_span input = {bytes, sizeof(expected)};
    struct mscpd_dlm_grant grant = {0};
    memset(space, 0xa5, sizeof(space));
    memcpy(bytes, expected, sizeof(expected));
    /* The other resource status bits have no bearing on value validity. */
    bytes[109] |= 0xf1;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_OK);
    CHECK(grant.rebuild_sequence == 0x0102 && grant.directory_sequence == 0x0304);
    CHECK(grant.process_lock == 0xa1b2c3d4U && grant.master_lock == 0x01020304U);
    CHECK(grant.granted_mode == 5 && grant.requested_mode == 3);
    CHECK(grant.lock_status == 0x8596 && grant.lock_status_high == 0x1234 && grant.value_invalid);
    CHECK(grant.value_sequence == 0x05060708U && memcmp(grant.value, expected + 36U, 16U) == 0);
    CHECK(grant.granted_start == 0x04030201U && grant.granted_end == 0x08070605U);
    CHECK(grant.requested_start == 0x55667788U && grant.requested_end == UINT32_MAX);
    memset(bytes, 0xa5, sizeof(expected));
    CHECK(mscpd_dlm_encode_grant(0xabcd, 0x7586, 0x11223344U, &grant, output) == MSCPD_WIRE_OK);
    CHECK(memcmp(bytes, expected, sizeof(expected)) == 0 && space[0] == 0xa5 &&
        space[sizeof(space) - 1U] == 0xa5);
    grant.master_lock = 0;
    for (size_t size = 0; size < sizeof(expected); ++size) {
        CHECK(mscpd_dlm_decode_grant((struct mscpd_span){bytes, size}, &grant) == MSCPD_WIRE_TRUNCATED);
        CHECK(mscpd_dlm_encode_grant(0, 0, 0, &grant, (struct mscpd_mut_span){bytes, size})
            == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(grant.master_lock == 0 && memcmp(bytes, expected, sizeof(expected)) == 0);
    bytes[8] |= 0x80;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_UNSUPPORTED);
    bytes[8] = 1;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_UNSUPPORTED);
    bytes[8] = 2; bytes[9] = 1;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_UNSUPPORTED);
    bytes[9] = 2; bytes[31] = 6;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_INVALID);
    bytes[31] = 0; bytes[30] = 6;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_INVALID);
    bytes[30] = 0; bytes[109] = 1;
    CHECK(mscpd_dlm_decode_grant(input, &grant) == MSCPD_WIRE_OK && !grant.value_invalid);
    grant.granted_mode = 6;
    CHECK(mscpd_dlm_encode_grant(0, 0, 0, &grant, output) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_decode_grant((struct mscpd_span){NULL, 132}, &grant) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_decode_grant(input, NULL) == MSCPD_WIRE_INVALID);
    return 0;
}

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
    CHECK(test_grant() == 0);
    puts("DLM wire tests passed");
    return 0;
}
