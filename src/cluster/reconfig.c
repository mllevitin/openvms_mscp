/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/reconfig.h"
#include <string.h>

static bool mapped(const uint8_t *map, size_t slot)
{
    return (map[slot / 8U] & (1U << (slot % 8U))) != 0U;
}

static bool contains(const uint8_t *reachable, const uint8_t *proposed)
{
    for (size_t i = 0U; i < MSCPD_CLUSTER_VECTOR_BYTES; ++i) {
        if ((reachable[i] & proposed[i]) != proposed[i]) {
            return false;
        }
    }
    return true;
}

static enum mscpd_wire_status control(struct mscpd_span input, uint8_t function,
    uint8_t phase, bool needs_reply, uint32_t *transaction)
{
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.facility != 1U || header.response || header.function != function
        || input.size > MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if ((header.response_id != 0U) != needs_reply || input.data[16] != phase || input.data[17] != 3U) {
        return MSCPD_WIRE_INVALID;
    }
    return mscpd_wire_read_le32(input, 12U, transaction);
}

enum mscpd_wire_status mscpd_reconfig_begin(struct mscpd_reconfig *change, const struct mscpd_join *view,
    uint32_t sender, uint32_t *highest_seen, struct mscpd_span input, bool *accepted)
{
    size_t slot = sender & UINT16_MAX;
    if (!change || !view || !highest_seen || !accepted || !sender || slot >= MSCPD_CLUSTER_SLOTS
        || view->phase != MSCPD_JOIN_REBUILD || view->released_step != 12U
        || sender != view->members[slot].csid
        || memcmp(view->local.system_id, view->members[slot].identity.system_id, sizeof(view->local.system_id)) == 0) {
        return MSCPD_WIRE_INVALID;
    }
    uint32_t transaction;
    enum mscpd_wire_status status = control(input, 3U, 0x20U, true, &transaction);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    *accepted = false;
    if (((*highest_seen - transaction) & UINT32_C(0x80000000)) == 0U) {
        return MSCPD_WIRE_OK;
    }
    *highest_seen = transaction;
    if (change->phase == MSCPD_RECONFIG_IDLE) {
        change->phase = MSCPD_RECONFIG_LOCKED;
        change->transaction = transaction;
        change->previous_transaction = view->transaction;
        change->coordinator = sender;
        (void)mscpd_wire_read_le64(input, 20U, &change->timestamp);
        *accepted = true;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_reconfig_topology(struct mscpd_reconfig *change, uint32_t sender,
    const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output)
{
    if (!change || !reachable || change->phase != MSCPD_RECONFIG_LOCKED || change->coordinator != sender) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_topology request;
    enum mscpd_wire_status status = mscpd_cluster_decode_topology(input, &request);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (request.transaction != change->transaction || request.header.response) {
        return MSCPD_WIRE_INVALID;
    }
    status = mscpd_cluster_topology_reply(&request, reachable, sequence, acknowledged, output);
    if (status == MSCPD_WIRE_OK) {
        memcpy(change->remote_map, request.reachable, sizeof(change->remote_map));
        change->phase = MSCPD_RECONFIG_TOPOLOGY;
    }
    return status;
}

enum mscpd_wire_status mscpd_reconfig_prepare(struct mscpd_reconfig *change, const struct mscpd_join *view,
    uint32_t sender, const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], struct mscpd_span input, bool *accepted)
{
    if (!change || !view || !reachable || !accepted || change->phase != MSCPD_RECONFIG_TOPOLOGY
        || change->coordinator != sender || (sender & UINT16_MAX) >= MSCPD_CLUSTER_SLOTS
        || view->transaction != change->previous_transaction) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_reconfig proposal;
    enum mscpd_wire_status status = mscpd_cluster_decode_reconfig(input, &proposal);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (proposal.transaction != change->transaction) {
        return MSCPD_WIRE_INVALID;
    }
    *accepted = false;
    if (proposal.membership_sequence != view->membership_sequence
        || proposal.formation_time != view->proposal.formation_time || (proposal.flags & 1U) != 0U
        || memcmp(proposal.founder, view->proposal.founder, sizeof(proposal.founder)) != 0
        || !proposal.quorum || proposal.rebuild_type < 2U || proposal.rebuild_type > 4U
        || !mapped(proposal.member_map, sender & UINT16_MAX)
        || !contains(reachable, proposal.member_map) || !contains(change->remote_map, proposal.member_map)) {
        return MSCPD_WIRE_OK;
    }
    bool local = false;
    for (size_t slot = 0U; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
        if (!mapped(proposal.member_map, slot)) {
            continue;
        }
        const struct mscpd_cluster_member *member = &view->members[slot];
        if (!member->csid) {
            return MSCPD_WIRE_OK;
        }
        if (memcmp(member->identity.system_id, view->local.system_id, sizeof(view->local.system_id)) == 0
            && member->identity.incarnation == view->local.incarnation) {
            local = true;
        }
    }
    if (local) {
        change->proposal = proposal;
        change->phase = MSCPD_RECONFIG_PREPARED;
        *accepted = true;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_reconfig_finish(struct mscpd_reconfig *change, struct mscpd_join *view,
    uint32_t sender, const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], struct mscpd_span input)
{
    if (!change || !view || !reachable || change->phase == MSCPD_RECONFIG_IDLE || sender != change->coordinator
        || (sender & UINT16_MAX) >= MSCPD_CLUSTER_SLOTS || view->transaction != change->previous_transaction) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    uint32_t transaction;
    bool abort = header.function == 4U;
    status = control(input, abort ? 4U : 10U, abort ? 0x50U : 0x60U, false, &transaction);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (transaction != change->transaction) {
        return MSCPD_WIRE_INVALID;
    }
    if (!abort) {
        const struct mscpd_cluster_reconfig *p = &change->proposal;
        if (change->phase != MSCPD_RECONFIG_PREPARED || !contains(reachable, p->member_map)) {
            return MSCPD_WIRE_INVALID;
        }
        view->coordinator = view->members[sender & UINT16_MAX].identity;
        view->transaction = transaction;
        view->timestamp = change->timestamp;
        view->quorum = p->quorum;
        view->expected_votes = p->expected_votes;
        view->rebuild_type = p->rebuild_type;
        view->membership_sequence = p->membership_sequence + UINT32_C(1);
        for (size_t slot = 0U; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
            if (!mapped(p->member_map, slot)) {
                view->members[slot] = (struct mscpd_cluster_member){0};
            }
        }
        if (p->rebuild_type == 4U) {
            ++view->rebuild_sequence;
            view->directory_sequence = view->rebuild_sequence;
            view->partial_sequence = view->rebuild_sequence;
        } else {
            if (p->rebuild_type == 3U) {
                ++view->directory_sequence;
            }
            ++view->partial_sequence;
        }
        view->barrier = MSCPD_JOIN_LOCAL_WORK;
        view->released_step = 0U;
        view->ready_response_id = 0U;
    }
    *change = (struct mscpd_reconfig){0};
    return MSCPD_WIRE_OK;
}
