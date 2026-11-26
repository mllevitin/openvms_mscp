/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/tmscp/target.h"

#include "mscpd/wire/tmscp.h"

#include <stdio.h>
#include <string.h>

static unsigned int checks;
static unsigned int failures;

#define CHECK(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #expression); \
    } \
} while (0)

struct action_log {
    unsigned int count;
    struct mscpd_tmscp_action action;
};

static void record_action(
    void *context,
    const struct mscpd_tmscp_action *action
)
{
    struct action_log *log = context;

    ++log->count;
    log->action = *action;
}

static size_t encode_command(
    struct mscpd_tmscp_message *command,
    uint8_t output[MSCPD_TMSCP_TARGET_MESSAGE_MAX]
)
{
    struct mscpd_wire_error error;

    CHECK(mscpd_tmscp_encode(command,
        (struct mscpd_mut_span){output, MSCPD_TMSCP_TARGET_MESSAGE_MAX},
        &error) == MSCPD_WIRE_OK);
    return command->wire_size;
}

static struct mscpd_tmscp_message decode_end(const struct action_log *log)
{
    struct mscpd_tmscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    CHECK(log->count != 0U);
    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){log->action.message, log->action.message_size},
        &end, &error) == MSCPD_WIRE_OK);
    CHECK(end.is_end);
    return end;
}

static void test_control_and_empty_unit(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        false, false));
    CHECK(mscpd_tmscp_target_config_valid(&config));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(target != NULL);

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x1234);
    command.header.unit = MSCPD_TMSCP_SLUN;
    command.header.sequence_number = 1U;
    command.header.opcode = 0x04U;
    command.has_stcon = true;
    command.stcon.version = 1U;
    command.stcon.timeout = 20U;
    command.wire_size = 32U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    end = decode_end(&log);
    CHECK(end.header.opcode == 0x04U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.stcon.controller_flags == UINT16_C(0x0004));
    CHECK(end.stcon.software_revision == 31U);
    CHECK(end.stcon.hardware_revision == 1U);
    CHECK(end.stcon.maximum_byte_count == UINT32_C(1024) * UINT32_C(1024));

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x5678);
    command.header.unit = MSCPD_TMSCP_SLUN;
    command.header.sequence_number = 2U;
    command.header.opcode = 0x03U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.command_reference == UINT32_C(0x5678));
    CHECK(end.header.modifier_status == UINT16_C(0x0023));
    CHECK(end.header.unit == MSCPD_TMSCP_SLUN);
    CHECK(end.unit_characteristics.multiple_unit == MSCPD_TMSCP_SLUN);
    CHECK(end.unit_characteristics.media_identifier
        == UINT32_C(0x6adabc00));
    CHECK(end.unit_characteristics.unit_identifier
        == UINT64_C(0x35620000000000e8));
    CHECK(end.unit_characteristics.maximum_write_record == 0U);
    CHECK(end.unit_characteristics.format_menu == 0U);

    command.header.opcode = 0x09U;
    command.has_unit_characteristics = true;
    command.wire_size = 36U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == UINT16_C(0x0023));
    CHECK(end.unit_characteristics.maximum_write_record
        == UINT32_C(1024) * UINT32_C(1024));
    mscpd_tmscp_target_destroy(target);
}

static void test_present_unit_ownership(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    memset(&command, 0, sizeof(command));
    command.header.unit = MSCPD_TMSCP_SLUN | 6U;
    command.header.opcode = 0x09U;
    command.has_unit_characteristics = true;
    command.wire_size = 36U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(2),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == UINT16_C(0x0003));
    mscpd_tmscp_target_destroy(target);
}

static void test_get_unit_name(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        false, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    memset(&command, 0, sizeof(command));
    command.header.unit = MSCPD_TMSCP_SLUN | 6U;
    command.header.opcode = 0x07U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.header.unit == (uint16_t)(MSCPD_TMSCP_SLUN | 6U));
    CHECK(end.has_unit_name && !end.has_unit_characteristics);
    CHECK(end.unit_name.length == 0U);
    mscpd_tmscp_target_destroy(target);
}

