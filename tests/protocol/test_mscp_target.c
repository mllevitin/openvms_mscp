/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/target.h"
#include "mscpd/wire/base.h"
#include "mscpd/wire/mscp.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef ENOMEDIUM
#define ENOMEDIUM ENXIO /* Linux-only errno; the value is only carried here. */
#endif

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

#define ACTION_MAX 8U

struct action_log {
    struct mscpd_mscp_action actions[ACTION_MAX];
    size_t count;
};

struct synchronous_cancel_context {
    struct mscpd_mscp_target *target;
    struct action_log *log;
    enum mscpd_mscp_target_status completion_status;
};

static struct mscpd_mscp_host_handle test_host;

static void attach_test_host(struct mscpd_mscp_target *target)
{
    CHECK(mscpd_mscp_target_host_attach(target, 1U, &test_host)
        == MSCPD_MSCP_TARGET_OK);
}

static enum mscpd_mscp_target_status receive_target(
    struct mscpd_mscp_target *target,
    struct mscpd_span command,
    mscpd_mscp_action_fn action,
    void *context
)
{
    return mscpd_mscp_target_receive_host(target, test_host, command, action,
        context);
}

static bool target_online(const struct mscpd_mscp_target *target)
{
    return mscpd_mscp_target_host_online(target, test_host);
}

static void reconnect_target(struct mscpd_mscp_target *target)
{
    CHECK(mscpd_mscp_target_host_detach(target, test_host, NULL, NULL)
        == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
}

static void record_action(void *context, const struct mscpd_mscp_action *action)
{
    struct action_log *log = context;

    if (log->count < ACTION_MAX) {
        log->actions[log->count++] = *action;
    }
}

static void complete_cancel_action(
    void *context,
    const struct mscpd_mscp_action *action
)
{
    struct synchronous_cancel_context *cancel = context;

    record_action(cancel->log, action);
    if (action->type == MSCPD_MSCP_ACTION_CANCEL_TRANSFER) {
        cancel->completion_status = mscpd_mscp_target_transfer_complete(
            cancel->target, action->request, false, record_action, cancel->log);
    }
}

static size_t command(
    uint8_t bytes[36],
    uint32_t command_reference,
    uint16_t unit,
    uint8_t opcode,
    uint16_t modifier
)
{
    struct mscpd_mut_span output = {bytes, 36U};

    memset(bytes, 0, 36U);
    CHECK(mscpd_wire_write_le32(output, 0U, command_reference) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le16(output, 4U, unit) == MSCPD_WIRE_OK);
    bytes[8] = opcode;
    CHECK(mscpd_wire_write_le16(output, 10U, modifier) == MSCPD_WIRE_OK);
    return 36U;
}

static struct mscpd_mscp_message decode_end(const struct mscpd_mscp_action *action)
{
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;

    memset(&message, 0, sizeof(message));
    CHECK(action->type == MSCPD_MSCP_ACTION_SEND_END
        || action->type == MSCPD_MSCP_ACTION_TERMINATE
        || action->type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){action->message, action->message_size},
        &message, &error) == MSCPD_WIRE_OK);
    return message;
}

static struct mscpd_mscp_target *new_target(void)
{
    const uint8_t system_id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(system_id, 135U, UINT32_C(0x007fffff));
    struct mscpd_mscp_target *target = NULL;

    CHECK(mscpd_mscp_target_config_valid(&config));
    CHECK(config.maximum_commands == 16U);
    CHECK(config.allocation_class == 135U);
    CHECK(config.unit_count == 1U);
    CHECK(config.units[0].unit_number == 1U);
    CHECK(config.units[0].media_identifier == UINT32_C(0x25495c00));
    CHECK(config.controller_identifier == UINT64_C(0x0104000000000487));
    CHECK(config.units[0].unit_identifier == UINT64_C(0x12a1000100000087));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    return target;
}

static void test_controller_identity_is_configurable(void)
{
    const uint8_t system_id[6] = {0xdfU, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(system_id, 223U, 7U);

    CHECK(mscpd_mscp_target_config_valid(&config));
    CHECK(config.allocation_class == 223U);
    CHECK(config.controller_identifier == UINT64_C(0x01040000000004df));
    CHECK(config.units[0].unit_identifier == UINT64_C(0x12a10001000000df));
}

static void configure(struct mscpd_mscp_target *target, struct action_log *log)
{
    uint8_t bytes[36];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    struct mscpd_mscp_message end;
    size_t size = command(bytes, UINT32_C(0x1000), 0U, 0x04U, 0U);

    CHECK(mscpd_wire_write_le16(output, 12U, 0U) == MSCPD_WIRE_OK);
    log->count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, size}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U);
    end = decode_end(&log->actions[0]);
    CHECK(end.header.opcode == 0x04U && end.is_end);
    CHECK(end.header.command_reference == UINT32_C(0x1000));
    CHECK(end.header.unit == 135U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.stcon.version == 0U);
    CHECK(end.stcon.controller_flags == 0U);
    CHECK(end.stcon.timeout == 20U);
    CHECK(end.stcon.software_revision == 1U);
    CHECK(end.stcon.hardware_revision == 5U);
    CHECK(end.stcon.identifier_or_time == UINT64_C(0x0104000000000487));
}

static void online(struct mscpd_mscp_target *target, struct action_log *log)
{
    uint8_t bytes[36];
    struct mscpd_mscp_message end;

    log->count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes,
            command(bytes, UINT32_C(0x1002), UINT16_C(0x4001), 0x09U, 0U)},
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U);
    end = decode_end(&log->actions[0]);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.header.unit == UINT16_C(0x4001));
    CHECK(end.unit_characteristics.unit_flags == UINT16_C(0x1000));
    CHECK(end.unit_characteristics.unit_identifier
        == UINT64_C(0x12a1000100000087));
    CHECK(end.unit_characteristics.media_identifier == UINT32_C(0x25495c00));
    CHECK(end.unit_characteristics.unit_size == UINT32_C(0x00800000));
    CHECK(target_online(target));
}

static struct mscpd_mscp_message controller_command(struct mscpd_mscp_target *target,
    uint32_t ref, uint16_t unit, uint8_t opcode, uint16_t modifier)
{
    uint8_t bytes[36];
    struct action_log log = {0};
    command(bytes, ref, unit, opcode, modifier);
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    struct mscpd_mscp_message end = decode_end(&log.actions[0]);
    CHECK(end.is_end && end.header.command_reference == ref && end.header.opcode == opcode);
    return end;
}

static void test_generic_geometry(void)
{
    const uint8_t id[6] = {1U};
    static const uint32_t boundaries[] = {
        128U * 32U * 65535U, 128U * 64U * 65535U, 128U * 128U * 65535U,
        128U * 255U * 65535U, 255U * 255U * 65535U
    };
    for (unsigned hsc = 0; hsc < 2U; ++hsc) {
        for (size_t i = 0U; i < sizeof(boundaries) / sizeof(boundaries[0]); ++i) {
            for (uint32_t n = boundaries[i] - 1U; n <= boundaries[i] + 1U; ++n) {
                struct mscpd_mscp_target_config config = hsc
                    ? mscpd_mscp_target_config_hsc50(id, 17U)
                    : mscpd_mscp_target_config_init(id, 17U);
                bool added = mscpd_mscp_target_config_add_unit(&config, 1U, n - 1U, false);
                CHECK(added == (n <= MSCPD_MSCP_GEOMETRY_MAX_BLOCKS));
                if (!added) {
                    CHECK(config.unit_count == 0U);
                    continue;
                }
                const struct mscpd_mscp_unit_config *u = &config.units[0];
                uint32_t per_cylinder = (uint32_t)u->track * u->group * u->cylinder;
                CHECK(u->maximum_lbn == n - 1U && u->track <= 255U && u->group <= 255U);
                CHECK(per_cylinder != 0U && (n - 1U) / per_cylinder < 65535U);
                CHECK(mscpd_mscp_target_config_valid(&config));
            }
        }
    }
    struct mscpd_mscp_target_config config = mscpd_mscp_target_config_hsc50(id, 17U);
    struct mscpd_mscp_target *target = NULL;
    CHECK(mscpd_mscp_target_config_add_unit(&config, 1U, 285156249U, true));
    CHECK(mscpd_mscp_target_config_add_unit(&config, 2U, 4095U, false));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    struct mscpd_mscp_message end = controller_command(target, 1U, 0U, 4U, 0U);
    CHECK(end.stcon.controller_flags == 0x8000U);
    end = controller_command(target, 2U, 1U, 3U, 0U);
    CHECK(end.unit_characteristics.track == 128U && end.unit_characteristics.group == 64U
        && end.unit_characteristics.cylinder == 1U);
    CHECK(end.unit_characteristics.replacement_table_copies == 0U
        && end.unit_characteristics.replacement_table_size == 0U
        && end.unit_characteristics.replacement_blocks_per_track == 0U);
    CHECK(end.unit_characteristics.unit_flags == 0x8000U);
    CHECK(end.unit_characteristics.media_identifier == UINT32_C(0x25495c00));
    CHECK(end.unit_characteristics.unit_identifier == UINT64_C(0x0205000000110001));
    end = controller_command(target, 3U, 1U, 9U, 0U);
    CHECK(end.unit_characteristics.unit_size == 285156250U);
    CHECK(end.unit_characteristics.unit_flags == 0x8000U);
    end = controller_command(target, 4U, 1U, 10U, 0U);
    CHECK(end.unit_characteristics.unit_flags == 0x8000U);
    end = controller_command(target, 5U, 2U, 3U, 0U);
    CHECK(end.unit_characteristics.track == 128U && end.unit_characteristics.group == 32U);
    CHECK(end.unit_characteristics.unit_flags == 0x9000U);
    CHECK(end.unit_characteristics.unit_identifier == UINT64_C(0x0205000000110002));
    mscpd_mscp_target_destroy(target);
}

