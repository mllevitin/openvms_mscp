/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/tmscp/target.h"

#include "mscpd/wire/tmscp.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define TMSCP_OP_ABORT UINT8_C(0x01)
#define TMSCP_OP_GTCMD UINT8_C(0x02)
#define TMSCP_OP_GTUNT UINT8_C(0x03)
#define TMSCP_OP_STCON UINT8_C(0x04)
#define TMSCP_OP_DSPLY UINT8_C(0x06)
#define TMSCP_OP_GTUNM UINT8_C(0x07)
#define TMSCP_OP_AVAIL UINT8_C(0x08)
#define TMSCP_OP_ONLIN UINT8_C(0x09)
#define TMSCP_OP_STUNT UINT8_C(0x0a)
#define TMSCP_OP_DTACP UINT8_C(0x0b)
#define TMSCP_OP_ACCESS UINT8_C(0x10)
#define TMSCP_OP_ERASE UINT8_C(0x12)
#define TMSCP_OP_FLUSH UINT8_C(0x13)
#define TMSCP_OP_ERGAP UINT8_C(0x16)
#define TMSCP_OP_COMP UINT8_C(0x20)
#define TMSCP_OP_READ UINT8_C(0x21)
#define TMSCP_OP_WRITE UINT8_C(0x22)
#define TMSCP_OP_WRITM UINT8_C(0x24)
#define TMSCP_OP_REPOS UINT8_C(0x25)

#define TMSCP_ST_SUCC UINT16_C(0)
#define TMSCP_ST_ICMD UINT16_C(1)
#define TMSCP_ST_OFFLN UINT16_C(3)
#define TMSCP_ST_AVLBL UINT16_C(4)
#define TMSCP_ST_WRTPR UINT16_C(6)
#define TMSCP_ST_CNTLR UINT16_C(10)
#define TMSCP_ST_DRIVE UINT16_C(11)
#define TMSCP_ST_BOT UINT16_C(13)
#define TMSCP_ST_TAPEM UINT16_C(14)
#define TMSCP_ST_PLOST UINT16_C(18)
#define TMSCP_ST_PRESE UINT16_C(19)
#define TMSCP_SC_NOVOL UINT16_C(0x0020)

#define TMSCP_EF_PLS UINT8_C(0x04)
#define TMSCP_EF_EOT UINT8_C(0x08)
#define TMSCP_EF_SEREX UINT8_C(0x10)

#define TMSCP_MD_NXUNT UINT16_C(0x0001)
#define TMSCP_MD_REWND UINT16_C(0x0002)
#define TMSCP_MD_OBJCT UINT16_C(0x0004)
#define TMSCP_MD_REVRS UINT16_C(0x0008)
#define TMSCP_MD_UNLOD UINT16_C(0x0010)
#define TMSCP_MD_IMMED UINT16_C(0x0040)
#define TMSCP_MD_DLEOT UINT16_C(0x0080)
#define TMSCP_MD_CLSEX UINT16_C(0x2000)

#define TMSCP_UF_WRTPS UINT16_C(0x1000)
#define TMSCP_UF_WRTPH UINT16_C(0x2000)
#define TMSCP_CF_MLTHS UINT16_C(0x0004)
#define TMSCP_TC_MTD_ENH UINT16_C(0x0001)
#define TMSCP_MEDIA_GENERIC_MK UINT32_C(0x6adabc00)
#define TMSCP_DEVICE_MKB UINT16_C(0x3562)
#define TMSCP_EMULATOR_SOFTWARE_REVISION UINT8_C(31)
#define TMSCP_EMULATOR_HARDWARE_REVISION UINT8_C(1)

struct unit_state {
    struct mscpd_tmscp_unit_config config;
    uint64_t online_host;
    uint32_t position;
    bool serious_exception;
    bool position_lost;
    bool end_of_tape;
};

struct request_state {
    bool used;
    uint32_t generation;
    uint64_t host_identity;
    uint8_t unit_index;
    enum mscpd_tmscp_request_state state;
    enum mscpd_tmscp_tape_operation operation;
    int32_t count;
    uint32_t progress;
    struct mscpd_tmscp_message command;
};

struct mscpd_tmscp_target {
    struct mscpd_tmscp_target_config config;
    struct unit_state units[MSCPD_TMSCP_TARGET_MAX_UNITS];
    struct request_state requests[MSCPD_TMSCP_TARGET_MAX_COMMANDS];
    uint32_t next_generation;
};

static uint64_t identifier_from_system(
    const uint8_t system_id[6],
    uint8_t model,
    uint8_t device_class
)
{
    uint64_t result = 0U;
    size_t index;

    for (index = 0U; index < 6U; ++index) {
        result |= (uint64_t)system_id[index] << (index * 8U);
    }
    result |= (uint64_t)model << 48U;
    result |= (uint64_t)device_class << 56U;
    return result;
}

struct mscpd_tmscp_target_config mscpd_tmscp_target_config_init(
    const uint8_t local_system_id[6],
    uint8_t allocation_class
)
{
    static const uint8_t zero[6];
    struct mscpd_tmscp_target_config config;
    const uint8_t *system_id = local_system_id == NULL ? zero : local_system_id;

    memset(&config, 0, sizeof(config));
    config.allocation_class = allocation_class;
    config.controller_timeout = 20U;
    config.maximum_byte_count = UINT32_C(1024) * UINT32_C(1024);
    config.controller_identifier = identifier_from_system(system_id, 4U, 2U);
    return config;
}