static void test_next_unit_polling(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        false, false));
    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        false, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x58510008);
    command.header.unit = 1U;
    command.header.opcode = 0x03U;
    command.header.modifier_status = 1U;
    command.wire_size = 28U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.command_reference == UINT32_C(0x58510008));
    CHECK(end.header.unit == MSCPD_TMSCP_SLUN);
    CHECK(end.header.modifier_status == UINT16_C(0x0023));
    CHECK(end.unit_characteristics.multiple_unit == MSCPD_TMSCP_SLUN);

    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 1U);
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.unit == (uint16_t)(MSCPD_TMSCP_SLUN | 6U));
    CHECK(end.header.modifier_status == UINT16_C(0x0023));

    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 7U);
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.unit == 0U);
    CHECK(end.header.modifier_status == UINT16_C(0x0003));
    mscpd_tmscp_target_destroy(target);
}

static void test_empty_unit_end_shapes(void)
{
    static const struct {
        uint8_t opcode;
        size_t command_size;
        size_t end_size;
        uint16_t status;
    } cases[] = {
        {0x08U, 12U, 12U, 0x0000U}, {0x10U, 16U, 36U, 0x0023U},
        {0x12U, 12U, 12U, 0x0023U}, {0x13U, 12U, 32U, 0x0023U},
        {0x16U, 12U, 12U, 0x0023U}, {0x20U, 28U, 36U, 0x0023U},
        {0x21U, 28U, 36U, 0x0023U}, {0x22U, 28U, 36U, 0x0023U},
        {0x24U, 12U, 32U, 0x0023U}, {0x25U, 20U, 32U, 0x0023U}
    };
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t index;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        false, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        struct mscpd_tmscp_message command;
        struct mscpd_tmscp_message end;
        struct action_log log;
        size_t size;

        memset(&command, 0, sizeof(command));
        command.header.command_reference = (uint32_t)(index + 1U);
        command.header.unit = MSCPD_TMSCP_SLUN;
        command.header.opcode = cases[index].opcode;
        command.wire_size = cases[index].command_size;
        command.has_transfer = cases[index].opcode >= 0x20U
            && cases[index].opcode <= 0x22U;
        command.has_reposition = cases[index].opcode == 0x25U;
        size = encode_command(&command, bytes);
        memset(&log, 0, sizeof(log));
        CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
            (struct mscpd_span){bytes, size}, record_action, &log)
            == MSCPD_TMSCP_TARGET_OK);
        end = decode_end(&log);
        CHECK(end.wire_size == cases[index].end_size);
        CHECK(end.header.modifier_status == cases[index].status);
    }
    mscpd_tmscp_target_destroy(target);
}

static void test_control_end_shapes(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    uint8_t opcode;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        false, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    for (opcode = 1U; opcode <= 2U; ++opcode) {
        struct mscpd_tmscp_message command;
        struct mscpd_tmscp_message end;
        struct action_log log;
        size_t size;

        memset(&command, 0, sizeof(command));
        command.header.opcode = opcode;
        command.has_command_status = opcode == 2U;
        command.wire_size = 16U;
        size = encode_command(&command, bytes);
        memset(&log, 0, sizeof(log));
        CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
            (struct mscpd_span){bytes, size}, record_action, &log)
            == MSCPD_TMSCP_TARGET_OK);
        end = decode_end(&log);
        CHECK(end.wire_size == (opcode == 1U ? 16U : 20U));
        CHECK(end.header.modifier_status == 0U);
    }
    mscpd_tmscp_target_destroy(target);
}

