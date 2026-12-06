/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/master.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    const uint32_t a = 0x10001, b = 0x10002, local = 0x20003, process = 0xaabbccdd;
    const uint8_t value[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t rx[MSCPD_DLM_P27_SIZE + 1] = {0}, tx[MSCPD_DLM_P27_SIZE + 1] = {0};
    struct mscpd_mut_span message = {rx + 1, sizeof(rx) - 1}, output = {tx + 1, sizeof(tx) - 1};
    struct mscpd_span input = {message.data, message.size}, result = {output.data, output.size};
    struct mscpd_dlm_root_request request = {.rebuild_sequence = 3, .directory_sequence = 9,
        .process_id = 123, .process_lock = process, .requested_mode = MSCPD_LOCK_NL,
        .flags = 16, .access_mode = 3, .name = {(const uint8_t *)"root", 4}, .requested_end = UINT32_MAX};
    struct mscpd_dlm_master master = {0};
    struct mscpd_dlm_grant grant;
    uint32_t aid, bid, count, recipient;
    bool reply = false;
    CHECK(mscpd_master_start(&master, 3, 9));
    CHECK(!mscpd_master_start(&master, 3, 9));
    CHECK(mscpd_dlm_encode_root_request(1, 0, 111, &request, message) == MSCPD_WIRE_OK);
    CHECK(!mscpd_master_receive(&master, a, (struct mscpd_span){input.data, 131}, 1, 1, output, &reply));
    message.data[28] = 20; /* A failed new NOQUEUE request must allocate no copy. */
    message.data[30] = MSCPD_LOCK_EX;
    CHECK(mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && reply && output.data[34] == 0xfc);
    uint16_t condition;
    CHECK(mscpd_wire_read_le16(result, 32, &condition) == MSCPD_WIRE_OK && condition == 0x09b8);
    CHECK(!master.copies);
    message.data[28] = 16;
    message.data[30] = MSCPD_LOCK_NL;
    message.data[111] = 1;
    CHECK(!mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && !master.copies);
    message.data[111] = 0;
    CHECK(mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && reply && output.data[34] == 0xfa);
    CHECK(mscpd_wire_read_le32(result, 20, &aid) == MSCPD_WIRE_OK && aid);
    CHECK(!mscpd_master_receive(&master, a, input, 2, 1, output, &reply));
    CHECK(mscpd_master_receive(&master, b, input, 1, 1, output, &reply));
    CHECK(mscpd_wire_read_le32(result, 20, &bid) == MSCPD_WIRE_OK && bid && bid != aid);
    message.data[9] = MSCPD_DLM_CONVERT_REQUEST;
    message.data[30] = MSCPD_LOCK_EX;
    (void)mscpd_wire_write_le32(message, 20, aid);
    (void)mscpd_wire_write_le16(message, 28, 6);
    CHECK(!mscpd_master_receive(&master, b, input, 2, 2, output, &reply));
    CHECK(!mscpd_master_receive(&master, 0x20001, input, 2, 2, output, &reply));
    CHECK(mscpd_master_receive(&master, a, input, 2, 2, output, &reply) && output.data[34] == 0xfc);
    (void)mscpd_wire_write_le16(message, 28, 3);
    CHECK(mscpd_master_receive(&master, a, input, 3, 3, output, &reply) && output.data[34] == 0xfb);
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    message.data[8] = MSCPD_CLUSTER_LOCK_INFO;
    message.data[9] = 1;
    (void)mscpd_wire_write_le32(message, 24, aid);
    (void)mscpd_wire_write_le32(message, 28, process);
    (void)mscpd_wire_write_le16(message, 80, 2);
    CHECK(mscpd_master_info(&master, local, a, input, 4, 4, output) && output.data[32] == 4);
    (void)mscpd_wire_write_le16(message, 80, 3);
    CHECK(mscpd_master_info(&master, local, b, input, 4, 4, output) && output.data[32] == 2);
    CHECK(mscpd_master_info(&master, local, a, input, 4, 4, output) && output.data[32] == 1);
    CHECK(mscpd_wire_read_le32(result, 44, &count) == MSCPD_WIRE_OK && count == 2);
    CHECK(mscpd_wire_read_le32(result, 68, &count) == MSCPD_WIRE_OK && count == 1);
    CHECK(mscpd_wire_read_le32(result, 72, &count) == MSCPD_WIRE_OK && count == local);
    CHECK(mscpd_master_release(&master, value));
    CHECK(!mscpd_master_release(&master, value));
    CHECK(mscpd_master_next(&master, &recipient, &grant) && recipient == a && grant.master_lock == aid
        && grant.granted_mode == MSCPD_LOCK_EX && grant.value_sequence == 1 && !memcmp(grant.value, value, 16));
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    CHECK(mscpd_dlm_encode_dequeue(5, 5, &grant, message) == MSCPD_WIRE_OK);
    (void)mscpd_wire_write_le16(message, 14, 8);
    CHECK(!mscpd_master_receive(&master, a, input, 5, 5, output, &reply));
    (void)mscpd_wire_write_le16(message, 14, 9);
    CHECK(mscpd_master_receive(&master, a, input, 5, 5, output, &reply) && !reply);
    CHECK(!mscpd_master_receive(&master, a, input, 5, 5, output, &reply));
    (void)mscpd_wire_write_le32(message, 20, bid);
    CHECK(mscpd_master_receive(&master, b, input, 5, 5, output, &reply) && !reply && !master.copies);
    mscpd_master_destroy(&master);
    puts("Root master arbitration and distributed lock information passed");
    return 0;
}