bool mscpd_tmscp_target_config_add_unit(
    struct mscpd_tmscp_target_config *config,
    uint16_t unit_number,
    bool writable,
    bool media_present,
    bool write_protected
)
{
    struct mscpd_tmscp_unit_config unit;
    size_t index;

    if (config == NULL || config->unit_count >= MSCPD_TMSCP_TARGET_MAX_UNITS
        || unit_number >= MSCPD_TMSCP_SLUN) {
        return false;
    }
    for (index = 0U; index < config->unit_count; ++index) {
        if (config->units[index].unit_number == unit_number) {
            return false;
        }
        if (config->units[index].unit_number > unit_number) {
            break;
        }
    }
    memset(&unit, 0, sizeof(unit));
    unit.unit_number = unit_number;
    unit.unit_identifier = (uint64_t)config->allocation_class
        | (uint64_t)unit_number << 32U
        | (uint64_t)TMSCP_DEVICE_MKB << 48U;
    /* TUDRIVER uses MEDIA_ID to select the device type. MKX00 is the
     * source-defined Generic SCSI tape identity, not a cartridge label. */
    unit.media_identifier = TMSCP_MEDIA_GENERIC_MK;
    unit.maximum_write_record = UINT32_C(1024) * UINT32_C(1024);
    unit.writable = writable;
    unit.media_present = media_present;
    unit.write_protected = write_protected;
    memmove(&config->units[index + 1U], &config->units[index],
        (config->unit_count - index) * sizeof(config->units[0]));
    config->units[index] = unit;
    ++config->unit_count;
    return true;
}

bool mscpd_tmscp_target_config_valid(
    const struct mscpd_tmscp_target_config *config
)
{
    size_t index;

    if (config == NULL || config->allocation_class == 0U
        || config->controller_timeout == 0U
        || config->maximum_byte_count == 0U
        || config->maximum_byte_count > MSCPD_TAPE_MAX_RECORD
        || config->controller_identifier == 0U || config->unit_count == 0U
        || config->unit_count > MSCPD_TMSCP_TARGET_MAX_UNITS) {
        return false;
    }
    for (index = 0U; index < config->unit_count; ++index) {
        const struct mscpd_tmscp_unit_config *unit = &config->units[index];

        if (unit->unit_number >= MSCPD_TMSCP_SLUN
            || unit->unit_identifier == 0U
            || unit->maximum_write_record == 0U
            || unit->maximum_write_record > config->maximum_byte_count
            || (index != 0U
                && config->units[index - 1U].unit_number
                    >= unit->unit_number)) {
            return false;
        }
    }
    return true;
}

enum mscpd_tmscp_target_status mscpd_tmscp_target_create(
    const struct mscpd_tmscp_target_config *config,
    struct mscpd_tmscp_target **result
)
{
    struct mscpd_tmscp_target *target;
    size_t index;

    if (result == NULL || !mscpd_tmscp_target_config_valid(config)) {
        return MSCPD_TMSCP_TARGET_INVALID;
    }
    *result = NULL;
    target = calloc(1U, sizeof(*target));
    if (target == NULL) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    target->config = *config;
    for (index = 0U; index < config->unit_count; ++index) {
        target->units[index].config = config->units[index];
    }
    *result = target;
    return MSCPD_TMSCP_TARGET_OK;
}

void mscpd_tmscp_target_destroy(struct mscpd_tmscp_target *target)
{
    if (target != NULL) {
        memset(target, 0, sizeof(*target));
        free(target);
    }
}

static struct unit_state *find_unit(
    struct mscpd_tmscp_target *target,
    uint16_t wire_unit,
    uint8_t *unit_index
)
{
    uint16_t unit_number;
    size_t index;

    if ((wire_unit & MSCPD_TMSCP_SLUN) == 0U) {
        return NULL;
    }
    unit_number = wire_unit & (uint16_t)~MSCPD_TMSCP_SLUN;
    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].config.unit_number == unit_number) {
            if (unit_index != NULL) {
                *unit_index = (uint8_t)index;
            }
            return &target->units[index];
        }
    }
    return NULL;
}

static struct unit_state *find_next_unit(
    struct mscpd_tmscp_target *target,
    uint16_t wire_unit
)
{
    uint16_t first_unit;
    size_t index;

    if (wire_unit == 0U) {
        return NULL;
    }
    if ((wire_unit & MSCPD_TMSCP_SLUN) != 0U) {
        first_unit = wire_unit & (uint16_t)~MSCPD_TMSCP_SLUN;
    } else if (wire_unit == 1U) {
        first_unit = 0U;
    } else {
        return NULL;
    }
    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].config.unit_number >= first_unit) {
            return &target->units[index];
        }
    }
    return NULL;
}

