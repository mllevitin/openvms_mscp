/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_DLM_SEARCH_H
#define MSCPD_DLM_SEARCH_H

#include "mscpd/wire/dlm.h"
#include "mscpd/dlm/process.h"

/* Answer a search timestamp request from a member of the committed view.
 * The issuer resets its expiration on directory or full rebuild. Times are
 * unsigned OpenVMS absolute times measured in 100 ns units. */
bool mscpd_dlm_timestamp_request(uint64_t *expiration, uint64_t now, uint32_t sender,
    uint16_t rebuild, uint16_t directory, struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output);

typedef bool (*mscpd_dlm_search_send)(void *context, uint32_t destination, bool redo,
    const struct mscpd_dlm_search *message);

/* Follow the owner's other waits when a master points to a process copy.
 * The latest expiration is shared by all owners and the timestamp issuer.
 * Reset it and all owner marks on a full or directory rebuild. */
bool mscpd_dlm_search_process(uint64_t *latest, struct mscpd_dlm_search_owner *owner,
    uint32_t local, const struct mscpd_dlm_search *search,
    mscpd_dlm_search_send send, void *context);

#endif
