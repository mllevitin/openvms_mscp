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
    if (!change || !view || !highest_seen || !accepted || !slot || slot >= MSCPD_CLUSTER_SLOTS
        || !mscpd_join_recovered(view)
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

/* For a cluster voting through nodes, the merit of a fully connected
 * group is 256 per vote plus one per node. Search only groups containing
 * the local member. An equally ranked proposal stands. */
struct subcluster {
    uint32_t merit[MSCPD_CLUSTER_SLOTS];
    uint8_t links[MSCPD_CLUSTER_SLOTS][MSCPD_CLUSTER_VECTOR_BYTES];
};

static bool better_group(const struct subcluster *graph, uint8_t available[MSCPD_CLUSTER_VECTOR_BYTES],
    uint32_t chosen, uint32_t upper, uint32_t proposed)
{
    while (upper > proposed) {
        if (chosen > proposed) {
            return true;
        }
        size_t first = 1U;
        while (first < MSCPD_CLUSTER_SLOTS && !mapped(available, first)) {
            ++first;
        }
        if (first == MSCPD_CLUSTER_SLOTS) {
            return false;
        }
        uint8_t rest[MSCPD_CLUSTER_VECTOR_BYTES], included[MSCPD_CLUSTER_VECTOR_BYTES];
        memcpy(rest, available, sizeof(rest));
        uint32_t group = 0U, included_merit = 0U;
        for (size_t i = first; i < MSCPD_CLUSTER_SLOTS; ++i) {
            if (!mapped(available, i)) {
                continue;
            }
            /* Members with identical remaining neighbours can enter or
             * leave together. Each row includes the member itself. */
            size_t b = 0U;
            while (b < sizeof(rest) && !((graph->links[i][b] ^ graph->links[first][b]) & available[b])) {
                ++b;
            }
            if (b == sizeof(rest)) {
                rest[i / 8U] &= (uint8_t)~(1U << (i % 8U));
                group += graph->merit[i];
            }
        }
        for (size_t b = 0U; b < sizeof(rest); ++b) {
            included[b] = rest[b] & graph->links[first][b];
        }
        for (size_t i = first + 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
            if (mapped(included, i)) {
                included_merit += graph->merit[i];
            }
        }
        if (better_group(graph, included, chosen + group, chosen + group + included_merit, proposed)) {
            return true;
        }
        memcpy(available, rest, sizeof(rest));
        upper -= group;
    }
    return false;
}

static enum mscpd_wire_status compare_subclusters(const struct mscpd_join *view,
    const struct mscpd_reconfig_node nodes[MSCPD_CLUSTER_SLOTS], const struct mscpd_reconfig *change,
    const struct mscpd_cluster_reconfig *proposal, size_t local, bool *accepted)
{
    struct subcluster graph = {0};
    uint8_t available[MSCPD_CLUSTER_VECTOR_BYTES] = {0};
    uint32_t upper = 0U;
    size_t sender = change->coordinator & UINT16_MAX;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (!view->members[i].csid || !mapped(nodes[local].reachable, i)) {
            continue;
        }
        if (nodes[i].csid != view->members[i].csid) {
            return MSCPD_WIRE_INVALID;
        }
        const uint8_t *row = i == sender ? change->remote_map : nodes[i].reachable;
        if (!mapped(row, i)) {
            return MSCPD_WIRE_INVALID;
        }
        if (!mapped(row, local)) {
            continue;
        }
        graph.merit[i] = (uint32_t)nodes[i].votes * 256U + 1U;
        upper += graph.merit[i];
        if (i != local) {
            available[i / 8U] |= (uint8_t)(1U << (i % 8U));
        }
        /* Each edge requires connectivity in both directions. */
        for (size_t j = 1U; j <= i; ++j) {
            const uint8_t *other = j == sender ? change->remote_map : nodes[j].reachable;
            if (graph.merit[j] && mapped(row, j) && mapped(other, i)) {
                graph.links[i][j / 8U] |= (uint8_t)(1U << (j % 8U));
                graph.links[j][i / 8U] |= (uint8_t)(1U << (i % 8U));
            }
        }
    }
    *accepted = !better_group(&graph, available, graph.merit[local], upper, proposal->figure_of_merit);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_reconfig_prepare(struct mscpd_reconfig *change, const struct mscpd_join *view,
    uint32_t sender, const struct mscpd_reconfig_node nodes[MSCPD_CLUSTER_SLOTS], struct mscpd_span input, bool *accepted)
{
    if (!change || !view || !nodes || !accepted || change->phase != MSCPD_RECONFIG_TOPOLOGY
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
        || (proposal.member_map[0] & 1U) || !contains(change->remote_map, proposal.member_map)) {
        return MSCPD_WIRE_OK;
    }
    size_t local = MSCPD_CLUSTER_SLOTS;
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
            local = slot;
        }
    }
    if (local == MSCPD_CLUSTER_SLOTS || !contains(nodes[local].reachable, proposal.member_map)) {
        return MSCPD_WIRE_OK;
    }
    status = compare_subclusters(view, nodes, change, &proposal, local, accepted);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (*accepted) {
        change->proposal = proposal;
        change->phase = MSCPD_RECONFIG_PREPARED;
    }
    return MSCPD_WIRE_OK;
}