static void fill_unit_end(
    const struct unit_state *unit,
    struct mscpd_tmscp_message *end
)
{
    end->has_unit_characteristics = true;
    end->unit_characteristics.multiple_unit =
        (uint16_t)(MSCPD_TMSCP_SLUN | unit->config.unit_number);
    if (!unit->config.writable || unit->config.write_protected) {
        end->unit_characteristics.unit_flags = TMSCP_UF_WRTPS;
        if (unit->config.write_protected) {
            end->unit_characteristics.unit_flags |= TMSCP_UF_WRTPH;
        }
    }
    end->unit_characteristics.tape_characteristics = TMSCP_TC_MTD_ENH;
    end->unit_characteristics.unit_identifier = unit->config.unit_identifier;
    end->unit_characteristics.media_identifier = unit->config.media_identifier;
    end->unit_characteristics.format = unit->config.format;
    end->unit_characteristics.speed = unit->config.speed;
    end->unit_characteristics.format_menu = unit->config.format_menu;
    end->unit_characteristics.maximum_write_record =
        unit->config.maximum_write_record;
    end->unit_characteristics.noise_record = unit->config.noise_record;
}

static bool unit_operation(uint8_t opcode)
{
    switch (opcode) {
    case TMSCP_OP_GTUNT:
    case TMSCP_OP_GTUNM:
    case TMSCP_OP_AVAIL:
    case TMSCP_OP_ONLIN:
    case TMSCP_OP_STUNT:
    case TMSCP_OP_ACCESS:
    case TMSCP_OP_ERASE:
    case TMSCP_OP_FLUSH:
    case TMSCP_OP_ERGAP:
    case TMSCP_OP_COMP:
    case TMSCP_OP_READ:
    case TMSCP_OP_WRITE:
    case TMSCP_OP_WRITM:
    case TMSCP_OP_REPOS:
        return true;
    default:
        return false;
    }
}

static uint8_t unit_flags(const struct unit_state *unit)
{
    uint8_t flags = 0U;

    if (unit != NULL) {
        if (unit->position_lost) {
            flags |= TMSCP_EF_PLS;
        }
        if (unit->end_of_tape) {
            flags |= TMSCP_EF_EOT;
        }
        if (unit->serious_exception) {
            flags |= TMSCP_EF_SEREX;
        }
    }
    return flags;
}

static bool encode_end(
    const struct mscpd_tmscp_message *command,
    uint16_t status,
    uint8_t flags,
    uint32_t position,
    uint32_t tape_record,
    uint32_t records_skipped,
    uint32_t marks_skipped,
    const struct mscpd_tmscp_target *target,
    const struct unit_state *unit,
    struct mscpd_tmscp_action *emitted
)
{
    struct mscpd_tmscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    end.header = command->header;
    end.header.flags = flags;
    end.header.modifier_status = status;
    end.is_end = true;
    switch (command->header.opcode) {
    case TMSCP_OP_ABORT:
        end.wire_size = 16U;
        break;
    case TMSCP_OP_GTCMD:
        end.has_command_status = true;
        end.command_status = command->command_status;
        end.wire_size = 20U;
        break;
    case TMSCP_OP_STCON:
        end.has_stcon = true;
        end.stcon.version = 0U;
        end.stcon.controller_flags = TMSCP_CF_MLTHS;
        end.stcon.timeout = target->config.controller_timeout;
        end.stcon.software_revision = TMSCP_EMULATOR_SOFTWARE_REVISION;
        end.stcon.hardware_revision = TMSCP_EMULATOR_HARDWARE_REVISION;
        end.stcon.identifier_or_time = target->config.controller_identifier;
        end.stcon.maximum_byte_count = target->config.maximum_byte_count;
        end.wire_size = 32U;
        break;
    case TMSCP_OP_DSPLY:
        end.has_display = true;
        end.display = command->display;
        end.wire_size = 36U;
        break;
    case TMSCP_OP_GTUNT:
    case TMSCP_OP_ONLIN:
    case TMSCP_OP_STUNT:
        end.has_unit_characteristics = true;
        if (unit != NULL) {
            end.header.unit = (uint16_t)(MSCPD_TMSCP_SLUN
                | unit->config.unit_number);
            fill_unit_end(unit, &end);
        } else if (command->header.opcode == TMSCP_OP_GTUNT) {
            end.header.unit = 0U;
        }
        end.wire_size = 44U;
        break;
    case TMSCP_OP_GTUNM:
        end.has_unit_name = true;
        end.header.unit = unit == NULL ? 0U
            : (uint16_t)(MSCPD_TMSCP_SLUN | unit->config.unit_number);
        end.unit_name.length = 0U;
        end.wire_size = 44U;
        break;
    case TMSCP_OP_ACCESS:
        end.wire_size = 36U;
        break;
    case TMSCP_OP_FLUSH:
        end.wire_size = 32U;
        break;
    case TMSCP_OP_WRITM:
        end.transfer.position = position;
        end.wire_size = 32U;
        break;
    case TMSCP_OP_COMP:
    case TMSCP_OP_READ:
    case TMSCP_OP_WRITE:
        end.has_transfer = true;
        end.transfer = command->transfer;
        end.transfer.position = position;
        end.transfer.tape_record = tape_record;
        end.wire_size = 36U;
        break;
    case TMSCP_OP_REPOS:
        end.has_reposition = true;
        end.reposition.record_count = records_skipped;
        end.reposition.tape_mark_count = marks_skipped;
        end.transfer.position = position;
        end.wire_size = 32U;
        break;
    default:
        end.wire_size = 12U;
        break;
    }
    if (mscpd_tmscp_encode(&end,
        (struct mscpd_mut_span){emitted->message, sizeof(emitted->message)},
        &error) != MSCPD_WIRE_OK) {
        return false;
    }
    emitted->message_size = end.wire_size;
    return true;
}