static void test_display_is_rejected_without_disconnect(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    memset(&command, 0, sizeof(command));
    command.header.unit = MSCPD_TMSCP_SLUN;
    command.header.opcode = 0x06U;
    command.has_display = true;
    command.display.item = 1U;
    command.display.mode = 1U;
    memcpy(command.display.text, "\004TEST", 5U);
    command.wire_size = 36U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.opcode == 0x06U);
    CHECK(end.header.modifier_status == UINT16_C(0x0801));
    CHECK(end.has_display && end.display.item == 1U);
    CHECK(memcmp(end.display.text, "\004TEST", 5U) == 0);
    mscpd_tmscp_target_destroy(target);
}

static void online_unit(
    struct mscpd_tmscp_target *target,
    uint16_t unit,
    uint64_t host
)
{
    struct mscpd_tmscp_message command;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    memset(&command, 0, sizeof(command));
    command.header.unit = unit;
    command.header.opcode = 0x09U;
    command.has_unit_characteristics = true;
    command.wire_size = 36U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(decode_end(&log).header.modifier_status == 0U);
}

static uint16_t immediate_unit_status(
    struct mscpd_tmscp_target *target,
    uint16_t unit,
    uint64_t host,
    uint8_t opcode
)
{
    struct mscpd_tmscp_message command;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    memset(&command, 0, sizeof(command));
    command.header.unit = unit;
    command.header.opcode = opcode;
    command.has_unit_characteristics = opcode == 0x09U;
    command.wire_size = opcode == 0x09U ? 36U : 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_SEND_END);
    return decode_end(&log).header.modifier_status;
}

static void release_unit(
    struct mscpd_tmscp_target *target,
    uint16_t unit,
    uint64_t host
)
{
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct mscpd_tape_result result = {MSCPD_TAPE_OK, 0U, 0};
    struct mscpd_tmscp_request_handle request;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    memset(&command, 0, sizeof(command));
    command.header.unit = unit;
    command.header.opcode = 0x08U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    CHECK(log.action.tape_operation == MSCPD_TMSCP_TAPE_REWIND);
    request = log.action.request;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
}

static void test_multihost_ownership_handoff(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    const uint16_t unit = MSCPD_TMSCP_SLUN | 6U;
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);

    online_unit(target, unit, UINT64_C(1));
    CHECK(immediate_unit_status(target, unit, UINT64_C(2), 0x03U)
        == UINT16_C(0x0004));
    CHECK(immediate_unit_status(target, unit, UINT64_C(2), 0x09U)
        == UINT16_C(0x0003));
    CHECK(immediate_unit_status(target, unit, UINT64_C(2), 0x08U)
        == UINT16_C(0x0003));

    release_unit(target, unit, UINT64_C(1));
    online_unit(target, unit, UINT64_C(2));
    CHECK(immediate_unit_status(target, unit, UINT64_C(1), 0x03U)
        == UINT16_C(0x0004));

    release_unit(target, unit, UINT64_C(2));
    online_unit(target, unit, UINT64_C(1));
    mscpd_tmscp_target_destroy(target);
}

static void test_host_detach_is_fail_closed_while_busy(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    const uint16_t unit = MSCPD_TMSCP_SLUN | 6U;
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct mscpd_tape_result result = {MSCPD_TAPE_OK, 0U, 0};
    struct mscpd_tmscp_request_handle request;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(mscpd_tmscp_target_host_detach(NULL, UINT64_C(1))
        == MSCPD_TMSCP_TARGET_INVALID);
    CHECK(mscpd_tmscp_target_host_detach(target, UINT64_C(0))
        == MSCPD_TMSCP_TARGET_INVALID);
    online_unit(target, unit, UINT64_C(1));

    memset(&command, 0, sizeof(command));
    command.header.unit = unit;
    command.header.opcode = 0x24U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    request = log.action.request;
    CHECK(mscpd_tmscp_target_host_detach(target, UINT64_C(1))
        == MSCPD_TMSCP_TARGET_BUSY);
    CHECK(immediate_unit_status(target, unit, UINT64_C(2), 0x03U)
        == UINT16_C(0x0004));

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(mscpd_tmscp_target_host_detach(target, UINT64_C(1))
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, unit, UINT64_C(2));
    CHECK(mscpd_tmscp_target_host_detach(target, UINT64_C(2))
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, unit, UINT64_C(1));
    mscpd_tmscp_target_destroy(target);
}

