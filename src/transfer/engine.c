/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/transfer/engine.h"

#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <stdlib.h>
#include <string.h>

enum transfer_state {
    TRANSFER_FREE = 0,
    TRANSFER_SEND_READY,
    TRANSFER_SEND_WAIT_ACK,
    TRANSFER_RECEIVE
};

struct local_buffer {
    bool used;
    uint32_t generation;
    uint32_t connection_generation;
    uint32_t name;
    uint8_t *bytes;
    uint32_t size;
    enum mscpd_transfer_buffer_access access;
    uint8_t references;
};

struct transfer {
    bool used;
    uint32_t generation;
    enum transfer_state state;
    enum mscpd_transfer_direction direction;
    uint32_t connection_generation;
    uint32_t local_connection;
    uint32_t response_id;
    uint32_t buffer_slot;
    uint32_t buffer_generation;
    uint32_t local_offset;
    uint32_t remote_name;
    uint32_t remote_offset;
    uint32_t length;
    uint32_t cursor;
    uint64_t deadline_ms;
    uint8_t final_message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    uint16_t final_message_size;
    bool prepared;
    uint32_t preparation;
    uint32_t prepared_offset;
    uint32_t prepared_length;
    bool prepared_final;
    uint32_t final_transport_sequence;
    bool previous_valid;
    uint32_t previous_offset;
    uint32_t previous_length;
    uint32_t previous_transfer_length;
    bool previous_final;
};

struct mscpd_transfer_engine {
    struct mscpd_transfer_config config;
    uint64_t last_now_ms;
    uint32_t next_buffer_name;
    uint32_t next_preparation;
    uint32_t total_buffer_bytes;
    size_t active;
    struct local_buffer buffers[MSCPD_TRANSFER_BUFFER_HARD_MAX];
    struct transfer transfers[MSCPD_TRANSFER_HARD_MAX];
};

static uint64_t deadline_after(uint64_t now_ms, uint32_t interval_ms)
{
    if (UINT64_MAX - now_ms < interval_ms) {
        return UINT64_MAX;
    }
    return now_ms + interval_ms;
}

static bool advance_time(struct mscpd_transfer_engine *engine, uint64_t now_ms)
{
    if (now_ms < engine->last_now_ms) {
        return false;
    }
    engine->last_now_ms = now_ms;
    return true;
}

static bool range_valid(uint32_t offset, uint32_t length, uint32_t capacity)
{
    return offset <= capacity && length <= capacity - offset;
}

struct mscpd_transfer_config mscpd_transfer_target_ro_config(void)
{
    const struct mscpd_transfer_config config = {
        MSCPD_TRANSFER_SINGLE_SERVICE_SLOTS,
        MSCPD_TRANSFER_SINGLE_SERVICE_SLOTS,
        MSCPD_TRANSFER_BYTES_HARD_MAX,
        MSCPD_TRANSFER_SINGLE_SERVICE_SLOTS * MSCPD_TRANSFER_BYTES_HARD_MAX,
        MSCPD_TRANSFER_SEGMENT_HARD_MAX,
        MSCPD_TRANSFER_PACKET_HARD_MAX,
        MSCPD_TRANSFER_WATCHDOG_MS,
        UINT32_C(0x80000001)
    };
    return config;
}

bool mscpd_transfer_config_valid(const struct mscpd_transfer_config *config)
{
    return config != NULL
        && config->maximum_buffers > 0U
        && config->maximum_buffers <= MSCPD_TRANSFER_BUFFER_HARD_MAX
        && config->maximum_transfers > 0U
        && config->maximum_transfers <= MSCPD_TRANSFER_HARD_MAX
        && config->maximum_transfer_bytes > 0U
        && config->maximum_transfer_bytes <= MSCPD_TRANSFER_BYTES_HARD_MAX
        && config->maximum_total_buffer_bytes >= config->maximum_transfer_bytes
        && config->maximum_total_buffer_bytes <= MSCPD_TRANSFER_TOTAL_BYTES_HARD_MAX
        && config->maximum_segment_bytes > 0U
        && config->maximum_segment_bytes <= MSCPD_TRANSFER_SEGMENT_HARD_MAX
        && config->maximum_packet_bytes
            >= 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
        && config->maximum_packet_bytes <= MSCPD_TRANSFER_PACKET_HARD_MAX
        && config->timeout_ms > 0U
        && config->initial_buffer_name != 0U;
}

