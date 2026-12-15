/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_TRANSFER_ENGINE_H
#define MSCPD_TRANSFER_ENGINE_H

#include "mscpd/wire/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_TRANSFER_SINGLE_SERVICE_SLOTS 8U
/* Runtime capacity for 16 disk commands and 8 tape commands on one peer. */
/* Per peer: every disk and tape command, plus one console transfer. */
#define MSCPD_TRANSFER_HARD_MAX 25U
#define MSCPD_TRANSFER_BUFFER_HARD_MAX MSCPD_TRANSFER_HARD_MAX
#define MSCPD_TRANSFER_BYTES_HARD_MAX (UINT32_C(1024) * UINT32_C(1024))
#define MSCPD_TRANSFER_TOTAL_BYTES_HARD_MAX (MSCPD_TRANSFER_BUFFER_HARD_MAX * MSCPD_TRANSFER_BYTES_HARD_MAX)
#define MSCPD_TRANSFER_SEGMENT_HARD_MAX 1426U
#define MSCPD_TRANSFER_PACKET_HARD_MAX 2048U
#define MSCPD_TRANSFER_MESSAGE_HARD_MAX 216U
#define MSCPD_TRANSFER_WATCHDOG_MS UINT32_C(90000)

enum mscpd_transfer_status {
    MSCPD_TRANSFER_OK = 0,
    MSCPD_TRANSFER_INVALID,
    MSCPD_TRANSFER_BAD_STATE,
    MSCPD_TRANSFER_CAPACITY,
    MSCPD_TRANSFER_RANGE,
    MSCPD_TRANSFER_PROTOCOL
};

enum mscpd_transfer_direction {
    MSCPD_TRANSFER_SEND = 0,
    MSCPD_TRANSFER_RECEIVE
};

enum mscpd_transfer_buffer_access {
    MSCPD_TRANSFER_BUFFER_READ = 1,
    MSCPD_TRANSFER_BUFFER_WRITE = 2
};

enum mscpd_transfer_completion_status {
    MSCPD_TRANSFER_COMPLETE = 0,
    MSCPD_TRANSFER_TIMED_OUT,
    MSCPD_TRANSFER_CANCELLED,
    MSCPD_TRANSFER_FAILED_PROTOCOL
};

struct mscpd_transfer_buffer_handle {
    uint32_t slot;
    uint32_t generation;
    uint32_t name;
};

struct mscpd_transfer_handle {
    uint32_t slot;
    uint32_t generation;
};

struct mscpd_transfer_config {
    uint8_t maximum_buffers;
    uint8_t maximum_transfers;
    uint32_t maximum_transfer_bytes;
    uint32_t maximum_total_buffer_bytes;
    uint16_t maximum_segment_bytes;
    uint16_t maximum_packet_bytes;
    uint32_t timeout_ms;
    uint32_t initial_buffer_name;
};

/* With inline storage all metadata and bytes[0..size) are defined. Unused storage
 * is left untouched. Never send or compare the entire packet structure. */
struct mscpd_transfer_packet {
    struct mscpd_transfer_handle transfer;
    uint32_t preparation;
    uint32_t data_offset;
    uint32_t data_length;
    bool final;
    size_t size;
    uint8_t bytes[MSCPD_TRANSFER_PACKET_HARD_MAX];
};

struct mscpd_transfer_completion {
    struct mscpd_transfer_handle transfer;
    enum mscpd_transfer_direction direction;
    enum mscpd_transfer_completion_status status;
    uint32_t transferred;
};

typedef void (*mscpd_transfer_completion_fn)(
    void *context,
    const struct mscpd_transfer_completion *completion
);

struct mscpd_transfer_engine;

struct mscpd_transfer_config mscpd_transfer_target_ro_config(void);
bool mscpd_transfer_config_valid(const struct mscpd_transfer_config *config);
enum mscpd_transfer_status mscpd_transfer_engine_create(
    const struct mscpd_transfer_config *config,
    struct mscpd_transfer_engine **result
);
void mscpd_transfer_engine_destroy(struct mscpd_transfer_engine *engine);
enum mscpd_transfer_status mscpd_transfer_buffer_register(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    void *bytes,
    uint32_t size,
    enum mscpd_transfer_buffer_access access,
    struct mscpd_transfer_buffer_handle *result
);
enum mscpd_transfer_status mscpd_transfer_buffer_unregister(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_buffer_handle handle
);
/* final_message rides on the last SNT_DATWM_LP packet. An empty one sends
 * plain SNT_DAT packets, for a READ whose END must wait (read-compare). */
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
);
enum mscpd_transfer_status mscpd_transfer_prepare_send(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_transfer_packet *result
);
/* Encode into caller-owned storage instead of result->bytes. Only the
 * metadata in result is needed by commit_send. Insufficient capacity
 * leaves the transfer ready to retry and does not modify output. */
enum mscpd_transfer_status mscpd_transfer_prepare_send_into(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_mut_span output,
    struct mscpd_transfer_packet *result
);
enum mscpd_transfer_status mscpd_transfer_commit_send(
    struct mscpd_transfer_engine *engine,
    const struct mscpd_transfer_packet *packet,
    uint32_t transport_sequence,
    uint64_t now_ms
);
enum mscpd_transfer_status mscpd_transfer_transmit_acked(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint32_t transport_sequence,
    struct mscpd_transfer_completion *completion
);
enum mscpd_transfer_status mscpd_transfer_cancel(
    struct mscpd_transfer_engine *engine,
    struct mscpd_transfer_handle handle,
    struct mscpd_transfer_completion *completion
);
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
);
enum mscpd_transfer_status mscpd_transfer_receive_segment(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    uint8_t opcode,
    struct mscpd_span payload,
    uint64_t now_ms,
    bool *duplicate,
    struct mscpd_transfer_completion *completion
);
size_t mscpd_transfer_cancel_connection(
    struct mscpd_transfer_engine *engine,
    uint32_t connection_generation,
    mscpd_transfer_completion_fn completion,
    void *completion_context
);
size_t mscpd_transfer_tick(
    struct mscpd_transfer_engine *engine,
    uint64_t now_ms,
    mscpd_transfer_completion_fn completion,
    void *completion_context
);
size_t mscpd_transfer_active(const struct mscpd_transfer_engine *engine);

#endif
