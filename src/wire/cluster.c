/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/cluster.h"
#include <string.h>

enum mscpd_wire_status mscpd_cluster_decode_csp(struct mscpd_span input, struct mscpd_cluster_csp *result)
{
    struct mscpd_cluster_csp csp = {0};
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &csp.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (csp.header.facility != MSCPD_CLUSTER_CSP || csp.header.function != 0U
        || input.size > MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (csp.header.response_id == 0U) {
        return MSCPD_WIRE_INVALID;
    }
    if (csp.header.response) {
        csp.result = input.data[24];
        if (csp.result == 0U || csp.result >= 9U) {
            return MSCPD_WIRE_UNSUPPORTED;
        }
    } else {
        csp.client = input.data[26];
        csp.server = input.data[27];
        (void)mscpd_wire_read_le32(input, 28U, &csp.descriptor_size);
    }
    *result = csp;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_no_csp(struct mscpd_span request, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output)
{
    struct mscpd_cluster_csp csp;
    enum mscpd_wire_status status = mscpd_cluster_decode_csp(request, &csp);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (csp.header.response || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_CLUSTER_P27_MESSAGE_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, csp.header.response_id);
    output.data[8] = MSCPD_CLUSTER_CSP | 0x80U;
    output.data[24] = MSCPD_CSP_NO_SERVER;
    return MSCPD_WIRE_OK;
}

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

enum mscpd_wire_status mscpd_cluster_decode_p27_status(
    struct mscpd_span input, struct mscpd_cluster_status *result)
{
    struct mscpd_cluster_status report = {0};
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &report.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (report.header.facility != 1U || report.header.function != 1U || report.header.response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (input.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    const size_t name_length = input.data[48];
    if (name_length >= sizeof(report.quorum_disk_name)) return MSCPD_WIRE_INVALID;
    memcpy(report.quorum_disk_name, input.data + 48U, name_length + 1U);
    const uint8_t flags = input.data[12];
    report.member = (flags & MSCPD_CM_STATUS_MEMBER) != 0U;
    report.shutting_down = (flags & MSCPD_CM_STATUS_SHUTDOWN) != 0U;
    report.dynamic_quorum = (flags & MSCPD_CM_STATUS_DYN_QUORUM) != 0U;
    report.quorum_file_active = (flags & MSCPD_CM_STATUS_QF_ACTIVE) != 0U;
    report.quorum_file_watcher = (flags & MSCPD_CM_STATUS_QF_WATCHER) != 0U;
    report.quorum_file_noaccess = (flags & MSCPD_CM_STATUS_QF_NOACCESS) != 0U;
    (void)mscpd_wire_read_le32(input, 44U, &report.highest_transaction);
    /* Offsets 14 and 16 are obsolete. The node's quorum and votes follow the member count. */
    (void)mscpd_wire_read_le16(input, 18U, &report.members);
    (void)mscpd_wire_read_le16(input, 20U, &report.node_quorum);
    (void)mscpd_wire_read_le16(input, 22U, &report.node_votes);
    (void)mscpd_wire_read_le16(input, 24U, &report.quorum_disk_votes);
    (void)mscpd_wire_read_le16(input, 26U, &report.lock_directory_weight);
    (void)mscpd_wire_read_le64(input, 28U, &report.formation_time);
    (void)mscpd_wire_read_le32(input, 72U, &report.max_vc_timeout_seconds);
    (void)mscpd_wire_read_le16(input, 76U, &report.expected_votes);
    memcpy(report.software_version, input.data + 88U, sizeof(report.software_version));
    *result = report;
    return MSCPD_WIRE_OK;
}

/* A topology request and its response carry the sender's own connectivity.
 * The coordinator can select a smaller set in its phase-one proposal. */
static enum mscpd_wire_status reconfig_header(struct mscpd_span input, uint8_t function,
    uint8_t phase, struct mscpd_cluster_header *header)
{
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header->facility != 1U || header->function != function || input.size > MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (!header->response_id || input.data[16] != phase || input.data[17] != 3U) {
        return MSCPD_WIRE_INVALID;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_decode_reconfig(
    struct mscpd_span input, struct mscpd_cluster_reconfig *proposal)
{
    struct mscpd_cluster_reconfig p = {0};
    if (!proposal) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = reconfig_header(input, 8U, 0x40U, &p.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (p.header.response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    (void)mscpd_wire_read_le32(input, 12U, &p.transaction);
    (void)mscpd_wire_read_le16(input, 20U, &p.next_csid);
    (void)mscpd_wire_read_le16(input, 22U, &p.quorum);
    p.rebuild_type = input.data[24];
    (void)mscpd_wire_read_le16(input, 26U, &p.quorum_disk_votes);
    (void)mscpd_wire_read_le32(input, 28U, &p.figure_of_merit);
    (void)mscpd_wire_read_le64(input, 32U, &p.formation_time);
    p.flags = input.data[48];
    memcpy(p.founder, input.data + 49U, sizeof(p.founder));
    memcpy(p.member_map, input.data + 55U, sizeof(p.member_map));
    (void)mscpd_wire_read_le32(input, 87U, &p.membership_sequence);
    (void)mscpd_wire_read_le16(input, 91U, &p.expected_votes);
    (void)mscpd_wire_read_le16(input, 96U, &p.next_node);
    *proposal = p;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_decode_topology(
    struct mscpd_span input, struct mscpd_cluster_topology *topology)
{
    struct mscpd_cluster_topology t = {0};
    if (!topology) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = reconfig_header(input, 15U, 0x30U, &t.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le32(input, 12U, &t.transaction);
    memcpy(t.reachable, input.data + 20U, sizeof(t.reachable));
    *topology = t;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_topology_reply(const struct mscpd_cluster_topology *request,
    const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], uint16_t sequence, uint16_t acknowledged,
    struct mscpd_mut_span output)
{
    if (!request || !reachable || !output.data || request->header.facility != 1U
        || request->header.response || request->header.function != 15U || !request->header.response_id) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    uint8_t message[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0};
    struct mscpd_mut_span bytes = {message, sizeof(message)};
    (void)mscpd_wire_write_le16(bytes, 0U, sequence);
    (void)mscpd_wire_write_le16(bytes, 2U, acknowledged);
    (void)mscpd_wire_write_le32(bytes, 4U, request->header.response_id);
    message[8] = 0x81U;
    message[9] = 15U;
    (void)mscpd_wire_write_le32(bytes, 12U, request->transaction);
    message[16] = 0x30U;
    message[17] = 3U;
    memcpy(message + 20U, reachable, MSCPD_CLUSTER_VECTOR_BYTES);
    memcpy(output.data, message, sizeof(message));
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_decode_enter(struct mscpd_span input, struct mscpd_cluster_enter *result)
{
    struct mscpd_cluster_header header;
    if (result == NULL) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (header.facility != 1U || header.function != 2U || header.response)
        return MSCPD_WIRE_UNSUPPORTED;
    if (input.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) return MSCPD_WIRE_TRUNCATED;
    if (input.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE || header.response_id) return MSCPD_WIRE_INVALID;

    struct mscpd_cluster_enter enter;
    uint16_t flags;
    (void)mscpd_wire_read_le16(input, 20U, &flags);
    enter.generation_valid = (flags & 1U) != 0U;
    memcpy(enter.founder, input.data + 22U, sizeof(enter.founder));
    (void)mscpd_wire_read_le64(input, 28U, &enter.formation_time);
    (void)mscpd_wire_read_le32(input, 36U, &enter.generation);
    *result = enter;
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
    (void)mscpd_wire_read_le32(input, 28U, &j.figure_of_merit);
    (void)mscpd_wire_read_le64(input, 32U, &j.formation_time);
    (void)mscpd_wire_read_le64(input, 40U, &j.current_time);
    j.flags = input.data[48];
    memcpy(j.founder, input.data + 49U, sizeof(j.founder));
    memcpy(j.member_map, input.data + 55U, sizeof(j.member_map));
    (void)mscpd_wire_read_le32(input, 87U, &j.generation);
    (void)mscpd_wire_read_le32(input, 92U, &j.membership_sequence);
    (void)mscpd_wire_read_le16(input, 96U, &j.expected_votes);
    (void)mscpd_wire_read_le16(input, 98U, &j.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 100U, &j.directory_sequence);
    (void)mscpd_wire_read_le16(input, 102U, &j.partial_sequence);
    (void)mscpd_wire_read_le16(input, 104U, &j.next_node);
    (void)mscpd_wire_read_le64(input, 106U, &j.time_differential);
    *result = j;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_encode_join(const struct mscpd_cluster_join *p,
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id, struct mscpd_mut_span output)
{
    if (!p || !sequence || !response_id || !p->transaction || !output.data) return MSCPD_WIRE_INVALID;
    if (output.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) return MSCPD_WIRE_NO_SPACE;

    memset(output.data, 0, MSCPD_CLUSTER_P27_MESSAGE_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = 1U;
    output.data[9] = 9U;
    (void)mscpd_wire_write_le32(output, 12U, p->transaction);
    output.data[16] = 0x40U;
    output.data[17] = 2U;
    (void)mscpd_wire_write_le16(output, 20U, p->next_csid);
    (void)mscpd_wire_write_le16(output, 22U, p->quorum);
    output.data[24] = p->rebuild_type;
    (void)mscpd_wire_write_le16(output, 26U, p->quorum_disk_votes);
    (void)mscpd_wire_write_le32(output, 28U, p->figure_of_merit);
    (void)mscpd_wire_write_le64(output, 32U, p->formation_time);
    (void)mscpd_wire_write_le64(output, 40U, p->current_time);
    output.data[48] = p->flags;
    memcpy(output.data + 49U, p->founder, sizeof(p->founder));
    memcpy(output.data + 55U, p->member_map, sizeof(p->member_map));
    (void)mscpd_wire_write_le32(output, 87U, p->generation);
    (void)mscpd_wire_write_le32(output, 92U, p->membership_sequence);
    (void)mscpd_wire_write_le16(output, 96U, p->expected_votes);
    (void)mscpd_wire_write_le16(output, 98U, p->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 100U, p->directory_sequence);
    (void)mscpd_wire_write_le16(output, 102U, p->partial_sequence);
    (void)mscpd_wire_write_le16(output, 104U, p->next_node);
    (void)mscpd_wire_write_le64(output, 106U, p->time_differential);
    return MSCPD_WIRE_OK;
}

#define CNX_FACILITY 1U
#define CNX_READY 11U
#define CNX_DOSTEP 12U

enum mscpd_wire_status mscpd_cluster_decode_step(
    struct mscpd_span input, struct mscpd_cluster_step *result)
{
    struct mscpd_cluster_step event = {0};
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &event.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (event.header.facility != CNX_FACILITY
        || (event.header.function != CNX_READY && event.header.function != CNX_DOSTEP)
        || (event.header.function == CNX_DOSTEP && event.header.response)) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < (event.header.response ? 19U : 20U)) {
        return MSCPD_WIRE_TRUNCATED;
    }
    (void)mscpd_wire_read_le32(input, 12U, &event.transaction);
    if (event.header.response) {
        event.kind = MSCPD_CLUSTER_READY_REPLY;
        if (input.data[18] > 1U) {
            return MSCPD_WIRE_INVALID;
        }
        event.accepted = input.data[18] == 1U;
    } else {
        event.kind = event.header.function == CNX_READY ? MSCPD_CLUSTER_READY : MSCPD_CLUSTER_DOSTEP;
        (void)mscpd_wire_read_le32(input, 16U, &event.step);
        if (event.step == 0U) {
            return MSCPD_WIRE_INVALID;
        }
    }
    *result = event;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cluster_encode_ready(uint32_t transaction, uint32_t step,
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id, struct mscpd_mut_span output)
{
    if (step == 0U || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_CLUSTER_P27_MESSAGE_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = CNX_FACILITY;
    output.data[9] = CNX_READY;
    (void)mscpd_wire_write_le32(output, 12U, transaction);
    (void)mscpd_wire_write_le32(output, 16U, step);
    return MSCPD_WIRE_OK;
}
