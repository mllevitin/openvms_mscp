/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/admission.h"

#include <stdlib.h>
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

void mscpd_cm_stream_clear(struct mscpd_cm_stream *stream)
{
    free(stream->saved);
    *stream = (struct mscpd_cm_stream){0};
}

static bool reserve_message(struct mscpd_cm_stream *stream)
{
    if (stream->count < stream->capacity) {
        return true;
    }
    /* The signed 16-bit ordering bound in mscpd_cm_send also bounds capacity. */
    size_t capacity = stream->capacity ? 2U * stream->capacity : 1U;
    uint8_t (*saved)[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = malloc(capacity * sizeof(*saved));
    if (saved == NULL) {
        return false;
    }
    if (stream->count != 0U) {
        size_t first = stream->capacity - stream->head;
        memcpy(saved, stream->saved + stream->head, first * sizeof(*saved));
        memcpy(saved + first, stream->saved, stream->head * sizeof(*saved));
    }
    free(stream->saved);
    stream->saved = saved;
    stream->capacity = capacity;
    stream->head = 0U;
    return true;
}

static bool submit(struct mscpd_cm_stream *stream, struct mscpd_span message,
    mscpd_cm_emit emit, void *context)
{
    uint16_t sequence, ack;
    if (stream == NULL || message.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE
        || mscpd_wire_read_le16(message, 0U, &sequence) != MSCPD_WIRE_OK
        || mscpd_wire_read_le16(message, 2U, &ack) != MSCPD_WIRE_OK
        || sequence != mscpd_cm_next(stream->sent) || ack != stream->received
        || (uint16_t)(sequence - stream->peer_ack) > INT16_MAX
        || (emit && stream->replay_remaining != 0U) || !reserve_message(stream)) {
        return false;
    }
    size_t slot = (stream->head + stream->count) % stream->capacity;
    memcpy(stream->saved[slot], message.data, message.size);
    if (emit) {
        if (!emit(context, message)) {
            return false;
        }
        stream->last_ack_sent = ack;
    } else {
        ++stream->replay_remaining;
    }
    ++stream->count;
    stream->sent = sequence;
    return true;
}

bool mscpd_cm_queue(struct mscpd_cm_stream *stream, struct mscpd_span message)
{
    return submit(stream, message, NULL, NULL);
}

bool mscpd_cm_send(struct mscpd_cm_stream *stream, struct mscpd_span message,
    mscpd_cm_emit emit, void *context)
{
    return emit != NULL && submit(stream, message, emit, context);
}

bool mscpd_cm_can_resume(const struct mscpd_cm_stream *stream, uint16_t last_received)
{
    return stream != NULL && (last_received != 0U || stream->peer_ack == 0U)
        && distance(stream->peer_ack, last_received) <= stream->count - stream->replay_remaining;
}

static bool acknowledge(struct mscpd_cm_stream *stream, uint16_t ack)
{
    size_t advance = distance(stream->peer_ack, ack);
    if (!mscpd_cm_can_resume(stream, ack)) {
        return false;
    }
    if (advance != 0U) {
        stream->head = (stream->head + advance) % stream->capacity;
        stream->count -= advance;
        stream->peer_ack = ack;
    }
    return true;
}

bool mscpd_cm_resume(struct mscpd_cm_stream *stream, uint16_t last_received)
{
    if (stream == NULL || !acknowledge(stream, last_received)) {
        return false;
    }
    stream->replay_remaining = stream->count;
    return true;
}

bool mscpd_cm_replay_one(struct mscpd_cm_stream *stream, mscpd_cm_emit emit, void *context)
{
    if (stream == NULL || emit == NULL || stream->replay_remaining == 0U) {
        return false;
    }
    size_t slot = (stream->head + stream->count - stream->replay_remaining) % stream->capacity;
    struct mscpd_mut_span message = {stream->saved[slot], sizeof(stream->saved[slot])};
    (void)mscpd_wire_write_le16(message, 2U, stream->received);
    if (!emit(context, (struct mscpd_span){message.data, message.size})) {
        return false;
    }
    stream->last_ack_sent = stream->received;
    --stream->replay_remaining;
    return true;
}

bool mscpd_cm_replay(struct mscpd_cm_stream *stream, mscpd_cm_emit emit, void *context)
{
    if (stream == NULL || emit == NULL) {
        return false;
    }
    while (stream->replay_remaining != 0U) {
        if (!mscpd_cm_replay_one(stream, emit, context)) {
            return false;
        }
    }
    return true;
}

bool mscpd_cm_received(struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *header)
{
    if (stream == NULL || header == NULL || header->sequence != mscpd_cm_next(stream->received)
        || !acknowledge(stream, header->acknowledged)) {
        return false;
    }
    stream->received = header->sequence;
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

static void put_transition(struct mscpd_mut_span output, const struct mscpd_cm_transition *current)
{
    (void)mscpd_wire_write_le32(output, 12U, current->transaction);
    output.data[16] = current->phase;
    output.data[17] = current->code;
}

uint32_t mscpd_cm_next_transaction(uint32_t highest_seen)
{
    return highest_seen == UINT32_MAX ? 1U : highest_seen + 1U;
}

enum mscpd_wire_status mscpd_cm_request_join_reservation(struct mscpd_cm_reservation *pending,
    uint32_t member_csid, uint32_t response_id, const struct mscpd_cm_stream *stream,
    const struct mscpd_cm_transition *current, struct mscpd_mut_span request)
{
    if (!pending || pending->response_id || !member_csid || !response_id || !current
        || current->phase != MSCPD_CM_IDLE_PHASE) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 1U, MSCPD_CM_RESLOCK, response_id, request);
    if (status != MSCPD_WIRE_OK) return status;
    /* The initiator selects JOIN before reserving; the transaction advances
     * only after acquisition. */
    const struct mscpd_cm_transition join = {current->transaction, current->phase, 2U};
    put_transition(request, &join);
    *pending = (struct mscpd_cm_reservation){member_csid, response_id};
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_finish_reservation(struct mscpd_cm_reservation *pending,
    uint32_t sender_csid, struct mscpd_span reply, uint32_t *highest_seen,
    enum mscpd_cm_reply_result *result)
{
    struct mscpd_cluster_header header;
    if (!pending || !highest_seen || !result || !sender_csid || reply.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE)
        return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(reply, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (!header.response || header.facility != 1U || header.function != MSCPD_CM_RESLOCK || !header.response_id)
        return MSCPD_WIRE_INVALID;
    if (pending->response_id != header.response_id || pending->member_csid != sender_csid) {
        *result = MSCPD_CM_REPLY_STALE;
        return MSCPD_WIRE_OK;
    }
    *pending = (struct mscpd_cm_reservation){0};
    if (!(reply.data[18] & 1U)) {
        *result = MSCPD_CM_REPLY_DECLINED;
        return MSCPD_WIRE_OK;
    }
    uint32_t remote_highest;
    (void)mscpd_wire_read_le32(reply, 20U, &remote_highest);
    uint32_t highest = *highest_seen;
    if ((highest - remote_highest) & UINT32_C(0x80000000)) highest = remote_highest;
    *highest_seen = mscpd_cm_next_transaction(highest);
    *result = MSCPD_CM_REPLY_GRANTED;
    return MSCPD_WIRE_OK;
}

bool mscpd_cm_system_precedes(const uint8_t first[6], const uint8_t second[6])
{
    for (size_t i = 0U; i < 6U; ++i) {
        if (first[i] != second[i]) return (first[i] ^ 0x80U) < (second[i] ^ 0x80U);
    }
    return false;
}

uint32_t mscpd_cm_first_reserver(const struct mscpd_join *view,
    const uint8_t long_break[MSCPD_CLUSTER_VECTOR_BYTES])
{
    const struct mscpd_cluster_member *first = NULL;
    if (!view || !long_break) return 0U;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *member = &view->members[i];
        if (member->csid && !(long_break[i / 8U] & (1U << (i % 8U)))
            && (!first || mscpd_cm_system_precedes(member->identity.system_id, first->identity.system_id)))
            first = member;
    }
    return first ? first->csid : 0U;
}

enum mscpd_wire_status mscpd_cm_begin_locks(struct mscpd_cm_lock_sequence *locks,
    const struct mscpd_join *selected, uint32_t transaction, uint64_t timestamp)
{
    if (!locks || locks->transaction || !selected || !transaction || !timestamp) return MSCPD_WIRE_INVALID;
    size_t count = 0U;
    bool local = false;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *member = &selected->members[i];
        if (!member->csid) continue;
        if ((member->csid & UINT16_MAX) != i) return MSCPD_WIRE_INVALID;
        if (!memcmp(selected->local.system_id, member->identity.system_id, sizeof(selected->local.system_id))) {
            if (local || selected->local.incarnation != member->identity.incarnation) return MSCPD_WIRE_INVALID;
            local = true;
            continue;
        }
        size_t pos = count;
        while (pos) {
            const struct mscpd_cluster_member *previous = &selected->members[locks->target[pos - 1U] & UINT16_MAX];
            if (!mscpd_cm_system_precedes(member->identity.system_id, previous->identity.system_id)) break;
            locks->target[pos] = locks->target[pos - 1U];
            --pos;
        }
        locks->target[pos] = member->csid;
        ++count;
    }
    if (!local || !count) return MSCPD_WIRE_INVALID;
    locks->count = count;
    locks->transaction = transaction;
    locks->timestamp = timestamp;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_request_lock(struct mscpd_cm_lock_sequence *locks,
    uint32_t member_csid, uint32_t response_id, const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    if (!locks || !locks->transaction || locks->canceling || locks->pending_response || !response_id
        || locks->granted >= locks->count || member_csid != locks->target[locks->granted]) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 1U, 3U, response_id, output);
    if (status != MSCPD_WIRE_OK) return status;
    const struct mscpd_cm_transition lock = {locks->transaction, 0x20U, 2U};
    put_transition(output, &lock);
    (void)mscpd_wire_write_le64(output, 20U, locks->timestamp);
    locks->pending_response = response_id;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_finish_lock(struct mscpd_cm_lock_sequence *locks,
    uint32_t sender_csid, struct mscpd_span reply, enum mscpd_cm_reply_result *result)
{
    struct mscpd_cluster_header header;
    if (!locks || !sender_csid || !result || reply.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(reply, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (!header.response || header.facility != 1U || header.function != 3U || !header.response_id)
        return MSCPD_WIRE_INVALID;
    if (locks->pending_response != header.response_id || locks->granted >= locks->count
        || sender_csid != locks->target[locks->granted]) {
        *result = MSCPD_CM_REPLY_STALE;
        return MSCPD_WIRE_OK;
    }
    locks->pending_response = 0U;
    if (reply.data[18] & 1U) {
        ++locks->granted;
        *result = MSCPD_CM_REPLY_GRANTED;
    } else {
        locks->canceling = true;
        *result = MSCPD_CM_REPLY_DECLINED;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_unlock(const struct mscpd_cm_lock_sequence *locks,
    uint32_t member_csid, const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    if (!locks || !locks->canceling || locks->pending_response || locks->released >= locks->granted
        || member_csid != locks->target[locks->released]) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 1U, 4U, 0U, output);
    if (status != MSCPD_WIRE_OK) return status;
    const struct mscpd_cm_transition unlock = {locks->transaction, 0x50U, 2U};
    put_transition(output, &unlock);
    return MSCPD_WIRE_OK;
}

static void next_description(struct mscpd_cm_descriptions *state, const struct mscpd_join *selected)
{
    state->target = 0U;
    while (state->phase == MSCPD_CM_DESC_MEMBERS || state->phase == MSCPD_CM_DESC_JOINER) {
        for (; state->slot < MSCPD_CLUSTER_SLOTS; ++state->slot) {
            const struct mscpd_cluster_member *node = &selected->members[state->slot];
            if (!node->csid) continue;
            if (state->phase == MSCPD_CM_DESC_MEMBERS) {
                state->target = state->joiner;
            } else {
                if (!memcmp(node->identity.system_id, selected->local.system_id, sizeof(node->identity.system_id)))
                    continue;
                state->target = node->csid;
            }
            return;
        }
        if (state->pending) return;
        if (state->phase == MSCPD_CM_DESC_MEMBERS) {
            state->phase = MSCPD_CM_DESC_JOINER;
            state->slot = 1U;
        } else {
            state->phase = MSCPD_CM_DESC_VECTOR;
        }
    }
    /* The provisional CSID still occupies a free slot in the committed
     * vector. Send its previous generation as well as the reserved slot 0. */
    while (state->slot) {
        uint32_t csid = selected->members[--state->slot].csid;
        if (!csid || csid == state->joiner) {
            state->target = state->joiner;
            return;
        }
    }
    state->phase = MSCPD_CM_DESC_COMPLETE;
}

enum mscpd_wire_status mscpd_cm_begin_descriptions(struct mscpd_cm_descriptions *state,
    const struct mscpd_cm_lock_sequence *locks, const struct mscpd_join *selected, uint32_t joiner)
{
    size_t slot = joiner & UINT16_MAX;
    if (!state || state->phase != MSCPD_CM_DESC_IDLE || !selected || !slot || slot >= MSCPD_CLUSTER_SLOTS
        || selected->members[slot].csid != joiner || !locks || !locks->transaction || locks->canceling
        || !locks->count || locks->count >= MSCPD_CLUSTER_SLOTS || locks->granted != locks->count
        || locks->pending_response) return MSCPD_WIRE_INVALID;
    size_t occupied = 0U;
    for (size_t i = 0U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        uint32_t csid = selected->members[i].csid;
        if (csid) ++occupied;
        if ((!csid || csid == joiner) && !(selected->vector_received[i / 8U] & (1U << (i % 8U))))
            return MSCPD_WIRE_INVALID;
    }
    if (occupied != locks->count + 1U) return MSCPD_WIRE_INVALID;
    bool joining = false;
    for (size_t i = 0U; i < locks->count; ++i) {
        uint32_t target = locks->target[i];
        size_t index = target & UINT16_MAX;
        if (!index || index >= MSCPD_CLUSTER_SLOTS || selected->members[index].csid != target)
            return MSCPD_WIRE_INVALID;
        if (target == joiner) joining = true;
    }
    if (!joining) return MSCPD_WIRE_INVALID;
    *state = (struct mscpd_cm_descriptions){
        .phase = MSCPD_CM_DESC_MEMBERS, .transaction = locks->transaction, .joiner = joiner, .slot = 1U
    };
    next_description(state, selected);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_describe(struct mscpd_cm_descriptions *state,
    const struct mscpd_join *selected, const struct mscpd_cm_stream *stream,
    uint32_t response_id, struct mscpd_mut_span output)
{
    if (!state || !selected || !state->target || state->slot >= MSCPD_CLUSTER_SLOTS)
        return MSCPD_WIRE_INVALID;
    bool vector = state->phase == MSCPD_CM_DESC_VECTOR;
    if (vector != (response_id == 0U)) return MSCPD_WIRE_INVALID;
    if (!vector) {
        for (size_t i = 1U; i < state->slot; ++i)
            if (state->response[i] == response_id) return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = begin_message(stream, 1U, vector ? 6U : 5U, response_id, output);
    if (status != MSCPD_WIRE_OK) return status;
    const struct mscpd_cm_transition transition = {state->transaction, 0x20U, 2U};
    put_transition(output, &transition);
    if (vector) {
        (void)mscpd_wire_write_le16(output, 20U, (uint16_t)state->slot);
        (void)mscpd_wire_write_le16(output, 22U, selected->previous_sequence[state->slot]);
    } else {
        size_t index = state->phase == MSCPD_CM_DESC_MEMBERS ? state->slot : state->joiner & UINT16_MAX;
        const struct mscpd_cluster_member *node = &selected->members[index];
        memcpy(output.data + 20U, node->identity.system_id, sizeof(node->identity.system_id));
        (void)mscpd_wire_write_le64(output, 28U, node->identity.incarnation);
        (void)mscpd_wire_write_le32(output, 36U, node->csid);
        (void)mscpd_wire_write_le16(output, 40U, node->node_id);
        state->response[state->slot++] = response_id;
        ++state->pending;
    }
    next_description(state, selected);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_description_reply(struct mscpd_cm_descriptions *state,
    const struct mscpd_join *selected, uint32_t sender_csid, struct mscpd_span reply,
    enum mscpd_cm_reply_result *result)
{
    struct mscpd_cluster_header header;
    if (!state || !selected || !sender_csid || !result || reply.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE)
        return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(reply, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (!header.response || header.facility != 1U || header.function != 5U || !header.response_id)
        return MSCPD_WIRE_INVALID;
    *result = MSCPD_CM_REPLY_STALE;
    if (state->phase != MSCPD_CM_DESC_MEMBERS && state->phase != MSCPD_CM_DESC_JOINER) return MSCPD_WIRE_OK;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (state->response[i] != header.response_id) continue;
        uint32_t expected = state->phase == MSCPD_CM_DESC_MEMBERS ? state->joiner : selected->members[i].csid;
        if (sender_csid != expected) return MSCPD_WIRE_OK;
        state->response[i] = 0U;
        --state->pending;
        if (!(reply.data[18] & 1U)) {
            state->phase = MSCPD_CM_DESC_REJECTED;
            state->target = 0U;
            *result = MSCPD_CM_REPLY_DECLINED;
        } else {
            *result = MSCPD_CM_REPLY_GRANTED;
            if (!state->target && !state->pending) next_description(state, selected);
        }
        break;
    }
    return MSCPD_WIRE_OK;
}

static bool commit_locked(const struct mscpd_cm_commit *commit, const struct mscpd_cm_lock_sequence *locks)
{
    return commit && locks && commit->transaction && commit->transaction == locks->transaction
        && locks->count && locks->count < MSCPD_CLUSTER_SLOTS && locks->granted == locks->count
        && !locks->canceling && commit->proposed <= locks->count;
}

enum mscpd_wire_status mscpd_cm_propose(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, const struct mscpd_join *stage,
    uint32_t target, const struct mscpd_cm_stream *stream, uint32_t response_id,
    uint64_t current_time, uint64_t time_differential, struct mscpd_mut_span output)
{
    if (!commit_locked(commit, locks) || !stage || !stream || !current_time || !response_id
        || stage->phase != MSCPD_JOIN_PREPARED || stage->transaction != commit->transaction
        || commit->proposed == locks->count || target != locks->target[commit->proposed])
        return MSCPD_WIRE_INVALID;
    for (size_t i = 0U; i < commit->proposed; ++i)
        if (commit->response[i] == response_id) return MSCPD_WIRE_INVALID;
    struct mscpd_cluster_join proposal = stage->proposal;
    proposal.current_time = current_time;
    proposal.time_differential = time_differential;
    enum mscpd_wire_status status = mscpd_cluster_encode_join(&proposal,
        mscpd_cm_next(stream->sent), stream->received, response_id, output);
    if (status == MSCPD_WIRE_OK) {
        commit->response[commit->proposed++] = response_id;
        ++commit->pending;
    }
    return status;
}

enum mscpd_wire_status mscpd_cm_proposal_reply(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, uint32_t sender, struct mscpd_span input,
    enum mscpd_cm_reply_result *result)
{
    if (!commit_locked(commit, locks) || !sender || !result || input.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE)
        return MSCPD_WIRE_INVALID;
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (!header.response || header.facility != 1U || header.function != 9U || !header.response_id)
        return MSCPD_WIRE_INVALID;
    *result = MSCPD_CM_REPLY_STALE;
    for (size_t i = 0U; i < commit->proposed; ++i) {
        if (commit->response[i] != header.response_id || locks->target[i] != sender) continue;
        commit->response[i] = 0U;
        --commit->pending;
        bool accepted = (input.data[18] & 1U) != 0U;
        if (!accepted) commit->declined = true;
        *result = accepted ? MSCPD_CM_REPLY_GRANTED : MSCPD_CM_REPLY_DECLINED;
        break;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_phase_two(const struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, uint32_t target,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    if (!commit_locked(commit, locks) || commit->pending || commit->declined
        || commit->proposed != locks->count || commit->notified >= locks->count
        || target != locks->target[commit->notified]) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 1U, 10U, 0U, output);
    if (status != MSCPD_WIRE_OK) return status;
    const struct mscpd_cm_transition phase_two = {commit->transaction, 0x60U, 2U};
    put_transition(output, &phase_two);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_reserve_transition(const struct mscpd_cm_stream *stream,
    struct mscpd_span request, const struct mscpd_cm_transition *current, uint32_t highest_seen,
    uint64_t now_ms, uint64_t *reserved_until_ms, struct mscpd_mut_span reply)
{
    struct mscpd_cluster_header header;
    if (!current || !reserved_until_ms || request.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(request, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (header.facility != 1U || header.function != MSCPD_CM_RESLOCK
        || header.response || !header.response_id) {
        return MSCPD_WIRE_INVALID;
    }
    status = begin_message(stream, 0x81U, MSCPD_CM_RESLOCK, header.response_id, reply);
    if (status != MSCPD_WIRE_OK) return status;

    bool granted = current->phase == MSCPD_CM_IDLE_PHASE && now_ms >= *reserved_until_ms;
    put_transition(reply, current);
    reply.data[18] = granted ? 1U : 0U;
    (void)mscpd_wire_write_le32(reply, 20U, highest_seen);
    if (granted) {
        const uint64_t duration_ms = 600U;
        *reserved_until_ms = now_ms > UINT64_MAX - duration_ms ? UINT64_MAX : now_ms + duration_ms;
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_candidate_status(const struct mscpd_candidate_status *node,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output)
{
    if (node == NULL || node->reference_time == 0U || node->vc_timeout_seconds == 0U
        || node->quorum_disk_name[0] >= sizeof(node->quorum_disk_name)
        || (node->quorum_direct && !node->quorum_disk_name[0])
        || (node->quorum_active && !node->quorum_direct)
        || (node->quorum_watcher && (!node->quorum_active || !node->members))) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = begin_message(stream, 1U, 1U, 0U, output);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    const uint16_t expected = node->expected_votes ? node->expected_votes : 1U;
    output.data[12] = node->quorum_direct ? 0U : MSCPD_CM_STATUS_QF_NOACCESS;
    if (node->quorum_active) output.data[12] |= MSCPD_CM_STATUS_QF_ACTIVE;
    if (node->quorum_watcher) output.data[12] |= MSCPD_CM_STATUS_QF_WATCHER;
    memcpy(output.data + 48U, node->quorum_disk_name, 1U + node->quorum_disk_name[0]);
    (void)mscpd_wire_write_le16(output, 24U, node->quorum_disk_votes);
    if (node->members) {
        output.data[12] |= MSCPD_CM_STATUS_MEMBER;
        if (node->quorate) {
            output.data[12] |= MSCPD_CM_STATUS_DYN_QUORUM;
        }
        (void)mscpd_wire_write_le16(output, 18U, node->members);
        (void)mscpd_wire_write_le64(output, 28U, node->formation_time);
        (void)mscpd_wire_write_le64(output, 36U, node->last_transition);
        (void)mscpd_wire_write_le32(output, 44U, node->highest_transaction);
    }
    (void)mscpd_wire_write_le16(output, 20U, (uint16_t)(expected / 2U + 1U));
    (void)mscpd_wire_write_le16(output, 22U, node->node_votes);
    (void)mscpd_wire_write_le16(output, 26U, node->lock_directory_weight);
    (void)mscpd_wire_write_le64(output, 64U, node->reference_time);
    (void)mscpd_wire_write_le32(output, 72U, node->vc_timeout_seconds);
    (void)mscpd_wire_write_le16(output, 76U, expected);
    (void)mscpd_wire_write_le32(output, 84U, node->uptime_seconds);
    memcpy(output.data + 88U, node->software_version, sizeof(node->software_version));
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_cwlnm_inactive_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cluster_header *request, struct mscpd_mut_span output)
{
    if (!request || request->facility != MSCPD_CLUSTER_CWLNM || request->function != MSCPD_CWLNM_ACTIVE
        || request->response || !request->response_id) {
        return MSCPD_WIRE_INVALID;
    }
    /* begin_message clears the body, including the local database sequence
     * at byte 24 and the local capability status at byte 36. */
    return begin_message(stream, 0x80U | MSCPD_CLUSTER_CWLNM, MSCPD_CWLNM_ACTIVE, request->response_id, output);
}

enum mscpd_wire_status mscpd_cm_quorum_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cluster_header *request, uint16_t membership_sequence,
    bool trusted, struct mscpd_mut_span output)
{
    if (!request || request->facility != 1U || request->function != 16U
        || request->response || !request->response_id) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 0x81U, 16U, request->response_id, output);
    if (status != MSCPD_WIRE_OK) return status;
    (void)mscpd_wire_write_le16(output, 12U, membership_sequence);
    return mscpd_wire_write_le16(output, 14U, trusted ? 1U : 0U);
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

enum mscpd_wire_status mscpd_cm_transition_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cm_transition *current, const struct mscpd_cluster_header *request,
    bool accepted, struct mscpd_mut_span output)
{
    if (!current || !request || request->response || !request->response_id || request->facility != 1U
        || (request->function != 3U && request->function != 8U && request->function != 11U))
        return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 0x81U, request->function, request->response_id, output);
    if (status != MSCPD_WIRE_OK) return status;
    put_transition(output, current);
    output.data[18] = accepted ? 1U : 0U;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_cm_dostep(const struct mscpd_cm_stream *stream,
    uint32_t transaction, uint32_t step, struct mscpd_mut_span output)
{
    if (!step) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = begin_message(stream, 1U, 12U, 0U, output);
    if (status != MSCPD_WIRE_OK) return status;
    (void)mscpd_wire_write_le32(output, 12U, transaction);
    (void)mscpd_wire_write_le32(output, 16U, step);
    return MSCPD_WIRE_OK;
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