enum mscpd_transfer_status mscpd_transfer_engine_create(
    const struct mscpd_transfer_config *config,
    struct mscpd_transfer_engine **result
)
{
    struct mscpd_transfer_engine *engine;

    if (result == NULL || !mscpd_transfer_config_valid(config)) {
        return MSCPD_TRANSFER_INVALID;
    }
    *result = NULL;
    engine = calloc(1U, sizeof(*engine));
    if (engine == NULL) {
        return MSCPD_TRANSFER_CAPACITY;
    }
    engine->config = *config;
    engine->next_buffer_name = config->initial_buffer_name;
    engine->next_preparation = 1U;
    *result = engine;
    return MSCPD_TRANSFER_OK;
}

void mscpd_transfer_engine_destroy(struct mscpd_transfer_engine *engine)
{
    if (engine != NULL) {
        memset(engine, 0, sizeof(*engine));
        free(engine);
    }
}

static struct local_buffer *buffer_from_handle(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_buffer_handle handle
)
{
    struct local_buffer *buffer;

    if (handle.slot >= engine->config.maximum_buffers) {
        return NULL;
    }
    buffer = &engine->buffers[handle.slot];
    if (!buffer->used || buffer->generation != handle.generation
        || buffer->name != handle.name) {
        return NULL;
    }
    return buffer;
}

enum mscpd_transfer_status mscpd_transfer_buffer_register(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    void *bytes,
    uint32_t size,
    enum mscpd_transfer_buffer_access access,
    struct mscpd_transfer_buffer_handle *result
)
{
    size_t index;

    if (engine == NULL || result == NULL || connection_generation == 0U
        || (bytes == NULL && size != 0U)
        || (access != MSCPD_TRANSFER_BUFFER_READ
            && access != MSCPD_TRANSFER_BUFFER_WRITE)) {
        return MSCPD_TRANSFER_INVALID;
    }
    if (size > engine->config.maximum_total_buffer_bytes
        - engine->total_buffer_bytes) {
        return MSCPD_TRANSFER_CAPACITY;
    }
    for (index = 0U; index < engine->config.maximum_buffers; ++index) {
        struct local_buffer *buffer = &engine->buffers[index];

        if (!buffer->used) {
            uint32_t generation = buffer->generation + 1U;
            uint32_t name = engine->next_buffer_name++;

            if (generation == 0U) {
                generation = 1U;
            }
            if (name == 0U) {
                name = engine->next_buffer_name++;
            }
            memset(buffer, 0, sizeof(*buffer));
            buffer->used = true;
            buffer->generation = generation;
            buffer->connection_generation = connection_generation;
            buffer->name = name;
            buffer->bytes = bytes;
            buffer->size = size;
            buffer->access = access;
            engine->total_buffer_bytes += size;
            result->slot = (uint32_t)index;
            result->generation = generation;
            result->name = name;
            return MSCPD_TRANSFER_OK;
        }
    }
    return MSCPD_TRANSFER_CAPACITY;
}

enum mscpd_transfer_status mscpd_transfer_buffer_unregister(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_buffer_handle handle
)
{
    struct local_buffer *buffer;

    if (engine == NULL) {
        return MSCPD_TRANSFER_INVALID;
    }
    buffer = buffer_from_handle(engine, handle);
    if (buffer == NULL) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    if (buffer->references != 0U) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    engine->total_buffer_bytes -= buffer->size;
    buffer->used = false;
    buffer->bytes = NULL;
    buffer->size = 0U;
    ++buffer->generation;
    if (buffer->generation == 0U) {
        ++buffer->generation;
    }
    return MSCPD_TRANSFER_OK;
}

static struct transfer *allocate_transfer(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle *handle
)
{
    size_t index;

    if (engine->active >= engine->config.maximum_transfers) {
        return NULL;
    }
    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        struct transfer *transfer = &engine->transfers[index];

        if (!transfer->used) {
            uint32_t generation = transfer->generation + 1U;

            if (generation == 0U) {
                generation = 1U;
            }
            memset(transfer, 0, sizeof(*transfer));
            transfer->used = true;
            transfer->generation = generation;
            handle->slot = (uint32_t)index;
            handle->generation = generation;
            ++engine->active;
            return transfer;
        }
    }
    return NULL;
}