/* A receiver knows its own row and the coordinator's row. When all
 * reachable members are retained their combined merit is an upper bound
 * on any alternative, without assuming paths between third parties. */
enum mscpd_wire_status mscpd_reconfig_reachable(struct mscpd_reconfig *change,
    const struct mscpd_join *view, uint32_t sender, const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES],
    uint16_t node_votes, struct mscpd_span input, bool *accepted)
{
    if (!change || !view || !reachable || !accepted || change->phase != MSCPD_RECONFIG_TOPOLOGY
        || !sender || sender != change->coordinator || view->transaction != change->previous_transaction)
        return MSCPD_WIRE_INVALID;
    struct mscpd_cluster_reconfig proposal;
    enum mscpd_wire_status status = mscpd_cluster_decode_reconfig(input, &proposal);
    if (status != MSCPD_WIRE_OK) return status;
    if (proposal.transaction != change->transaction) return MSCPD_WIRE_INVALID;
    *accepted = false;
    if (proposal.membership_sequence != view->membership_sequence
        || proposal.formation_time != view->proposal.formation_time
        || memcmp(proposal.founder, view->proposal.founder, sizeof(proposal.founder))
        || (proposal.rebuild_type != 2U && proposal.rebuild_type != 3U)
        || !proposal.quorum || (proposal.member_map[0] & 1U)
        || !contains(change->remote_map, proposal.member_map)
        || memcmp(reachable, proposal.member_map, sizeof(proposal.member_map)))
        return MSCPD_WIRE_OK;
    bool active = false, local = false, coordinator = false;
    uint32_t count = 0U;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *m = &view->members[i];
        if (!mapped(proposal.member_map, i)) continue;
        if ((m->csid & UINT16_MAX) != i) return MSCPD_WIRE_OK;
        coordinator |= m->csid == sender;
        local |= m->identity.incarnation == view->local.incarnation
            && !memcmp(m->identity.system_id, view->local.system_id, sizeof(view->local.system_id));
        ++count;
        active |= m->quorum_file_active;
    }
    if (!local || !coordinator) return MSCPD_WIRE_OK;
    bool disk = (proposal.flags & MSCPD_CM_PROPOSE_DISK_VOTE) != 0U;
    if (disk && (!active || proposal.quorum_disk_votes > view->disk_vote_limit)) return MSCPD_WIRE_OK;
    uint32_t votes = node_votes + (disk ? proposal.quorum_disk_votes : 0U);
    if (votes < proposal.quorum || proposal.figure_of_merit < votes * 256U + count) return MSCPD_WIRE_OK;
    change->proposal = proposal;
    change->phase = MSCPD_RECONFIG_PREPARED;
    *accepted = true;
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
        view->next_csid = p->next_csid;
        view->timestamp = change->timestamp;
        view->quorum = p->quorum;
        view->disk_vote_limit = p->quorum_disk_votes;
        view->figure_of_merit = p->figure_of_merit;
        view->disk_votes = (p->flags & MSCPD_CM_PROPOSE_DISK_VOTE) ? p->quorum_disk_votes : 0U;
        view->expected_votes = p->expected_votes;
        view->rebuild_type = p->rebuild_type;
        view->membership_sequence = p->membership_sequence + UINT32_C(1);
        for (size_t slot = 0U; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
            if (view->members[slot].csid && !mapped(p->member_map, slot)) {
                /* A future holder must advance the departing incarnation's sequence. */
                view->previous_sequence[slot] = (uint16_t)(view->members[slot].csid >> 16U);
                view->vector_received[slot / 8U] |= (uint8_t)(1U << (slot % 8U));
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
