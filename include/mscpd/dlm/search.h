/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_DLM_SEARCH_H
#define MSCPD_DLM_SEARCH_H

#include "mscpd/wire/dlm.h"

/* Answer a search timestamp request from a member of the committed view.
 * The issuer resets its expiration on directory or full rebuild. Times are
 * unsigned OpenVMS absolute times measured in 100 ns units. */
bool mscpd_dlm_timestamp_request(uint64_t *expiration, uint64_t now, uint32_t sender,
    uint16_t rebuild, uint16_t directory, struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output);

#endif