static struct transfer *transfer_from_handle(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle
)
{
    struct transfer *transfer;

    if (handle.slot >= engine->config.maximum_transfers) {
        return NULL;
    }
    transfer = &engine->transfers[handle.slot];
    if (!transfer->used || transfer->generation != handle.generation) {
        return NULL;
    }
    return transfer;
}

static void release_transfer(
    struct mscpd_transfer_engine *engine,
    struct transfer *transfer
)
{
    struct local_buffer *buffer = &engine->buffers[transfer->buffer_slot];

    if (buffer->used && buffer->generation == transfer->buffer_generation
        && buffer->references != 0U) {
        --buffer->references;
    }
    transfer->used = false;
    transfer->state = TRANSFER_FREE;
    ++transfer->generation;
    if (transfer->generation == 0U) {
        ++transfer->generation;
    }
    --engine->active;
}

static void set_completion(
    const struct transfer *transfer,
    size_t slot,
    enum mscpd_transfer_completion_status status,
    struct mscpd_transfer_completion *completion
)
{
    if (completion == NULL) {
        return;
    }
    completion->transfer.slot = (uint32_t)slot;
    completion->transfer.generation = transfer->generation;
    completion->direction = transfer->direction;
    completion->status = status;
    completion->transferred = transfer->cursor;
}

static bool response_id_available(
    const struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t response_id
)
{
    size_t index;

    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        const struct transfer *transfer = &engine->transfers[index];

        if (transfer->used
            && transfer->connection_generation == connection_generation
            && transfer->response_id == response_id) {
            return false;
        }
    }
    return true;
}

static bool start_arguments_valid(
    const struct mscpd_transfer_engine *engine,
    const struct local_buffer *buffer,
    uint32_t connection_generation,
    uint32_t response_id,
    uint32_t local_offset,
    uint32_t remote_offset,
    uint32_t length
)
{
    return connection_generation != 0U
        && buffer->connection_generation == connection_generation
        && response_id != 0U
        && length <= engine->config.maximum_transfer_bytes
        && range_valid(local_offset, length, buffer->size)
        && remote_offset <= UINT32_MAX - length
        && response_id_available(engine, connection_generation, response_id);
}

enum mscpd_transfer_status mscpd_transfer_start_send_with_message(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t local_connection,
    uint32_t response_id,
    struct mscpd_transfer_buffer_handle source,
    uint32_t source_offset,
    uint32_t remote_name,
    uint32_t remote_offset,
    uint32_t length,
    struct mscpd_span final_message,
    uint64_t now_ms,
    struct mscpd_transfer_handle *result
)
{
    struct local_buffer *buffer;
    struct transfer *transfer;
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;

    if (engine == NULL || result == NULL || local_connection == 0U
        || remote_name == 0U || (final_message.data == NULL && final_message.size != 0U)
        || !advance_time(engine, now_ms)) {
        return MSCPD_TRANSFER_INVALID;
    }
    buffer = buffer_from_handle(engine, source);
    if (buffer == NULL || buffer->access != MSCPD_TRANSFER_BUFFER_READ) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    if (!start_arguments_valid(engine, buffer, connection_generation, response_id,
        source_offset, remote_offset, length)) {
        return MSCPD_TRANSFER_RANGE;
    }
    if (final_message.size != 0U && (final_message.size > MSCPD_TRANSFER_MESSAGE_HARD_MAX
        || final_message.size > engine->config.maximum_segment_bytes
        || mscpd_scs_decode_message(final_message, &message, &error) != MSCPD_WIRE_OK
        || message.wire_size != final_message.size
        || message.type != MSCPD_SCS_APPL_MSG)) {
        return MSCPD_TRANSFER_INVALID;
    }
    transfer = allocate_transfer(engine, result);
    if (transfer == NULL) {
        return MSCPD_TRANSFER_CAPACITY;
    }
    transfer->state = TRANSFER_SEND_READY;
    transfer->direction = MSCPD_TRANSFER_SEND;
    transfer->connection_generation = connection_generation;
    transfer->local_connection = local_connection;
    transfer->response_id = response_id;
    transfer->buffer_slot = source.slot;
    transfer->buffer_generation = source.generation;
    transfer->local_offset = source_offset;
    transfer->remote_name = remote_name;
    transfer->remote_offset = remote_offset;
    transfer->length = length;
    transfer->deadline_ms = deadline_after(now_ms, engine->config.timeout_ms);
    transfer->final_message_size = (uint16_t)final_message.size;
    if (final_message.size != 0U) {
        memcpy(transfer->final_message, final_message.data, final_message.size);
    }
    ++buffer->references;
    return MSCPD_TRANSFER_OK;
}

