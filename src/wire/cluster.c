/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/cluster.h"
#include <string.h>

enum mscpd_wire_status mscpd_cluster_decode_connect(
    struct mscpd_span input, struct mscpd_cluster_connect *result)
{
    struct mscpd_cluster_connect c = {0};
    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (input.size < MSCPD_CLUSTER_CONNECT_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (input.size != MSCPD_CLUSTER_CONNECT_SIZE) {
        return MSCPD_WIRE_INVALID;
    }
    c.eco = input.data[0];
    c.version = input.data[1];
    c.kind = input.data[2];
    c.ack_limit = input.data[3];
    (void)mscpd_wire_read_le16(input, 4U, &c.quorum);
    (void)mscpd_wire_read_le16(input, 6U, &c.votes);
    (void)mscpd_wire_read_le16(input, 8U, &c.members);
    c.cluster_flags = input.data[10];
    c.connection_flags = input.data[11];
    (void)mscpd_wire_read_le16(input, 12U, &c.last_received);
    c.cluster_version = input.data[14];
    *result = c;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_encode_connect(
    const struct mscpd_cluster_connect *c, struct mscpd_mut_span output)
{
    if (c == NULL || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_CLUSTER_CONNECT_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    output.data[0] = c->eco;
    output.data[1] = c->version;
    output.data[2] = c->kind;
    output.data[3] = c->ack_limit;
    (void)mscpd_wire_write_le16(output, 4U, c->quorum);
    (void)mscpd_wire_write_le16(output, 6U, c->votes);
    (void)mscpd_wire_write_le16(output, 8U, c->members);
    output.data[10] = c->cluster_flags;
    output.data[11] = c->connection_flags;
    (void)mscpd_wire_write_le16(output, 12U, c->last_received);
    output.data[14] = c->cluster_version;
    output.data[15] = 0;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_decode_join(
    struct mscpd_span input, struct mscpd_cluster_join *result)
{
    struct mscpd_cluster_join j = {0};
    enum mscpd_wire_status status;
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    status = mscpd_cluster_decode_header(input, &j.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (j.header.facility != 1U || j.header.function != 9U || j.header.response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    /* The common P27 join layout includes the time differential at offset 106. */
    if (input.size < 114U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (input.data[16] != 0x40U || input.data[17] != 2U) {
        return MSCPD_WIRE_INVALID;
    }
    (void)mscpd_wire_read_le32(input, 12U, &j.transaction);
    (void)mscpd_wire_read_le16(input, 20U, &j.next_csid);
    (void)mscpd_wire_read_le16(input, 22U, &j.quorum);
    j.rebuild_type = input.data[24];
    (void)mscpd_wire_read_le16(input, 26U, &j.quorum_disk_votes);
    (void)mscpd_wire_read_le64(input, 32U, &j.formation_time);
    j.flags = input.data[48];
    memcpy(j.founder, input.data + 49U, sizeof(j.founder));
    memcpy(j.member_map, input.data + 55U, sizeof(j.member_map));
    (void)mscpd_wire_read_le32(input, 87U, &j.generation);
    (void)mscpd_wire_read_le32(input, 92U, &j.membership_sequence);
    (void)mscpd_wire_read_le16(input, 96U, &j.expected_votes);
    (void)mscpd_wire_read_le16(input, 98U, &j.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 100U, &j.directory_sequence);
    (void)mscpd_wire_read_le16(input, 102U, &j.partial_sequence);
    *result = j;
    return MSCPD_WIRE_OK;
}
