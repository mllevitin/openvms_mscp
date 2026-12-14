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

static enum mscpd_wire_status decode_new_lock_fields(struct mscpd_span message, struct mscpd_dlm_new_lock *result)
{
    struct mscpd_dlm_new_lock lock = {0};
    if (message.size < 48U) {
        return MSCPD_WIRE_TRUNCATED;
    }
    if (message.data[47] == 0U || message.data[47] > 31U || message.data[30] > 5U) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_span_slice(message, 48U, message.data[47], &lock.name);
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

enum mscpd_wire_status mscpd_dlm_decode_new_lock(
    struct mscpd_span message, struct mscpd_dlm_new_lock *result)
{
    struct mscpd_cluster_header header;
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
    return decode_new_lock_fields(message, result);
}

static uint32_t rotate_left_nine(uint32_t value)
{
    return (value << 9U) | (value >> 23U);
}

enum mscpd_wire_status mscpd_dlm_root_hash(uint16_t group, uint8_t access_mode,
    struct mscpd_span name, uint32_t *hash)
{
    if (hash == NULL || name.data == NULL || name.size == 0U || name.size > 31U) {
        return MSCPD_WIRE_INVALID;
    }
    uint32_t scope = (uint32_t)group | ((uint32_t)access_mode << 16U) | ((uint32_t)name.size << 24U);
    uint32_t value = rotate_left_nine(scope);
    for (size_t offset = 0U; offset < name.size; offset += 4U) {
        uint32_t word = 0U;
        for (size_t byte = 0U; byte < 4U && offset + byte < name.size; ++byte) {
            word |= (uint32_t)name.data[offset + byte] << (8U * byte);
        }
        value = rotate_left_nine(value ^ word);
    }
    *hash = value * UINT32_C(0xa53f19b7);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_root_request(
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_root_request *request, struct mscpd_mut_span output)
{
    if (request == NULL || (output.data == NULL && output.size != 0U) || response_id == 0U
        || request->process_lock == 0U || request->requested_mode > 5U) {
        return MSCPD_WIRE_INVALID;
    }
    uint32_t hash;
    if (mscpd_dlm_root_hash(request->group, request->access_mode, request->name, &hash) != MSCPD_WIRE_OK) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }

