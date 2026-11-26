/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/target.h"
#include "mscpd/scs/session.h"
#include "mscpd/storage/backend.h"
#include "mscpd/transfer/engine.h"
#include "mscpd/wire/base.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #condition); \
    } \
} while (false)

struct action_log {
    struct mscpd_mscp_action action;
    size_t count;
};

static void record_action(void *context, const struct mscpd_mscp_action *action)
{
    struct action_log *log = context;

    log->action = *action;
    ++log->count;
}

static void put16(uint8_t *bytes, size_t size, size_t offset, uint16_t value)
{
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){bytes, size},
        offset, value) == MSCPD_WIRE_OK);
}

static void put32(uint8_t *bytes, size_t size, size_t offset, uint32_t value)
{
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){bytes, size},
        offset, value) == MSCPD_WIRE_OK);
}

static void make_command(
    uint8_t bytes[36],
    uint32_t reference,
    uint16_t unit,
    uint8_t opcode
)
{
    memset(bytes, 0, 36U);
    put32(bytes, 36U, 0U, reference);
    put16(bytes, 36U, 4U, unit);
    bytes[8] = opcode;
}

static bool write_all(int fd, const uint8_t *bytes, size_t size)
{
    size_t done = 0U;

    while (done < size) {
        ssize_t count = write(fd, bytes + done, size - done);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        done += (size_t)count;
    }
    return true;
}

static size_t encode_final_scs(
    const struct mscpd_mscp_action *read_action,
    uint8_t output[MSCPD_SCS_WIRE_HARD_MAX]
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;

    memset(&message, 0, sizeof(message));
    message.length = (uint16_t)(14U + read_action->message_size);
    message.ppd_type = 4U;
    message.type = MSCPD_SCS_APPL_MSG;
    message.credit = 1U;
    message.destination_connection = UINT32_C(0x11112222);
    message.source_connection = UINT32_C(0x33334444);
    CHECK(mscpd_scs_encode_message(&message,
        (struct mscpd_span){read_action->message, read_action->message_size},
        (struct mscpd_mut_span){output, MSCPD_SCS_WIRE_HARD_MAX}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_SCS_HEADER_SIZE + read_action->message_size;
}

static void run_read_only_integration(void)
{
    const uint8_t system_id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result storage_result;
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_target_config target_config;
    struct mscpd_mscp_host_handle host;
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_config transfer_config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_buffer_handle buffer_handle;
    struct mscpd_transfer_handle transfer_handle;
    struct mscpd_transfer_completion completion;
    struct mscpd_mscp_request_handle request;
    struct action_log log;
    uint8_t original[4096];
    uint8_t buffer[2048];
    uint8_t received[2048];
    uint8_t command[36];
    uint8_t final_scs[MSCPD_SCS_WIRE_HARD_MAX];
    char path[] = "/tmp/mscpd-ro-integration-XXXXXX";
    uint32_t sequence = 100U;
    size_t final_scs_size;
    size_t received_size = 0U;
    size_t index;
    int fd = mkstemp(path);

    CHECK(fd >= 0);
    for (index = 0U; index < sizeof(original); ++index) {
        original[index] = (uint8_t)((index * 37U + 11U) & 0xffU);
    }
    CHECK(write_all(fd, original, sizeof(original)));
    CHECK(close(fd) == 0);
    storage_result = mscpd_storage_open(path, MSCPD_STORAGE_READ_ONLY,
        MSCPD_STORAGE_BLOCK_SIZE, &storage);
    CHECK(storage_result.status == MSCPD_STORAGE_OK);
    target_config = mscpd_mscp_target_ro_config(system_id, 135U, 7U);
    CHECK(mscpd_mscp_target_create(&target_config, &target)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, 1U, &host)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_transfer_engine_create(&transfer_config, &engine)
        == MSCPD_TRANSFER_OK);

    memset(&log, 0, sizeof(log));
    make_command(command, 1U, 0U, 0x04U);
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){command, sizeof(command)}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_SEND_END);
    log.count = 0U;
    make_command(command, 2U, UINT16_C(0x4001), 0x09U);
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){command, sizeof(command)}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_online(target, host));

    log.count = 0U;
    make_command(command, 3U, UINT16_C(0x4001), 0x21U);
    put32(command, sizeof(command), 12U, sizeof(buffer));
    put32(command, sizeof(command), 16U, 8U);
    put32(command, sizeof(command), 20U, UINT32_C(0xaabbccdd));
    put32(command, sizeof(command), 24U, UINT32_C(0x33334444));
    put32(command, sizeof(command), 28U, 2U);
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){command, sizeof(command)}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_READ_STORAGE);
    request = log.action.request;
    storage_result = mscpd_storage_read_exact(storage, log.action.storage_offset,
        buffer, log.action.byte_count);
    CHECK(storage_result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(buffer, original + 1024U, sizeof(buffer)) == 0);

    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request,
        &storage_result, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    final_scs_size = encode_final_scs(&log.action, final_scs);
    CHECK(mscpd_transfer_buffer_register(engine, 7U, buffer, sizeof(buffer),
        MSCPD_TRANSFER_BUFFER_READ, &buffer_handle) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_send_with_message(engine, 7U,
        UINT32_C(0x33334444), UINT32_C(0x90000001), buffer_handle, 0U,
        log.action.remote_buffer_name, log.action.remote_buffer_offset,
        log.action.byte_count, (struct mscpd_span){final_scs, final_scs_size},
        1000U, &transfer_handle) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_mscp_target_commit_read_end(target, request)
        == MSCPD_MSCP_TARGET_OK);
    for (;;) {
        struct mscpd_transfer_packet packet;
        size_t payload_offset;

        CHECK(mscpd_transfer_prepare_send(engine, transfer_handle, &packet)
            == MSCPD_TRANSFER_OK);
        CHECK(packet.bytes[0] == (packet.final
            ? MSCPD_PPC_SNT_DATWM_LP : MSCPD_PPC_SNT_DATWM));
        payload_offset = 1U + (packet.final ? final_scs_size : 0U)
            + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE;
        CHECK(payload_offset + packet.data_length == packet.size);
        memcpy(received + received_size, packet.bytes + payload_offset,
            packet.data_length);
        received_size += packet.data_length;
        CHECK(mscpd_transfer_commit_send(engine, &packet, sequence, 1001U)
            == MSCPD_TRANSFER_OK);
        if (packet.final) {
            break;
        }
        ++sequence;
    }
    CHECK(received_size == sizeof(received));
    CHECK(memcmp(received, buffer, sizeof(received)) == 0);
    CHECK(mscpd_transfer_transmit_acked(engine, 7U, sequence, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_COMPLETE);
    CHECK(completion.transferred == sizeof(buffer));
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    storage_result = mscpd_storage_write_exact(storage, 0U, buffer, 512U);
    CHECK(storage_result.status == MSCPD_STORAGE_READ_ONLY_ERROR);
    memset(buffer, 0, sizeof(buffer));
    storage_result = mscpd_storage_read_exact(storage, 1024U,
        buffer, sizeof(buffer));
    CHECK(storage_result.status == MSCPD_STORAGE_OK);
    CHECK(memcmp(buffer, original + 1024U, sizeof(buffer)) == 0);

    CHECK(mscpd_transfer_buffer_unregister(engine, buffer_handle)
        == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
    mscpd_mscp_target_destroy(target);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(unlink(path) == 0);
}

int main(void)
{
    run_read_only_integration();
    (void)printf("read-only integration checks=%u failures=%u\n",
        checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