static void test_hsc50_addressing(void)
{
    const uint8_t id[6] = {0x87U, 4U};
    struct mscpd_mscp_target_config config = mscpd_mscp_target_config_hsc50(id, 135U);
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_message end;
    struct mscpd_mscp_unit_config unit;

    config.maximum_hosts = 2U;
    struct mscpd_mscp_unit_config disk = {
        .unit_number = 7U, .track = 51U, .group = 1U, .cylinder = 14U,
        .maximum_lbn = 891071U, .media_identifier = UINT32_C(0x25641051),
        .unit_identifier = UINT64_C(0x12a1000700000087)
    };
    CHECK(!mscpd_mscp_target_config_add_hsc_disk(&config, &disk));
    disk.unit_identifier = UINT64_C(0x0205000000001007);
    CHECK(mscpd_mscp_target_config_add_hsc_disk(&config, &disk));
    disk.unit_number = 1U;
    disk.writable = true;
    CHECK(!mscpd_mscp_target_config_add_hsc_disk(&config, &disk));
    disk.unit_identifier = UINT64_C(0x0205000000001001);
    CHECK(mscpd_mscp_target_config_add_hsc_disk(&config, &disk));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    end = controller_command(target, 1U, 0U, 0x04U, 0U);
    CHECK(end.stcon.identifier_or_time == UINT64_C(0x0101000000000487));
    CHECK(end.header.unit == 135U && (end.stcon.controller_flags & MSCPD_MSCP_CF_MLTHS) != 0U);
    CHECK(mscpd_mscp_target_wire_unit(target, 7U) == 7U);
    CHECK(mscpd_mscp_target_unit_config(target, 1U, &unit));
    CHECK(!mscpd_mscp_target_unit_config(target, 0x4001U, &unit));

    end = controller_command(target, 2U, 1U, 0x03U, 1U);
    CHECK(end.header.unit == 1U && end.header.modifier_status == 4U);
    CHECK(end.unit_characteristics.unit_identifier == config.units[0].unit_identifier);
    CHECK(end.unit_characteristics.media_identifier == UINT32_C(0x25641051));
    CHECK(end.unit_characteristics.track == 51U && end.unit_characteristics.group == 1U
        && end.unit_characteristics.cylinder == 14U);
    end = controller_command(target, 3U, 2U, 0x03U, 1U);
    CHECK(end.header.unit == 7U && end.header.modifier_status == 4U);
    CHECK(end.unit_characteristics.unit_identifier != config.units[0].unit_identifier);
    end = controller_command(target, 4U, 8U, 0x03U, 1U);
    CHECK(end.header.unit == 0U && end.header.modifier_status == 3U);

    /* The EMULA address must never select an HSC disk, even during polling. */
    end = controller_command(target, 5U, 0x4001U, 0x03U, 1U);
    CHECK(end.header.unit == 0U && end.header.modifier_status == 3U);
    end = controller_command(target, 6U, 0x4001U, 0x09U, 0U);
    CHECK(end.header.modifier_status == 3U && !target_online(target));
    end = controller_command(target, 7U, 1U, 0x09U, 0U);
    CHECK(end.header.unit == 1U && end.header.modifier_status == 0U);
    CHECK(end.unit_characteristics.unit_size == 891072U);
    CHECK(end.unit_characteristics.unit_identifier == config.units[0].unit_identifier);
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host, 1U));
    CHECK(!mscpd_mscp_target_host_unit_online(target, test_host, 0x4001U));
    end = controller_command(target, 8U, 0U, 0x03U, 0U);
    CHECK(end.header.unit == 0U && end.header.modifier_status == 3U);
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host, 1U));
    mscpd_mscp_target_destroy(target);
}

static void test_discovery_lifecycle(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log;
    struct mscpd_mscp_message end;
    uint8_t bytes[36];

    memset(&log, 0, sizeof(log));
    command(bytes, 1U, 1U, 0x03U, 1U);
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_PROTOCOL);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_FATAL);
    reconnect_target(target);

    configure(target, &log);
    log.count = 0U;
    command(bytes, UINT32_C(0x1001), 1U, 0x03U, 1U);
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.unit == UINT16_C(0x4001));
    CHECK(end.header.modifier_status == 4U);
    CHECK(end.unit_characteristics.multiple_unit == UINT16_C(0x0100));
    CHECK(end.unit_characteristics.track == 128U);
    CHECK(end.unit_characteristics.group == 32U);
    CHECK(end.unit_characteristics.cylinder == 1U);

    log.count = 0U;
    command(bytes, UINT32_C(0x1003), UINT16_C(0x4002), 0x03U, 1U);
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.unit == 0U);
    CHECK(end.header.modifier_status == 3U);

    online(target, &log);
    log.count = 0U;
    command(bytes, UINT32_C(0x1004), UINT16_C(0x4001), 0x08U, 0U);
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.modifier_status == 0U);
    CHECK(!target_online(target));
    mscpd_mscp_target_destroy(target);
}

static void set_transfer(
    uint8_t bytes[36],
    uint32_t count,
    uint32_t offset,
    uint32_t name,
    uint32_t connection,
    uint32_t lbn
)
{
    struct mscpd_mut_span output = {bytes, 36U};

    CHECK(mscpd_wire_write_le32(output, 12U, count) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 16U, offset) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 20U, name) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 24U, connection) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 28U, lbn) == MSCPD_WIRE_OK);
}

static struct mscpd_mscp_request_handle start_read(
    struct mscpd_mscp_target *target,
    struct action_log *log,
    uint32_t reference,
    uint32_t count,
    uint32_t lbn
)
{
    uint8_t bytes[36];

    command(bytes, reference, UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, count, 4U, UINT32_C(0x11223344),
        UINT32_C(0x55667788), lbn);
    log->count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U);
    CHECK(log->actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    CHECK(log->actions[0].storage_offset == (uint64_t)lbn * 512U);
    CHECK(log->actions[0].byte_count == count);
    return log->actions[0].request;
}

