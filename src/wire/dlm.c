/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/dlm.h"

enum mscpd_wire_status mscpd_cluster_decode_header(
    struct mscpd_span message, struct mscpd_cluster_header *result)
{
    struct mscpd_cluster_header header = {0};
    if (result == NULL || (message.data == NULL && message.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (message.size < 12U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    (void)mscpd_wire_read_le16(message, 0U, &header.sequence);
    (void)mscpd_wire_read_le16(message, 2U, &header.acknowledged);
    (void)mscpd_wire_read_le32(message, 4U, &header.response_id);
    header.facility = message.data[8] & 0x7fU;
    header.response = (message.data[8] & 0x80U) != 0U;
    header.function = message.data[9];
    *result = header;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_new_lock(
    struct mscpd_span message, struct mscpd_dlm_new_lock *result)
{
    struct mscpd_cluster_header header;
    struct mscpd_dlm_new_lock lock = {0};
    enum mscpd_wire_status status;
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    status = mscpd_cluster_decode_header(message, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.facility != MSCPD_CLUSTER_LOCK_MANAGER || header.function != MSCPD_DLM_NEW_LOCK || header.response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (message.size < 48U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (message.data[47] == 0U || message.data[47] > 31U || message.data[30] > 5U) {
        return MSCPD_WIRE_INVALID;
    }
    status = mscpd_span_slice(message, 48U, message.data[47], &lock.name);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le32(message, 20U, &lock.process_id);
    (void)mscpd_wire_read_le32(message, 24U, &lock.process_lock);
    (void)mscpd_wire_read_le16(message, 28U, &lock.flags);
    lock.mode = message.data[30];
    (void)mscpd_wire_read_le32(message, 36U, &lock.parent_process_lock);
    (void)mscpd_wire_read_le32(message, 40U, &lock.parent_master_lock);
    (void)mscpd_wire_read_le16(message, 44U, &lock.group);
    lock.access_mode = message.data[46];
    *result = lock;
    return MSCPD_WIRE_OK;
}