static void descriptor_for(
    const struct transfer *transfer,
    const struct local_buffer *buffer,
    uint32_t cursor,
    struct mscpd_scs_block_descriptor *descriptor
)
{
    descriptor->local_connection = transfer->local_connection;
    descriptor->response_id = transfer->response_id;
    descriptor->transfer_length = transfer->length - cursor;
    if (transfer->direction == MSCPD_TRANSFER_SEND) {
        descriptor->send_name = buffer->name;
        descriptor->send_offset = transfer->local_offset + cursor;
        descriptor->receive_name = transfer->remote_name;
        descriptor->receive_offset = transfer->remote_offset + cursor;
    } else {
        descriptor->send_name = transfer->remote_name;
        descriptor->send_offset = transfer->remote_offset + cursor;
        descriptor->receive_name = buffer->name;
        descriptor->receive_offset = transfer->local_offset + cursor;
    }
}

enum mscpd_transfer_status mscpd_transfer_prepare_send(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_transfer_packet *result
)
{
    if (result == NULL) {
        return MSCPD_TRANSFER_INVALID;
    }
    return mscpd_transfer_prepare_send_into(engine, handle,
        (struct mscpd_mut_span){result->bytes, sizeof(result->bytes)}, result);
}

enum mscpd_transfer_status mscpd_transfer_prepare_send_into(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_mut_span output,
    struct mscpd_transfer_packet *result
)
{
    struct transfer *transfer;
    struct local_buffer *buffer;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_wire_error error;
    uint32_t remaining;
    uint32_t data_length;
    size_t descriptor_offset;
    size_t data_offset;
    size_t packet_size;

    if (engine == NULL || result == NULL || output.data == NULL) {
        return MSCPD_TRANSFER_INVALID;
    }
    transfer = transfer_from_handle(engine, handle);
    if (transfer == NULL || transfer->state != TRANSFER_SEND_READY
        || transfer->prepared) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    buffer = &engine->buffers[transfer->buffer_slot];
    if (!buffer->used || buffer->generation != transfer->buffer_generation) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    remaining = transfer->length - transfer->cursor;
    data_length = remaining > engine->config.maximum_segment_bytes
        ? engine->config.maximum_segment_bytes : remaining;
    result->transfer = handle;
    result->final = remaining <= engine->config.maximum_segment_bytes
        && transfer->final_message_size
            <= engine->config.maximum_segment_bytes - remaining;
    descriptor_offset = 1U + (result->final ? transfer->final_message_size : 0U);
    data_offset = descriptor_offset + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE;
    packet_size = data_offset + data_length;
    if (packet_size > engine->config.maximum_packet_bytes || packet_size > output.size) {
        return MSCPD_TRANSFER_CAPACITY;
    }
    /* Without a final message the data goes as plain SNT_DAT packets. */
    if (transfer->final_message_size == 0U) {
        output.data[0] = result->final ? MSCPD_PPC_SNT_DAT_LP : MSCPD_PPC_SNT_DAT;
    } else {
        output.data[0] = result->final
            ? MSCPD_PPC_SNT_DATWM_LP : MSCPD_PPC_SNT_DATWM;
    }
    if (result->final && transfer->final_message_size != 0U) {
        memcpy(output.data + 1U, transfer->final_message, transfer->final_message_size);
    }
    descriptor_for(transfer, buffer, transfer->cursor, &descriptor);
    if (mscpd_scs_encode_block_descriptor(&descriptor,
        (struct mscpd_mut_span){output.data + descriptor_offset,
            output.size - descriptor_offset}, &error) != MSCPD_WIRE_OK) {
        return MSCPD_TRANSFER_INVALID;
    }
    if (data_length != 0U) {
        memcpy(output.data + data_offset,
            buffer->bytes + transfer->local_offset + transfer->cursor, data_length);
    }
    result->data_offset = transfer->cursor;
    result->data_length = data_length;
    result->size = packet_size;
    result->preparation = engine->next_preparation++;
    if (engine->next_preparation == 0U) {
        ++engine->next_preparation;
    }
    transfer->prepared = true;
    transfer->preparation = result->preparation;
    transfer->prepared_offset = result->data_offset;
    transfer->prepared_length = result->data_length;
    transfer->prepared_final = result->final;
    return MSCPD_TRANSFER_OK;
}