static void test_read_and_write_protect(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log;
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_request_info info;
    struct mscpd_storage_result storage = {MSCPD_STORAGE_OK, 1024U, 0};
    struct mscpd_mscp_message end;
    uint8_t bytes[36];

    memset(&log, 0, sizeof(log));
    configure(target, &log);
    online(target, &log);
    handle = start_read(target, &log, UINT32_C(0x2000), 1024U, 3U);
    CHECK(mscpd_mscp_target_outstanding(target) == 1U);
    CHECK(mscpd_mscp_target_request_info(target, handle, &info));
    CHECK(info.state == MSCPD_MSCP_REQUEST_STORAGE);
    CHECK(info.progress == UINT32_MAX - 1U);

    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &storage,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(log.actions[0].remote_buffer_offset == 4U);
    CHECK(log.actions[0].remote_buffer_name == UINT32_C(0x11223344));
    CHECK(log.actions[0].remote_connection == UINT32_C(0x55667788));
    end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x21U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.transfer.byte_count == 1024U);
    CHECK(end.transfer.logical_block == 3U);
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    command(bytes, UINT32_C(0x2001), UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x22U);
    CHECK(end.header.modifier_status == 6U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_fail_closed_and_abort(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log;
    struct mscpd_mscp_request_handle handle;
    struct mscpd_storage_result failed = {MSCPD_STORAGE_IO, 0U, 5};
    struct mscpd_storage_result cancelled = {MSCPD_STORAGE_CANCELLED, 0U, 0};
    struct mscpd_mscp_message end;
    struct mscpd_mut_span output;
    uint8_t bytes[36];

    memset(&log, 0, sizeof(log));
    configure(target, &log);
    online(target, &log);
    handle = start_read(target, &log, UINT32_C(0x3000), 512U, 1U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &failed,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_FATAL);
    CHECK(!target_online(target));
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    reconnect_target(target);
    configure(target, &log);
    online(target, &log);
    handle = start_read(target, &log, UINT32_C(0x3001), 512U, 1U);
    command(bytes, UINT32_C(0x3002), UINT16_C(0x4001), 0x01U, 0U);
    output.data = bytes;
    output.size = sizeof(bytes);
    CHECK(mscpd_wire_write_le32(output, 12U, UINT32_C(0x3001))
        == MSCPD_WIRE_OK);
    log.count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
    CHECK(log.actions[0].request.slot == handle.slot);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &cancelled,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x21U && end.header.modifier_status == 2U);
    end = decode_end(&log.actions[1]);
    CHECK(end.header.opcode == 0x01U && end.header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_host_detach_synchronous_cancel(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log = {0};
    struct synchronous_cancel_context cancel = {
        target, &log, MSCPD_MSCP_TARGET_INVALID
    };
    struct mscpd_mscp_request_handle handle;
    struct mscpd_storage_result read_ok = {MSCPD_STORAGE_OK, 512U, 0};

    configure(target, &log);
    online(target, &log);
    handle = start_read(target, &log, UINT32_C(0x3003), 512U, 1U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &read_ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U
        && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    log.count = 0U;
    CHECK(mscpd_mscp_target_host_detach(target, test_host,
        complete_cancel_action, &cancel) == MSCPD_MSCP_TARGET_OK);
    CHECK(cancel.completion_status == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_TRANSFER);
    CHECK(log.actions[1].type == MSCPD_MSCP_ACTION_FATAL);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, false,
        record_action, &log) == MSCPD_MSCP_TARGET_BAD_STATE);
    mscpd_mscp_target_destroy(target);
}

static void test_invalid_paths(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log;
    struct mscpd_mscp_message end;
    uint8_t bytes[36];

    memset(&log, 0, sizeof(log));
    configure(target, &log);
    command(bytes, UINT32_C(0x4000), UINT16_C(0x4001), 0x07U, 0U);
    log.count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].message_size == 36U);
    CHECK(mscpd_wire_read_le16(
        (struct mscpd_span){log.actions[0].message, log.actions[0].message_size},
        10U, &end.header.modifier_status) == MSCPD_WIRE_OK);
    CHECK(end.header.modifier_status == UINT16_C(0x0801));

    command(bytes, UINT32_C(0x4001), UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, 513U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_wire_read_le16(
        (struct mscpd_span){log.actions[0].message, log.actions[0].message_size},
        10U, &end.header.modifier_status) == MSCPD_WIRE_OK);
    CHECK(end.header.modifier_status == 4U);

    online(target, &log);
    command(bytes, UINT32_C(0x4002), UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, MSCPD_MSCP_MAX_DATA_BYTES + 1U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_wire_read_le16(
        (struct mscpd_span){log.actions[0].message, log.actions[0].message_size},
        10U, &end.header.modifier_status) == MSCPD_WIRE_OK);
    CHECK(end.header.modifier_status == UINT16_C(0x0c01));
    mscpd_mscp_target_destroy(target);
}

static void test_zero_read_and_capacity(void)
{
    const uint8_t id[6] = {1U};
    struct mscpd_mscp_target_config config = mscpd_mscp_target_ro_config(id, 1U, 0U);
    struct mscpd_mscp_target *target = new_target();
    struct action_log log = {0};
    struct mscpd_mscp_message end;
    uint8_t bytes[36];

    CHECK(mscpd_mscp_target_config_valid(&config));
    config.units[0].maximum_lbn = UINT32_MAX - 1U;
    CHECK(!mscpd_mscp_target_config_valid(&config));
    config.units[0].maximum_lbn = UINT32_MAX;
    CHECK(!mscpd_mscp_target_config_valid(&config));
    configure(target, &log);
    online(target, &log);
    command(bytes, 0x5000U, UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, 0U, UINT32_MAX, 0U, 0U, UINT32_MAX);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.command_reference == 0x5000U);
    CHECK(end.header.modifier_status == 0U && end.transfer.byte_count == 0U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_alpha84_discovery_lengths(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log = {0};
    uint8_t bytes[36];

    command(bytes, 1U, 0U, 0x04U, 0U);
    CHECK(receive_target(target, (struct mscpd_span){bytes, 34U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    log.count = 0U;
    command(bytes, 2U, 1U, 0x03U, 1U);
    CHECK(receive_target(target, (struct mscpd_span){bytes, 28U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.unit == 0x4001U);
    log.count = 0U;
    command(bytes, 3U, 0x4002U, 0x03U, 1U);
    CHECK(receive_target(target, (struct mscpd_span){bytes, 28U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.unit == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_end_ownership(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log = {0};
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_request_info info;
    struct mscpd_storage_result storage = {MSCPD_STORAGE_OK, 512U, 0};
    uint8_t bytes[36];
    uint32_t progress = 0U;

    configure(target, &log);
    online(target, &log);
    handle = start_read(target, &log, 0x6000U, 512U, 0U);
    CHECK(mscpd_mscp_target_commit_read_end(target, handle)
        == MSCPD_MSCP_TARGET_BAD_STATE);
    command(bytes, 0x6001U, UINT16_C(0x4001), 0x02U, 0U);
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){bytes, sizeof(bytes)},
        12U, 0x6000U) == MSCPD_WIRE_OK);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_wire_read_le32((struct mscpd_span){log.actions[0].message,
        log.actions[0].message_size}, 16U, &progress) == MSCPD_WIRE_OK);
    CHECK(progress == UINT32_MAX - 1U);
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &storage,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_commit_read_end(target, handle) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_commit_read_end(target, handle)
        == MSCPD_MSCP_TARGET_BAD_STATE);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_wire_read_le32((struct mscpd_span){log.actions[0].message,
        log.actions[0].message_size}, 16U, &progress) == MSCPD_WIRE_OK);
    CHECK(progress == 0U);
    bytes[8] = 0x01U;
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_request_info(target, handle, &info));
    CHECK(info.end_committed && !info.abort_requested);
    CHECK(mscpd_mscp_target_outstanding(target) == 1U);
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    CHECK(mscpd_mscp_target_commit_read_end(target, handle)
        == MSCPD_MSCP_TARGET_BAD_STATE);
    mscpd_mscp_target_destroy(target);
}

static void test_available_spindown(void)
{
    struct mscpd_mscp_target *target = new_target();
    struct action_log log;
    uint8_t bytes[36];
    uint16_t status = 0U;

    configure(target, &log);
    online(target, &log);
    /* Alpha DISMOUNT sends a 12-byte AVAIL/MD_SPNDW. */
    command(bytes, 0x7000U, UINT16_C(0x4001), 0x08U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 12U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(!target_online(target));
    online(target, &log);
    /* MD_ALLCD is not allowed by this single-peer profile. */
    command(bytes, 0x7001U, UINT16_C(0x4001), 0x08U, 2U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 12U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(mscpd_wire_read_le16((struct mscpd_span){log.actions[0].message,
        log.actions[0].message_size}, 10U, &status) == MSCPD_WIRE_OK);
    CHECK(status == UINT16_C(0x0a01));
    CHECK(target_online(target));
    mscpd_mscp_target_destroy(target);
}

static struct mscpd_mscp_target *new_writable(struct action_log *log)
{
    const uint8_t id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(id, 135U, UINT32_C(0x007fffff));
    struct mscpd_mscp_target *target = NULL;
    uint8_t bytes[36];

    config.units[0].writable = true;
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    configure(target, log);
    command(bytes, 2U, UINT16_C(0x4001), 0x09U, 0U);
    log->count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U);
    CHECK(decode_end(&log->actions[0]).unit_characteristics.unit_flags == 0U);
    CHECK(target_online(target));
    return target;
}

static void writable_command(struct mscpd_mscp_target *target,
    struct action_log *log, uint32_t reference, uint8_t opcode, uint32_t value)
{
    uint8_t bytes[36];

    command(bytes, reference, UINT16_C(0x4001), opcode, 0U);
    if (opcode == 0x21U || opcode == 0x22U) {
        set_transfer(bytes, 1024U, 3U, UINT32_C(0xaabbccdd), 7U, value);
    } else {
        CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){bytes, 36U},
            12U, value) == MSCPD_WIRE_OK);
    }
    log->count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, log) == MSCPD_MSCP_TARGET_OK);
}

