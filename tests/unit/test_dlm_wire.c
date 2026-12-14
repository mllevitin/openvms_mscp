/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/dlm.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

static int test_deadlock_found(void)
{
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U] = {0};
    struct mscpd_span input = {bytes + 1U, MSCPD_DLM_P27_SIZE};
    struct mscpd_mut_span out = {bytes + 1U, input.size};
    struct mscpd_dlm_deadlock_found notice = {0};
    out.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    out.data[9] = MSCPD_DLM_DEADLOCK_FOUND;
    out.data[12] = 4U;
    out.data[14] = 17U;
    out.data[18] = 2U;
    (void)mscpd_wire_write_le32(out, 44U, UINT32_C(0x70001029));
    (void)mscpd_wire_write_le32(out, 48U, UINT32_C(0x00030041));
    memset(out.data + 32, 0xab, 12); /* Expiration and priority are unused. */
    for (size_t size = 0; size < input.size; ++size)
        CHECK(mscpd_dlm_decode_deadlock_found((struct mscpd_span){input.data, size}, &notice) != MSCPD_WIRE_OK);
    CHECK(mscpd_dlm_decode_deadlock_found(input, &notice) == MSCPD_WIRE_OK);
    CHECK(!notice.origin_csid && !notice.origin_lock && notice.victim_lock == UINT32_C(0x70001029));
    CHECK(notice.victim_csid == UINT32_C(0x00030041) && notice.rebuild_sequence == 4U
        && notice.directory_sequence == 17U && notice.lifetime == 2U);
    out.data[28] = 5U;
    CHECK(mscpd_dlm_decode_deadlock_found(input, &notice) == MSCPD_WIRE_INVALID);
    CHECK(notice.origin_csid == 0U);
    (void)mscpd_wire_write_le32(out, 24U, UINT32_C(0xa10028));
    CHECK(mscpd_dlm_decode_deadlock_found(input, &notice) == MSCPD_WIRE_OK);
    CHECK(notice.origin_csid == 5U && notice.origin_lock == UINT32_C(0xa10028));
    out.data[4] = 1U;
    CHECK(mscpd_dlm_decode_deadlock_found(input, &notice) == MSCPD_WIRE_INVALID);
    out.data[4] = 0U;
    (void)mscpd_wire_write_le32(out, 44U, 0U);
    CHECK(mscpd_dlm_decode_deadlock_found(input, &notice) == MSCPD_WIRE_INVALID);
    CHECK(notice.victim_lock == UINT32_C(0x70001029));
    return 0;
}

static int test_deadlock_search(void)
{
    uint8_t storage[MSCPD_DLM_P27_SIZE + 2U] = {0};
    uint8_t *p = storage + 1U;
    struct mscpd_span input = {p, MSCPD_DLM_P27_SIZE};
    p[8] = 2; p[9] = 10;
    p[12] = 1; p[13] = 2; p[14] = 3; p[15] = 4;
    p[24] = 5; p[27] = 6; p[28] = 7; p[31] = 8; p[52] = 9; p[55] = 10;
    struct mscpd_dlm_search search = {0};
    for (size_t size = 0U; size < input.size; ++size) {
        CHECK(mscpd_dlm_decode_search((struct mscpd_span){p, size}, &search) == MSCPD_WIRE_TRUNCATED);
    }
    p[18] = 3; p[20] = 0x54; p[23] = 0x25; p[32] = 0xb7; p[39] = 0xda;
    p[40] = 0x31; p[43] = 0xe9; p[44] = 0x06; p[47] = 0x37;
    p[48] = 0x53; p[51] = 0xe1; p[56] = 0x23; p[59] = 0x43;
    CHECK(mscpd_dlm_decode_search(input, &search) == MSCPD_WIRE_OK);
    CHECK(search.rebuild_sequence == 0x0201 && search.directory_sequence == 0x0403);
    CHECK(search.origin_lock == 0x06000005 && search.origin_csid == 0x08000007 && search.next_lock == 0x0a000009);
    CHECK(search.lifetime == 3 && search.expiration == UINT64_C(0xda000000000000b7));
    CHECK(search.origin_pid == 0x25000054U && search.task_pid == 0x43000023U);
    CHECK(search.victim_priority == 0xe9000031U && search.victim_lock == 0x37000006U && search.victim_csid == 0xe1000053U);
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U];
    memset(bytes, 0x6a, sizeof(bytes));
    struct mscpd_mut_span output = {bytes + 1U, input.size};
    for (size_t size = 0; size < input.size; ++size)
        CHECK(mscpd_dlm_encode_search(8, 7, &search, (struct mscpd_mut_span){output.data, size}) == MSCPD_WIRE_NO_SPACE);
    CHECK(output.data[0] == 0x6a);
    CHECK(mscpd_dlm_encode_search(8, 7, &search, output) == MSCPD_WIRE_OK);
    CHECK(output.data[0] == 8 && output.data[2] == 7 && !memcmp(p + 4, output.data + 4, input.size - 4U));
    CHECK(bytes[0] == 0x6a && bytes[sizeof(bytes)-1U] == 0x6a);
    p[9] = MSCPD_DLM_TIMESTAMP_REQUEST;
    CHECK(mscpd_dlm_decode_timestamp_request(input, &search) == MSCPD_WIRE_OK && !search.expiration);
    CHECK(search.victim_priority == 0xe9000031U && search.task_pid == 0x43000023U);
    p[9] = MSCPD_DLM_SEARCH_DEADLOCK;
    CHECK(mscpd_dlm_decode_search((struct mscpd_span){p, input.size + 1U}, &search) == MSCPD_WIRE_UNSUPPORTED);
    p[8] |= 0x80;
    CHECK(mscpd_dlm_decode_search(input, &search) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 2; p[4] = 1;
    CHECK(mscpd_dlm_decode_search(input, &search) == MSCPD_WIRE_INVALID);
    p[4] = 0; p[52] = 0; p[55] = 0;
    CHECK(mscpd_dlm_decode_search(input, &search) == MSCPD_WIRE_INVALID);
    CHECK(search.next_lock == 0x0a000009);
    return 0;
}