static enum mscpd_tmscp_target_status emit_immediate(
    const struct mscpd_tmscp_message *command,
    uint16_t status,
    const struct mscpd_tmscp_target *target,
    const struct unit_state *unit,
    uint64_t host_identity,
    mscpd_tmscp_action_fn action,
    void *context
)
{
    struct mscpd_tmscp_action emitted;

    memset(&emitted, 0, sizeof(emitted));
    emitted.type = command->header.opcode == TMSCP_OP_DTACP
        ? MSCPD_TMSCP_ACTION_TERMINATE : MSCPD_TMSCP_ACTION_SEND_END;
    emitted.host_identity = host_identity;
    emitted.unit = command->header.unit;
    if (!encode_end(command, status, unit_flags(unit),
        unit == NULL ? 0U : unit->position, 0U, 0U, 0U,
        target, unit, &emitted)) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    action(context, &emitted);
    return MSCPD_TMSCP_TARGET_OK;
}

static struct request_state *allocate_request(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    uint8_t unit_index,
    const struct mscpd_tmscp_message *command,
    struct mscpd_tmscp_request_handle *handle
)
{
    size_t index;

    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        struct request_state *request = &target->requests[index];

        if (request->used) {
            continue;
        }
        ++target->next_generation;
        if (target->next_generation == 0U) {
            ++target->next_generation;
        }
        memset(request, 0, sizeof(*request));
        request->used = true;
        request->generation = target->next_generation;
        request->host_identity = host_identity;
        request->unit_index = unit_index;
        request->progress = UINT32_MAX;
        request->command = *command;
        handle->slot = (uint32_t)index;
        handle->generation = request->generation;
        return request;
    }
    return NULL;
}

static struct request_state *find_request(
    struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle handle
)
{
    struct request_state *request;

    if (target == NULL || handle.slot >= MSCPD_TMSCP_TARGET_MAX_COMMANDS) {
        return NULL;
    }
    request = &target->requests[handle.slot];
    return request->used && request->generation == handle.generation
        ? request : NULL;
}

static void fill_action_from_request(
    const struct request_state *request,
    struct mscpd_tmscp_request_handle handle,
    struct mscpd_tmscp_action *emitted
)
{
    emitted->request = handle;
    emitted->host_identity = request->host_identity;
    emitted->unit = request->command.header.unit;
    if (request->command.has_transfer) {
        emitted->byte_count = request->command.transfer.byte_count;
        emitted->remote_buffer_offset = request->command.transfer.buffer_offset;
        emitted->remote_buffer_name = request->command.transfer.buffer_name;
        emitted->remote_connection = request->command.transfer.remote_connection;
    }
}

static enum mscpd_tmscp_target_status emit_request_end(
    struct mscpd_tmscp_target *target,
    struct request_state *request,
    struct mscpd_tmscp_request_handle handle,
    uint16_t status,
    uint32_t tape_record,
    uint32_t records_skipped,
    uint32_t marks_skipped,
    mscpd_tmscp_action_fn action,
    void *context
)
{
    struct mscpd_tmscp_action emitted;
    struct unit_state *unit = &target->units[request->unit_index];

    memset(&emitted, 0, sizeof(emitted));
    emitted.type = MSCPD_TMSCP_ACTION_SEND_END;
    fill_action_from_request(request, handle, &emitted);
    if (!encode_end(&request->command, status, unit_flags(unit),
        unit->position, tape_record, records_skipped, marks_skipped,
        target, unit, &emitted)) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    memset(request, 0, sizeof(*request));
    action(context, &emitted);
    return MSCPD_TMSCP_TARGET_OK;
}

static enum mscpd_tmscp_target_status start_tape_action(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    uint8_t unit_index,
    const struct mscpd_tmscp_message *command,
    enum mscpd_tmscp_action_type action_type,
    enum mscpd_tmscp_tape_operation operation,
    int32_t count,
    mscpd_tmscp_action_fn action,
    void *context
)
{
    struct mscpd_tmscp_request_handle handle;
    struct request_state *request = allocate_request(target, host_identity,
        unit_index, command, &handle);
    struct mscpd_tmscp_action emitted;

    if (request == NULL) {
        return emit_immediate(command, TMSCP_ST_CNTLR, target,
            &target->units[unit_index], host_identity, action, context);
    }
    request->state = action_type == MSCPD_TMSCP_ACTION_WRITE_TRANSFER
        ? MSCPD_TMSCP_REQUEST_TRANSFER : MSCPD_TMSCP_REQUEST_TAPE;
    request->operation = operation;
    request->count = count;
    memset(&emitted, 0, sizeof(emitted));
    emitted.type = action_type;
    emitted.tape_operation = operation;
    emitted.count = count;
    fill_action_from_request(request, handle, &emitted);
    action(context, &emitted);
    return MSCPD_TMSCP_TARGET_OK;
}

