/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/join.h"
#include <string.h>

static bool same_system(const struct mscpd_cluster_identity *a, const struct mscpd_cluster_identity *b)
{
    return memcmp(a->system_id, b->system_id, sizeof(a->system_id)) == 0;
}

static bool same_incarnation(const struct mscpd_cluster_identity *a, const struct mscpd_cluster_identity *b)
{
    return same_system(a, b) && a->incarnation == b->incarnation;
}

enum mscpd_wire_status mscpd_join_receive_lock(struct mscpd_join *join,
    uint32_t *highest_seen, bool ready, const struct mscpd_cluster_identity *local,
    const struct mscpd_cluster_identity *peer, struct mscpd_span input, bool *accepted)
{
    static const uint8_t zero[6] = {0};
    struct mscpd_cluster_header header;
    uint32_t transaction;
    uint64_t timestamp;
    if (join == NULL || highest_seen == NULL || accepted == NULL || local == NULL || peer == NULL
        || local->incarnation == 0U || peer->incarnation == 0U
        || same_system(local, peer) || memcmp(local->system_id, zero, sizeof(zero)) == 0
        || memcmp(peer->system_id, zero, sizeof(zero)) == 0) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.facility != 1U || header.response || header.function != 3U) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < 28U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (input.data[16] != 0x20U || input.data[17] != 2U) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    (void)mscpd_wire_read_le32(input, 12U, &transaction);
    (void)mscpd_wire_read_le64(input, 20U, &timestamp);
    /* The comparison is modulo 2^32. Only a strictly newer transaction can
     * claim the transition. A busy node still remembers the new number. */
    uint32_t difference = *highest_seen - transaction;
    *accepted = false;
    if ((difference & UINT32_C(0x80000000)) == 0U) {
        return MSCPD_WIRE_OK;
    }
    *highest_seen = transaction;
    if (ready && join->phase == MSCPD_JOIN_IDLE) {
        join->local = *local;
        join->coordinator = *peer;
        join->transaction = transaction;
        join->timestamp = timestamp;
        join->phase = MSCPD_JOIN_COLLECTING;
        *accepted = true;
    }
    return MSCPD_WIRE_OK;
}

/* The data on either side of the standard transaction subheader is
 * function-specific. Do not copy padding from incoming messages. */
static enum mscpd_wire_status join_request(const struct mscpd_join *join, struct mscpd_span input,
    uint8_t phase, struct mscpd_cluster_header *header)
{
    uint32_t transaction;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header->facility != 1U || header->response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < 20U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    (void)mscpd_wire_read_le32(input, 12U, &transaction);
    if (transaction != join->transaction || input.data[16] != phase || input.data[17] != 2U) {
        return MSCPD_WIRE_INVALID;
    }
    return MSCPD_WIRE_OK;
}

