/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/process.h"

#include <string.h>

struct mscpd_dlm_process_copy *mscpd_dlm_find_copy(const struct mscpd_dlm_search_owner *owner, uint32_t lock_id)
{
    if (!owner || !lock_id) return NULL;
    for (struct mscpd_dlm_process_copy *copy = owner->copies; copy; copy = copy->next) {
        if (copy->grant.process_lock == lock_id) return copy;
    }
    return NULL;
}

bool mscpd_dlm_attach_copy(struct mscpd_dlm_search_owner *owner,
    struct mscpd_dlm_process_copy *copy, uint32_t lock_id)
{
    if (!owner || !copy || copy->owner || !lock_id || mscpd_dlm_find_copy(owner, lock_id)) return false;
    *copy = (struct mscpd_dlm_process_copy){.owner = owner, .next = owner->copies};
    copy->grant.process_lock = lock_id;
    owner->copies = copy;
    return true;
}

bool mscpd_dlm_detach_copy(struct mscpd_dlm_process_copy *copy)
{
    if (!copy || !copy->owner) return false;
    struct mscpd_dlm_process_copy **link = &copy->owner->copies;
    while (*link && *link != copy) link = &(*link)->next;
    if (!*link) return false;
    *link = copy->next;
    *copy = (struct mscpd_dlm_process_copy){0};
    return true;
}

enum mscpd_dlm_grant_result mscpd_dlm_process_granted(struct mscpd_dlm_search_owner *owner,
    uint32_t sender, const struct mscpd_dlm_grant *grant)
{
    if (!owner || !grant || !sender || !grant->process_lock || !grant->master_lock) return MSCPD_DLM_GRANT_INVALID;
    struct mscpd_dlm_process_copy *copy = mscpd_dlm_find_copy(owner, grant->process_lock);
    if (!copy) return MSCPD_DLM_GRANT_STALE;
    if (copy->master_csid != sender || copy->grant.master_lock != grant->master_lock) return MSCPD_DLM_GRANT_INVALID;
    if (copy->state == MSCPD_LOCK_FREE) return MSCPD_DLM_GRANT_STALE;
    if (copy->state == MSCPD_LOCK_GRANTED && copy->conversion_canceled && !copy->request.blocking_ast) {
        /* The conversion completion crossed CANCEL. Keep the retained mode
         * and accept a newer resource value, including sequence wrap. */
        uint32_t advance = grant->value_sequence - copy->grant.value_sequence;
        if (advance != 0U && advance <= INT32_MAX) {
            copy->grant.value_sequence = grant->value_sequence;
            copy->grant.value_invalid = grant->value_invalid;
            memcpy(copy->grant.value, grant->value, sizeof(copy->grant.value));
        }
        return MSCPD_DLM_GRANT_STALE;
    }
    if ((copy->state != MSCPD_LOCK_WAITING && copy->state != MSCPD_LOCK_CONVERTING)
        || grant->granted_mode != copy->request.requested_mode || grant->requested_mode != copy->request.requested_mode
        || grant->granted_start != copy->request.requested_start || grant->granted_end != copy->request.requested_end)
        return MSCPD_DLM_GRANT_INVALID;
    copy->grant = *grant;
    copy->state = MSCPD_LOCK_GRANTED;
    return MSCPD_DLM_GRANT_APPLIED;
}