static bool prepare_sequential(
    struct unit_state *unit,
    const struct mscpd_tmscp_message *command,
    uint16_t *status
)
{
    if ((command->header.modifier_status & TMSCP_MD_CLSEX) != 0U) {
        unit->serious_exception = false;
        unit->position_lost = false;
        unit->end_of_tape = false;
    }
    if (unit->serious_exception) {
        *status = TMSCP_ST_PRESE;
        return false;
    }
    return true;
}

static enum mscpd_tmscp_target_status handle_gtcmd(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    const struct mscpd_tmscp_message *command,
    mscpd_tmscp_action_fn action,
    void *context
)
{
    struct mscpd_tmscp_message response = *command;
    struct mscpd_tmscp_action emitted;
    size_t index;

    response.command_status.command_status = 0U;
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        struct request_state *request = &target->requests[index];

        if (!request->used || request->host_identity != host_identity
            || request->command.header.unit != command->header.unit
            || request->command.header.command_reference
                != command->command_status.outstanding_reference) {
            continue;
        }
        /* VMS 7.3 TMSCP.MAR decrements the progress value on each GTCMD for
         * a non-MSCP-class tape device so long ERASE and REPOS operations do
         * not expire merely because the local driver remains in one ioctl. */
        --request->progress;
        response.command_status.command_status = request->progress;
        break;
    }
    memset(&emitted, 0, sizeof(emitted));
    emitted.type = MSCPD_TMSCP_ACTION_SEND_END;
    emitted.host_identity = host_identity;
    emitted.unit = command->header.unit;
    if (!encode_end(&response, TMSCP_ST_SUCC, 0U, 0U, 0U, 0U, 0U,
        target, NULL, &emitted)) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    action(context, &emitted);
    return MSCPD_TMSCP_TARGET_OK;
}

bool mscpd_tmscp_target_host_busy(
    const struct mscpd_tmscp_target *target,
    uint64_t host_identity
)
{
    size_t index;

    if (target == NULL || host_identity == 0U) {
        return false;
    }
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        if (target->requests[index].used
            && target->requests[index].host_identity == host_identity) {
            return true;
        }
    }
    return false;
}

enum mscpd_tmscp_target_status mscpd_tmscp_target_host_detach(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity
)
{
    size_t index;

    if (target == NULL || host_identity == 0U) {
        return MSCPD_TMSCP_TARGET_INVALID;
    }
    if (mscpd_tmscp_target_host_busy(target, host_identity)) {
        return MSCPD_TMSCP_TARGET_BUSY;
    }
    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].online_host == host_identity) {
            target->units[index].online_host = 0U;
        }
    }
    return MSCPD_TMSCP_TARGET_OK;
}