static void test_writable_order(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_mscp_request_handle write, read, flush;
    struct mscpd_storage_result result = {MSCPD_STORAGE_OK, 1024U, 0};
    struct mscpd_mscp_message end;
    uint32_t progress = 0U;

    writable_command(target, &log, 100U, 0x22U, UINT32_C(0x00400001));
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    CHECK(log.actions[0].storage_offset == UINT64_C(0x80000200));
    write = log.actions[0].request;
    CHECK(mscpd_mscp_target_commit_read_end(target, write) == MSCPD_MSCP_TARGET_BAD_STATE);
    writable_command(target, &log, 101U, 0x21U, 0U);
    CHECK(log.count == 0U);
    writable_command(target, &log, 102U, 0x13U, 0U);
    CHECK(log.count == 0U);
    writable_command(target, &log, 103U, 0x22U, 10U);
    CHECK(log.count == 0U && mscpd_mscp_target_outstanding(target) == 4U);
    writable_command(target, &log, 104U, 0x02U, 101U);
    CHECK(log.count == 1U);
    CHECK(mscpd_wire_read_le32((struct mscpd_span){log.actions[0].message,
        log.actions[0].message_size}, 16U, &progress) == MSCPD_WIRE_OK);
    CHECK(progress == UINT32_MAX);
    writable_command(target, &log, 105U, 0x01U, 103U);
    CHECK(log.count == 2U);
    CHECK(decode_end(&log.actions[0]).header.opcode == 0x22U);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 2U);
    CHECK(decode_end(&log.actions[1]).header.command_reference == 105U);
    CHECK(mscpd_mscp_target_outstanding(target) == 3U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, write, &result,
        record_action, &log) == MSCPD_MSCP_TARGET_BAD_STATE);
    CHECK(mscpd_mscp_target_transfer_complete(target, write, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
    CHECK(log.actions[0].storage_offset == UINT64_C(0x80000200));
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, write, &result,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x22U && end.header.modifier_status == 0U);
    CHECK(end.transfer.byte_count == 1024U && end.header.command_reference == 100U);
    CHECK(log.actions[0].message_size == 36U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    read = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, read, &result,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(mscpd_mscp_target_commit_read_end(target, read) == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_transfer_complete(target, read, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SYNC_STORAGE);
    flush = log.actions[0].request;
    result.bytes_transferred = 0U;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, flush, &result,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x13U && end.header.modifier_status == 0U);
    CHECK(end.header.command_reference == 102U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_queued_available(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_storage_result result = {MSCPD_STORAGE_OK, 0U, 0};
    struct mscpd_mscp_request_handle flush;

    writable_command(target, &log, 100U, 0x13U, 0U);
    flush = log.actions[0].request;
    writable_command(target, &log, 101U, 0x08U, 0U);
    CHECK(log.count == 0U);
    writable_command(target, &log, 102U, 0x09U, 0U);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, flush, &result,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U);
    CHECK(decode_end(&log.actions[0]).header.command_reference == 101U);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(decode_end(&log.actions[1]).header.command_reference == 102U);
    CHECK(target_online(target));
    mscpd_mscp_target_destroy(target);
}

static void test_writable_failures(void)
{
    const enum mscpd_storage_status statuses[] = {MSCPD_STORAGE_IO,
        MSCPD_STORAGE_NO_SPACE, MSCPD_STORAGE_SYNC_FAILED,
        MSCPD_STORAGE_BACKEND_CHANGED, MSCPD_STORAGE_OK,
        MSCPD_STORAGE_COMPARE_FAILED};

    for (size_t i = 0U; i < sizeof(statuses) / sizeof(statuses[0]); ++i) {
        struct action_log log;
        struct mscpd_mscp_target *target = new_writable(&log);
        struct mscpd_mscp_request_handle request;
        struct mscpd_storage_result result = {statuses[i], 512U, 5};
        struct mscpd_mscp_message end;

        writable_command(target, &log, 110U, 0x22U, 0U);
        request = log.actions[0].request;
        CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, request, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U);
        end = decode_end(&log.actions[0]);
        CHECK(end.header.modifier_status == (statuses[i] == MSCPD_STORAGE_COMPARE_FAILED
            ? 7U : 11U) && end.transfer.byte_count == 0U);
        CHECK(!target_online(target));
        writable_command(target, &log, 111U, 0x09U, 0U);
        CHECK(decode_end(&log.actions[0]).header.modifier_status == 3U);
        reconnect_target(target);
        configure(target, &log);
        writable_command(target, &log, 112U, 0x09U, 0U);
        CHECK(decode_end(&log.actions[0]).header.modifier_status == 3U);
        CHECK(!target_online(target));
        CHECK(mscpd_mscp_target_storage_complete(target, request, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_BAD_STATE);
        mscpd_mscp_target_destroy(target);
    }
}

static void test_writable_abort_and_epoch(void)
{
    for (unsigned int phase = 0U; phase < 4U; ++phase) {
        struct action_log log;
        struct mscpd_mscp_target *target = new_writable(&log);
        struct mscpd_mscp_request_handle request;
        struct mscpd_storage_result result = {MSCPD_STORAGE_OK, 1024U, 0};

        writable_command(target, &log, 120U, 0x22U, 0U);
        request = log.actions[0].request;
        if (phase != 0U) {
            CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
                record_action, &log) == MSCPD_MSCP_TARGET_OK);
        }
        writable_command(target, &log, 121U, 0x01U, 120U);
        if (phase == 0U) {
            CHECK(log.count == 0U);
            CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
                record_action, &log) == MSCPD_MSCP_TARGET_OK);
        } else {
            CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
            log.count = 0U;
            if (phase == 2U) {
                result.status = MSCPD_STORAGE_CANCELLED;
                result.bytes_transferred = 0U;
            } else if (phase == 3U) {
                result.status = MSCPD_STORAGE_SYNC_FAILED;
            }
            CHECK(mscpd_mscp_target_storage_complete(target, request, &result,
                record_action, &log) == MSCPD_MSCP_TARGET_OK);
        }
        CHECK(log.count == 2U);
        CHECK(decode_end(&log.actions[0]).header.opcode == 0x22U);
        CHECK(decode_end(&log.actions[0]).header.modifier_status == 2U);
        CHECK(decode_end(&log.actions[1]).header.command_reference == 121U);
        CHECK(target_online(target) == (phase != 3U));
        CHECK(mscpd_mscp_target_outstanding(target) == 0U);
        mscpd_mscp_target_destroy(target);
    }
    {
        struct action_log log;
        struct mscpd_mscp_target *target = new_writable(&log);
        struct mscpd_mscp_request_handle old;

        writable_command(target, &log, 130U, 0x22U, 0U);
        old = log.actions[0].request;
        writable_command(target, &log, 131U, 0x22U, 8U);
        CHECK(mscpd_mscp_target_outstanding(target) == 2U);
        reconnect_target(target);
        CHECK(mscpd_mscp_target_outstanding(target) == 0U);
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 0U);
        CHECK(mscpd_mscp_target_transfer_complete(target, old, true,
            record_action, &log) == MSCPD_MSCP_TARGET_BAD_STATE);
        CHECK(log.count == 0U);
        mscpd_mscp_target_destroy(target);
    }
}

static void test_group_order_and_abort(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_mscp_request_handle writes[3];
    struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 1024U, 0};

    for (uint32_t i = 0; i < 3U; ++i) {
        writable_command(target, &log, 50U + i, 0x22U, 2U * i);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        writes[i] = log.actions[0].request;
    }
    /* Starts halfway through the third write. Later disjoint writes must
     * wait behind this conflict too. */
    writable_command(target, &log, 53U, 0x22U, 5U);
    CHECK(log.count == 0U);
    writable_command(target, &log, 54U, 0x13U, 0U);
    CHECK(log.count == 0U);
    for (size_t i = 2U; i != 0U; --i) {
        CHECK(mscpd_mscp_target_transfer_complete(target, writes[i], true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 0U);
    }
    writable_command(target, &log, 55U, 0x01U, 51U);
    CHECK(log.count == 3U && log.actions[0].type == MSCPD_MSCP_ACTION_RELEASE_WRITE);
    CHECK(decode_end(&log.actions[1]).header.modifier_status == 2U);
    CHECK(decode_end(&log.actions[2]).header.command_reference == 55U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, writes[0], true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_GROUP);
    CHECK(log.actions[0].group_count == 2U && log.actions[0].group[0].slot == writes[0].slot
        && log.actions[0].group[1].slot == writes[2].slot);
    for (size_t i = 0; i <= 2U; i += 2U) {
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, writes[i], &ok, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && decode_end(&log.actions[0]).header.command_reference == 50U + i);
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == (i == 2U ? 1U : 0U));
    }
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    struct mscpd_mscp_request_handle overlap = log.actions[0].request;
    CHECK(mscpd_mscp_target_transfer_complete(target, overlap, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_storage_complete(target, overlap, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SYNC_STORAGE);
    mscpd_mscp_target_destroy(target);
}

static void complete_write_comparison(struct mscpd_mscp_target *target, struct action_log *log,
    struct mscpd_mscp_request_handle request, const struct mscpd_storage_result *result)
{
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER);
    CHECK(result->status == MSCPD_STORAGE_COMPARE_FAILED
        ? log->actions[0].byte_count > result->bytes_transferred
        : log->actions[0].byte_count == result->bytes_transferred);
    log->count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_COMPARE_STORAGE);
    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, result,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
}