static int test_return_directory_entry(void)
{
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U];
    uint8_t *b = bytes + 1U;
    struct mscpd_span name = {b + 2U, 3U};
    memset(bytes, 0xa3, sizeof(bytes));
    b[2] = 0U; b[3] = 0x82; b[4] = 0x35;
    uint32_t hash;
    CHECK(mscpd_dlm_root_hash(0x1234U, 3U, name, &hash) == MSCPD_WIRE_OK);
    for (size_t n = 0; n < MSCPD_DLM_P27_SIZE; ++n) {
        CHECK(mscpd_dlm_encode_remove_dir(1, 0, 1, 2, 0x1234, 3, name, (struct mscpd_mut_span){b,n})
            == MSCPD_WIRE_NO_SPACE);
        CHECK(b[3] == 0x82);
    }
    CHECK(mscpd_dlm_encode_remove_dir(7, 5, 31, 19, 0x1234, 3, name,
        (struct mscpd_mut_span){b, MSCPD_DLM_P27_SIZE}) == MSCPD_WIRE_OK);
    mscpd_dlm_directory_record key;
    CHECK(mscpd_dlm_decode_remove_dir((struct mscpd_span){b, MSCPD_DLM_P27_SIZE}, &key) == MSCPD_WIRE_OK);
    CHECK(key.header.sequence == 7 && key.header.acknowledged == 5 && key.header.response_id == 0);
    CHECK(key.rebuild_sequence == 31 && key.directory_sequence == 19 && key.group == 0x1234);
    CHECK(key.access_mode == 3 && key.hash == hash && key.name.size == 3);
    CHECK(key.name.data[0] == 0 && key.name.data[1] == 0x82 && key.name.data[2] == 0x35);
    CHECK(bytes[0] == 0xa3 && bytes[sizeof(bytes)-1U] == 0xa3);
    return 0;
}

