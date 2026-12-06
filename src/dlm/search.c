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