static void test_compare_write_barrier(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 1024U, 0};
    uint8_t bytes[36];

    writable_command(target, &log, 70U, 0x22U, 0U);
    struct mscpd_mscp_request_handle first = log.actions[0].request;
    command(bytes, 71U, UINT16_C(0x4001), 0x22U, UINT16_C(0x4000));
    set_transfer(bytes, 1024U, 0U, 1U, 7U, 2U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    writable_command(target, &log, 72U, 0x22U, 4U);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_transfer_complete(target, first, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_storage_complete(target, first, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    struct mscpd_mscp_request_handle compare = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, compare, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE
        && !log.actions[0].verify);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, compare, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    /* The following WRITE must still wait while the host buffer is fetched. */
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    complete_write_comparison(target, &log, compare, &ok);
    CHECK(decode_end(&log.actions[0]).header.opcode == 0x22U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    mscpd_mscp_target_destroy(target);
}

static void test_write_suppress_recovery(void)
{
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
    const struct mscpd_storage_result mismatch = {MSCPD_STORAGE_COMPARE_FAILED, 123U, 0};
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    uint8_t bytes[36];

    for (unsigned pass = 0; pass < 2U; ++pass) {
        command(bytes, 75U + pass, 0x4001U, 0x22U, pass == 0U ? 0x0100U : 0x4100U);
        set_transfer(bytes, 512U, 3U, 7U, 8U, 1U);
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        struct mscpd_mscp_request_handle handle = log.actions[0].request;
        CHECK(mscpd_mscp_target_transfer_complete(target, handle, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &ok, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        if (pass != 0U) {
            CHECK(log.actions[0].byte_count == 512U);
            complete_write_comparison(target, &log, handle, &mismatch);
        }
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
        struct mscpd_mscp_message end = decode_end(&log.actions[0]);
        CHECK(end.header.modifier_status == (pass == 0U ? 0U : 7U));
        CHECK(end.transfer.byte_count == (pass == 0U ? 512U : 123U));
        CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    }
    mscpd_mscp_target_destroy(target);
}

static void test_compare_write_host_error(bool during_retry)
{
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
    const struct mscpd_storage_result different = {MSCPD_STORAGE_COMPARE_FAILED, 0U, 0};
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    uint8_t bytes[36];

    command(bytes, 73U, UINT16_C(0x4001), 0x22U, UINT16_C(0x4000));
    set_transfer(bytes, 512U, 3U, 7U, 8U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    struct mscpd_mscp_request_handle handle = log.actions[0].request;
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER);
    if (during_retry) {
        CHECK(mscpd_mscp_target_transfer_complete(target, handle, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &different, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    }
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, false, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
    struct mscpd_mscp_message end = decode_end(&log.actions[0]);
    CHECK(end.header.opcode == 0x22U && end.header.command_reference == 73U
        && end.header.modifier_status == 9U && end.transfer.byte_count == 0U);
    CHECK(target_online(target) && mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static struct mscpd_mscp_request_handle compare_read_command(
    struct mscpd_mscp_target *target,
    struct action_log *log,
    uint32_t reference,
    uint16_t modifiers,
    bool verify
)
{
    uint8_t bytes[36];

    command(bytes, reference, UINT16_C(0x4001), 0x21U, modifiers);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 1U);
    log->count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE
        && log->actions[0].verify == verify);
    return log->actions[0].request;
}

/* Step a compare READ from its storage read to the read-back of the host
 * buffer: data sent without an END, then COMPARE_TRANSFER. */
static struct mscpd_mscp_request_handle compare_until_fetch(
    struct mscpd_mscp_target *target,
    struct action_log *log,
    struct mscpd_mscp_request_handle request
)
{
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};

    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &ok,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER
        && log->actions[0].verify);
    log->count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER
        && log->actions[0].byte_count == 512U && log->actions[0].remote_buffer_name == 1U);
    return request;
}

/* The read-back succeeds and the unit is read again for the compare. */
static void compare_fetched(
    struct mscpd_mscp_target *target,
    struct action_log *log,
    struct mscpd_mscp_request_handle request
)
{
    log->count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_COMPARE_STORAGE
        && log->actions[0].byte_count == 512U && log->actions[0].storage_offset == 512U);
}

static void check_compare_end(struct action_log *log, uint32_t reference, uint16_t status)
{
    struct mscpd_mscp_message end;

    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
    end = decode_end(&log->actions[0]);
    CHECK(end.header.opcode == 0x21U && end.header.command_reference == reference);
    CHECK(end.header.modifier_status == status);
    CHECK(end.transfer.byte_count == (status == 0U ? 512U : 0U));
}

static void test_host_compare_and_read_modifiers(void)
{
    struct action_log log = {0};
    struct mscpd_mscp_target *target = new_target();
    struct mscpd_mscp_request_handle request;
    struct mscpd_mscp_message end;
    struct mscpd_storage_result mismatch = {MSCPD_STORAGE_COMPARE_FAILED, 317U, 0};
    uint8_t bytes[36];

    command(bytes, 1U, 0U, 4U, 0U);
    bytes[14] = 0x10U; /* Subscribe to error logs for this connection. */
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    online(target, &log);

    /* Each new modifier independently and all together, on read-only media. */
    for (unsigned i = 0U; i < 8U; ++i) {
        uint16_t flags = (uint16_t)(((i & 3U) << 8U) | ((i & 4U) << 13U));
        command(bytes, 100U + i, 0x4001U, 0x20U, flags);
        set_transfer(bytes, 512U, 0U, 1U, 2U, 1U);
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER);
        CHECK(!log.actions[0].verify && log.actions[0].remote_buffer_name == 1U);
        request = log.actions[0].request;
        compare_fetched(target, &log, request);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, request, &mismatch,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].message_size == 32U);
        end = decode_end(&log.actions[0]);
        CHECK(end.header.opcode == 0x20U && end.header.modifier_status == 7U);
        CHECK(end.header.flags == 0U && end.transfer.byte_count == 317U);
        CHECK(target_online(target) && mscpd_mscp_target_outstanding(target) == 0U);

        request = compare_read_command(target, &log, 200U + i, flags, false);
        const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, request, &ok,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
        CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
    }

    /* Suppressing recovery leaves one final log and no retry on mismatch. */
    request = compare_read_command(target, &log, 300U, 0xe300U, true);
    compare_fetched(target, &log, compare_until_fetch(target, &log, request));
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &mismatch,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_ERROR_LOG);
    CHECK(!log.actions[0].compare_log.continuing && log.actions[0].compare_log.attempt == 1U);
    end = decode_end(&log.actions[1]);
    CHECK(end.header.modifier_status == 7U && end.transfer.byte_count == 317U);

    command(bytes, 301U, 0x4001U, 0x20U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    request = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, false,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 9U);

    for (uint8_t op = 0x20U; op <= 0x21U; ++op) {
        command(bytes, 302U, 0x4001U, op, op == 0x20U ? 0x4000U : 0x0001U);
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        end = decode_end(&log.actions[0]);
        CHECK(log.actions[0].message_size == 36U && end.header.modifier_status == 0x0a01U);
        command(bytes, 303U, 0x4001U, op, 0U);
        set_transfer(bytes, 512U, 0U, 1U, 2U, UINT32_MAX);
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        end = decode_end(&log.actions[0]);
        CHECK(log.actions[0].message_size == 32U && end.header.modifier_status == 0x1c01U);
    }
    CHECK(target_online(target) && mscpd_mscp_target_outstanding(target) == 0U);
    /* A real disk failure is different from a data mismatch. */
    const struct mscpd_storage_result io_error = {MSCPD_STORAGE_IO, 0U, EIO};
    command(bytes, 304U, 0x4001U, 0x20U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    request = log.actions[0].request;
    compare_fetched(target, &log, request);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &io_error,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 11U);
    CHECK(!target_online(target) && mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

/* The 28-bit disk header must never wrap a large disk address into another
 * block or the reserved header-code bits. No disk image is needed here. */
static void test_error_log_lbn_boundary(void)
{
    const uint8_t id[6] = {1U};
    struct mscpd_mscp_target_config config = mscpd_mscp_target_ro_config(id, 1U, MSCPD_MSCP_GEOMETRY_MAX_BLOCKS - 1U);
    struct mscpd_mscp_target *target = NULL;
    struct action_log log = {0};
    uint8_t cmd[36];
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    command(cmd, 1U, 0U, 4U, 0U);
    cmd[14] = 0x10U;
    CHECK(receive_target(target, (struct mscpd_span){cmd, sizeof(cmd)}, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    command(cmd, 2U, 0x4001U, 9U, 0U);
    CHECK(receive_target(target, (struct mscpd_span){cmd, sizeof(cmd)}, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    for (unsigned i = 0U; i < 2U; ++i) {
        uint32_t start = UINT32_C(0x0ffffffe) + i;
        struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 1024U, 0};
        struct mscpd_storage_result mismatch = {MSCPD_STORAGE_COMPARE_FAILED, 1000U, 0};
        log.count = 0U;
        command(cmd, 3U + i, 0x4001U, 0x21U, 0x4000U);
        /* Trigger the error on the second chunk and retry only this suffix. */
        set_transfer(cmd, MSCPD_STORAGE_MAX_TRANSFER + 1024U, 0U, 1U, 2U,
            start - MSCPD_STORAGE_MAX_TRANSFER / MSCPD_STORAGE_BLOCK_SIZE);
        CHECK(receive_target(target, (struct mscpd_span){cmd, sizeof(cmd)}, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        struct mscpd_mscp_request_handle request = log.actions[0].request;
        const struct mscpd_storage_result first = {MSCPD_STORAGE_OK, MSCPD_STORAGE_MAX_TRANSFER, 0};
        CHECK(mscpd_mscp_target_storage_complete(target, request, &first, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(mscpd_mscp_target_transfer_complete(target, request, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(mscpd_mscp_target_transfer_complete(target, request, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, request, &first, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        for (unsigned attempt = 0U; attempt < 2U; ++attempt) {
            CHECK(log.actions[attempt].type == MSCPD_MSCP_ACTION_READ_STORAGE
                && log.actions[attempt].byte_count == 1024U
                && log.actions[attempt].storage_offset == (uint64_t)start * MSCPD_STORAGE_BLOCK_SIZE
                && log.actions[attempt].remote_buffer_offset == MSCPD_STORAGE_MAX_TRANSFER);
            CHECK(mscpd_mscp_target_storage_complete(target, request, &ok, record_action, &log) == MSCPD_MSCP_TARGET_OK);
            CHECK(mscpd_mscp_target_transfer_complete(target, request, true, record_action, &log) == MSCPD_MSCP_TARGET_OK);
            CHECK(mscpd_mscp_target_transfer_complete(target, request, true, record_action, &log) == MSCPD_MSCP_TARGET_OK);
            log.count = 0U;
            CHECK(mscpd_mscp_target_storage_complete(target, request, &mismatch, record_action, &log) == MSCPD_MSCP_TARGET_OK);
            CHECK(log.count == 2U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_ERROR_LOG);
            uint8_t bytes[MSCPD_MSCP_TARGET_MESSAGE_MAX];
            size_t size = 0U;
            CHECK(mscpd_mscp_encode_compare_log(&log.actions[0].compare_log, false,
                (struct mscpd_mut_span){bytes, sizeof(bytes)}, &size, NULL) == MSCPD_WIRE_OK);
            struct mscpd_span dg = {bytes, size};
            uint32_t lbn;
            if (i == 0U) {
                CHECK(dg.size == 44U && dg.data[8] == 2U);
                CHECK(mscpd_wire_read_le32(dg, 40U, &lbn) == MSCPD_WIRE_OK && lbn == start + 1U);
            } else {
                uint16_t unit;
                CHECK(dg.size == 28U && dg.data[8] == 0U && dg.data[4] == 0U && dg.data[5] == 0U);
                CHECK(mscpd_wire_read_le16(dg, 22U, &unit) == MSCPD_WIRE_OK && unit == 0x4001U);
                CHECK(mscpd_wire_read_le32(dg, 24U, &lbn) == MSCPD_WIRE_OK && lbn == start + 1U);
            }
        }
    }
    mscpd_mscp_target_destroy(target);
}

static void check_compare_read(struct mscpd_mscp_target *target, struct action_log *log)
{
    const struct mscpd_storage_result mismatch = {MSCPD_STORAGE_COMPARE_FAILED, 0U, 0};
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
    struct mscpd_mscp_request_handle request;

    /* OpenVMS x86 V9.2-3 MOUNT reads the home block with MD_COMP. MSCP 4.15:
     * the END waits until the host buffer matches the unit. */
    request = compare_read_command(target, log, 90U, UINT16_C(0x4000), true);
    compare_fetched(target, log, compare_until_fetch(target, log, request));
    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &ok,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    check_compare_end(log, 90U, 0U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    /* A difference retries the whole transfer once. */
    request = compare_read_command(target, log, 91U, UINT16_C(0x6000), true);
    compare_fetched(target, log, compare_until_fetch(target, log, request));
    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &mismatch,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE
        && log->actions[0].verify);
    compare_fetched(target, log, compare_until_fetch(target, log, request));
    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &ok,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    check_compare_end(log, 91U, 0U);

    /* A difference on the retry too fails the command; the unit stays usable. */
    request = compare_read_command(target, log, 92U, UINT16_C(0x4000), true);
    for (unsigned int attempt = 0U; attempt < 2U; ++attempt) {
        compare_fetched(target, log, compare_until_fetch(target, log, request));
        log->count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, request, &mismatch,
            record_action, log) == MSCPD_MSCP_TARGET_OK);
    }
    check_compare_end(log, 92U, 7U);
    CHECK(target_online(target));
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    /* A host buffer that cannot be read back fails the command only. */
    request = compare_read_command(target, log, 93U, UINT16_C(0x4000), true);
    (void)compare_until_fetch(target, log, request);
    log->count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, false,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    check_compare_end(log, 93U, 9U);
    CHECK(target_online(target));
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    /* A READ without the modifier still carries its END with the data. */
    request = compare_read_command(target, log, 94U, 0U, false);
    log->count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &ok,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER
        && !log->actions[0].verify);
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
}

static void test_compare_read(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_target();

    memset(&log, 0, sizeof(log));
    configure(target, &log);
    online(target, &log);
    check_compare_read(target, &log);
    mscpd_mscp_target_destroy(target);
    target = new_writable(&log);
    check_compare_read(target, &log);
    mscpd_mscp_target_destroy(target);
}

static void test_ready_write_after_disk_failure(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_storage_result error = {MSCPD_STORAGE_SYNC_FAILED, 0U, 5};
    writable_command(target, &log, 60U, 0x22U, 0U);
    struct mscpd_mscp_request_handle head = log.actions[0].request;
    CHECK(mscpd_mscp_target_transfer_complete(target, head, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    writable_command(target, &log, 61U, 0x22U, 2U);
    struct mscpd_mscp_request_handle next = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, next, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, head, &error, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 11U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U && log.actions[0].type == MSCPD_MSCP_ACTION_RELEASE_WRITE);
    CHECK(decode_end(&log.actions[1]).header.command_reference == 61U);
    CHECK(decode_end(&log.actions[1]).header.modifier_status == 11U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static struct mscpd_mscp_request_handle start_large(struct mscpd_mscp_target *target,
    struct action_log *log, uint8_t opcode, uint16_t modifier)
{
    uint8_t bytes[36];
    command(bytes, 900U, UINT16_C(0x4001), opcode, modifier);
    set_transfer(bytes, 2U * MSCPD_STORAGE_MAX_TRANSFER + 1U, 23U, 7U, 8U, 3U);
    log->count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && log->actions[0].byte_count == MSCPD_STORAGE_MAX_TRANSFER);
    return log->actions[0].request;
}

static void test_large_write_order_and_failure(void)
{
    const uint32_t chunk = MSCPD_STORAGE_MAX_TRANSFER;
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, chunk, 0};
    const struct mscpd_storage_result failed = {MSCPD_STORAGE_SYNC_FAILED, chunk, EIO};

    enum { ABORT_RECEIVE, DETACH_STORAGE, FAIL_SYNC, ABORT_STORAGE };
    for (unsigned scenario = ABORT_RECEIVE; scenario <= ABORT_STORAGE; ++scenario) {
        struct action_log log;
        struct mscpd_mscp_target *target = new_writable(&log);
        struct mscpd_mscp_request_handle h = start_large(target, &log, 0x22U, 0U);
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, h, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
        /* Even a disjoint short write cannot bypass the pending durability barrier. */
        writable_command(target, &log, 901U, 0x22U, 8192U);
        CHECK(log.count == 0U);
        CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        CHECK(log.actions[0].remote_buffer_offset == 23U + chunk);
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 0U);
        if (scenario == ABORT_RECEIVE) {
            writable_command(target, &log, 902U, 0x01U, 900U);
            CHECK(log.count == 0U);
        }
        CHECK(mscpd_mscp_target_transfer_complete(target, h, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        if (scenario == ABORT_RECEIVE) {
            CHECK(log.count == 2U && decode_end(&log.actions[0]).header.modifier_status == 2U);
            CHECK(decode_end(&log.actions[1]).header.command_reference == 902U);
        } else {
            CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
            CHECK(log.actions[0].storage_offset == 3U * 512U + chunk);
            log.count = 0U;
            if (scenario == DETACH_STORAGE) {
                CHECK(mscpd_mscp_target_host_detach(target, test_host, record_action, &log)
                    == MSCPD_MSCP_TARGET_OK);
                CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
                CHECK(mscpd_mscp_target_outstanding(target) == 1U);
                log.count = 0U;
                CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
                    == MSCPD_MSCP_TARGET_OK);
                CHECK(log.count == 0U && mscpd_mscp_target_outstanding(target) == 0U);
                mscpd_mscp_target_destroy(target);
                continue;
            }
            if (scenario == FAIL_SYNC) {
                CHECK(mscpd_mscp_target_storage_complete(target, h, &failed, record_action, &log)
                    == MSCPD_MSCP_TARGET_OK);
                CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 11U);
                CHECK(decode_end(&log.actions[0]).transfer.byte_count == chunk && !target_online(target));
            } else {
                writable_command(target, &log, 902U, 0x01U, 900U);
                CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
                log.count = 0U;
                CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
                    == MSCPD_MSCP_TARGET_OK);
                CHECK(log.count == 2U && decode_end(&log.actions[0]).header.modifier_status == 2U);
            }
        }
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U);
        if (scenario == FAIL_SYNC) {
            CHECK(decode_end(&log.actions[0]).header.modifier_status == 3U);
        } else {
            CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        }
        mscpd_mscp_target_destroy(target);
    }
}

static void test_large_read_and_compare(void)
{
    const uint32_t chunk = MSCPD_STORAGE_MAX_TRANSFER;
    const struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, chunk, 0};
    const struct mscpd_storage_result mismatch = {MSCPD_STORAGE_COMPARE_FAILED, 777U, 0};
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_mscp_request_handle h = start_large(target, &log, 0x21U, 0U);

    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER
        && log.actions[0].message_size == 0U);
    CHECK(mscpd_mscp_target_commit_read_end(target, h) == MSCPD_MSCP_TARGET_BAD_STATE);
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, h, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE
        && log.actions[0].storage_offset == 3U * 512U + chunk);
    writable_command(target, &log, 901U, 0x01U, 900U);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U && decode_end(&log.actions[0]).header.modifier_status == 2U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    h = start_large(target, &log, 0x20U, 0U);
    for (unsigned i = 0U; i < 2U; ++i) {
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER
            && log.actions[0].remote_buffer_offset == 23U + i * chunk);
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, h, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_STORAGE
            && log.actions[0].storage_offset == 3U * 512U + i * chunk);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, h, i == 0U ? &ok : &mismatch,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
    }
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 7U);
    CHECK(decode_end(&log.actions[0]).transfer.byte_count == chunk + 777U);
    CHECK(target_online(target) && mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);

    target = new_target();
    configure(target, &log);
    online(target, &log);
    h = start_large(target, &log, 0x21U, 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, h, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_transfer_complete(target, h, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    const struct mscpd_storage_result io_error = {MSCPD_STORAGE_IO, 37U, EIO};
    CHECK(mscpd_mscp_target_storage_complete(target, h, &io_error, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 11U);
    CHECK(decode_end(&log.actions[0]).transfer.byte_count == chunk && !target_online(target));
    mscpd_mscp_target_destroy(target);
}

static void test_writable_bounds(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    const uint32_t counts[] = {MSCPD_MSCP_MAX_DATA_BYTES + 1U,
        UINT32_MAX, 1024U, 1024U, MSCPD_MSCP_MAX_DATA_BYTES, MSCPD_MSCP_MAX_DATA_BYTES};
    uint8_t bytes[36];

    for (size_t i = 0U; i < sizeof(counts) / sizeof(counts[0]); ++i) {
        command(bytes, (uint32_t)i + 140U, UINT16_C(0x4001), 0x22U, 0U);
        /* Check the whole host buffer and disk range before touching the first chunk. */
        uint32_t offset = i == 2U ? UINT32_MAX : i == 4U ? UINT32_MAX - counts[i] + 1U : 0U;
        uint32_t lbn = i == 3U ? UINT32_C(0x007fffff) : i == 5U ? UINT32_C(0x007ff000) : 0U;
        set_transfer(bytes, counts[i], offset, 7U, 8U, lbn);
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
        CHECK((decode_end(&log.actions[0]).header.modifier_status & 0x1fU) == 1U);
        CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    }
    command(bytes, 150U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 0U, UINT32_MAX, 0U, 0U, UINT32_MAX);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 0U);
    for (uint32_t i = 0U; i < 8U; ++i) {
        writable_command(target, &log, 160U + i, 0x22U, i * 2U);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    }
    command(bytes, 170U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 0U, 7U, 8U, 0U);
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_CAPACITY);
    CHECK(mscpd_mscp_target_outstanding(target) == 8U);
    mscpd_mscp_target_destroy(target);
}

static void test_short_transfer(void)
{
    const uint32_t lengths[] = {1U, 56U, 511U, 512U, 513U};
    uint8_t bytes[36];
    for (size_t i = 0U; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
        struct action_log log;
        struct mscpd_mscp_target *target = new_writable(&log);
        struct mscpd_mscp_request_handle handle;
        struct mscpd_storage_result result = {MSCPD_STORAGE_OK, lengths[i], 0};
        command(bytes, 180U, UINT16_C(0x4001), 0x22U, UINT16_C(0x4000));
        set_transfer(bytes, lengths[i], 3U, 7U, 8U, UINT32_C(0x007ffffe));
        log.count = 0U;
        CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        CHECK(log.actions[0].byte_count == lengths[i]);
        handle = log.actions[0].request;
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
        CHECK(!log.actions[0].verify && log.actions[0].byte_count == lengths[i]);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.actions[0].remote_buffer_offset == 3U && log.actions[0].remote_buffer_name == 7U
            && log.actions[0].remote_connection == 8U);
        complete_write_comparison(target, &log, handle, &result);
        CHECK(decode_end(&log.actions[0]).transfer.byte_count == lengths[i]);
        CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
        CHECK(mscpd_mscp_target_outstanding(target) == 0U);
        mscpd_mscp_target_destroy(target);
    }
}

static void test_large_erase(void)
{
    struct action_log log;
    struct mscpd_mscp_target *target = new_writable(&log);
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_request_info before;
    struct mscpd_mscp_request_info after;
    const uint32_t total = UINT32_C(0xfffffe00);
    uint32_t done = 0U;
    uint8_t bytes[36];

    command(bytes, 200U, UINT16_C(0x4001), 0x12U, UINT16_C(0x4000));
    /* ERASE does not use a remote descriptor, even if its fields are invalid. */
    set_transfer(bytes, total, UINT32_MAX, 0U, 0U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    handle = log.actions[0].request;
    CHECK(mscpd_mscp_target_request_info(target, handle, &before));
    while (done < total) {
        struct mscpd_storage_result result = {MSCPD_STORAGE_OK, 0U, 0};
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_ERASE_STORAGE);
        CHECK(log.actions[0].verify);
        CHECK(log.actions[0].storage_offset == UINT64_C(512) + done);
        CHECK(log.actions[0].byte_count > 0U
            && log.actions[0].byte_count <= MSCPD_STORAGE_MAX_TRANSFER
            && log.actions[0].byte_count <= total - done);
        result.bytes_transferred = log.actions[0].byte_count;
        done += log.actions[0].byte_count;
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        if (done < total) {
            CHECK(mscpd_mscp_target_request_info(target, handle, &after));
            CHECK(after.progress < before.progress && after.progress != 0U);
            before = after;
        }
    }
    CHECK(log.count == 1U && log.actions[0].message_size == 36U);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(decode_end(&log.actions[0]).transfer.byte_count == total);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);

    command(bytes, 201U, UINT16_C(0x4001), 0x12U, 0U);
    set_transfer(bytes, 1024U, 0U, 0U, 0U, UINT32_C(0x007fffff));
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == UINT16_C(0x0c01));

    set_transfer(bytes, MSCPD_STORAGE_MAX_TRANSFER + 512U, 0U, 0U, 0U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 32U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    handle = log.actions[0].request;
    {
        struct mscpd_storage_result result = {MSCPD_STORAGE_OK,
            MSCPD_STORAGE_MAX_TRANSFER, 0};
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.actions[0].byte_count == 512U && !log.actions[0].verify);
        result.status = MSCPD_STORAGE_SYNC_FAILED;
        result.bytes_transferred = 512U;
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(decode_end(&log.actions[0]).header.modifier_status == 11U);
        CHECK(decode_end(&log.actions[0]).transfer.byte_count == MSCPD_STORAGE_MAX_TRANSFER);
        CHECK(!target_online(target));
    }
    mscpd_mscp_target_destroy(target);
}