static void test_gtcmd_keeps_long_tape_operation_alive(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    const uint16_t unit = MSCPD_TMSCP_SLUN | 6U;
    const uint64_t host = UINT64_C(1);
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct mscpd_tape_result result = {MSCPD_TAPE_OK, 0U, 0};
    struct mscpd_tmscp_request_handle request;
    struct action_log log;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, unit, host);

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x10203040);
    command.header.unit = unit;
    command.header.opcode = 0x12U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    CHECK(log.action.tape_operation == MSCPD_TMSCP_TAPE_ERASE);
    request = log.action.request;

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x50607080);
    command.header.unit = unit;
    command.header.opcode = 0x02U;
    command.has_command_status = true;
    command.command_status.outstanding_reference = UINT32_C(0x10203040);
    command.wire_size = 16U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.command_status.outstanding_reference == UINT32_C(0x10203040));
    CHECK(end.command_status.command_status == UINT32_C(0xfffffffe));

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.command_status.command_status == UINT32_C(0xfffffffd));

    command.command_status.outstanding_reference = UINT32_C(0xdeadbeef);
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, host,
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.command_status.command_status == 0U);

    command.command_status.outstanding_reference = UINT32_C(0x10203040);
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(2),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.command_status.command_status == 0U);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    CHECK(decode_end(&log).header.modifier_status == 0U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);
    mscpd_tmscp_target_destroy(target);
}

static void test_read_record_and_tape_mark(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    struct mscpd_tape_result result;
    struct mscpd_tmscp_request_handle request;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, false,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, (uint16_t)(MSCPD_TMSCP_SLUN | 6U), UINT64_C(1));

    memset(&command, 0, sizeof(command));
    command.header.command_reference = UINT32_C(0x10203040);
    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 6U);
    command.header.opcode = 0x21U;
    command.has_transfer = true;
    command.transfer.byte_count = 80U;
    command.transfer.buffer_offset = 4U;
    command.transfer.buffer_name = UINT32_C(0x778899aa);
    command.transfer.remote_connection = UINT32_C(17);
    command.wire_size = 28U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 1U);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_READ_TAPE);
    CHECK(log.action.byte_count == 80U);
    CHECK(log.action.remote_buffer_name == UINT32_C(0x778899aa));
    request = log.action.request;
    CHECK(mscpd_tmscp_target_outstanding(target) == 1U);

    result.status = MSCPD_TAPE_OK;
    result.bytes_transferred = 80U;
    result.saved_errno = 0;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_READ_TRANSFER);
    CHECK(log.action.byte_count == 80U);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.transfer.position == 1U);
    CHECK(end.transfer.tape_record == 80U);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    request = log.action.request;
    result.status = MSCPD_TAPE_TAPE_MARK;
    result.bytes_transferred = 0U;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 14U);
    CHECK((end.header.flags & UINT8_C(0x10)) != 0U);
    CHECK(end.transfer.position == 2U);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 19U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);
    mscpd_tmscp_target_destroy(target);
}

static void test_rewind_operation(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct action_log log;
    struct mscpd_tape_result result = {MSCPD_TAPE_OK, 0U, 0};
    struct mscpd_tmscp_request_handle request;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, false,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, (uint16_t)(MSCPD_TMSCP_SLUN | 6U), UINT64_C(1));
    memset(&command, 0, sizeof(command));
    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 6U);
    command.header.opcode = 0x25U;
    command.header.modifier_status = UINT16_C(0x2002);
    command.has_reposition = true;
    command.wire_size = 20U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    CHECK(log.action.tape_operation == MSCPD_TMSCP_TAPE_REWIND);
    request = log.action.request;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    CHECK(decode_end(&log).header.modifier_status == 0U);
    CHECK(decode_end(&log).transfer.position == 0U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);
    mscpd_tmscp_target_destroy(target);
}

