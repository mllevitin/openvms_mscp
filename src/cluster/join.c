/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/admission.h"
#include <string.h>

static bool same_system(const struct mscpd_cluster_identity *a, const struct mscpd_cluster_identity *b)
{
    return memcmp(a->system_id, b->system_id, sizeof(a->system_id)) == 0;
}

static bool same_incarnation(const struct mscpd_cluster_identity *a, const struct mscpd_cluster_identity *b)
{
    return same_system(a, b) && a->incarnation == b->incarnation;
}

bool mscpd_join_recovered(const struct mscpd_join *view)
{
    return view && view->phase == MSCPD_JOIN_REBUILD
        && (view->barrier == MSCPD_JOIN_MERGE_COMPLETE || view->released_step == 12U);
}

enum mscpd_wire_status mscpd_join_assign_ids(const struct mscpd_join *view,
    uint32_t *csid, uint16_t *node_id)
{
    if (!view || !csid || !node_id || view->phase != MSCPD_JOIN_REBUILD) {
        return MSCPD_WIRE_INVALID;
    }
    size_t slot = view->next_csid;
    for (size_t examined = 0U; examined < MSCPD_CLUSTER_SLOTS - 1U; ++examined) {
        if (slot == 0U || slot >= MSCPD_CLUSTER_SLOTS) slot = 1U;
        if (!view->members[slot].csid) {
            if (!(view->vector_received[slot / 8U] & (1U << (slot % 8U)))) {
                return MSCPD_WIRE_INVALID;
            }
            uint16_t sequence = (uint16_t)(view->previous_sequence[slot] + 1U);
            *csid = ((uint32_t)sequence << 16U) | (uint32_t)slot;
            *node_id = view->next_node;
            return MSCPD_WIRE_OK;
        }
        ++slot;
    }
    return MSCPD_WIRE_NO_SPACE;
}

static enum mscpd_wire_status select_members(const struct mscpd_join *view,
    const struct mscpd_join_selection *selection, size_t slot,
    struct mscpd_cluster_join *proposal, bool *accepted)
{
    uint32_t votes = 0U;
    bool local = false, weighted = false, matching = true, active = false;
    const uint8_t *disk = NULL;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *node = &view->members[i];
        if (!node->csid && i != slot) continue;
        const struct mscpd_cluster_status *report = i == slot ? selection->candidate : selection->incumbent[i];
        if (!report || report->quorum_disk_name[0] >= sizeof(report->quorum_disk_name))
            return MSCPD_WIRE_INVALID;
        if (i != slot) {
            if ((node->csid & UINT16_MAX) != i || same_system(&node->identity, &selection->identity))
                return MSCPD_WIRE_INVALID;
            weighted |= report->lock_directory_weight != 0U;
        }
        bool self = i != slot && same_incarnation(&node->identity, &view->local);
        local |= self;
        proposal->member_map[i / 8U] |= (uint8_t)(1U << (i % 8U));
        votes += report->node_votes;
        if (proposal->expected_votes < report->expected_votes) proposal->expected_votes = report->expected_votes;