static void test_multiunit_registry_and_isolation(void)
{
    const uint8_t id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_config_init(id, 135U);
    struct mscpd_mscp_target *target = NULL;
    struct action_log log = {0};
    struct mscpd_mscp_message end;
    struct mscpd_mscp_request_handle request;
    struct mscpd_storage_result failed = {MSCPD_STORAGE_IO, 0U, 5};
    struct mscpd_storage_result read_ok = {MSCPD_STORAGE_OK, 512U, 0};
    uint8_t bytes[36];

    CHECK(mscpd_mscp_target_config_add_unit(&config, 7U, 63U, false));
    CHECK(mscpd_mscp_target_config_add_unit(&config, 1U, 127U, true));
    CHECK(!mscpd_mscp_target_config_add_unit(&config, 7U, 63U, false));
    CHECK(!mscpd_mscp_target_config_add_unit(&config, 256U, 63U, false));
    CHECK(config.unit_count == 2U);
    CHECK(config.units[0].unit_number == 1U);
    CHECK(config.units[1].unit_number == 7U);
    CHECK(config.units[0].volume_serial == UINT32_C(0x00001350));
    CHECK(config.units[1].volume_serial == UINT32_C(0x00001356));
    CHECK(mscpd_mscp_target_config_valid(&config));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    configure(target, &log);

    command(bytes, 10U, 2U, 0x03U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 28U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.unit == UINT16_C(0x4007));
    CHECK(end.unit_characteristics.multiple_unit == UINT16_C(0x0700));
    CHECK(end.unit_characteristics.unit_flags == UINT16_C(0x1000));

    command(bytes, 11U, 8U, 0x03U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 28U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.unit == 0U && end.header.modifier_status == 3U);

    command(bytes, 12U, UINT16_C(0x4001), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    command(bytes, 13U, UINT16_C(0x4007), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4001)));
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4007)));
    {
        struct mscpd_mscp_unit_config unit_config;

        CHECK(mscpd_mscp_target_unit_config(target, UINT16_C(0x4007),
            &unit_config));
        CHECK(unit_config.unit_number == 7U);
        CHECK(unit_config.maximum_lbn == 63U && !unit_config.writable);
        CHECK(unit_config.media_identifier != 0U);
        CHECK(!mscpd_mscp_target_unit_config(target, UINT16_C(0x4005),
            &unit_config));
    }

    command(bytes, 14U, UINT16_C(0x4007), 0x22U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 6U);

    command(bytes, 15U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    CHECK(log.actions[0].unit == UINT16_C(0x4001));
    request = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
    CHECK(log.actions[0].unit == UINT16_C(0x4001));
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &failed,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 11U);
    CHECK(!mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4001)));
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4007)));

    command(bytes, 16U, UINT16_C(0x4007), 0x21U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    CHECK(log.actions[0].unit == UINT16_C(0x4007));
    request = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &read_ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    mscpd_mscp_target_destroy(target);
}

