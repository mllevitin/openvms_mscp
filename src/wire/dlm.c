/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/dlm.h"

#include <string.h>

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

/* The resource status byte in an asynchronous grant is separate from the
 * requested and granted modes. Only its value-invalid bit is consumed. */
#define GRANT_VALUE_INVALID 0x02U

enum mscpd_wire_status mscpd_dlm_decode_grant(
    struct mscpd_span message, struct mscpd_dlm_grant *result)
{
    struct mscpd_cluster_header header;
    struct mscpd_dlm_grant grant;
    enum mscpd_wire_status status;
    if (result == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    status = mscpd_cluster_decode_header(message, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (header.facility != MSCPD_CLUSTER_LOCK_MANAGER || header.function != MSCPD_DLM_GRANTED
        || header.response) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (message.size < MSCPD_DLM_GRANT_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    grant.requested_mode = message.data[30];
    grant.granted_mode = message.data[31];
    if (grant.requested_mode > 5U || grant.granted_mode > 5U) {
        return MSCPD_WIRE_INVALID;
    }
    (void)mscpd_wire_read_le16(message, 12U, &grant.rebuild_sequence);
    (void)mscpd_wire_read_le16(message, 14U, &grant.directory_sequence);
    (void)mscpd_wire_read_le32(message, 20U, &grant.master_lock);
    (void)mscpd_wire_read_le32(message, 24U, &grant.process_lock);
    (void)mscpd_wire_read_le16(message, 28U, &grant.lock_status);
    memcpy(grant.value, message.data + 36U, sizeof(grant.value));
    (void)mscpd_wire_read_le32(message, 52U, &grant.value_sequence);
    (void)mscpd_wire_read_le16(message, 86U, &grant.lock_status_high);
    grant.value_invalid = (message.data[109] & GRANT_VALUE_INVALID) != 0U;
    (void)mscpd_wire_read_le32(message, 112U, &grant.granted_start);
    (void)mscpd_wire_read_le32(message, 116U, &grant.granted_end);
    (void)mscpd_wire_read_le32(message, 120U, &grant.requested_start);
    (void)mscpd_wire_read_le32(message, 124U, &grant.requested_end);
    *result = grant;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_grant(
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_grant *grant, struct mscpd_mut_span output)
{
    if (grant == NULL || (output.data == NULL && output.size != 0U)
        || grant->requested_mode > 5U || grant->granted_mode > 5U) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_GRANT_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_DLM_GRANT_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = MSCPD_DLM_GRANTED;
    (void)mscpd_wire_write_le16(output, 12U, grant->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, grant->directory_sequence);
    (void)mscpd_wire_write_le32(output, 20U, grant->master_lock);
    (void)mscpd_wire_write_le32(output, 24U, grant->process_lock);
    (void)mscpd_wire_write_le16(output, 28U, grant->lock_status);
    output.data[30] = grant->requested_mode;
    output.data[31] = grant->granted_mode;
    memcpy(output.data + 36U, grant->value, sizeof(grant->value));
    (void)mscpd_wire_write_le32(output, 52U, grant->value_sequence);
    (void)mscpd_wire_write_le16(output, 86U, grant->lock_status_high);
    output.data[109] = grant->value_invalid ? GRANT_VALUE_INVALID : 0U;
    (void)mscpd_wire_write_le32(output, 112U, grant->granted_start);
    (void)mscpd_wire_write_le32(output, 116U, grant->granted_end);
    (void)mscpd_wire_write_le32(output, 120U, grant->requested_start);
    (void)mscpd_wire_write_le32(output, 124U, grant->requested_end);
    return MSCPD_WIRE_OK;
}