enum mscpd_tmscp_target_status mscpd_tmscp_target_receive(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    struct mscpd_span bytes,
    mscpd_tmscp_action_fn action,
    void *action_context
)
{
    struct mscpd_tmscp_message command;
    struct mscpd_wire_error error;
    struct unit_state *unit;
    uint8_t unit_index = 0U;
    uint16_t status;

    if (target == NULL || host_identity == 0U || action == NULL
        || mscpd_tmscp_decode(bytes, &command, &error) != MSCPD_WIRE_OK
        || command.is_end || command.is_attention) {
        return MSCPD_TMSCP_TARGET_PROTOCOL;
    }
    unit = find_unit(target, command.header.unit, &unit_index);
    if (command.header.opcode == TMSCP_OP_GTUNT
        && command.header.modifier_status == TMSCP_MD_NXUNT) {
        unit = find_next_unit(target, command.header.unit);
    }
    switch (command.header.opcode) {
    case TMSCP_OP_STCON:
    case TMSCP_OP_ABORT:
        return emit_immediate(&command, TMSCP_ST_SUCC, target, NULL,
            host_identity, action, action_context);
    case TMSCP_OP_GTCMD:
        return handle_gtcmd(target, host_identity, &command, action,
            action_context);
    case TMSCP_OP_GTUNT:
        if ((command.header.modifier_status
                & (uint16_t)~TMSCP_MD_NXUNT) != 0U) {
            status = TMSCP_ST_ICMD;
        } else {
            status = unit == NULL || !unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : (unit->online_host == host_identity
                    ? TMSCP_ST_SUCC : TMSCP_ST_AVLBL);
        }
        break;
    case TMSCP_OP_GTUNM:
        status = command.header.modifier_status != 0U ? TMSCP_ST_ICMD
            : (unit == NULL ? TMSCP_ST_OFFLN : TMSCP_ST_SUCC);
        break;
    case TMSCP_OP_ONLIN:
        if (unit == NULL || !unit->config.media_present) {
            status = (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL);
        } else if (unit->online_host == 0U
            || unit->online_host == host_identity) {
            unit->online_host = host_identity;
            status = TMSCP_ST_SUCC;
        } else {
            status = TMSCP_ST_OFFLN;
        }
        break;
    case TMSCP_OP_STUNT:
        status = unit != NULL && unit->config.media_present
            ? TMSCP_ST_SUCC
            : (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL);
        break;
    case TMSCP_OP_AVAIL:
        if (unit == NULL) {
            status = TMSCP_ST_OFFLN;
            break;
        }
        if (unit->online_host != 0U && unit->online_host != host_identity) {
            status = TMSCP_ST_OFFLN;
            break;
        }
        if (!unit->config.media_present) {
            unit->online_host = 0U;
            status = TMSCP_ST_SUCC;
            break;
        }
        if ((command.header.modifier_status
            & (uint16_t)~(TMSCP_MD_CLSEX | TMSCP_MD_UNLOD)) != 0U) {
            status = TMSCP_ST_ICMD;
            break;
        }
        if (!prepare_sequential(unit, &command, &status)) {
            break;
        }
        return start_tape_action(target, host_identity, unit_index, &command,
            MSCPD_TMSCP_ACTION_OPERATE_TAPE,
            (command.header.modifier_status & TMSCP_MD_UNLOD) != 0U
                ? MSCPD_TMSCP_TAPE_UNLOAD : MSCPD_TMSCP_TAPE_REWIND,
            0, action, action_context);
    case TMSCP_OP_DTACP:
        status = TMSCP_ST_SUCC;
        break;
    case TMSCP_OP_DSPLY:
        status = TMSCP_ST_ICMD | UINT16_C(0x0800);
        break;
    case TMSCP_OP_ACCESS:
        status = unit != NULL && !unit->config.media_present
            ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
            : (unit != NULL && unit->online_host == host_identity
                ? TMSCP_ST_SUCC : TMSCP_ST_OFFLN);
        break;
    case TMSCP_OP_READ:
        if (unit == NULL || !unit->config.media_present
            || unit->online_host != host_identity) {
            status = unit != NULL && !unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : TMSCP_ST_OFFLN;
            break;
        }
        if ((command.header.modifier_status & (uint16_t)~TMSCP_MD_CLSEX) != 0U
            || command.transfer.byte_count == 0U
            || command.transfer.byte_count > unit->config.maximum_write_record) {
            status = TMSCP_ST_ICMD;
            break;
        }
        if (!prepare_sequential(unit, &command, &status)) {
            break;
        }
        return start_tape_action(target, host_identity, unit_index, &command,
            MSCPD_TMSCP_ACTION_READ_TAPE, MSCPD_TMSCP_TAPE_REWIND, 0,
            action, action_context);
    case TMSCP_OP_WRITE:
        if (unit == NULL || !unit->config.media_present
            || unit->online_host != host_identity) {
            status = unit != NULL && !unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : TMSCP_ST_OFFLN;
            break;
        }
        if (!unit->config.writable || unit->config.write_protected) {
            status = TMSCP_ST_WRTPR;
            break;
        }
        if ((command.header.modifier_status & (uint16_t)~TMSCP_MD_CLSEX) != 0U
            || command.transfer.byte_count == 0U
            || command.transfer.byte_count > unit->config.maximum_write_record) {
            status = TMSCP_ST_ICMD;
            break;
        }
        if (!prepare_sequential(unit, &command, &status)) {
            break;
        }
        return start_tape_action(target, host_identity, unit_index, &command,
            MSCPD_TMSCP_ACTION_WRITE_TRANSFER, MSCPD_TMSCP_TAPE_REWIND, 0,
            action, action_context);
    case TMSCP_OP_FLUSH:
    case TMSCP_OP_WRITM:
    case TMSCP_OP_ERASE:
        if (unit == NULL || !unit->config.media_present
            || unit->online_host != host_identity) {
            status = unit != NULL && !unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : TMSCP_ST_OFFLN;
            break;
        }
        if (command.header.opcode != TMSCP_OP_FLUSH
            && (!unit->config.writable || unit->config.write_protected)) {
            status = TMSCP_ST_WRTPR;
            break;
        }
        if ((command.header.modifier_status
            & (uint16_t)~(TMSCP_MD_CLSEX | TMSCP_MD_IMMED)) != 0U) {
            status = TMSCP_ST_ICMD;
            break;
        }
        if (!prepare_sequential(unit, &command, &status)) {
            break;
        }
        return start_tape_action(target, host_identity, unit_index, &command,
            MSCPD_TMSCP_ACTION_OPERATE_TAPE,
            command.header.opcode == TMSCP_OP_FLUSH
                ? MSCPD_TMSCP_TAPE_SYNC
                : (command.header.opcode == TMSCP_OP_WRITM
                    ? MSCPD_TMSCP_TAPE_WRITE_MARKS
                    : MSCPD_TMSCP_TAPE_ERASE),
            command.header.opcode == TMSCP_OP_WRITM ? 1 : 0,
            action, action_context);
    case TMSCP_OP_REPOS: {
        uint16_t allowed = TMSCP_MD_CLSEX | TMSCP_MD_REWND
            | TMSCP_MD_OBJCT | TMSCP_MD_REVRS | TMSCP_MD_IMMED
            | TMSCP_MD_DLEOT;
        uint32_t raw_count;
        enum mscpd_tmscp_tape_operation operation;
        int32_t count;

        if (unit == NULL || !unit->config.media_present
            || unit->online_host != host_identity) {
            status = unit != NULL && !unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : TMSCP_ST_OFFLN;
            break;
        }
        if ((command.header.modifier_status & (uint16_t)~allowed) != 0U) {
            status = TMSCP_ST_ICMD;
            break;
        }
        if (!prepare_sequential(unit, &command, &status)) {
            break;
        }
        if ((command.header.modifier_status & TMSCP_MD_REWND) != 0U) {
            return start_tape_action(target, host_identity, unit_index,
                &command, MSCPD_TMSCP_ACTION_OPERATE_TAPE,
                MSCPD_TMSCP_TAPE_REWIND, 0, action, action_context);
        }
        if ((command.header.modifier_status & TMSCP_MD_OBJCT) != 0U
            || (command.reposition.record_count != 0U
                && command.reposition.tape_mark_count != 0U)) {
            status = TMSCP_ST_ICMD;
            break;
        }
        raw_count = command.reposition.record_count != 0U
            ? command.reposition.record_count
            : command.reposition.tape_mark_count;
        if (raw_count == 0U) {
            status = unit->position == 0U ? TMSCP_ST_BOT : TMSCP_ST_SUCC;
            if (status == TMSCP_ST_BOT) {
                unit->serious_exception = true;
            }
            break;
        }
        if (raw_count > (uint32_t)INT32_MAX) {
            status = TMSCP_ST_ICMD;
            break;
        }
        operation = command.reposition.record_count != 0U
            ? MSCPD_TMSCP_TAPE_SPACE_RECORDS
            : MSCPD_TMSCP_TAPE_SPACE_MARKS;
        count = (int32_t)raw_count;
        if ((command.header.modifier_status & TMSCP_MD_REVRS) != 0U) {
            count = -count;
        }
        return start_tape_action(target, host_identity, unit_index, &command,
            MSCPD_TMSCP_ACTION_OPERATE_TAPE, operation, count,
            action, action_context);
    }
    case TMSCP_OP_ERGAP:
    case TMSCP_OP_COMP:
        status = unit == NULL ? TMSCP_ST_OFFLN
            : (!unit->config.media_present
                ? (uint16_t)(TMSCP_ST_OFFLN | TMSCP_SC_NOVOL)
                : TMSCP_ST_ICMD);
        break;
    default:
        status = TMSCP_ST_ICMD;
        break;
    }
    if (unit_operation(command.header.opcode) && unit == NULL
        && status != TMSCP_ST_AVLBL) {
        status = TMSCP_ST_OFFLN;
    }
    return emit_immediate(&command, status, target, unit,
        host_identity, action, action_context);
}