static void test_multiunit_available_is_per_unit(void)
{
    const uint8_t id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_config_init(id, 135U);
    struct mscpd_mscp_target *target = NULL;
    struct action_log log = {0};
    struct mscpd_mscp_request_handle request;
    struct mscpd_storage_result read_ok = {MSCPD_STORAGE_OK, 512U, 0};
    uint8_t bytes[36];

    CHECK(mscpd_mscp_target_config_add_unit(&config, 1U, 127U, false));
    CHECK(mscpd_mscp_target_config_add_unit(&config, 7U, 127U, false));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    configure(target, &log);
    command(bytes, 20U, UINT16_C(0x4001), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    command(bytes, 21U, UINT16_C(0x4007), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);

    command(bytes, 22U, UINT16_C(0x4007), 0x21U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U
        && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    request = log.actions[0].request;

    command(bytes, 23U, UINT16_C(0x4001), 0x08U, 1U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 12U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U
        && decode_end(&log.actions[0]).header.modifier_status == 0U);
    CHECK(!mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4001)));
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4007)));

    /* A unit-state change on the active read-only disk waits for the READ's
     * final ACK. The next READ must see the new access state. */
    command(bytes, 24U, UINT16_C(0x4007), 0x08U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, 12U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    command(bytes, 25U, UINT16_C(0x4007), 0x21U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    CHECK(receive_target(target, (struct mscpd_span){bytes, 36U},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, request, &read_ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U
        && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(mscpd_mscp_target_commit_read_end(target, request) == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U);
    CHECK(decode_end(&log.actions[0]).header.command_reference == 24U);
    CHECK(decode_end(&log.actions[1]).header.command_reference == 25U);
    CHECK(decode_end(&log.actions[1]).header.modifier_status == 4U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_removable_unit_characteristics(void)
{
    const uint8_t id[6] = {0x87U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_config_init(id, 135U);
    struct mscpd_mscp_target *target = NULL;
    struct action_log log = {0};
    struct mscpd_mscp_message end;
    struct mscpd_mscp_request_handle request;
    struct mscpd_storage_result changed = {
        MSCPD_STORAGE_MEDIA_CHANGED, 0U, ENOMEDIUM
    };
    uint8_t bytes[36];

    CHECK(mscpd_mscp_target_config_add_unit(
        &config, 1U, 2047U, false));
    CHECK(mscpd_mscp_target_config_add_unit_with_media(
        &config, 9U, 2047U, false, true));
    CHECK(!config.units[0].removable && config.units[1].removable);
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    attach_test_host(target);
    configure(target, &log);
    command(bytes, UINT32_C(0x9900), UINT16_C(0x4009), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    end = decode_end(&log.actions[0]);
    CHECK(end.unit_characteristics.unit_flags == UINT16_C(0x1080));
    CHECK(end.unit_characteristics.unit_size == 2048U);

    command(bytes, UINT32_C(0x9901), UINT16_C(0x4001), 0x09U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);
    command(bytes, UINT32_C(0x9902), UINT16_C(0x4009), 0x21U, 0U);
    set_transfer(bytes, 512U, 0U, 1U, 2U, 0U);
    log.count = 0U;
    CHECK(receive_target(target, (struct mscpd_span){bytes, sizeof(bytes)},
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    request = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &changed,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U);
    end = decode_end(&log.actions[0]);
    CHECK(end.header.modifier_status == 11U);
    CHECK(!mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4009)));
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host,
        UINT16_C(0x4001)));
    CHECK(!mscpd_mscp_target_set_removable_media(target, 0x4001U, 0U));
    CHECK(!mscpd_mscp_target_set_removable_media(target, 0x4009U, 1024U));
    end = controller_command(target, 0x9903U, 0x4009U, 0x08U, 0U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_set_removable_media(target, 0x4009U, 0U));
    CHECK(mscpd_mscp_target_unit_offline(target, 0x4009U));
    CHECK(!mscpd_mscp_target_unit_offline(target, 0x4001U));
    end = controller_command(target, 0x9904U, 0x4009U, 0x03U, 1U);
    CHECK(end.header.unit == 0x4009U && end.header.modifier_status == 0x23U);
    end = controller_command(target, 0x9905U, 0x4009U, 0x09U, 0U);
    CHECK(end.header.modifier_status == 0x23U && end.unit_characteristics.unit_size == 0U);
    CHECK(!mscpd_mscp_target_set_removable_media(target, 0x4009U, UINT64_MAX));
    CHECK(mscpd_mscp_target_set_removable_media(target, 0x4009U, 1024U));
    CHECK(!mscpd_mscp_target_unit_offline(target, 0x4009U));
    end = controller_command(target, 0x9906U, 0x4009U, 0x09U, 0U);
    CHECK(end.header.modifier_status == 0U && end.unit_characteristics.unit_size == 1024U);
    CHECK(!mscpd_mscp_target_set_removable_media(target, 0x4009U, 0U));
    CHECK(mscpd_mscp_target_host_unit_online(target, test_host, 0x4001U));
    mscpd_mscp_target_destroy(target);
}

int main(void)
{
    test_controller_identity_is_configurable();
    test_discovery_lifecycle();
    test_generic_geometry();
    test_hsc50_addressing();
    test_read_and_write_protect();
    test_fail_closed_and_abort();
    test_host_detach_synchronous_cancel();
    test_invalid_paths();
    test_zero_read_and_capacity();
    test_alpha84_discovery_lengths();
    test_end_ownership();
    test_available_spindown();
    test_writable_order();
    test_queued_available();
    test_writable_failures();
    test_writable_abort_and_epoch();
    test_large_write_order_and_failure();
    test_large_read_and_compare();
    test_writable_bounds();
    test_group_order_and_abort();
    test_compare_write_barrier();
    test_error_log_lbn_boundary();
    test_host_compare_and_read_modifiers();
    test_write_suppress_recovery();
    test_compare_write_host_error(false);
    test_compare_write_host_error(true);
    test_compare_read();
    test_ready_write_after_disk_failure();
    test_large_erase();
    test_short_transfer();
    test_multiunit_registry_and_isolation();
    test_multiunit_available_is_per_unit();
    test_removable_unit_characteristics();
    (void)printf("mscp target checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