static enum mscpd_wire_status stage_node(struct mscpd_join *join, struct mscpd_span input,
    const struct mscpd_cluster_identity *endpoint)
{
    struct mscpd_cluster_member node = {0};
    if (input.size < 42U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    memcpy(node.identity.system_id, input.data + 20U, sizeof(node.identity.system_id));
    (void)mscpd_wire_read_le64(input, 28U, &node.identity.incarnation);
    (void)mscpd_wire_read_le32(input, 36U, &node.csid);
    (void)mscpd_wire_read_le16(input, 40U, &node.node_id);
    size_t index = node.csid & UINT16_MAX;
    if (endpoint == NULL || !same_incarnation(endpoint, &node.identity)
        || node.csid == 0U || index >= MSCPD_CLUSTER_SLOTS) {
        return MSCPD_WIRE_INVALID;
    }
    for (size_t i = 0; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *existing = &join->members[i];
        if (existing->csid == 0U) {
            continue;
        }
        if (i == index) {
            if (existing->csid != node.csid || existing->node_id != node.node_id
                || !same_incarnation(&existing->identity, &node.identity)) {
                return MSCPD_WIRE_INVALID;
            }
        } else if (same_system(&existing->identity, &node.identity)) {
            return MSCPD_WIRE_INVALID;
        }
    }
    join->members[index] = node;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_description(struct mscpd_join *join,
    struct mscpd_span input, const struct mscpd_cluster_identity *endpoint)
{
    struct mscpd_cluster_header header;
    uint16_t index, sequence;
    if (join == NULL || join->phase != MSCPD_JOIN_COLLECTING) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = join_request(join, input, 0x20U, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.function == 5U) {
        return stage_node(join, input, endpoint);
    }
    if (header.function != 6U) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < 24U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    (void)mscpd_wire_read_le16(input, 20U, &index);
    (void)mscpd_wire_read_le16(input, 22U, &sequence);
    if (index >= MSCPD_CLUSTER_SLOTS) {
        return MSCPD_WIRE_INVALID;
    }
    uint8_t bit = (uint8_t)(1U << (index % 8U));
    if ((join->vector_received[index / 8U] & bit) != 0U && join->previous_sequence[index] != sequence) {
        return MSCPD_WIRE_INVALID;
    }
    join->previous_sequence[index] = sequence;
    join->vector_received[index / 8U] |= bit;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_prepare(struct mscpd_join *join, struct mscpd_span input)
{
    struct mscpd_cluster_join proposal;
    bool local = false, coordinator = false;
    if (join == NULL || join->phase != MSCPD_JOIN_COLLECTING) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_join(input, &proposal);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (proposal.transaction != join->transaction) {
        return MSCPD_WIRE_INVALID;
    }
    /* A voting quorum disk needs its own validated membership record. */
    if ((proposal.flags & 1U) != 0U) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    for (size_t i = 0; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *member = &join->members[i];
        uint8_t bit = (uint8_t)(1U << (i % 8U));
        bool proposed = (proposal.member_map[i / 8U] & bit) != 0U;
        if (proposed != (member->csid != 0U)) {
            return MSCPD_WIRE_INVALID;
        }
        if (proposed) {
            local |= same_incarnation(&member->identity, &join->local);
            coordinator |= same_incarnation(&member->identity, &join->coordinator);
        }
    }
    if (!local || !coordinator) {
        return MSCPD_WIRE_INVALID;
    }
    join->proposal = proposal;
    join->phase = MSCPD_JOIN_PREPARED;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_phase_two(struct mscpd_join *join, struct mscpd_span input)
{
    struct mscpd_cluster_header header;
    if (join == NULL || join->phase != MSCPD_JOIN_PREPARED) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = join_request(join, input, 0x60U, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.function != 10U) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (header.response_id != 0U) {
        return MSCPD_WIRE_INVALID;
    }
    uint16_t full = join->proposal.rebuild_sequence;
    uint16_t directory = join->proposal.directory_sequence;
    uint16_t partial = join->proposal.partial_sequence;
    switch (join->proposal.rebuild_type) {
    case 1U: /* Merge reuses the current generations. */
        break;
    case 3U: /* Directory rebuild. */
        ++directory;
        ++partial;
        break;
    case 4U: /* A full rebuild first aligns both subordinate generations. */
        ++full;
        directory = partial = full;
        break;
    default:
        return MSCPD_WIRE_UNSUPPORTED;
    }
    join->rebuild_sequence = full;
    join->directory_sequence = directory;
    join->partial_sequence = partial;
    join->membership_sequence = join->proposal.membership_sequence + UINT32_C(1);
    join->quorum = join->proposal.quorum;
    join->expected_votes = join->proposal.expected_votes;
    join->rebuild_type = join->proposal.rebuild_type;
    join->phase = MSCPD_JOIN_REBUILD;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_ready(struct mscpd_join *join, uint32_t transaction,
    uint32_t step, uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    struct mscpd_mut_span output)
{
    if (join == NULL || join->phase != MSCPD_JOIN_REBUILD || join->transaction != transaction
        || join->barrier != MSCPD_JOIN_LOCAL_WORK || join->released_step == UINT32_MAX
        || step != join->released_step + 1U) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_encode_ready(transaction, step,
        sequence, acknowledged, response_id, output);
    if (status == MSCPD_WIRE_OK) {
        join->ready_response_id = response_id;
        join->barrier = MSCPD_JOIN_WAIT_READY_REPLY;
    }
    return status;
}

enum mscpd_wire_status mscpd_join_receive_step(struct mscpd_join *join, struct mscpd_span input)
{
    struct mscpd_cluster_step event;
    if (join == NULL || join->phase != MSCPD_JOIN_REBUILD) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_step(input, &event);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (event.kind == MSCPD_CLUSTER_READY_REPLY) {
        if (join->barrier != MSCPD_JOIN_WAIT_READY_REPLY
            || event.header.response_id != join->ready_response_id) {
            return MSCPD_WIRE_INVALID;
        }
        /* A coordinator can decline while it is still on another transition.
         * Its reply describes its own state. Correlate the negative result
         * by the outstanding request ID on this connection. */
        if (event.accepted && event.transaction != join->transaction) {
            return MSCPD_WIRE_INVALID;
        }
        join->barrier = event.accepted ? MSCPD_JOIN_WAIT_DOSTEP : MSCPD_JOIN_LOCAL_WORK;
    } else if (event.kind == MSCPD_CLUSTER_DOSTEP) {
        if (join->barrier != MSCPD_JOIN_WAIT_DOSTEP || event.transaction != join->transaction
            || event.step != join->released_step + 1U) {
            return MSCPD_WIRE_INVALID;
        }
        join->released_step = event.step;
        join->barrier = MSCPD_JOIN_LOCAL_WORK;
    } else {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    return MSCPD_WIRE_OK;
}