static uint16_t map_tape_error(
    struct unit_state *unit,
    const struct mscpd_tape_result *result
)
{
    switch (result->status) {
    case MSCPD_TAPE_NO_MEDIA:
        unit->config.media_present = false;
        unit->online_host = 0U;
        return TMSCP_ST_OFFLN | TMSCP_SC_NOVOL;
    case MSCPD_TAPE_WRITE_PROTECTED:
        unit->config.write_protected = true;
        unit->serious_exception = true;
        return TMSCP_ST_WRTPR;
    case MSCPD_TAPE_TAPE_MARK:
        unit->serious_exception = true;
        return TMSCP_ST_TAPEM;
    case MSCPD_TAPE_BEGINNING_OF_TAPE:
        unit->position = 0U;
        unit->serious_exception = true;
        return TMSCP_ST_BOT;
    case MSCPD_TAPE_END_OF_TAPE:
        unit->end_of_tape = true;
        unit->serious_exception = true;
        return TMSCP_ST_SUCC;
    case MSCPD_TAPE_POSITION_LOST:
        unit->position_lost = true;
        unit->serious_exception = true;
        return TMSCP_ST_PLOST;
    case MSCPD_TAPE_UNSUPPORTED:
    case MSCPD_TAPE_INVALID:
        return TMSCP_ST_ICMD;
    case MSCPD_TAPE_IO:
    case MSCPD_TAPE_LOCKED:
    case MSCPD_TAPE_BACKEND_CHANGED:
    default:
        unit->serious_exception = true;
        return TMSCP_ST_DRIVE;
    }
}