static void test_write_record_and_marks_report_position(void)
{
    const uint8_t system_id[6] = {0xe8U, 4U, 0U, 0U, 0U, 0U};
    struct mscpd_tmscp_target_config config =
        mscpd_tmscp_target_config_init(system_id, 232U);
    struct mscpd_tmscp_target *target = NULL;
    struct mscpd_tmscp_message command;
    struct mscpd_tmscp_message end;
    struct action_log log;
    struct mscpd_tape_result result = {MSCPD_TAPE_OK, 31U, 0};
    struct mscpd_tmscp_request_handle request;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];
    size_t size;

    CHECK(mscpd_tmscp_target_config_add_unit(&config, 6U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &target)
        == MSCPD_TMSCP_TARGET_OK);
    online_unit(target, (uint16_t)(MSCPD_TMSCP_SLUN | 6U), UINT64_C(1));

    memset(&command, 0, sizeof(command));
    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 6U);
    command.header.opcode = 0x22U;
    command.has_transfer = true;
    command.transfer.byte_count = 31U;
    command.transfer.buffer_name = UINT32_C(0x778899aa);
    command.transfer.remote_connection = UINT32_C(17);
    command.wire_size = 28U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_WRITE_TRANSFER);
    request = log.action.request;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_transfer_complete(target, request, true,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_WRITE_TAPE);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.transfer.position == 1U);
    CHECK(end.transfer.tape_record == 31U);

    memset(&command, 0, sizeof(command));
    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 6U);
    command.header.opcode = 0x24U;
    command.wire_size = 12U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    CHECK(log.action.tape_operation == MSCPD_TMSCP_TAPE_WRITE_MARKS);
    CHECK(log.action.count == 1);
    request = log.action.request;
    result.bytes_transferred = 0U;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 0U);
    CHECK(end.transfer.position == 2U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);

    /* OpenVMS issues this exact reverse-one-record REPOS after its second
     * close-time tape mark. DLEOT is valid for REPOS and must not turn the
     * otherwise valid request into ICMD. */
    memset(&command, 0, sizeof(command));
    command.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN | 6U);
    command.header.opcode = 0x25U;
    command.header.modifier_status = UINT16_C(0x2088);
    command.has_reposition = true;
    command.reposition.record_count = 1U;
    command.wire_size = 20U;
    size = encode_command(&command, bytes);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_receive(target, UINT64_C(1),
        (struct mscpd_span){bytes, size}, record_action, &log)
        == MSCPD_TMSCP_TARGET_OK);
    CHECK(log.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    CHECK(log.action.tape_operation == MSCPD_TMSCP_TAPE_SPACE_RECORDS);
    CHECK(log.action.count == -1);
    request = log.action.request;
    result.status = MSCPD_TAPE_TAPE_MARK;
    result.bytes_transferred = 0U;
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_tmscp_target_tape_complete(target, request, &result,
        record_action, &log) == MSCPD_TMSCP_TARGET_OK);
    end = decode_end(&log);
    CHECK(end.header.modifier_status == 14U);
    CHECK(end.transfer.position == 1U);
    CHECK(end.reposition.record_count == 0U);
    CHECK(end.reposition.tape_mark_count == 0U);
    CHECK(mscpd_tmscp_target_outstanding(target) == 0U);
    mscpd_tmscp_target_destroy(target);
}

int main(void)
{
    test_control_and_empty_unit();
    test_present_unit_ownership();
    test_get_unit_name();
    test_next_unit_polling();
    test_empty_unit_end_shapes();
    test_control_end_shapes();
    test_display_is_rejected_without_disconnect();
    test_multihost_ownership_handoff();
    test_host_detach_is_fail_closed_while_busy();
    test_gtcmd_keeps_long_tape_operation_alive();
    test_read_record_and_tape_mark();
    test_rewind_operation();
    test_write_record_and_marks_report_position();
    (void)printf("tmscp/target: %u checks, %u failures\n", checks, failures);
    return failures == 0U ? 0 : 1;
}
