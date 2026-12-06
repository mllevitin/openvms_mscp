/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/search.h"

bool mscpd_dlm_timestamp_request(uint64_t *expiration, uint64_t now, uint32_t sender,
    uint16_t rebuild, uint16_t directory, struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output)
{
    struct mscpd_dlm_search request;
    if (!expiration || !now || !sender
        || mscpd_dlm_decode_timestamp_request(input, &request) != MSCPD_WIRE_OK
        || request.rebuild_sequence != rebuild || request.directory_sequence != directory
        || request.origin_csid != sender) return false;

    uint8_t shift = request.lifetime;
    /* The native issuer shifts a positive longword interval of 50 ms. */
    const uint32_t base_ticks = UINT32_C(500000);
    if (shift >= 31U || base_ticks > ((uint32_t)INT32_MAX >> shift)) return false;
    uint32_t duration = base_ticks << shift;
    if (*expiration > now)
        return mscpd_dlm_encode_redo_search(sequence, acknowledged, &request, output) == MSCPD_WIRE_OK;
    if (now > UINT64_MAX - duration) return false;
    request.expiration = now + duration;
    if (mscpd_dlm_encode_search(sequence, acknowledged, &request, output) != MSCPD_WIRE_OK) return false;
    *expiration = request.expiration;
    return true;
}

bool mscpd_dlm_search_process(uint64_t *latest, struct mscpd_dlm_search_owner *owner,
    uint32_t local, const struct mscpd_dlm_process_copy *copies, const struct mscpd_dlm_search *search,
    mscpd_dlm_search_send send, void *context)
{
    if (!latest || !owner || !local || !search || !send || !search->next_lock || !search->expiration
        || !search->origin_csid || !search->origin_lock) return false;

    const struct mscpd_dlm_process_copy *start = copies;
    while (start && start->lock_id != search->next_lock) start = start->next;
    if (!start || start->state == MSCPD_LOCK_FREE) return true; /* Raced a dequeue. */
    if (start->remastering) return send(context, search->origin_csid, true, search);
    if (search->expiration < *latest) {
        struct mscpd_dlm_search retry = *search;
        ++retry.lifetime;
        return send(context, retry.origin_csid, true, &retry);
    }
    *latest = search->expiration;
    if (owner->visited_expiration == *latest) return true;
    owner->visited_expiration = *latest;

    bool incomplete = false;
    for (const struct mscpd_dlm_process_copy *copy = copies; copy; copy = copy->next) {
        if (copy == start || copy->no_deadlock_wait
            || (copy->state != MSCPD_LOCK_WAITING && copy->state != MSCPD_LOCK_CONVERTING)) continue;
        if (copy->remastering) {
            incomplete = true;
            continue;
        }
        if (!copy->master_csid || !copy->master_lock || !copy->lock_id) return false;
        struct mscpd_dlm_search next = *search;
        next.next_lock = copy->master_lock;
        /* An existing zero-priority victim is final. Equal nonzero priorities
         * select the current waiting frame over the candidate in the message. */
        if (next.victim_priority && owner->priority <= next.victim_priority) {
            next.victim_priority = owner->priority;
            next.victim_lock = copy->lock_id;
            next.victim_csid = local;
        }
        if (!send(context, copy->master_csid, false, &next)) return false;
    }
    return !incomplete || send(context, search->origin_csid, true, search);
}
