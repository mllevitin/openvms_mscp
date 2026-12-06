/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/admission.h"

#include <string.h>

uint16_t mscpd_cm_next(uint16_t sequence)
{
    return sequence == UINT16_MAX ? 1U : (uint16_t)(sequence + 1U);
}

/* Zero is the initial watermark and never appears in the sequence ring. */
static unsigned int distance(uint16_t from, uint16_t to)
{
    return to >= from ? (unsigned int)to - from : (unsigned int)UINT16_MAX - from + to;
}

bool mscpd_cm_received(struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *header)
{
    if (stream == NULL || header == NULL || header->sequence != mscpd_cm_next(stream->received)
        || (header->acknowledged == 0U && stream->peer_ack != 0U)
        || distance(stream->peer_ack, header->acknowledged) > distance(stream->peer_ack, stream->sent)) {
        return false;
    }
    stream->received = header->sequence;
    stream->peer_ack = header->acknowledged;
    return true;
}

bool mscpd_cm_ack_covers(uint16_t previous, uint16_t acknowledged, uint16_t sequence)
{
    return sequence != 0U && acknowledged != 0U && sequence != previous
        && distance(previous, sequence) <= distance(previous, acknowledged);
}

bool mscpd_cm_ack_due(const struct mscpd_cm_stream *stream, uint8_t peer_limit)
{
    return stream != NULL && peer_limit != 0U && distance(stream->last_ack_sent, stream->received) >= peer_limit;
}

static enum mscpd_wire_status begin_message(const struct mscpd_cm_stream *stream,
    uint8_t facility, uint8_t function, uint32_t response_id, struct mscpd_mut_span output)
{
    if (stream == NULL || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_CLUSTER_P27_MESSAGE_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, mscpd_cm_next(stream->sent));
    (void)mscpd_wire_write_le16(output, 2U, stream->received);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = facility;
    output.data[9] = function;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_candidate_status(const struct mscpd_candidate_status *node,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    if (node == NULL || node->reference_time == 0U || node->vc_timeout_seconds == 0U) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = begin_message(stream, 1U, 1U, 0U, output);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    /* A nonvoting candidate has no formation time, lock directory or quorum disk. */
    output.data[12] = 0x10U; /* No access to a quorum file. */
    (void)mscpd_wire_write_le16(output, 20U, 1U);
    (void)mscpd_wire_write_le64(output, 64U, node->reference_time);
    (void)mscpd_wire_write_le32(output, 72U, node->vc_timeout_seconds);
    (void)mscpd_wire_write_le16(output, 76U, 1U);
    (void)mscpd_wire_write_le32(output, 84U, node->uptime_seconds);
    memcpy(output.data + 88U, node->software_version, sizeof(node->software_version));
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_first_enter(const struct mscpd_cm_stream *stream,
    struct mscpd_mut_span output)
{
    enum mscpd_wire_status status = begin_message(stream, 1U, 2U, 0U, output);
    if (status == MSCPD_WIRE_OK) {
        output.data[17] = 2U; /* JOIN, before a coordinator assigns a transaction. */
    }
    return status;
}

enum mscpd_wire_status mscpd_cm_ack(const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    return begin_message(stream, 4U, 0U, 0U, output);
}

bool mscpd_cm_slots_complete(const struct mscpd_join *join)
{
    if (join == NULL || join->phase != MSCPD_JOIN_COLLECTING) {
        return false;
    }
    for (size_t i = 0U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (join->members[i].csid == 0U && (join->vector_received[i / 8U] & (1U << (i % 8U))) == 0U) {
            return false;
        }
    }
    return true;
}

enum mscpd_wire_status mscpd_cm_join_response(const struct mscpd_join *join,
    const struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *request,
    bool accepted, struct mscpd_mut_span output)
{
    if (join == NULL || request == NULL || request->facility != 1U || request->response
        || request->response_id == 0U || (request->function != 3U && request->function != 5U
            && request->function != 9U)) {
        return MSCPD_WIRE_INVALID;
    }
    uint8_t phase;
    switch (join->phase) {
    case MSCPD_JOIN_IDLE: phase = 0U; break; /* Initial state of a fresh candidate. */
    case MSCPD_JOIN_COLLECTING: phase = 0x20U; break;
    case MSCPD_JOIN_PREPARED: phase = 0x40U; break;
    default: return MSCPD_WIRE_INVALID;
    }
    if (accepted && join->phase != (request->function == 9U ? MSCPD_JOIN_PREPARED : MSCPD_JOIN_COLLECTING)) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = begin_message(stream, 0x81U, request->function,
        request->response_id, output);
    if (status == MSCPD_WIRE_OK) {
        (void)mscpd_wire_write_le32(output, 12U, join->transaction);
        output.data[16] = phase;
        output.data[17] = join->phase == MSCPD_JOIN_IDLE ? 0U : 2U;
        output.data[18] = accepted ? 1U : 0U;
    }
    return status;
}
