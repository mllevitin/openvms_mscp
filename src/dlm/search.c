/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/search.h"

#include <string.h>

bool mscpd_dlm_timestamp_request(uint64_t *expiration, uint64_t now, uint32_t sender,
    uint16_t rebuild, uint16_t directory, struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output)
{
    struct mscpd_cluster_header h;
    uint16_t full, dir;
    uint32_t origin, lock, next;
    if (!expiration || !now || !sender || !sequence || !input.data || input.size != MSCPD_DLM_P27_SIZE
        || !output.data || output.size < MSCPD_DLM_P27_SIZE
        || mscpd_cluster_decode_header(input, &h) != MSCPD_WIRE_OK || h.response || h.response_id
        || h.facility != MSCPD_CLUSTER_LOCK_MANAGER || h.function != MSCPD_DLM_TIMESTAMP_REQUEST)
        return false;
    (void)mscpd_wire_read_le16(input, 12U, &full);
    (void)mscpd_wire_read_le16(input, 14U, &dir);
    (void)mscpd_wire_read_le32(input, 24U, &lock);
    (void)mscpd_wire_read_le32(input, 28U, &origin);
    (void)mscpd_wire_read_le32(input, 52U, &next);
    if (full != rebuild || dir != directory || origin != sender || !lock || !next) return false;

    uint8_t shift = input.data[18];
    /* The native issuer shifts a positive longword interval of 50 ms. */
    const uint32_t base_ticks = UINT32_C(500000);
    if (shift >= 31U || base_ticks > ((uint32_t)INT32_MAX >> shift)) return false;
    uint32_t duration = base_ticks << shift;
    bool available = *expiration <= now;
    if (available && now > UINT64_MAX - duration) return false;

    uint8_t bytes[MSCPD_DLM_P27_SIZE] = {0};
    struct mscpd_mut_span result = {bytes, sizeof(bytes)};
    (void)mscpd_wire_write_le16(result, 0U, sequence);
    (void)mscpd_wire_write_le16(result, 2U, acknowledged);
    bytes[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    bytes[9] = available ? MSCPD_DLM_SEARCH_DEADLOCK : MSCPD_DLM_REDO_SEARCH;
    (void)mscpd_wire_write_le16(result, 12U, rebuild);
    (void)mscpd_wire_write_le16(result, 14U, directory);
    bytes[18] = shift;
    (void)mscpd_wire_write_le32(result, 24U, lock);
    if (available) {
        memcpy(bytes + 20U, input.data + 20U, 12U); /* Origin EPID, LKID, CSID. */
        memcpy(bytes + 40U, input.data + 40U, 20U); /* Victim, next LKID, task PID. */
        *expiration = now + duration;
        (void)mscpd_wire_write_le64(result, 32U, *expiration);
    }
    memcpy(output.data, bytes, sizeof(bytes));
    return true;
}