enum mscpd_transfer_status mscpd_transfer_commit_send(
    struct mscpd_transfer_engine *engine,
    const struct mscpd_transfer_packet *packet,
    uint32_t transport_sequence,
    uint64_t now_ms
)
{
    struct transfer *transfer;

    if (engine == NULL || packet == NULL || !advance_time(engine, now_ms)) {
        return MSCPD_TRANSFER_INVALID;
    }
    transfer = transfer_from_handle(engine, packet->transfer);
    if (transfer == NULL || transfer->state != TRANSFER_SEND_READY
        || !transfer->prepared
        || transfer->preparation != packet->preparation
        || transfer->prepared_offset != packet->data_offset
        || transfer->prepared_length != packet->data_length
        || transfer->prepared_final != packet->final) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    transfer->cursor += transfer->prepared_length;
    transfer->prepared = false;
    transfer->deadline_ms = deadline_after(now_ms, engine->config.timeout_ms);
    if (transfer->prepared_final) {
        if (transfer->cursor != transfer->length) {
            return MSCPD_TRANSFER_PROTOCOL;
        }
        transfer->state = TRANSFER_SEND_WAIT_ACK;
        transfer->final_transport_sequence = transport_sequence;
    }
    return MSCPD_TRANSFER_OK;
}

enum mscpd_transfer_status mscpd_transfer_transmit_acked(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t transport_sequence,
    struct mscpd_transfer_completion *completion
)
{
    size_t index;

    if (engine == NULL || connection_generation == 0U) {
        return MSCPD_TRANSFER_INVALID;
    }
    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        struct transfer *transfer = &engine->transfers[index];

        if (transfer->used && transfer->state == TRANSFER_SEND_WAIT_ACK
            && transfer->connection_generation == connection_generation
            && transfer->final_transport_sequence == transport_sequence) {
            set_completion(transfer, index, MSCPD_TRANSFER_COMPLETE, completion);
            release_transfer(engine, transfer);
            return MSCPD_TRANSFER_OK;
        }
    }
    return MSCPD_TRANSFER_BAD_STATE;
}

enum mscpd_transfer_status mscpd_transfer_cancel(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_transfer_completion *completion
)
{
    struct transfer *transfer;

    if (engine == NULL) {
        return MSCPD_TRANSFER_INVALID;
    }
    transfer = transfer_from_handle(engine, handle);
    if (transfer == NULL) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    set_completion(transfer, handle.slot, MSCPD_TRANSFER_CANCELLED, completion);
    release_transfer(engine, transfer);
    return MSCPD_TRANSFER_OK;
}