        /* The local CSB always matches. A coordinator without a configured
         * path can learn the disk name from the first remote STATUS. */
        if (report->quorum_file_noaccess) {
            if (!self) matching = false;
            continue;
        }
        if (self && proposal->quorum_disk_votes > view->disk_vote_limit)
            proposal->quorum_disk_votes = view->disk_vote_limit;
        if (proposal->quorum_disk_votes > report->quorum_disk_votes)
            proposal->quorum_disk_votes = report->quorum_disk_votes;
        active |= report->quorum_file_active;
        const uint8_t *name = report->quorum_disk_name;
        if (!name[0]) matching = false;
        else if (!disk) disk = name;
        else if (disk[0] != name[0] || memcmp(disk + 1U, name + 1U, name[0])) matching = false;
    }
    if (!local) return MSCPD_WIRE_INVALID;
    if (matching && active) {
        votes += proposal->quorum_disk_votes;
        proposal->flags |= MSCPD_CM_PROPOSE_DISK_VOTE;
    }
    if (votes > UINT16_MAX) return MSCPD_WIRE_OVERFLOW;
    if (votes > proposal->expected_votes) proposal->expected_votes = (uint16_t)votes;
    proposal->quorum = (uint16_t)(proposal->expected_votes / 2U + 1U);
    *accepted = !selection->quorate || votes >= proposal->quorum;
    proposal->rebuild_type = weighted && !selection->candidate->lock_directory_weight ? 1U : 3U;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_select(const struct mscpd_join *view,
    const struct mscpd_join_selection *selection, struct mscpd_join *stage,
    uint32_t *candidate_csid, bool *accepted)
{
    static const uint8_t zero_id[6] = {0};
    if (!mscpd_join_recovered(view) || !selection || !selection->candidate || !stage || stage == view
        || stage->phase != MSCPD_JOIN_IDLE || !candidate_csid || !accepted
        || !selection->transaction || !selection->timestamp || !selection->identity.incarnation
        || !memcmp(selection->identity.system_id, zero_id, sizeof(zero_id))) return MSCPD_WIRE_INVALID;
    *accepted = false;
    struct mscpd_cluster_member newcomer = {.identity = selection->identity};
    enum mscpd_wire_status status = mscpd_join_assign_ids(view, &newcomer.csid, &newcomer.node_id);
    if (status != MSCPD_WIRE_OK) return status;
    size_t slot = newcomer.csid & UINT16_MAX;
    struct mscpd_cluster_join proposal = {
        .transaction = selection->transaction, .next_csid = (uint16_t)(slot + 1U),
        .next_node = (uint16_t)(newcomer.node_id + 1U), .expected_votes = view->expected_votes,
        .formation_time = view->proposal.formation_time, .figure_of_merit = view->figure_of_merit,
        .membership_sequence = view->membership_sequence, .generation = selection->enter.generation,
        .rebuild_sequence = view->rebuild_sequence, .directory_sequence = view->directory_sequence,
        .partial_sequence = view->partial_sequence, .quorum_disk_votes = UINT16_MAX
    };
    memcpy(proposal.founder, view->proposal.founder, sizeof(proposal.founder));
    if (selection->enter.generation_valid && selection->enter.formation_time == proposal.formation_time
        && !memcmp(selection->enter.founder, proposal.founder, sizeof(proposal.founder)))
        proposal.flags |= MSCPD_CM_PROPOSE_GENERATION_VALID;

    status = select_members(view, selection, slot, &proposal, accepted);
    if (status != MSCPD_WIRE_OK || !*accepted) return status;

    *stage = (struct mscpd_join){
        .phase = MSCPD_JOIN_COLLECTING, .transaction = proposal.transaction, .timestamp = selection->timestamp,
        .local = view->local, .coordinator = view->local, .proposal = proposal
    };
    memcpy(stage->members, view->members, sizeof(stage->members));
    memcpy(stage->vector_received, view->vector_received, sizeof(stage->vector_received));
    memcpy(stage->previous_sequence, view->previous_sequence, sizeof(stage->previous_sequence));
    stage->members[slot] = newcomer;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (!stage->members[i].csid) continue;
        const struct mscpd_cluster_status *report = i == slot ? selection->candidate : selection->incumbent[i];
        stage->members[i].quorum_file_active = report->quorum_file_active;
    }
    *candidate_csid = newcomer.csid;
    return MSCPD_WIRE_OK;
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
        || index == 0U || index >= MSCPD_CLUSTER_SLOTS) {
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

static enum mscpd_wire_status prepare_proposal(struct mscpd_join *join,
    const struct mscpd_cluster_join *proposal)
{
    bool local = false, coordinator = false, active_disk = false;
    if (proposal->transaction != join->transaction) {
        return MSCPD_WIRE_INVALID;
    }
    for (size_t i = 0; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *member = &join->members[i];
        uint8_t bit = (uint8_t)(1U << (i % 8U));
        bool proposed = (proposal->member_map[i / 8U] & bit) != 0U;
        if (proposed != (member->csid != 0U)) {
            return MSCPD_WIRE_INVALID;
        }
        if (proposed) {
            active_disk |= member->quorum_file_active;
            local |= same_incarnation(&member->identity, &join->local);
            coordinator |= same_incarnation(&member->identity, &join->coordinator);
        }
    }
    if (!local || !coordinator || ((proposal->flags & MSCPD_CM_PROPOSE_DISK_VOTE) && !active_disk)) {
        return MSCPD_WIRE_INVALID;
    }
    join->proposal = *proposal;
    join->phase = MSCPD_JOIN_PREPARED;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_join_prepare(struct mscpd_join *join, struct mscpd_span input)
{
    struct mscpd_cluster_join proposal;
    if (join == NULL || join->phase != MSCPD_JOIN_COLLECTING) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_join(input, &proposal);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    return prepare_proposal(join, &proposal);
}

enum mscpd_wire_status mscpd_cm_begin_commit(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_descriptions *descriptions, struct mscpd_join *stage)
{
    if (!commit || commit->transaction || !descriptions || descriptions->phase != MSCPD_CM_DESC_COMPLETE
        || !stage || stage->phase != MSCPD_JOIN_COLLECTING || !stage->transaction
        || stage->transaction != descriptions->transaction || !same_incarnation(&stage->local, &stage->coordinator)
        || (stage->proposal.rebuild_type != 1U && stage->proposal.rebuild_type != 3U))
        return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = prepare_proposal(stage, &stage->proposal);
    if (status == MSCPD_WIRE_OK) *commit = (struct mscpd_cm_commit){.transaction = stage->transaction};
    return status;
}

static enum mscpd_wire_status commit_proposal(struct mscpd_join *join);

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
    return commit_proposal(join);
}

enum mscpd_wire_status mscpd_cm_commit_local(const struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, struct mscpd_join *stage)
{
    if (!commit || !locks || !stage || !locks->count || locks->count >= MSCPD_CLUSTER_SLOTS
        || locks->canceling || locks->granted != locks->count || commit->transaction != locks->transaction
        || commit->pending || commit->declined || commit->proposed != locks->count || commit->notified != locks->count
        || stage->phase != MSCPD_JOIN_PREPARED || !stage->transaction || stage->transaction != commit->transaction
        || !same_incarnation(&stage->local, &stage->coordinator)) return MSCPD_WIRE_INVALID;
    return commit_proposal(stage);
}

static enum mscpd_wire_status commit_proposal(struct mscpd_join *join)
{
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
    join->next_csid = join->proposal.next_csid;
    join->next_node = join->proposal.next_node;
    join->membership_sequence = join->proposal.membership_sequence + UINT32_C(1);
    join->quorum = join->proposal.quorum;
    join->disk_vote_limit = join->proposal.quorum_disk_votes;
    join->figure_of_merit = join->proposal.figure_of_merit;
    join->disk_votes = (join->proposal.flags & MSCPD_CM_PROPOSE_DISK_VOTE) ? join->proposal.quorum_disk_votes : 0U;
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
        || join->rebuild_type == 1U || join->barrier != MSCPD_JOIN_LOCAL_WORK || join->released_step == UINT32_MAX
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

enum mscpd_wire_status mscpd_addition_lock(struct mscpd_join_addition *change,
    const struct mscpd_join *view, uint32_t sender, uint32_t *highest_seen,
    bool ready, struct mscpd_span input, bool *accepted)
{
    size_t slot = sender & UINT16_MAX;
    if (!change || !view || view == &change->staged || !slot || slot >= MSCPD_CLUSTER_SLOTS
        || view->phase != MSCPD_JOIN_REBUILD || view->members[slot].csid != sender) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK || !header.response_id) {
        return status == MSCPD_WIRE_OK ? MSCPD_WIRE_INVALID : status;
    }
    status = mscpd_join_receive_lock(&change->staged, highest_seen, ready && mscpd_join_recovered(view),
        &view->local, &view->members[slot].identity, input, accepted);
    if (status == MSCPD_WIRE_OK && *accepted) {
        struct mscpd_join *stage = &change->staged;
        change->base_transaction = view->transaction;
        change->coordinator = sender;
        memcpy(stage->members, view->members, sizeof(stage->members));
        memcpy(stage->previous_sequence, view->previous_sequence, sizeof(stage->previous_sequence));
        memcpy(stage->vector_received, view->vector_received, sizeof(stage->vector_received));
    }
    return status;
}

enum mscpd_wire_status mscpd_addition_description(struct mscpd_join_addition *change,
    uint32_t sender, const struct mscpd_cluster_identity *endpoint, struct mscpd_span input)
{
    if (!change || !sender || change->coordinator != sender) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.function != 5U || !header.response_id) {
        return MSCPD_WIRE_INVALID;
    }
    return mscpd_join_description(&change->staged, input, endpoint);
}