static int test_conversion(void)
{
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U];
    const struct mscpd_mut_span out = {bytes + 1U, MSCPD_DLM_P27_SIZE};
    const struct mscpd_span in = {out.data, out.size};
    const uint8_t value[16] = {0xce, [15] = 0xfe};
    const struct mscpd_span new_value = {value, sizeof(value)};
    const struct mscpd_span none = {0};
    struct mscpd_dlm_grant held = {
        .master_lock = 0x40302010U, .process_lock = 0x87654321U, .granted_mode = 3,
        .lock_status_high = 0x6593U, .granted_start = 8U, .granted_end = 257U
    };
    struct mscpd_dlm_root_request request = {
        .rebuild_sequence = 0x1122U, .directory_sequence = 0x3344U, .activity = 0x5213U, .priority = 0xab07U,
        .process_lock = held.process_lock, .requested_mode = 5, .requested_start = 4, .requested_end = UINT32_MAX,
        .process_id = 0xa17325d1U, .task_pid = 0x10015U, .deadlock_priority = 0x76543210U, .blocking_ast = true,
        .flags = MSCPD_DLM_ENQ_CONVERT | MSCPD_DLM_ENQ_VALBLK
    };
    const uint8_t expected[MSCPD_DLM_P27_SIZE] = {
        [0]=7,0,9,0,8,7,6,5,2,7, [12]=0x22,0x11,0x44,0x33,0x13,0x52,7,0xab,
        0x10,0x20,0x30,0x40,0x21,0x43,0x65,0x87,3,0,5,0,0x15,0,1,0,0xce,
        [51]=0xfe,0xd1,0x25,0x73,0xa1,0x10,0x32,0x54,0x76,
        [86]=0x93,0x65, [111]=1,8,0,0,0,1,1,0,0,4,0,0,0,255,255,255,255
    };
    memset(bytes, 0x47, sizeof(bytes));
    for (size_t size = 0; size < out.size; ++size) {
        struct mscpd_mut_span short_out = {out.data, size};
        CHECK(mscpd_dlm_encode_conversion(1, 0, 1, &request, &held, new_value, short_out) == MSCPD_WIRE_NO_SPACE);
        CHECK(mscpd_dlm_encode_cancel_conversion(1, 0, &held, short_out) == MSCPD_WIRE_NO_SPACE);
        CHECK(bytes[1] == 0x47);
    }
    CHECK(mscpd_dlm_encode_conversion(7, 9, 0x05060708U, &request, &held, new_value, out) == MSCPD_WIRE_OK);
    CHECK(!memcmp(out.data, expected, out.size) && bytes[0] == 0x47 && bytes[sizeof(bytes)-1U] == 0x47);
    CHECK(mscpd_dlm_encode_conversion(1, 0, 1, &request, &held, none, out) == MSCPD_WIRE_INVALID);
    request.flags = MSCPD_DLM_ENQ_CONVERT;
    CHECK(mscpd_dlm_encode_conversion(1, 0, 1, &request, &held, new_value, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_encode_conversion(1, 0, 1, &request, &held, none, out) == MSCPD_WIRE_OK);
    CHECK(out.data[36] == 0 && out.data[51] == 0);
    request.process_lock++;
    CHECK(mscpd_dlm_encode_conversion(1, 0, 1, &request, &held, none, out) == MSCPD_WIRE_INVALID);
    struct mscpd_dlm_lock_reply reply = {0};
    out.data[8] |= 0x80U;
    out.data[34] = MSCPD_DLM_REPLY_QUEUED;
    memset(out.data + 36U, 0x56, 20);
    for (size_t size = 0; size < in.size; ++size)
        CHECK(mscpd_dlm_decode_conversion_reply((struct mscpd_span){in.data,size}, &reply) == MSCPD_WIRE_TRUNCATED);
    CHECK(mscpd_dlm_decode_conversion_reply(in, &reply) == MSCPD_WIRE_OK && reply.result == MSCPD_DLM_REPLY_QUEUED);
    CHECK(reply.request_sequence == 0x5656U && !reply.value_sequence && !reply.lock_status_high && !reply.value[0] && reply.master_lock == held.master_lock);
    CHECK(mscpd_dlm_decode_lock_reply(in, &reply) == MSCPD_WIRE_UNSUPPORTED);
    out.data[34] = MSCPD_DLM_REPLY_GRANTED;
    CHECK(mscpd_dlm_decode_conversion_reply(in, &reply) == MSCPD_WIRE_OK && reply.process_lock == held.process_lock);
    CHECK(!reply.request_sequence && reply.value_sequence == 0x56565656U && reply.lock_status_high == held.lock_status_high && reply.value[0] == 0x56);
    out.data[34] = 0xfc;
    CHECK(mscpd_dlm_decode_conversion_reply(in, &reply) == MSCPD_WIRE_UNSUPPORTED);
    out.data[34] = MSCPD_DLM_REPLY_GRANTED;
    memset(out.data + 20U, 0, 4);
    CHECK(mscpd_dlm_decode_conversion_reply(in, &reply) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_encode_cancel_conversion(1, 2, &held, out) == MSCPD_WIRE_OK);
    uint8_t cancel[MSCPD_DLM_P27_SIZE];
    memcpy(cancel, out.data, out.size);
    CHECK(mscpd_dlm_encode_dequeue(1, 2, &held, out) == MSCPD_WIRE_OK);
    CHECK(cancel[28] == MSCPD_DLM_DEQ_CANCEL && cancel[31] == held.granted_mode && cancel[112] == 8);
    cancel[28] = 0;
    CHECK(!memcmp(cancel, out.data, out.size));
    return 0;
}