    /* Preserve counted name bytes even when reusing an incoming message buffer. */
    memmove(output.data + 48U, request->name.data, request->name.size);
    memset(output.data, 0, 48U);
    size_t end = 48U + request->name.size;
    memset(output.data + end, 0, MSCPD_DLM_P27_SIZE - end);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = MSCPD_DLM_NEW_LOCK;
    (void)mscpd_wire_write_le16(output, 12U, request->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, request->directory_sequence);
    (void)mscpd_wire_write_le16(output, 16U, request->activity);
    (void)mscpd_wire_write_le16(output, 18U, request->priority);
    (void)mscpd_wire_write_le32(output, 20U, request->process_id);
    (void)mscpd_wire_write_le32(output, 24U, request->process_lock);
    (void)mscpd_wire_write_le16(output, 28U, request->flags);
    output.data[30] = request->requested_mode;
    (void)mscpd_wire_write_le32(output, 32U, request->task_pid);
    (void)mscpd_wire_write_le16(output, 44U, request->group);
    output.data[46] = request->access_mode;
    output.data[47] = (uint8_t)request->name.size;
    (void)mscpd_wire_write_le32(output, 80U, request->deadlock_priority);
    (void)mscpd_wire_write_le16(output, 86U, request->lock_status_high);
    output.data[111] = request->blocking_ast ? 1U : 0U;
    (void)mscpd_wire_write_le32(output, 120U, request->requested_start);
    (void)mscpd_wire_write_le32(output, 124U, request->requested_end);
    (void)mscpd_wire_write_le32(output, 128U, hash);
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

enum mscpd_wire_status mscpd_dlm_encode_blocking(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_blocking *notice, struct mscpd_mut_span output)
{
    if (!notice || !notice->master_lock || !notice->process_lock || notice->granted_mode > 5U
        || notice->granted_end < notice->granted_start || (!output.data && output.size)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0, sequence);
    (void)mscpd_wire_write_le16(output, 2, acknowledged);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = MSCPD_DLM_BLOCKING;
    (void)mscpd_wire_write_le16(output, 12, notice->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14, notice->directory_sequence);
    (void)mscpd_wire_write_le32(output, 20, notice->master_lock);
    (void)mscpd_wire_write_le32(output, 24, notice->process_lock);
    output.data[31] = notice->granted_mode;
    (void)mscpd_wire_write_le32(output, 112, notice->granted_start);
    (void)mscpd_wire_write_le32(output, 116, notice->granted_end);
    return MSCPD_WIRE_OK;
}

static enum mscpd_wire_status decode_search(struct mscpd_span input, uint8_t function,
    struct mscpd_dlm_search *search)
{
    struct mscpd_cluster_header header;
    struct mscpd_dlm_search decoded = {0};
    if (search == NULL) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) return status;
    if (header.facility != MSCPD_CLUSTER_LOCK_MANAGER || header.function != function
        || header.response || input.size > MSCPD_DLM_P27_SIZE) return MSCPD_WIRE_UNSUPPORTED;
    if (input.size < MSCPD_DLM_P27_SIZE) return MSCPD_WIRE_TRUNCATED;
    if (header.response_id) return MSCPD_WIRE_INVALID;

    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    decoded.lifetime = input.data[18];
    (void)mscpd_wire_read_le32(input, 20U, &decoded.origin_pid);
    (void)mscpd_wire_read_le32(input, 24U, &decoded.origin_lock);
    (void)mscpd_wire_read_le32(input, 28U, &decoded.origin_csid);
    if (function == MSCPD_DLM_SEARCH_DEADLOCK)
        (void)mscpd_wire_read_le64(input, 32U, &decoded.expiration);
    (void)mscpd_wire_read_le32(input, 40U, &decoded.victim_priority);
    (void)mscpd_wire_read_le32(input, 44U, &decoded.victim_lock);
    (void)mscpd_wire_read_le32(input, 48U, &decoded.victim_csid);
    (void)mscpd_wire_read_le32(input, 52U, &decoded.next_lock);
    (void)mscpd_wire_read_le32(input, 56U, &decoded.task_pid);
    if (!decoded.origin_csid || !decoded.origin_lock || !decoded.next_lock) return MSCPD_WIRE_INVALID;
    *search = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_search(struct mscpd_span input, struct mscpd_dlm_search *search)
{
    return decode_search(input, MSCPD_DLM_SEARCH_DEADLOCK, search);
}

enum mscpd_wire_status mscpd_dlm_decode_timestamp_request(struct mscpd_span input, struct mscpd_dlm_search *search)
{
    return decode_search(input, MSCPD_DLM_TIMESTAMP_REQUEST, search);
}

static enum mscpd_wire_status encode_search_header(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_search *search, uint8_t function, struct mscpd_mut_span output)
{
    if (!sequence || !search || !output.data || !search->origin_lock) return MSCPD_WIRE_INVALID;
    if (output.size < MSCPD_DLM_P27_SIZE) return MSCPD_WIRE_NO_SPACE;
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = function;
    (void)mscpd_wire_write_le16(output, 12U, search->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, search->directory_sequence);
    output.data[18] = search->lifetime;
    (void)mscpd_wire_write_le32(output, 24U, search->origin_lock);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_search(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_search *search, struct mscpd_mut_span output)
{
    if (!search || !search->next_lock || !search->origin_csid || !search->expiration) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = encode_search_header(sequence, acknowledged, search, MSCPD_DLM_SEARCH_DEADLOCK, output);
    if (status != MSCPD_WIRE_OK) return status;
    (void)mscpd_wire_write_le32(output, 20U, search->origin_pid);
    (void)mscpd_wire_write_le32(output, 28U, search->origin_csid);
    (void)mscpd_wire_write_le64(output, 32U, search->expiration);
    (void)mscpd_wire_write_le32(output, 40U, search->victim_priority);
    (void)mscpd_wire_write_le32(output, 44U, search->victim_lock);
    (void)mscpd_wire_write_le32(output, 48U, search->victim_csid);
    (void)mscpd_wire_write_le32(output, 52U, search->next_lock);
    (void)mscpd_wire_write_le32(output, 56U, search->task_pid);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_redo_search(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_search *search, struct mscpd_mut_span output)
{
    return encode_search_header(sequence, acknowledged, search, MSCPD_DLM_REDO_SEARCH, output);
}

static enum mscpd_wire_status check_standard_message(struct mscpd_span input,
    const struct mscpd_cluster_header *header, uint8_t function, bool response, bool one_way)
{
    if (header->facility != MSCPD_CLUSTER_LOCK_MANAGER || header->function != function
        || header->response != response || input.size > MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    if (input.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_TRUNCATED;
    }
    return (header->response_id == 0U) == one_way ? MSCPD_WIRE_OK : MSCPD_WIRE_INVALID;
}

static enum mscpd_wire_status standard_header(struct mscpd_span input, uint8_t function, bool response,
    bool one_way, struct mscpd_cluster_header *header)
{
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, header);
    return status == MSCPD_WIRE_OK ? check_standard_message(input, header, function, response, one_way) : status;
}

enum mscpd_wire_status mscpd_dlm_decode_deadlock_found(struct mscpd_span input,
    struct mscpd_dlm_deadlock_found *notice)
{
    struct mscpd_cluster_header header;
    struct mscpd_dlm_deadlock_found decoded = {0};
    if (!notice) return MSCPD_WIRE_INVALID;
    enum mscpd_wire_status status = standard_header(input, MSCPD_DLM_DEADLOCK_FOUND, false, true, &header);
    if (status != MSCPD_WIRE_OK) return status;
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    decoded.lifetime = input.data[18];
    (void)mscpd_wire_read_le32(input, 28U, &decoded.origin_csid);
    if (decoded.origin_csid) (void)mscpd_wire_read_le32(input, 24U, &decoded.origin_lock);
    (void)mscpd_wire_read_le32(input, 44U, &decoded.victim_lock);
    (void)mscpd_wire_read_le32(input, 48U, &decoded.victim_csid);
    if (!decoded.victim_lock || !decoded.victim_csid || (decoded.origin_csid && !decoded.origin_lock))
        return MSCPD_WIRE_INVALID;
    *notice = decoded;
    return MSCPD_WIRE_OK;
}

static enum mscpd_wire_status decode_process_reply(struct mscpd_span input, uint8_t function,
    struct mscpd_dlm_lock_reply *reply)
{
    struct mscpd_cluster_header header;
    struct mscpd_dlm_lock_reply decoded = {0};
    if (reply == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, function, true, false, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    decoded.result = (enum mscpd_dlm_lock_result)input.data[34];
    if (decoded.result != MSCPD_DLM_REPLY_GRANTED && decoded.result != MSCPD_DLM_REPLY_QUEUED) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    (void)mscpd_wire_read_le32(input, 20U, &decoded.master_lock);
    (void)mscpd_wire_read_le32(input, 24U, &decoded.process_lock);
    if (decoded.master_lock == 0U || decoded.process_lock == 0U) {
        return MSCPD_WIRE_INVALID;
    }
    if (decoded.result == MSCPD_DLM_REPLY_GRANTED) {
        (void)mscpd_wire_read_le16(input, 86U, &decoded.lock_status_high);
        (void)mscpd_wire_read_le32(input, 52U, &decoded.value_sequence);
        decoded.value_invalid = (input.data[30] & GRANT_VALUE_INVALID) != 0U;
        memcpy(decoded.value, input.data + 36U, sizeof(decoded.value));
    } else {
        (void)mscpd_wire_read_le16(input, 52U, &decoded.request_sequence);
    }
    *reply = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_lock_reply(struct mscpd_span input, struct mscpd_dlm_lock_reply *reply)
{
    return decode_process_reply(input, MSCPD_DLM_NEW_LOCK, reply);
}

enum mscpd_wire_status mscpd_dlm_decode_conversion_reply(struct mscpd_span input, struct mscpd_dlm_lock_reply *reply)
{
    return decode_process_reply(input, MSCPD_DLM_CONVERT_REQUEST, reply);
}

enum mscpd_wire_status mscpd_dlm_encode_conversion(uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_root_request *request, const struct mscpd_dlm_grant *held,
    struct mscpd_span value, struct mscpd_mut_span out)
{
    if (!sequence || !response_id || !request || !held || !held->master_lock || !held->process_lock
        || request->process_lock != held->process_lock || !(request->flags & MSCPD_DLM_ENQ_CONVERT)
        || request->requested_mode > 5U || held->granted_mode > 5U
        || value.size != ((request->flags & MSCPD_DLM_ENQ_VALBLK) ? sizeof(held->value) : 0U)
        || (value.size && !value.data)
        || request->requested_start > request->requested_end || held->granted_start > held->granted_end
        || (!out.data && out.size)) return MSCPD_WIRE_INVALID;
    if (out.size < MSCPD_DLM_P27_SIZE) return MSCPD_WIRE_NO_SPACE;
    memset(out.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(out, 0, sequence);
    (void)mscpd_wire_write_le16(out, 2, acknowledged);
    (void)mscpd_wire_write_le32(out, 4, response_id);
    out.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    out.data[9] = MSCPD_DLM_CONVERT_REQUEST;
    (void)mscpd_wire_write_le16(out, 12, request->rebuild_sequence);
    (void)mscpd_wire_write_le16(out, 14, request->directory_sequence);
    (void)mscpd_wire_write_le16(out, 16, request->activity);
    (void)mscpd_wire_write_le16(out, 18, request->priority);
    (void)mscpd_wire_write_le32(out, 20, held->master_lock);
    (void)mscpd_wire_write_le32(out, 24, held->process_lock);
    (void)mscpd_wire_write_le16(out, 28, request->flags);
    out.data[30] = request->requested_mode;
    (void)mscpd_wire_write_le32(out, 32, request->task_pid);
    if (value.size) memcpy(out.data + 36U, value.data, value.size);
    (void)mscpd_wire_write_le32(out, 52, request->process_id);
    (void)mscpd_wire_write_le32(out, 56, request->deadlock_priority);
    (void)mscpd_wire_write_le16(out, 86, held->lock_status_high);
    out.data[111] = request->blocking_ast ? 1U : 0U;
    (void)mscpd_wire_write_le32(out, 112, held->granted_start);
    (void)mscpd_wire_write_le32(out, 116, held->granted_end);
    (void)mscpd_wire_write_le32(out, 120, request->requested_start);
    (void)mscpd_wire_write_le32(out, 124, request->requested_end);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_dequeue(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_grant *lock, struct mscpd_mut_span output)
{
    if (!sequence || lock == NULL || !lock->master_lock || !lock->process_lock || lock->granted_mode > 5U
        || lock->granted_start > lock->granted_end || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = MSCPD_DLM_DEQUEUE;
    (void)mscpd_wire_write_le16(output, 12U, lock->rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, lock->directory_sequence);
    (void)mscpd_wire_write_le32(output, 20U, lock->master_lock);
    (void)mscpd_wire_write_le32(output, 24U, lock->process_lock);
    output.data[31] = lock->granted_mode;
    (void)mscpd_wire_write_le16(output, 86U, lock->lock_status_high);
    (void)mscpd_wire_write_le32(output, 112U, lock->granted_start);
    (void)mscpd_wire_write_le32(output, 116U, lock->granted_end);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_cancel_conversion(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_grant *held, struct mscpd_mut_span output)
{
    enum mscpd_wire_status status = mscpd_dlm_encode_dequeue(sequence, acknowledged, held, output);
    if (status == MSCPD_WIRE_OK) (void)mscpd_wire_write_le16(output, 28U, MSCPD_DLM_DEQ_CANCEL);
    return status;
}

static enum mscpd_wire_status decode_directory_record(struct mscpd_span input, uint8_t function,
    mscpd_dlm_directory_record *entry)
{
    struct mscpd_dlm_enter_dir decoded;
    if (entry == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, function, false, function == MSCPD_DLM_REMOVE_DIR, &decoded.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    uint64_t parents;
    (void)mscpd_wire_read_le64(input, 36U, &parents);
    /* RMVDIR does not initialize either parent field; the receiver discards them. */
    if ((function != MSCPD_DLM_REMOVE_DIR && parents != 0U)
        || (function == MSCPD_DLM_NEW_LOCK && input.data[30] > 5U)
        || input.data[47] == 0U || input.data[47] > 31U) {
        return MSCPD_WIRE_INVALID;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    (void)mscpd_wire_read_le16(input, 44U, &decoded.group);
    decoded.access_mode = input.data[46];
    decoded.name = (struct mscpd_span){input.data + 48U, input.data[47]};
    (void)mscpd_wire_read_le32(input, 128U, &decoded.hash);
    *entry = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_enter_dir(struct mscpd_span input, struct mscpd_dlm_enter_dir *entry)
{
    return decode_directory_record(input, MSCPD_DLM_ENTER_DIR, entry);
}

static enum mscpd_wire_status encode_root_message(uint8_t function, uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t generation, uint16_t group, uint8_t access_mode,
    struct mscpd_span name, struct mscpd_mut_span output)
{
    uint32_t hash;
    if (sequence == 0U || (output.data == NULL && output.size != 0U)
        || mscpd_dlm_root_hash(group, access_mode, name, &hash) != MSCPD_WIRE_OK) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memmove(output.data + 48U, name.data, name.size);
    memset(output.data, 0, 48U);
    memset(output.data + 48U + name.size, 0, MSCPD_DLM_P27_SIZE - 48U - name.size);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    output.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = function;
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    (void)mscpd_wire_write_le16(output, 12U, rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, generation);
    (void)mscpd_wire_write_le16(output, 44U, group);
    output.data[46] = access_mode;
    output.data[47] = (uint8_t)name.size;
    (void)mscpd_wire_write_le32(output, 128U, hash);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_enter_dir(uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t directory_sequence, uint16_t group,
    uint8_t access_mode, struct mscpd_span name, struct mscpd_mut_span output)
{
    if (!response_id) return MSCPD_WIRE_INVALID;
    return encode_root_message(MSCPD_DLM_ENTER_DIR, sequence, acknowledged, response_id,
        rebuild_sequence, directory_sequence, group, access_mode, name, output);
}

enum mscpd_wire_status mscpd_dlm_encode_remove_dir(uint16_t sequence, uint16_t acknowledged,
    uint16_t rebuild_sequence, uint16_t directory_sequence, uint16_t group, uint8_t access_mode,
    struct mscpd_span name, struct mscpd_mut_span output)
{
    return encode_root_message(MSCPD_DLM_REMOVE_DIR, sequence, acknowledged, 0U, rebuild_sequence,
        directory_sequence, group, access_mode, name, output);
}

enum mscpd_wire_status mscpd_dlm_decode_remove_dir(struct mscpd_span input, mscpd_dlm_directory_record *record)
{
    return decode_directory_record(input, MSCPD_DLM_REMOVE_DIR, record);
}

enum mscpd_wire_status mscpd_dlm_decode_root_lookup(struct mscpd_span input, mscpd_dlm_directory_record *record)
{
    return decode_directory_record(input, MSCPD_DLM_NEW_LOCK, record);
}

enum mscpd_wire_status mscpd_dlm_decode_enter_dir_reply(struct mscpd_span input,
    struct mscpd_dlm_enter_dir_reply *reply)
{
    struct mscpd_dlm_enter_dir_reply decoded;
    if (reply == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, MSCPD_DLM_ENTER_DIR, true, false, &decoded.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (input.data[34] != MSCPD_DIR_DO_LOCAL && input.data[34] != MSCPD_DIR_RETRY) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    decoded.result = (enum mscpd_dlm_dir_result)input.data[34];
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    *reply = decoded;
    return MSCPD_WIRE_OK;
}

static enum mscpd_wire_status encode_standard_reply(uint8_t function, uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t directory_sequence,
    uint8_t result, struct mscpd_mut_span output)
{
    if (response_id == 0U || sequence == 0U || (output.data == NULL && output.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (output.size < MSCPD_DLM_P27_SIZE) {
        return MSCPD_WIRE_NO_SPACE;
    }
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, acknowledged);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = 0x80U | MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = function;
    (void)mscpd_wire_write_le16(output, 12U, rebuild_sequence);
    (void)mscpd_wire_write_le16(output, 14U, directory_sequence);
    output.data[34] = (uint8_t)result;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_enter_dir_reply(uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t directory_sequence,
    enum mscpd_dlm_dir_result result, struct mscpd_mut_span output)
{
    if (result != MSCPD_DIR_DO_LOCAL && result != MSCPD_DIR_RETRY) {
        return MSCPD_WIRE_INVALID;
    }
    return encode_standard_reply(MSCPD_DLM_ENTER_DIR, sequence, acknowledged, response_id,
        rebuild_sequence, directory_sequence, (uint8_t)result, output);
}

enum mscpd_wire_status mscpd_dlm_decode_root_reply(struct mscpd_span input, struct mscpd_dlm_root_reply *reply)
{
    struct mscpd_dlm_root_reply decoded = {0};
    if (reply == NULL) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, MSCPD_DLM_NEW_LOCK, true, false, &decoded.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    decoded.route.kind = (enum mscpd_directory_route_kind)input.data[34];
    switch (decoded.route.kind) {
    case MSCPD_ROUTE_RESEND:
        (void)mscpd_wire_read_le32(input, 28U, &decoded.route.destination);
        if (decoded.route.destination == 0U) {
            return MSCPD_WIRE_INVALID;
        }
        break;
    case MSCPD_ROUTE_DO_LOCAL:
    case MSCPD_ROUTE_RETRY:
        break;
    default:
        return MSCPD_WIRE_UNSUPPORTED;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.directory_sequence);
    *reply = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_root_reply(uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    uint16_t rebuild_sequence, uint16_t directory_sequence, const struct mscpd_directory_route *route,
    struct mscpd_mut_span output)
{
    if (route == NULL || (route->kind != MSCPD_ROUTE_DO_LOCAL && route->kind != MSCPD_ROUTE_RETRY
            && route->kind != MSCPD_ROUTE_RESEND) || (route->kind == MSCPD_ROUTE_RESEND) != (route->destination != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = encode_standard_reply(MSCPD_DLM_NEW_LOCK, sequence, acknowledged, response_id,
        rebuild_sequence, directory_sequence, (uint8_t)route->kind, output);
    if (status == MSCPD_WIRE_OK && route->kind == MSCPD_ROUTE_RESEND) {
        (void)mscpd_wire_write_le32(output, 28U, route->destination);
    }
    return status;
}

static bool valid_rebuilt_state(enum mscpd_rebuilt_state state)
{
    return state == MSCPD_REBUILT_GRANTED || state == MSCPD_REBUILT_CONVERTING || state == MSCPD_REBUILT_WAITING;
}

static enum mscpd_wire_status decode_rebuild_lock(struct mscpd_span input, struct mscpd_dlm_rebuild_lock *lock,
    uint8_t function)
{
    if (!lock) return MSCPD_WIRE_INVALID;
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = standard_header(input, function, false, false, &header);
    if (status != MSCPD_WIRE_OK) return status;
    struct mscpd_dlm_rebuild_lock decoded = {0};
    struct mscpd_dlm_root_request *request = &decoded.request;
    struct mscpd_dlm_new_lock common;
    status = decode_new_lock_fields(input, &common);
    if (status != MSCPD_WIRE_OK) return status;
    request->process_id = common.process_id;
    request->process_lock = common.process_lock;
    request->flags = common.flags;
    request->requested_mode = common.mode;
    request->access_mode = common.access_mode;
    request->group = common.group;
    request->name = common.name;
    decoded.parent_process_lock = common.parent_process_lock;
    decoded.parent_master_lock = common.parent_master_lock;
    decoded.granted_mode = input.data[31];
    decoded.state = (enum mscpd_rebuilt_state)input.data[110];
    if (!request->process_lock || !valid_rebuilt_state(decoded.state)
        || (decoded.state != MSCPD_REBUILT_WAITING && decoded.granted_mode > 5U)) return MSCPD_WIRE_INVALID;
    (void)mscpd_wire_read_le16(input, 12U, &request->rebuild_sequence);
    /* Failover uses the current directory generation. Dynamic remastering
     * carries the partial generation from the start of the move. */
    (void)mscpd_wire_read_le16(input, 14U, function == MSCPD_DLM_REBLDLOCK
        ? &request->directory_sequence : &decoded.partial_sequence);
    (void)mscpd_wire_read_le16(input, 16U, &request->activity);
    (void)mscpd_wire_read_le16(input, 18U, &request->priority);
    (void)mscpd_wire_read_le32(input, 32U, &request->task_pid);
    (void)mscpd_wire_read_le32(input, 80U, &request->deadlock_priority);
    (void)mscpd_wire_read_le16(input, 84U, &decoded.request_sequence);
    (void)mscpd_wire_read_le16(input, 86U, &request->lock_status_high);
    memcpy(decoded.value, input.data + 88U, sizeof(decoded.value));
    (void)mscpd_wire_read_le32(input, 104U, &decoded.value_sequence);
    decoded.lock_status = input.data[108];
    decoded.resource_status = input.data[109];
    decoded.rebuild_flags = input.data[111];
    request->blocking_ast = (decoded.rebuild_flags & 1U) != 0U;
    (void)mscpd_wire_read_le32(input, 112U, &decoded.granted_start);
    (void)mscpd_wire_read_le32(input, 116U, &decoded.granted_end);
    (void)mscpd_wire_read_le32(input, 120U, &request->requested_start);
    (void)mscpd_wire_read_le32(input, 124U, &request->requested_end);
    (void)mscpd_wire_read_le32(input, 128U, &decoded.hash);
    *lock = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_failover_lock(struct mscpd_span input, struct mscpd_dlm_rebuild_lock *lock)
{
    return decode_rebuild_lock(input, lock, MSCPD_DLM_REBLDLOCK);
}

enum mscpd_wire_status mscpd_dlm_decode_remaster_lock(struct mscpd_span input, struct mscpd_dlm_rebuild_lock *lock)
{
    return decode_rebuild_lock(input, lock, MSCPD_DLM_RM_RBLD_LOCK);
}

static enum mscpd_wire_status encode_rebuild_lock(uint16_t sequence, uint16_t ack, uint32_t response_id,
    const struct mscpd_dlm_rebuild_lock *lock, struct mscpd_mut_span output, uint8_t function)
{
    if (!sequence || !lock || !valid_rebuilt_state(lock->state) ||
        (lock->state != MSCPD_REBUILT_WAITING && lock->granted_mode > 5U)) return MSCPD_WIRE_INVALID;
    struct mscpd_dlm_root_request common = lock->request;
    if (function == MSCPD_DLM_RM_RBLD_LOCK) common.directory_sequence = lock->partial_sequence;
    enum mscpd_wire_status status = mscpd_dlm_encode_root_request(sequence, ack, response_id, &common, output);
    if (status != MSCPD_WIRE_OK) return status;
    output.data[9] = function;
    output.data[31] = lock->granted_mode;
    (void)mscpd_wire_write_le32(output, 36U, lock->parent_process_lock);
    (void)mscpd_wire_write_le32(output, 40U, lock->parent_master_lock);
    (void)mscpd_wire_write_le16(output, 84U, lock->request_sequence);
    memcpy(output.data + 88U, lock->value, sizeof(lock->value));
    (void)mscpd_wire_write_le32(output, 104U, lock->value_sequence);
    output.data[108] = lock->lock_status;
    output.data[109] = lock->resource_status;
    output.data[110] = (uint8_t)lock->state;
    output.data[111] = lock->rebuild_flags;
    (void)mscpd_wire_write_le32(output, 112U, lock->granted_start);
    (void)mscpd_wire_write_le32(output, 116U, lock->granted_end);
    (void)mscpd_wire_write_le32(output, 128U, lock->hash);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_failover_lock(uint16_t sequence, uint16_t ack, uint32_t response_id,
    const struct mscpd_dlm_rebuild_lock *lock, struct mscpd_mut_span output)
{
    return encode_rebuild_lock(sequence, ack, response_id, lock, output, MSCPD_DLM_REBLDLOCK);
}

enum mscpd_wire_status mscpd_dlm_encode_remaster_lock(uint16_t sequence, uint16_t ack, uint32_t response_id,
    const struct mscpd_dlm_rebuild_lock *lock, struct mscpd_mut_span output)
{
    return encode_rebuild_lock(sequence, ack, response_id, lock, output, MSCPD_DLM_RM_RBLD_LOCK);
}

enum mscpd_wire_status mscpd_dlm_decode_rebuilt_grant(struct mscpd_span input, uint32_t response_id,
    uint32_t process_lock, struct mscpd_dlm_rebuild_reply *reply)
{
    if (!reply) return MSCPD_WIRE_INVALID;
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) return status;
    /* Both function codes occurred on correlated, successful replies to
     * RM_RBLD_LOCK. The outstanding request identifies the operation. */
    if (header.function != MSCPD_DLM_NEW_LOCK && header.function != MSCPD_DLM_REBLDLOCK)
        return MSCPD_WIRE_UNSUPPORTED;
    status = check_standard_message(input, &header, header.function, true, false);
    if (status != MSCPD_WIRE_OK) return status;
    if (!response_id || !process_lock || header.response_id != response_id) return MSCPD_WIRE_INVALID;
    if (input.data[34] != MSCPD_DLM_REPLY_GRANTED) return MSCPD_WIRE_UNSUPPORTED;
    struct mscpd_dlm_rebuild_reply decoded = {.response_id = header.response_id};
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.partial_sequence);
    (void)mscpd_wire_read_le32(input, 20U, &decoded.master_lock);
    (void)mscpd_wire_read_le32(input, 24U, &decoded.process_lock);
    if (!decoded.master_lock || decoded.process_lock != process_lock) return MSCPD_WIRE_INVALID;
    *reply = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_remaster_wait(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t directory, uint16_t original_rebuild, uint16_t original_partial, struct mscpd_mut_span output)
{
    enum mscpd_wire_status status = encode_standard_reply(MSCPD_DLM_NEW_LOCK, sequence, ack, response_id,
        rebuild, directory, 0xf7U, output);
    if (status == MSCPD_WIRE_OK) {
        (void)mscpd_wire_write_le16(output, 35U, original_rebuild);
        (void)mscpd_wire_write_le16(output, 37U, original_partial);
    }
    return status;
}

enum mscpd_wire_status mscpd_dlm_decode_remaster(struct mscpd_span input, struct mscpd_dlm_remaster *event)
{
    struct mscpd_dlm_remaster decoded = {0};
    if (!event) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &decoded.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    uint8_t fn = decoded.header.function;
    switch (fn) {
    case MSCPD_DLM_RM_REQ:
    case MSCPD_DLM_RM_SHUTDOWN:
    case MSCPD_DLM_RM_PREPARE:
    case MSCPD_DLM_RM_RBLD_START:
    case MSCPD_DLM_RM_RBLD_DONE:
    case MSCPD_DLM_RM_COMPLETE:
        break;
    default:
        return MSCPD_WIRE_UNSUPPORTED;
    }
    status = check_standard_message(input, &decoded.header, fn, false,
        fn == MSCPD_DLM_RM_RBLD_START || fn == MSCPD_DLM_RM_RBLD_DONE);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.partial_sequence);
    (void)mscpd_wire_read_le16(input, 44U, &decoded.group);
    decoded.access_mode = input.data[46];
    if (input.data[47] == 0U || input.data[47] > 31U) {
        return MSCPD_WIRE_INVALID;
    }
    /* The parent ID slots are unused in these messages, including when
     * the sender reuses a buffer from an unrelated lock operation. */
    decoded.name = (struct mscpd_span){input.data + 48U, input.data[47]};
    (void)mscpd_wire_read_le32(input, 128U, &decoded.hash);
    if (fn == MSCPD_DLM_RM_SHUTDOWN) {
        (void)mscpd_wire_read_le32(input, 28U, &decoded.new_master);
        (void)mscpd_wire_read_le16(input, 32U, &decoded.original_rebuild);
        (void)mscpd_wire_read_le16(input, 34U, &decoded.original_partial);
    } else if (fn == MSCPD_DLM_RM_RBLD_DONE) {
        (void)mscpd_wire_read_le16(input, 28U, &decoded.expected_done);
    }
    *event = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_decode_remaster_value(struct mscpd_span input, struct mscpd_dlm_remaster_value *value)
{
    struct mscpd_dlm_remaster_value decoded = {0};
    struct mscpd_cluster_header header;
    if (!value) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, MSCPD_DLM_RM_WRTVALBLK, false, true, &header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.partial_sequence);
    (void)mscpd_wire_read_le32(input, 20U, &decoded.master_lock);
    (void)mscpd_wire_read_le32(input, 24U, &decoded.process_lock);
    if (!decoded.master_lock || !decoded.process_lock) {
        return MSCPD_WIRE_INVALID;
    }
    decoded.invalid = (input.data[30] & 2U) != 0U;
    memcpy(decoded.value, input.data + 36U, sizeof(decoded.value));
    (void)mscpd_wire_read_le32(input, 52U, &decoded.value_sequence);
    *value = decoded;
    return MSCPD_WIRE_OK;
}

static bool valid_remaster_result(enum mscpd_dlm_remaster_result result)
{
    return result == MSCPD_RM_ACK || result == MSCPD_RM_NAK || result == MSCPD_RM_RETRY || result == MSCPD_RM_FATAL;
}

enum mscpd_wire_status mscpd_dlm_decode_remaster_reply(struct mscpd_span input, struct mscpd_dlm_remaster_reply *reply)
{
    struct mscpd_dlm_remaster_reply decoded = {0};
    if (!reply) {
        return MSCPD_WIRE_INVALID;
    }
    enum mscpd_wire_status status = standard_header(input, MSCPD_DLM_RM_RESP, true, false, &decoded.header);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    decoded.result = (enum mscpd_dlm_remaster_result)input.data[34];
    if (!valid_remaster_result(decoded.result)) {
        return MSCPD_WIRE_UNSUPPORTED;
    }
    (void)mscpd_wire_read_le16(input, 12U, &decoded.rebuild_sequence);
    (void)mscpd_wire_read_le16(input, 14U, &decoded.partial_sequence);
    *reply = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_dlm_encode_remaster_reply(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t partial, enum mscpd_dlm_remaster_result result, struct mscpd_mut_span output)
{
    if (!valid_remaster_result(result)) {
        return MSCPD_WIRE_INVALID;
    }
    return encode_standard_reply(MSCPD_DLM_RM_RESP, sequence, ack, response_id, rebuild, partial, (uint8_t)result, output);
}

enum mscpd_wire_status mscpd_dlm_encode_remaster_complete(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t partial, uint16_t group, uint8_t access_mode, struct mscpd_span name,
    struct mscpd_mut_span output)
{
    if (!response_id) {
        return MSCPD_WIRE_INVALID;
    }
    return encode_root_message(MSCPD_DLM_RM_COMPLETE, sequence, ack, response_id, rebuild, partial,
        group, access_mode, name, output);
}

enum mscpd_wire_status mscpd_dlm_encode_remaster_done(uint16_t sequence, uint16_t ack, uint16_t rebuild,
    uint16_t partial, uint16_t expected_done, uint16_t group, uint8_t access_mode, struct mscpd_span name,
    struct mscpd_mut_span output)
{
    enum mscpd_wire_status status = encode_root_message(MSCPD_DLM_RM_RBLD_DONE, sequence, ack, 0U, rebuild,
        partial, group, access_mode, name, output);
    if (status == MSCPD_WIRE_OK) {
        (void)mscpd_wire_write_le16(output, 28U, expected_done);
    }
    return status;
}