static bool addition_matches(const struct mscpd_join_addition *change, const struct mscpd_join *view,
    uint32_t sender)
{
    return change && view && view != &change->staged && sender && change->coordinator == sender
        && view->transaction == change->base_transaction && view->phase == MSCPD_JOIN_REBUILD
        && mscpd_join_recovered(view);
}

enum mscpd_wire_status mscpd_addition_prepare(struct mscpd_join_addition *change,
    const struct mscpd_join *view, uint32_t sender, struct mscpd_span input)
{
    if (!addition_matches(change, view, sender) || change->staged.phase != MSCPD_JOIN_COLLECTING) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_join proposal;
    enum mscpd_wire_status status = mscpd_cluster_decode_join(input, &proposal);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (!proposal.header.response_id || proposal.rebuild_sequence != view->rebuild_sequence
        || proposal.directory_sequence != view->directory_sequence || proposal.partial_sequence != view->partial_sequence) {
        return MSCPD_WIRE_INVALID;
    }
    size_t added = 0U;
    for (size_t slot = 1U; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
        if (!view->members[slot].csid && change->staged.members[slot].csid) {
            ++added;
        }
    }
    if (added != 1U) {
        return MSCPD_WIRE_INVALID;
    }
    return prepare_proposal(&change->staged, &proposal);
}

