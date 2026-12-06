/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_DLM_PROCESS_H
#define MSCPD_DLM_PROCESS_H

#include "mscpd/dlm/resource.h"
#include "mscpd/wire/dlm.h"

/* Exclude this wait when following process-owned dependencies. */
#define MSCPD_LOCK_FLAG_NO_DEADLOCK_WAIT UINT16_C(0x0200)

/* Process copies have stable addresses from allocation until detachment.
 * The remote master LKID is qualified by master_csid. */
struct mscpd_dlm_search_owner;
struct mscpd_dlm_process_copy {
    struct mscpd_dlm_process_copy *next;
    struct mscpd_dlm_search_owner *owner;
    struct mscpd_dlm_root_request request;
    struct mscpd_dlm_grant grant;
    uint32_t master_csid;
    uint16_t request_sequence;
    enum mscpd_lock_state state;
    bool remastering;
    bool conversion_canceled;
};

struct mscpd_dlm_search_owner {
    struct mscpd_dlm_process_copy *copies;
    uint64_t visited_expiration;
    uint32_t priority;
};

/* The member supplies system-wide process LKIDs. Storage is owned by the
 * caller and must be zero-initialized before the first attachment. */
bool mscpd_dlm_attach_copy(struct mscpd_dlm_search_owner *owner,
    struct mscpd_dlm_process_copy *copy, uint32_t lock_id);
struct mscpd_dlm_process_copy *mscpd_dlm_find_copy(const struct mscpd_dlm_search_owner *owner, uint32_t lock_id);
/* A grant racing a dequeue has no live recipient. A different master LKID
 * on a live copy is an inconsistent grant. The caller validates the view. */
enum mscpd_dlm_grant_result { MSCPD_DLM_GRANT_APPLIED, MSCPD_DLM_GRANT_STALE, MSCPD_DLM_GRANT_INVALID };
enum mscpd_dlm_grant_result mscpd_dlm_process_granted(struct mscpd_dlm_search_owner *owner,
    uint32_t sender, const struct mscpd_dlm_grant *grant);
bool mscpd_dlm_detach_copy(struct mscpd_dlm_process_copy *copy);

#endif
