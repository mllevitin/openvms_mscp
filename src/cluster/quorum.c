/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/quorum.h"
#include <string.h>

static bool owner_matches(const struct mscpd_cluster_member *member, const struct mscpd_quorum_record *record)
{
    /* Disk arbitration compares the incarnation longword; endpoint admission
     * validates the entire software incarnation separately. */
    return record->owner_csid && member->csid == record->owner_csid
        && (uint32_t)member->identity.incarnation == (uint32_t)record->software_incarnation;
}

enum mscpd_quorum_owner mscpd_quorum_owner(const struct mscpd_join *view,
    const struct mscpd_quorum_record *record, const struct mscpd_cluster_member *refresh_pending, size_t count)
{
    if (!view || !record || (count && !refresh_pending) || view->phase != MSCPD_JOIN_REBUILD)
        return MSCPD_QOWNER_FOREIGN;
    if (record->ignore_owner) return MSCPD_QOWNER_STALE;
    if (record->formation_time != view->proposal.formation_time
        || memcmp(record->founder_system_id, view->proposal.founder, sizeof(record->founder_system_id)))
        return MSCPD_QOWNER_FOREIGN;
    size_t slot = record->owner_csid & UINT16_MAX;
    if (slot && slot < MSCPD_CLUSTER_SLOTS && owner_matches(&view->members[slot], record))
        return MSCPD_QOWNER_CURRENT;
    for (size_t i = 0; i < count; ++i) {
        if (owner_matches(&refresh_pending[i], record)) return MSCPD_QOWNER_REFRESH_PENDING;
    }
    return MSCPD_QOWNER_FOREIGN;
}

enum mscpd_wire_status mscpd_quorum_change_receive(struct mscpd_quorum_change *change,
    struct mscpd_join *view, uint32_t coordinator, uint32_t *highest, bool ready,
    const struct mscpd_cm_stream *stream, struct mscpd_span input, struct mscpd_mut_span reply,
    bool *send_reply)
{
    if (!change || !view || !highest || !stream || !send_reply || !input.data || !reply.data)
        return MSCPD_WIRE_INVALID;
    if (input.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE) return MSCPD_WIRE_INVALID;
    if (reply.size < input.size) return MSCPD_WIRE_NO_SPACE;
    struct mscpd_cluster_header h;
    if (mscpd_cluster_decode_header(input, &h) != MSCPD_WIRE_OK || h.facility != 1U || h.response || input.data[17] != 4U)
        return MSCPD_WIRE_INVALID;
    size_t slot = coordinator & UINT16_MAX;
    if (!slot || slot >= MSCPD_CLUSTER_SLOTS || view->members[slot].csid != coordinator
        || view->phase != MSCPD_JOIN_REBUILD) return MSCPD_WIRE_INVALID;
    uint32_t tx;
    (void)mscpd_wire_read_le32(input, 12U, &tx);
    uint8_t phase = input.data[16];
    bool accepted = false;
    *send_reply = false;
    if (h.function == 3U && phase == 0x20U && h.response_id) {
        if ((*highest - tx) & UINT32_C(0x80000000)) {
            *highest = tx;
            if (!change->phase && ready && mscpd_join_recovered(view)) {
                change->phase = phase;
                change->transaction = tx;
                change->coordinator = coordinator;
                change->base_transaction = view->transaction;
                (void)mscpd_wire_read_le64(input, 20U, &change->timestamp);
                accepted = true;
            }
        }
    } else {
        if (!change->phase || change->transaction != tx || change->coordinator != coordinator
            || change->base_transaction != view->transaction) return MSCPD_WIRE_INVALID;
        if (h.function == 4U && phase == 0x50U && !h.response_id) {
            *change = (struct mscpd_quorum_change){0};
            return MSCPD_WIRE_OK;
        }
        if (h.function == 10U && phase == 0x60U && !h.response_id && change->phase == 0x40U) {
            view->quorum = change->quorum;
            view->expected_votes = change->expected;
            view->disk_vote_limit = change->disk_vote_limit;
            view->disk_votes = change->votes;
            view->transaction = tx;
            view->timestamp = change->timestamp;
            view->coordinator = view->members[slot].identity;
            *change = (struct mscpd_quorum_change){0};
            return MSCPD_WIRE_OK;
        }
        if (h.function != 13U || phase != 0x40U || !h.response_id || change->phase != 0x20U)
            return MSCPD_WIRE_INVALID;
        bool add_disk = (input.data[48] & MSCPD_CM_PROPOSE_DISK_VOTE) != 0U;
        bool active = false;
        for (size_t i = 1; i < MSCPD_CLUSTER_SLOTS; ++i)
            active |= view->members[i].csid && view->members[i].quorum_file_active;
        if (!add_disk || active) {
            uint16_t quorum;
            (void)mscpd_wire_read_le16(input, 22U, &quorum);
            if (quorum) {
                change->quorum = quorum;
                (void)mscpd_wire_read_le16(input, 91U, &change->expected);
                (void)mscpd_wire_read_le16(input, 26U, &change->disk_vote_limit);
                change->votes = add_disk ? change->disk_vote_limit : 0U;
                change->phase = phase;
                accepted = true;
            }
        }
    }
    memset(reply.data, 0, input.size);
    (void)mscpd_wire_write_le16(reply, 0U, mscpd_cm_next(stream->sent));
    (void)mscpd_wire_write_le16(reply, 2U, stream->received);
    (void)mscpd_wire_write_le32(reply, 4U, h.response_id);
    reply.data[8] = 0x81U;
    reply.data[9] = h.function;
    (void)mscpd_wire_write_le32(reply, 12U, change->transaction);
    reply.data[16] = change->phase;
    reply.data[17] = change->phase ? 4U : 0U;
    reply.data[18] = accepted ? 1U : 0U;
    *send_reply = true;
    return MSCPD_WIRE_OK;
}