enum mscpd_transfer_status mscpd_transfer_start_receive(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t local_connection,
    uint32_t response_id,
    struct mscpd_transfer_buffer_handle destination,
    uint32_t destination_offset,
    uint32_t remote_name,
    uint32_t remote_offset,
    uint32_t length,
    uint8_t request_opcode,
    uint64_t now_ms,
    struct mscpd_transfer_handle *result,
    struct mscpd_transfer_packet *request
)
{
    struct local_buffer *buffer;
    struct transfer *transfer;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_wire_error error;

    if (engine == NULL || result == NULL || request == NULL
        || local_connection == 0U || remote_name == 0U
        || (request_opcode != MSCPD_PPC_REQ_DAT0
            && request_opcode != MSCPD_PPC_REQ_DAT1
            && request_opcode != MSCPD_PPC_REQ_DAT2)
        || !advance_time(engine, now_ms)) {
        return MSCPD_TRANSFER_INVALID;
    }
    buffer = buffer_from_handle(engine, destination);
    if (buffer == NULL || buffer->access != MSCPD_TRANSFER_BUFFER_WRITE) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    if (!start_arguments_valid(engine, buffer, connection_generation, response_id,
        destination_offset, remote_offset, length)) {
        return MSCPD_TRANSFER_RANGE;
    }
    transfer = allocate_transfer(engine, result);
    if (transfer == NULL) {
        return MSCPD_TRANSFER_CAPACITY;
    }
    transfer->state = TRANSFER_RECEIVE;
    transfer->direction = MSCPD_TRANSFER_RECEIVE;
    transfer->connection_generation = connection_generation;
    transfer->local_connection = local_connection;
    transfer->response_id = response_id;
    transfer->buffer_slot = destination.slot;
    transfer->buffer_generation = destination.generation;
    transfer->local_offset = destination_offset;
    transfer->remote_name = remote_name;
    transfer->remote_offset = remote_offset;
    transfer->length = length;
    transfer->deadline_ms = deadline_after(now_ms, engine->config.timeout_ms);
    ++buffer->references;

    request->transfer = *result;
    request->preparation = 0U;
    request->data_offset = 0U;
    request->data_length = 0U;
    request->final = false;
    request->bytes[0] = request_opcode;
    descriptor_for(transfer, buffer, 0U, &descriptor);
    if (mscpd_scs_encode_block_descriptor(&descriptor,
        (struct mscpd_mut_span){request->bytes + 1U,
            sizeof(request->bytes) - 1U}, &error) != MSCPD_WIRE_OK) {
        release_transfer(engine, transfer);
        return MSCPD_TRANSFER_INVALID;
    }
    request->size = 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE;
    return MSCPD_TRANSFER_OK;
}

static struct transfer *find_receive(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t local_connection,
    uint32_t response_id,
    size_t *slot
)
{
    size_t index;

    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        struct transfer *transfer = &engine->transfers[index];

        if (transfer->used && transfer->state == TRANSFER_RECEIVE
            && transfer->connection_generation == connection_generation
            && transfer->local_connection == local_connection
            && transfer->response_id == response_id) {
            *slot = index;
            return transfer;
        }
    }
    return NULL;
}

static enum mscpd_transfer_status fail_receive(
    struct mscpd_transfer_engine *engine,
    struct transfer *transfer,
    size_t slot,
    struct mscpd_transfer_completion *completion
)
{
    set_completion(transfer, slot, MSCPD_TRANSFER_FAILED_PROTOCOL, completion);
    release_transfer(engine, transfer);
    return MSCPD_TRANSFER_PROTOCOL;
}