enum mscpd_tmscp_target_status mscpd_tmscp_target_tape_complete(
    struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle handle,
    const struct mscpd_tape_result *result,
    mscpd_tmscp_action_fn action,
    void *action_context
)
{
    struct request_state *request;
    struct unit_state *unit;
    uint32_t records_skipped = 0U;
    uint32_t marks_skipped = 0U;

    if (target == NULL || result == NULL || action == NULL) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    request = find_request(target, handle);
    if (request == NULL) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    if (request->state != MSCPD_TMSCP_REQUEST_TAPE) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    unit = &target->units[request->unit_index];
    if (result->status != MSCPD_TAPE_OK) {
        if (result->status == MSCPD_TAPE_TAPE_MARK) {
            if (request->command.header.opcode == TMSCP_OP_READ) {
                ++unit->position;
            } else if (request->command.header.opcode == TMSCP_OP_REPOS
                && request->operation == MSCPD_TMSCP_TAPE_SPACE_RECORDS) {
                if (request->count < 0) {
                    if (unit->position != 0U) {
                        --unit->position;
                    }
                } else if (unit->position != UINT32_MAX) {
                    ++unit->position;
                }
            }
        }
        uint16_t status = map_tape_error(unit, result);

        return emit_request_end(target, request, handle, status,
            result->bytes_transferred, 0U, 0U, action, action_context);
    }
    switch (request->command.header.opcode) {
    case TMSCP_OP_READ: {
        struct mscpd_tmscp_action emitted;

        if (result->bytes_transferred == 0U
            || result->bytes_transferred > request->command.transfer.byte_count) {
            return emit_request_end(target, request, handle, TMSCP_ST_DRIVE,
                0U, 0U, 0U, action, action_context);
        }
        ++unit->position;
        request->state = MSCPD_TMSCP_REQUEST_TRANSFER;
        memset(&emitted, 0, sizeof(emitted));
        emitted.type = MSCPD_TMSCP_ACTION_READ_TRANSFER;
        fill_action_from_request(request, handle, &emitted);
        emitted.byte_count = result->bytes_transferred;
        if (!encode_end(&request->command, TMSCP_ST_SUCC, unit_flags(unit),
            unit->position, result->bytes_transferred, 0U, 0U,
            target, unit, &emitted)) {
            return MSCPD_TMSCP_TARGET_BAD_STATE;
        }
        action(action_context, &emitted);
        return MSCPD_TMSCP_TARGET_OK;
    }
    case TMSCP_OP_WRITE:
        ++unit->position;
        return emit_request_end(target, request, handle, TMSCP_ST_SUCC,
            result->bytes_transferred, 0U, 0U, action, action_context);
    case TMSCP_OP_REPOS:
        if (request->operation == MSCPD_TMSCP_TAPE_REWIND) {
            unit->position = 0U;
        } else {
            uint32_t distance = (uint32_t)(request->count < 0
                ? -request->count : request->count);

            if (request->count < 0) {
                unit->position = distance > unit->position
                    ? 0U : unit->position - distance;
            } else if (UINT32_MAX - unit->position < distance) {
                unit->position = UINT32_MAX;
            } else {
                unit->position += distance;
            }
            if (request->operation == MSCPD_TMSCP_TAPE_SPACE_RECORDS) {
                records_skipped = distance;
            } else {
                marks_skipped = distance;
            }
        }
        break;
    case TMSCP_OP_AVAIL:
        unit->position = 0U;
        unit->online_host = 0U;
        if (request->operation == MSCPD_TMSCP_TAPE_UNLOAD) {
            unit->config.media_present = false;
        }
        break;
    case TMSCP_OP_WRITM:
        ++unit->position;
        break;
    case TMSCP_OP_ERASE:
        unit->position = 0U;
        break;
    case TMSCP_OP_FLUSH:
        break;
    default:
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    return emit_request_end(target, request, handle, TMSCP_ST_SUCC,
        0U, records_skipped, marks_skipped, action, action_context);
}

enum mscpd_tmscp_target_status mscpd_tmscp_target_transfer_complete(
    struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle handle,
    bool transferred,
    mscpd_tmscp_action_fn action,
    void *action_context
)
{
    struct request_state *request;
    struct mscpd_tmscp_action emitted;

    if (target == NULL || action == NULL) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    request = find_request(target, handle);
    if (request == NULL) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    if (request->state != MSCPD_TMSCP_REQUEST_TRANSFER) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    if (request->command.header.opcode == TMSCP_OP_READ) {
        if (transferred) {
            memset(request, 0, sizeof(*request));
            return MSCPD_TMSCP_TARGET_OK;
        }
        return emit_request_end(target, request, handle, TMSCP_ST_DRIVE,
            0U, 0U, 0U, action, action_context);
    }
    if (request->command.header.opcode != TMSCP_OP_WRITE) {
        return MSCPD_TMSCP_TARGET_BAD_STATE;
    }
    if (!transferred) {
        return emit_request_end(target, request, handle, TMSCP_ST_DRIVE,
            0U, 0U, 0U, action, action_context);
    }
    request->state = MSCPD_TMSCP_REQUEST_TAPE;
    memset(&emitted, 0, sizeof(emitted));
    emitted.type = MSCPD_TMSCP_ACTION_WRITE_TAPE;
    fill_action_from_request(request, handle, &emitted);
    action(action_context, &emitted);
    return MSCPD_TMSCP_TARGET_OK;
}

bool mscpd_tmscp_target_request_info(
    const struct mscpd_tmscp_target *target,
    struct mscpd_tmscp_request_handle handle,
    struct mscpd_tmscp_request_info *result
)
{
    const struct request_state *request;

    if (target == NULL || result == NULL
        || handle.slot >= MSCPD_TMSCP_TARGET_MAX_COMMANDS) {
        return false;
    }
    request = &target->requests[handle.slot];
    if (!request->used || request->generation != handle.generation) {
        return false;
    }
    result->host_identity = request->host_identity;
    result->state = request->state;
    result->opcode = request->command.header.opcode;
    result->unit = request->command.header.unit;
    result->byte_count = request->command.has_transfer
        ? request->command.transfer.byte_count : 0U;
    return true;
}

size_t mscpd_tmscp_target_outstanding(const struct mscpd_tmscp_target *target)
{
    size_t count = 0U;
    size_t index;

    if (target == NULL) {
        return 0U;
    }
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        if (target->requests[index].used) {
            ++count;
        }
    }
    return count;
}