enum mscpd_wire_status mscpd_addition_commit(struct mscpd_join_addition *change,
    struct mscpd_join *view, uint32_t sender, struct mscpd_span input)
{
    if (!addition_matches(change, view, sender)) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_join_phase_two(&change->staged, input);
    if (status == MSCPD_WIRE_OK) {
        /* Only a newcomer installs the founding identity from a JOIN. An
         * incumbent keeps the foundation of its existing cluster. */
        change->staged.proposal.formation_time = view->proposal.formation_time;
        memcpy(change->staged.proposal.founder, view->proposal.founder, sizeof(view->proposal.founder));
        *view = change->staged;
        *change = (struct mscpd_join_addition){0};
    }
    return status;
}

enum mscpd_wire_status mscpd_addition_cancel(struct mscpd_join_addition *change,
    uint32_t sender, struct mscpd_span input)
{
    if (!change || !sender || change->coordinator != sender
        || (change->staged.phase != MSCPD_JOIN_COLLECTING && change->staged.phase != MSCPD_JOIN_PREPARED)) {
        return MSCPD_WIRE_INVALID;
    }
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = join_request(&change->staged, input, 0x50U, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.function != 4U || header.response_id != 0U) {
        return MSCPD_WIRE_INVALID;
    }
    *change = (struct mscpd_join_addition){0};
    return MSCPD_WIRE_OK;
}