static int test_process_lock(void)
{
    uint8_t storage[MSCPD_DLM_P27_SIZE + 2U];
    uint8_t *b = storage + 1U;
    const struct mscpd_span in = {b, MSCPD_DLM_P27_SIZE};
    const struct mscpd_mut_span out = {b, MSCPD_DLM_P27_SIZE};
    const uint8_t expected[MSCPD_DLM_P27_SIZE] = {
        [0] = 9, 8, 7, 6, [8] = 2, 3, [12] = 1, 2, 3, 4,
        [20] = 5, 6, 7, 8, 9, 10, 11, 12, [31] = 5, [86] = 13, 14,
        [116] = 0xff, 0xff, 0xff, 0xff
    };
    memset(storage, 0xa7, sizeof(storage));
    struct mscpd_dlm_grant lock = {
        .master_lock = 0x08070605, .process_lock = 0x0c0b0a09,
        .rebuild_sequence = 0x0201, .directory_sequence = 0x0403,
        .granted_mode = 5U, .lock_status_high = 0x0e0d, .granted_end = UINT32_MAX
    };
    for (size_t n = 0; n < out.size; ++n) {
        CHECK(mscpd_dlm_encode_dequeue(1, 0, &lock, (struct mscpd_mut_span){b,n}) == MSCPD_WIRE_NO_SPACE);
        CHECK(b[0] == 0xa7);
    }
    CHECK(mscpd_dlm_encode_dequeue(0x0809, 0x0607, &lock, out) == MSCPD_WIRE_OK);
    CHECK(memcmp(b, expected, out.size) == 0 && storage[0] == 0xa7 && storage[sizeof(storage)-1U] == 0xa7);
    b[4] = 37; b[8] = 0x82; b[9] = 1; b[34] = 0xfb; b[30] = 2;
    memset(b + 36, 0xec, 16);
    CHECK(mscpd_wire_write_le32(out, 52U, UINT32_C(0xef014382)) == MSCPD_WIRE_OK);
    struct mscpd_dlm_lock_reply reply = {0};
    for (size_t n = 0; n < in.size; ++n) {
        CHECK(mscpd_dlm_decode_lock_reply((struct mscpd_span){b,n}, &reply) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_dlm_decode_lock_reply(in, &reply) == MSCPD_WIRE_OK);
    CHECK(reply.result == MSCPD_DLM_REPLY_QUEUED && !reply.value_invalid && reply.value[0] == 0 && reply.value_sequence == 0);
    CHECK(reply.process_lock == lock.process_lock && reply.master_lock == lock.master_lock);
    CHECK(reply.rebuild_sequence == lock.rebuild_sequence && reply.directory_sequence == lock.directory_sequence);
    b[34] = 0xfa;
    CHECK(mscpd_dlm_decode_lock_reply(in, &reply) == MSCPD_WIRE_OK && reply.value_invalid);
    CHECK(reply.value_sequence == UINT32_C(0xef014382));
    CHECK(reply.result == MSCPD_DLM_REPLY_GRANTED && reply.lock_status_high == lock.lock_status_high);
    CHECK(memcmp(reply.value, b + 36, 16) == 0);
    b[34] = 0xf9;
    CHECK(mscpd_dlm_decode_lock_reply(in, &reply) == MSCPD_WIRE_UNSUPPORTED);
    b[34] = 0xfb;
    memset(b + 20, 0, 4);
    CHECK(mscpd_dlm_decode_lock_reply(in, &reply) == MSCPD_WIRE_INVALID);
    CHECK(reply.result == MSCPD_DLM_REPLY_GRANTED);
    return 0;
}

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

static int test_enter_dir(void)
{
    uint8_t space[MSCPD_DLM_P27_SIZE + 2U] = {0};
    uint8_t *p = space + 1U;
    struct mscpd_span input = {p, MSCPD_DLM_P27_SIZE};
    struct mscpd_mut_span output = {p, input.size};
    struct mscpd_dlm_enter_dir entry;
    struct mscpd_dlm_enter_dir_reply reply;
    p[0] = 2U; p[4] = 99U; p[8] = 2U; p[9] = 13U;
    p[12] = 3U; p[14] = 7U; p[15] = 1U; p[44] = 4U; p[46] = 2U; p[47] = 3U;
    p[48] = 'a'; p[50] = 'z'; p[128] = 4U; p[131] = 0x80U;
    for (size_t n = 0U; n < input.size; ++n) {
        CHECK(mscpd_dlm_decode_enter_dir((struct mscpd_span){p,n}, &entry) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_dlm_decode_enter_dir(input, &entry) == MSCPD_WIRE_OK);
    CHECK(entry.hash == UINT32_C(0x80000004) && entry.directory_sequence == 263U && entry.rebuild_sequence == 3U);
    CHECK(entry.group == 4U && entry.access_mode == 2U && entry.name.size == 3U
        && entry.name.data[1] == 0U && entry.name.data[2] == 'z');
    p[40] = 1U;
    CHECK(mscpd_dlm_decode_enter_dir(input, &entry) == MSCPD_WIRE_INVALID);
    p[40] = 0U; p[47] = 32U;
    CHECK(mscpd_dlm_decode_enter_dir(input, &entry) == MSCPD_WIRE_INVALID);
    memset(space, 0xad, sizeof(space));
    for (size_t n = 0U; n < input.size; ++n) {
        CHECK(mscpd_dlm_encode_enter_dir_reply(5U, 2U, 99U, 3U, 263U, MSCPD_DIR_RETRY,
            (struct mscpd_mut_span){p,n}) == MSCPD_WIRE_NO_SPACE && p[0] == 0xadU);
    }
    CHECK(mscpd_dlm_encode_enter_dir_reply(5U, 2U, 99U, 3U, 263U, MSCPD_DIR_RETRY, output) == MSCPD_WIRE_OK);
    CHECK(space[0] == 0xadU && space[sizeof(space)-1U] == 0xadU && p[34] == 0xfeU);
    CHECK(mscpd_dlm_decode_enter_dir_reply(input, &reply) == MSCPD_WIRE_OK && reply.result == MSCPD_DIR_RETRY);
    CHECK(reply.header.sequence == 5U && reply.header.acknowledged == 2U && reply.header.response_id == 99U);
    CHECK(reply.rebuild_sequence == 3U && reply.directory_sequence == 263U);
    p[34] = 0xf9U;
    CHECK(mscpd_dlm_decode_enter_dir_reply(input, &reply) == MSCPD_WIRE_OK && reply.result == MSCPD_DIR_DO_LOCAL);
    p[34] = 0U;
    CHECK(mscpd_dlm_decode_enter_dir_reply(input, &reply) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(mscpd_dlm_decode_enter_dir(input, &entry) == MSCPD_WIRE_UNSUPPORTED);
    const uint8_t name[] = {'a', 0U, 'z'};
    struct mscpd_span key = {name, sizeof(name)};
    uint32_t hash;
    CHECK(mscpd_dlm_root_hash(4U, 2U, key, &hash) == MSCPD_WIRE_OK);
    CHECK(mscpd_dlm_encode_enter_dir(5U, 2U, 0U, 3U, 263U, 4U, 2U, key, output) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_encode_enter_dir(5U, 2U, 99U, 3U, 263U, 4U, 2U, key,
        (struct mscpd_mut_span){p, input.size - 1U}) == MSCPD_WIRE_NO_SPACE);
    CHECK(mscpd_dlm_encode_enter_dir(5U, 2U, 99U, 3U, 263U, 4U, 2U, key, output) == MSCPD_WIRE_OK);
    CHECK(mscpd_dlm_decode_enter_dir(input, &entry) == MSCPD_WIRE_OK);
    CHECK(entry.header.response_id == 99U && entry.header.sequence == 5U && entry.header.acknowledged == 2U);
    CHECK(entry.rebuild_sequence == 3U && entry.directory_sequence == 263U && entry.hash == hash);
    CHECK(entry.group == 4U && entry.access_mode == 2U && entry.name.size == sizeof(name)
        && memcmp(entry.name.data, name, sizeof(name)) == 0);
    return 0;
}

static int test_directory_routing(void)
{
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U] = {0};
    uint8_t *p = bytes+1U;
    struct mscpd_span input = {p, MSCPD_DLM_P27_SIZE};
    struct mscpd_mut_span output = {p, input.size};
    mscpd_dlm_directory_record record;
    struct mscpd_dlm_root_reply reply;
    struct mscpd_directory_route route = {MSCPD_ROUTE_RESEND, UINT32_C(0x81000016)};
    p[8] = 2U; p[9] = 4U; p[47] = 1U;
    memset(p+36U, 0xee, 8U);
    CHECK(mscpd_dlm_decode_remove_dir(input, &record) == MSCPD_WIRE_OK && record.name.size == 1U);
    for (size_t i = 0U; i < input.size; ++i) {
        CHECK(mscpd_dlm_decode_remove_dir((struct mscpd_span){p,i}, &record) == MSCPD_WIRE_TRUNCATED);
    }
    p[4] = 3U;
    CHECK(mscpd_dlm_decode_remove_dir(input, &record) == MSCPD_WIRE_INVALID);
    p[9] = 1U;
    CHECK(mscpd_dlm_decode_root_lookup(input, &record) == MSCPD_WIRE_INVALID);
    memset(p+36U, 0, 8U);
    CHECK(mscpd_dlm_decode_root_lookup(input, &record) == MSCPD_WIRE_OK);
    CHECK(mscpd_dlm_encode_root_reply(5U, 3U, 88U, 10U, 20U, &route, output) == MSCPD_WIRE_OK);
    CHECK(p[28] == 0x16U && p[31] == 0x81U && p[34] == 0xf8U);
    CHECK(mscpd_dlm_decode_root_reply(input, &reply) == MSCPD_WIRE_OK && reply.route.destination == route.destination);
    CHECK(reply.rebuild_sequence == 10U && reply.directory_sequence == 20U && reply.header.response_id == 88U);
    route.kind = MSCPD_ROUTE_DO_LOCAL;
    CHECK(mscpd_dlm_encode_root_reply(5U, 3U, 88U, 10U, 20U, &route, output) == MSCPD_WIRE_INVALID);
    route.destination = 0U;
    CHECK(mscpd_dlm_encode_root_reply(5U, 3U, 88U, 10U, 20U, &route, output) == MSCPD_WIRE_OK);
    memset(p+28U, 0xee, 4U); /* No meaningful CSID in DO_LOCAL. */
    CHECK(mscpd_dlm_decode_root_reply(input, &reply) == MSCPD_WIRE_OK && reply.route.destination == 0U);
    p[34] = 0xfaU; /* A master grant uses another reply layout. */
    CHECK(mscpd_dlm_decode_root_reply(input, &reply) == MSCPD_WIRE_UNSUPPORTED);
    return 0;
}

static int test_root_request(void)
{
    static const struct { size_t length; uint32_t hash; } cases[] = {
        {1, 0x0540784bU}, {2, 0x88ab544bU}, {3, 0x6dd31694U}, {4, 0x273e12bcU},
        {5, 0x2d573b3dU}, {7, 0xb5142186U}, {10, 0xea70f8f6U}, {31, 0x40eccfabU}
    };
    uint8_t name[31];
    for (size_t i = 0; i < sizeof(name); ++i) {
        name[i] = (uint8_t)(0x91U + i);
    }
    uint32_t hash = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(mscpd_dlm_root_hash(0x5ca7U, 3U, (struct mscpd_span){name, cases[i].length}, &hash)
            == MSCPD_WIRE_OK && hash == cases[i].hash);
    }
    CHECK(mscpd_dlm_root_hash(0, 0, (struct mscpd_span){name, 32}, &hash) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_root_hash(0, 0, (struct mscpd_span){NULL, 1}, &hash) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_root_hash(0, 0, (struct mscpd_span){name, 0}, &hash) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_dlm_root_hash(0, 0, (struct mscpd_span){name, 1}, NULL) == MSCPD_WIRE_INVALID);
    CHECK(hash == cases[7].hash);

    static const uint8_t expected[MSCPD_DLM_P27_SIZE] = {
        [0] = 4, 3, 6, 5, 4, 3, 2, 1, 2, 1,
        [12] = 8, 7, 10, 9, 12, 11, 14, 13,
        [20] = 4, 3, 2, 1, 8, 7, 6, 5, 0x98, 0x76, 5, 0, 0x88, 0x77, 0x66, 0x55,
        [44] = 0x81, 0xf2, 3, 5, 0x41, 0x00, 0x80, 0xff, 0x00,
        [80] = 4, 3, 2, 1, [86] = 0x34, 0x12, [111] = 1,
        [120] = 2, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xcc, 0xb4, 0xad, 0x25
    };
    uint8_t storage[sizeof(expected) + 2U];
    struct mscpd_mut_span out = {storage + 1U, sizeof(expected)};
    struct mscpd_dlm_root_request request = {
        .rebuild_sequence = 0x0708, .directory_sequence = 0x090a, .activity = 0x0b0c, .priority = 0x0d0e,
        .process_id = 0x01020304U, .process_lock = 0x05060708U, .task_pid = 0x55667788U,
        .deadlock_priority = 0x01020304U, .flags = 0x7698, .lock_status_high = 0x1234,
        .group = 0xf281, .requested_mode = 5, .access_mode = 3, .blocking_ast = true,
        .requested_start = 2, .requested_end = UINT32_MAX, .name = {storage + 47U, 5}
    };
    memset(storage, 0xa5, sizeof(storage));
    memcpy(storage + 47U, expected + 48U, 5U); /* Overlap source and destination. */
    CHECK(mscpd_dlm_encode_root_request(0x0304, 0x0506, 0x01020304U, &request, out) == MSCPD_WIRE_OK);
    CHECK(memcmp(out.data, expected, sizeof(expected)) == 0);
    CHECK(storage[0] == 0xa5 && storage[sizeof(storage) - 1U] == 0xa5);
    request.name = (struct mscpd_span){expected + 48U, 5};
    for (size_t n = 0; n < sizeof(expected); ++n) {
        CHECK(mscpd_dlm_encode_root_request(0, 0, 1, &request, (struct mscpd_mut_span){out.data, n})
            == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(mscpd_dlm_encode_root_request(0, 0, 0, &request, out) == MSCPD_WIRE_INVALID);
    request.process_lock = 0;
    CHECK(mscpd_dlm_encode_root_request(0, 0, 1, &request, out) == MSCPD_WIRE_INVALID);
    request.process_lock = 1;
    request.requested_mode = 6;
    CHECK(mscpd_dlm_encode_root_request(0, 0, 1, &request, out) == MSCPD_WIRE_INVALID);
    CHECK(memcmp(out.data, expected, sizeof(expected)) == 0);
    return 0;
}

static int test_rebuilt_process_lock(void)
{
    uint8_t bytes[MSCPD_DLM_P27_SIZE + 2U] = {0x42U};
    uint8_t *p = bytes + 1;
    bytes[sizeof(bytes)-1U] = 0x64U;
    struct mscpd_span input = {p, MSCPD_DLM_P27_SIZE};
    struct mscpd_mut_span output = {p, MSCPD_DLM_P27_SIZE};
    const uint8_t name[] = {'T', 0, 'A'};
    struct mscpd_dlm_rebuild_lock lock = {.request = {.name = {name, sizeof(name)}, .rebuild_sequence = 0xa153U,
        .access_mode = 3U, .process_id = 0x123456U, .process_lock = 0x83U, .task_pid = 0x1a2bU,
        .flags = 3U, .requested_mode = 5U, .priority = 17U, .requested_end = UINT32_MAX},
        .partial_sequence = 0x789aU, .request_sequence = 0x8345U, .value_sequence = UINT32_MAX,
        .granted_mode = 0, .granted_end = UINT32_MAX, .rebuild_flags = 4U, .resource_status = 2U};
    CHECK(mscpd_dlm_root_hash(0, 3, lock.request.name, &lock.hash) == MSCPD_WIRE_OK);
    memset(lock.value, 0xe1, sizeof(lock.value));
    const enum mscpd_rebuilt_state states[] = {MSCPD_REBUILT_GRANTED, MSCPD_REBUILT_WAITING, MSCPD_REBUILT_CONVERTING};
    struct mscpd_dlm_rebuild_lock decoded;
    for (size_t i = 0; i < sizeof(states)/sizeof(states[0]); ++i) {
        lock.state = states[i];
        CHECK(mscpd_dlm_encode_remaster_lock(75U, 1U, 17U, &lock, output) == MSCPD_WIRE_OK);
        CHECK(p[9] == 18U && p[14] == 0x9aU && p[15] == 0x78U && p[30] == 5U && p[31] == 0U);
        CHECK(p[84] == 0x45U && p[85] == 0x83U && p[110] == (uint8_t)states[i]);
        CHECK(mscpd_dlm_decode_remaster_lock(input, &decoded) == MSCPD_WIRE_OK);
        CHECK(decoded.request.process_lock == 0x83U && decoded.partial_sequence == lock.partial_sequence);
        CHECK(decoded.request.priority == 17U && decoded.request.task_pid == 0x1a2bU);
        CHECK(decoded.state == states[i] && decoded.value_sequence == UINT32_MAX && decoded.hash == lock.hash);
        CHECK(!memcmp(decoded.value, lock.value, 16U) && !memcmp(decoded.request.name.data, name, sizeof(name)));
        CHECK(mscpd_dlm_encode_remaster_lock(75U, 1U, 17U, &decoded, output) == MSCPD_WIRE_OK);
        CHECK(!memcmp(p + 48U, name, sizeof(name)));
        CHECK(mscpd_dlm_decode_failover_lock(input, &decoded) != MSCPD_WIRE_OK);
        lock.request.directory_sequence = 0x1256U;
        CHECK(mscpd_dlm_encode_failover_lock(75U, 1U, 17U, &lock, output) == MSCPD_WIRE_OK);
        CHECK(p[9] == 8U && p[14] == 0x56U && p[15] == 0x12U);
        CHECK(mscpd_dlm_decode_remaster_lock(input, &decoded) != MSCPD_WIRE_OK);
        CHECK(mscpd_dlm_decode_failover_lock(input, &decoded) == MSCPD_WIRE_OK);
        CHECK(decoded.request.directory_sequence == 0x1256U && !decoded.partial_sequence);
        CHECK(decoded.state == states[i] && decoded.request_sequence == lock.request_sequence);
        p[9] = MSCPD_DLM_RM_RBLD_LOCK;
    }
    for (size_t n = 0; n < input.size; ++n) {
        p[9] = MSCPD_DLM_REBLDLOCK;
        CHECK(mscpd_dlm_decode_failover_lock((struct mscpd_span){p, n}, &decoded) == MSCPD_WIRE_TRUNCATED);
        p[9] = MSCPD_DLM_RM_RBLD_LOCK;
        CHECK(mscpd_dlm_decode_remaster_lock((struct mscpd_span){p, n}, &decoded) == MSCPD_WIRE_TRUNCATED);
        CHECK(mscpd_dlm_encode_failover_lock(75U, 1U, 17U, &lock, (struct mscpd_mut_span){p, n}) == MSCPD_WIRE_NO_SPACE);
        CHECK(mscpd_dlm_encode_remaster_lock(75U, 1U, 17U, &lock, (struct mscpd_mut_span){p, n}) == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(mscpd_dlm_encode_remaster_lock(75U, 1U, 17U, &lock, output) == MSCPD_WIRE_OK);
    p[110] = 0xf1U;
    CHECK(mscpd_dlm_decode_remaster_lock(input, &decoded) == MSCPD_WIRE_INVALID);
    p[8] = 0x82U; p[34] = 0xfaU;
    struct mscpd_dlm_rebuild_reply reply;
    const uint8_t functions[] = {1U, 8U};
    for (size_t i = 0; i < sizeof(functions); ++i) {
        p[9] = functions[i];
        CHECK(mscpd_dlm_decode_rebuilt_grant(input, 17U, 0x83U, &reply) == MSCPD_WIRE_OK);
        CHECK(reply.master_lock == lock.request.process_id && reply.process_lock == lock.request.process_lock);
        CHECK(reply.rebuild_sequence == lock.request.rebuild_sequence && reply.partial_sequence == lock.partial_sequence);
        CHECK(mscpd_dlm_decode_rebuilt_grant(input, 9U, 0x83U, &reply) == MSCPD_WIRE_INVALID);
        CHECK(mscpd_dlm_decode_rebuilt_grant(input, 17U, 0x84U, &reply) == MSCPD_WIRE_INVALID);
    }
    p[9] = 21U;
    CHECK(mscpd_dlm_decode_rebuilt_grant(input, 17U, 0x83U, &reply) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(bytes[0] == 0x42U && bytes[sizeof(bytes)-1U] == 0x64U);
    return 0;
}

static int test_remaster_messages(void)
{
    uint8_t storage[MSCPD_DLM_P27_SIZE + 2U];
    uint8_t *p = storage + 1U;
    struct mscpd_span input = {p, MSCPD_DLM_P27_SIZE};
    struct mscpd_mut_span out = {p, MSCPD_DLM_P27_SIZE};
    struct mscpd_dlm_remaster event;
    struct mscpd_dlm_remaster_value value;
    struct mscpd_dlm_remaster_reply reply;
    static const uint8_t functions[] = {14, 15, 16, 17, 19, 20};
    static const uint8_t states[] = {0xfa, 0xfb, 0xfe, 0xf5};
    memset(storage, 0xe7, sizeof(storage));
    p[8] = 2U; p[46] = 3U; p[47] = 3U;
    p[48] = 0U; p[49] = 0xffU; p[50] = 7U;
    for (size_t i = 0; i < sizeof(functions); ++i) {
        p[9] = functions[i];
        bool one_way = p[9] == 17U || p[9] == 19U;
        (void)mscpd_wire_write_le32(out, 4U, one_way ? 0U : 0x01ffaabbU);
        (void)mscpd_wire_write_le32(out, 28U, 0x12345678U);
        (void)mscpd_wire_write_le32(out, 32U, 0xabcdefffU);
        (void)mscpd_wire_write_le32(out, 12U, 0xbad01234U);
        for (size_t n = 0; n < input.size; ++n)
            CHECK(mscpd_dlm_decode_remaster((struct mscpd_span){p, n}, &event) == MSCPD_WIRE_TRUNCATED);
        CHECK(mscpd_dlm_decode_remaster((struct mscpd_span){p, input.size+1U}, &event) == MSCPD_WIRE_UNSUPPORTED);
        CHECK(mscpd_dlm_decode_remaster(input, &event) == MSCPD_WIRE_OK);
        CHECK(event.header.function == p[9] && event.rebuild_sequence == 0x1234U && event.partial_sequence == 0xbad0U);
        CHECK(event.group == 0xe7e7U && event.access_mode == 3U && event.name.size == 3U && event.name.data[1] == 0xffU);
        CHECK(event.new_master == (p[9] == 15U ? 0x12345678U : 0U));
        CHECK(event.original_rebuild == (p[9] == 15U ? 0xefffU : 0U));
        CHECK(event.original_partial == (p[9] == 15U ? 0xabcdU : 0U));
        CHECK(event.expected_done == (p[9] == 19U ? 0x5678U : 0U));
        (void)mscpd_wire_write_le32(out, 4U, one_way ? 1U : 0U);
        CHECK(mscpd_dlm_decode_remaster(input, &event) == MSCPD_WIRE_INVALID);
    }
    /* The name may come directly from a received message reused for output. */
    (void)mscpd_wire_write_le32(out, 4U, 1U);
    p[47] = 31U;
    CHECK(mscpd_dlm_encode_remaster_complete(0xfffeU, 0x10U, 0x10203040U, 2U, 0xabU,
        0xe7e7U, 3U, (struct mscpd_span){p+48U, 31U}, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_dlm_decode_remaster(input, &event) == MSCPD_WIRE_OK);
    CHECK(event.header.function == 20U && event.header.sequence == 0xfffeU && event.header.response_id == 0x10203040U);
    CHECK(event.name.size == 31U && event.name.data[0] == 0U && event.name.data[1] == 0xffU && event.name.data[30] == 0xe7U);
    uint32_t hash;
    CHECK(mscpd_dlm_root_hash(event.group, event.access_mode, event.name, &hash) == MSCPD_WIRE_OK && event.hash == hash);
    p[47] = 32U; CHECK(mscpd_dlm_decode_remaster(input, &event) == MSCPD_WIRE_INVALID);
    for (size_t i = 0; i < sizeof(states); ++i) {
        CHECK(mscpd_dlm_encode_remaster_reply(15U, 2U, 13U, 0x1fU, 0xabcU,
            (enum mscpd_dlm_remaster_result)states[i], out) == MSCPD_WIRE_OK);
        CHECK(p[8] == 0x82U && p[9] == 21U && p[34] == states[i]);
        CHECK(mscpd_dlm_decode_remaster_reply(input, &reply) == MSCPD_WIRE_OK);
        CHECK(reply.result == states[i] && reply.header.response_id == 13U && reply.partial_sequence == 0xabcU);
    }
    p[34] = 0U; CHECK(mscpd_dlm_decode_remaster_reply(input, &reply) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 2U; p[9] = 26U; memset(p+4U, 0, 4U);
    (void)mscpd_wire_write_le32(out, 20U, 0x80000001U);
    (void)mscpd_wire_write_le32(out, 24U, 0xf0000023U);
    (void)mscpd_wire_write_le32(out, 52U, 0xeeeeffffU);
    memset(p+36U, 0xdf, 16U); p[30] = 2U;
    CHECK(mscpd_dlm_decode_remaster_value(input, &value) == MSCPD_WIRE_OK);
    CHECK(value.invalid && value.value[15] == 0xdfU && value.value_sequence == 0xeeeeffffU);
    CHECK(value.process_lock == 0xf0000023U && value.master_lock == 0x80000001U);
    p[30] = 0U; CHECK(mscpd_dlm_decode_remaster_value(input, &value) == MSCPD_WIRE_OK && !value.invalid);
    memset(p+24U, 0, 4U); CHECK(mscpd_dlm_decode_remaster_value(input, &value) == MSCPD_WIRE_INVALID);
    CHECK(storage[0] == 0xe7U && storage[sizeof(storage)-1U] == 0xe7U);
    CHECK(mscpd_dlm_encode_remaster_wait(11U, 9U, 0x89U, 1U, 7U, 0xabcdU, 0x8172U, out) == MSCPD_WIRE_OK);
    CHECK(p[8] == 0x82U && p[9] == MSCPD_DLM_NEW_LOCK && p[4] == 0x89U && p[34] == 0xf7U);
    CHECK(p[35] == 0xcdU && p[36] == 0xabU && p[37] == 0x72U && p[38] == 0x81U);
    for (size_t n = 0; n < out.size; ++n) {
        CHECK(mscpd_dlm_encode_remaster_wait(11U, 9U, 0x89U, 1U, 7U, 1U, 2U,
            (struct mscpd_mut_span){p, n}) == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(storage[0] == 0xe7U && storage[sizeof(storage)-1U] == 0xe7U);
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
    CHECK(test_remaster_messages() == 0);
    CHECK(test_rebuilt_process_lock() == 0);
    CHECK(test_deadlock_search() == 0);
    CHECK(test_deadlock_found() == 0);
    CHECK(test_root_request() == 0);
    CHECK(test_grant() == 0);
    CHECK(test_conversion() == 0);
    CHECK(test_process_lock() == 0);
    CHECK(test_return_directory_entry() == 0);
    CHECK(test_enter_dir() == 0);
    CHECK(test_directory_routing() == 0);
    puts("DLM wire tests passed");
    return 0;
}