enum mscpd_transfer_status mscpd_transfer_receive_segment(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint8_t opcode,
    struct mscpd_span payload,
    uint64_t now_ms,
    bool *duplicate,
    struct mscpd_transfer_completion *completion
)
{
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_wire_error error;
    struct transfer *transfer;
    struct local_buffer *buffer;
    struct mscpd_span data;
    size_t slot;
    uint32_t remaining;
    bool final = opcode == MSCPD_PPC_RET_DAT_LP;

    if (duplicate != NULL) {
        *duplicate = false;
    }
    if (completion != NULL) {
        memset(completion, 0, sizeof(*completion));
    }
    if (engine == NULL || connection_generation == 0U
        || (opcode != MSCPD_PPC_RET_DAT && opcode != MSCPD_PPC_RET_DAT_LP)
        || payload.data == NULL || payload.size < MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
        || !advance_time(engine, now_ms)
        || mscpd_scs_decode_block_descriptor(payload, &descriptor, &error)
            != MSCPD_WIRE_OK) {
        return MSCPD_TRANSFER_INVALID;
    }
    transfer = find_receive(engine, connection_generation,
        descriptor.local_connection, descriptor.response_id, &slot);
    if (transfer == NULL) {
        return MSCPD_TRANSFER_BAD_STATE;
    }
    buffer = &engine->buffers[transfer->buffer_slot];
    if (!buffer->used || buffer->generation != transfer->buffer_generation) {
        return fail_receive(engine, transfer, slot, completion);
    }
    data.data = payload.data + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE;
    data.size = payload.size - MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE;
    remaining = transfer->length - transfer->cursor;

    if (transfer->previous_valid
        && final == transfer->previous_final
        && descriptor.transfer_length == transfer->previous_transfer_length
        && descriptor.send_offset == transfer->remote_offset
            + transfer->previous_offset
        && descriptor.receive_offset == transfer->local_offset
            + transfer->previous_offset
        && data.size == transfer->previous_length
        && descriptor.send_name == transfer->remote_name
        && descriptor.receive_name == buffer->name
        && (data.size == 0U
            || memcmp(data.data,
                buffer->bytes + transfer->local_offset + transfer->previous_offset,
                data.size) == 0)) {
        if (duplicate != NULL) {
            *duplicate = true;
        }
        return MSCPD_TRANSFER_OK;
    }

    /* RET_DAT/XCT_LEN does not define the copy length. VAX 7.3 sends
     * the remaining count while Alpha 8.4 sends the segment size.
     * PPC.RCV_BLKDAT derives R10 from packet length; our REQUEST_DATA and
     * buffer bounds constrain the range. */
    if (descriptor.send_name != transfer->remote_name
        || descriptor.receive_name != buffer->name
        || descriptor.send_offset != transfer->remote_offset + transfer->cursor
        || descriptor.receive_offset != transfer->local_offset + transfer->cursor
        || data.size > engine->config.maximum_segment_bytes
        || data.size > remaining
        || (!final && (data.size == 0U || data.size == remaining))
        || (final && data.size != remaining)) {
        return fail_receive(engine, transfer, slot, completion);
    }
    if (data.size != 0U) {
        memcpy(buffer->bytes + transfer->local_offset + transfer->cursor,
            data.data, data.size);
    }
    transfer->previous_valid = true;
    transfer->previous_offset = transfer->cursor;
    transfer->previous_length = (uint32_t)data.size;
    transfer->previous_transfer_length = descriptor.transfer_length;
    transfer->previous_final = final;
    transfer->cursor += (uint32_t)data.size;
    transfer->deadline_ms = deadline_after(now_ms, engine->config.timeout_ms);
    if (final) {
        set_completion(transfer, slot, MSCPD_TRANSFER_COMPLETE, completion);
        release_transfer(engine, transfer);
    }
    return MSCPD_TRANSFER_OK;
}

size_t mscpd_transfer_cancel_connection(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    mscpd_transfer_completion_fn completion,
    void *completion_context
)
{
    size_t index;
    size_t cancelled = 0U;

    if (engine == NULL || connection_generation == 0U) {
        return 0U;
    }
    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        struct transfer *transfer = &engine->transfers[index];

        if (transfer->used
            && transfer->connection_generation == connection_generation) {
            struct mscpd_transfer_completion value;

            memset(&value, 0, sizeof(value));
            set_completion(transfer, index, MSCPD_TRANSFER_CANCELLED, &value);
            /* The callback may unregister/free the buffer and reuse the slot. */
            release_transfer(engine, transfer);
            if (completion != NULL) {
                completion(completion_context, &value);
            }
            ++cancelled;
        }
    }
    return cancelled;
}

size_t mscpd_transfer_tick(
    struct mscpd_transfer_engine *engine,
    uint64_t now_ms,
    mscpd_transfer_completion_fn completion,
    void *completion_context
)
{
    size_t index;
    size_t timed_out = 0U;

    if (engine == NULL || !advance_time(engine, now_ms)) {
        return 0U;
    }
    for (index = 0U; index < engine->config.maximum_transfers; ++index) {
        struct transfer *transfer = &engine->transfers[index];

        if (transfer->used && now_ms >= transfer->deadline_ms) {
            struct mscpd_transfer_completion value;

            memset(&value, 0, sizeof(value));
            set_completion(transfer, index, MSCPD_TRANSFER_TIMED_OUT, &value);
            release_transfer(engine, transfer);
            if (completion != NULL) {
                completion(completion_context, &value);
            }
            ++timed_out;
        }
    }
    return timed_out;
}

size_t mscpd_transfer_active(const struct mscpd_transfer_engine *engine)
{
    return engine == NULL ? 0U : engine->active;
}
