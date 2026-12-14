/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/mscp.h"

#include <string.h>

struct opcode_size {
    uint8_t opcode;
    uint8_t command_size;
    uint8_t end_size;
};

static const struct opcode_size opcode_sizes[] = {
    {0x01U, 16U, 16U}, {0x02U, 20U, 20U}, {0x03U, 12U, 52U},
    {0x04U, 28U, 28U}, {0x07U, 12U, 44U}, {0x08U, 12U, 12U},
    {0x09U, 36U, 44U}, {0x0aU, 36U, 44U}, {0x0bU, 12U, 12U},
    {0x10U, 0U, 32U}, {0x11U, 32U, 32U}, {0x12U, 32U, 36U},
    {0x13U, 32U, 32U}, {0x14U, 32U, 12U}, {0x19U, 36U, 36U},
    {0x20U, 32U, 32U}, {0x21U, 32U, 32U}, {0x22U, 32U, 36U},
    {0x30U, 36U, 36U}
};

static enum mscpd_wire_status fail(
    enum mscpd_wire_status status,
    size_t offset,
    struct mscpd_wire_error *error
)
{
    if (error != NULL) {
        error->status = status;
        error->offset = offset;
    }
    return status;
}

static const struct opcode_size *find_opcode(uint8_t opcode)
{
    size_t index;

    for (index = 0U; index < sizeof(opcode_sizes) / sizeof(opcode_sizes[0]); ++index) {
        if (opcode_sizes[index].opcode == opcode) {
            return &opcode_sizes[index];
        }
    }
    return NULL;
}

static enum mscpd_wire_status validate_message_shape(
    uint8_t opcode,
    bool is_end,
    uint16_t modifier_status,
    size_t wire_size,
    const uint8_t *wire,
    struct mscpd_wire_error *error
)
{
    const struct opcode_size *entry = find_opcode(opcode);
    size_t minimum;
    size_t index;

    if (opcode == 0U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    if (entry == NULL) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    minimum = is_end ? entry->end_size : entry->command_size;
    if (minimum == 0U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    /* Packet errors use a 36-byte Invalid Command END. A normal READ
     * or COMP completion, including an invalid range, is 32 bytes. */
    if (is_end && (opcode == 0x20U || opcode == 0x21U)
        && wire_size == 36U && (modifier_status & 0xffU) == 1U) {
        return MSCPD_WIRE_OK;
    }
    if (wire_size < minimum) {
        return fail(MSCPD_WIRE_TRUNCATED, wire_size, error);
    }
    if (wire_size == minimum) {
        return MSCPD_WIRE_OK;
    }
    /* Alpha/V8.4 sends STCON=34 and GTUNT=28 with a zero tail.
     * Other forms are not extended; the tail is still checked byte by byte. */
    if (is_end || minimum > 36U
        || (wire_size != 36U
            && !(opcode == 0x04U && wire_size == 34U)
            && !(opcode == 0x03U && wire_size == 28U))) {
        return fail(MSCPD_WIRE_INVALID, minimum, error);
    }
    if (wire != NULL) {
        for (index = minimum; index < wire_size; ++index) {
            if (wire[index] != 0U) {
                return fail(MSCPD_WIRE_INVALID, index, error);
            }
        }
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_mscp_decode(
    struct mscpd_span input,
    struct mscpd_mscp_message *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_mscp_message temporary;
    uint8_t opcode_raw;
    enum mscpd_wire_status status;

    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_MSCP_BASIC_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    if (input.size > MSCPD_MSCP_MAX_MESSAGE_SIZE) {
        return fail(MSCPD_WIRE_INVALID, MSCPD_MSCP_MAX_MESSAGE_SIZE, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    opcode_raw = input.data[8];
    temporary.is_end = (opcode_raw & UINT8_C(0x80)) != 0U;
    temporary.is_attention = !temporary.is_end && (opcode_raw & UINT8_C(0x40)) != 0U;
    temporary.header.opcode = opcode_raw & UINT8_C(0x3f);
    if (temporary.is_attention) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    if (!temporary.is_end && input.data[9] != 0U) {
        return fail(MSCPD_WIRE_INVALID, 9U, error);
    }
    (void)mscpd_wire_read_le16(input, 10U, &temporary.header.modifier_status);
    status = validate_message_shape(
        temporary.header.opcode,
        temporary.is_end,
        temporary.header.modifier_status,
        input.size,
        input.data,
        error
    );
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    (void)mscpd_wire_read_le32(input, 0U, &temporary.header.command_reference);
    (void)mscpd_wire_read_le16(input, 4U, &temporary.header.unit);
    (void)mscpd_wire_read_le16(input, 6U, &temporary.header.sequence_number);
    temporary.header.flags = input.data[9];
    if ((temporary.header.opcode == 0x20U || temporary.header.opcode == 0x21U
            || temporary.header.opcode == 0x22U || temporary.header.opcode == 0x12U)
        && input.size >= MSCPD_MSCP_TRANSFER_SIZE) {
        temporary.has_transfer = true;
        (void)mscpd_wire_read_le32(input, 12U, &temporary.transfer.byte_count);
        (void)mscpd_wire_read_le32(input, 16U, &temporary.transfer.buffer_offset);
        (void)mscpd_wire_read_le32(input, 20U, &temporary.transfer.buffer_name);
        (void)mscpd_wire_read_le32(input, 24U, &temporary.transfer.remote_connection);
        (void)mscpd_wire_read_le32(input, 28U, &temporary.transfer.logical_block);
    }
    if (temporary.header.opcode == 0x04U && input.size >= 28U) {
        temporary.has_stcon = true;
        (void)mscpd_wire_read_le16(input, 12U, &temporary.stcon.version);
        (void)mscpd_wire_read_le16(input, 14U, &temporary.stcon.controller_flags);
        (void)mscpd_wire_read_le16(input, 16U, &temporary.stcon.timeout);
        temporary.stcon.software_revision = input.data[18];
        temporary.stcon.hardware_revision = input.data[19];
        (void)mscpd_wire_read_le64(input, 20U, &temporary.stcon.identifier_or_time);
    }
    if ((temporary.header.opcode == 0x09U || temporary.header.opcode == 0x0aU
            || (temporary.header.opcode == 0x03U && temporary.is_end))
        && input.size >= 36U) {
        temporary.has_unit_characteristics = true;
        (void)mscpd_wire_read_le16(input, 12U, &temporary.unit_characteristics.multiple_unit);
        (void)mscpd_wire_read_le16(input, 14U, &temporary.unit_characteristics.unit_flags);
        (void)mscpd_wire_read_le16(input, 16U, &temporary.unit_characteristics.tape_characteristics);
        if (input.data[18] != 0U || input.data[19] != 0U) {
            return fail(MSCPD_WIRE_INVALID, input.data[18] != 0U ? 18U : 19U, error);
        }
        (void)mscpd_wire_read_le64(input, 20U, &temporary.unit_characteristics.unit_identifier);
        (void)mscpd_wire_read_le32(input, 28U, &temporary.unit_characteristics.media_identifier);
        (void)mscpd_wire_read_le16(input, 32U, &temporary.unit_characteristics.shadow_unit);
        (void)mscpd_wire_read_le16(input, 34U, &temporary.unit_characteristics.copy_shadow_status);
        if (temporary.header.opcode == 0x03U && temporary.is_end) {
            (void)mscpd_wire_read_le16(input, 36U, &temporary.unit_characteristics.track);
            (void)mscpd_wire_read_le16(input, 38U, &temporary.unit_characteristics.group);
            (void)mscpd_wire_read_le16(input, 40U, &temporary.unit_characteristics.cylinder);
            temporary.unit_characteristics.software_revision = input.data[42];
            temporary.unit_characteristics.hardware_revision = input.data[43];
            (void)mscpd_wire_read_le16(input, 44U, &temporary.unit_characteristics.replacement_table_size);
            temporary.unit_characteristics.replacement_blocks_per_track = input.data[46];
            temporary.unit_characteristics.replacement_table_copies = input.data[47];
            (void)mscpd_wire_read_le16(input, 48U, &temporary.unit_characteristics.load_available);
            if (input.data[50] != 0U || input.data[51] != 0U) {
                return fail(MSCPD_WIRE_INVALID, input.data[50] != 0U ? 50U : 51U, error);
            }
        } else if (temporary.is_end) {
            (void)mscpd_wire_read_le32(input, 36U, &temporary.unit_characteristics.unit_size);
            (void)mscpd_wire_read_le32(input, 40U, &temporary.unit_characteristics.volume_serial);
        }
    }
    temporary.wire_size = input.size;
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_mscp_encode(
    const struct mscpd_mscp_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_MSCP_MAX_MESSAGE_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};
    enum mscpd_wire_status status;

    if (value == NULL || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (value->wire_size > sizeof(bytes)) {
        return fail(MSCPD_WIRE_INVALID, sizeof(bytes), error);
    }
    if (value->is_attention) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    status = validate_message_shape(
        value->header.opcode,
        value->is_end,
        value->header.modifier_status,
        value->wire_size,
        NULL,
        error
    );
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (!value->is_end && value->header.flags != 0U) {
        return fail(MSCPD_WIRE_INVALID, 9U, error);
    }
    if ((value->header.opcode == 0x20U || value->header.opcode == 0x21U
            || value->header.opcode == 0x22U || value->header.opcode == 0x12U)
        != value->has_transfer) {
        return fail(MSCPD_WIRE_INVALID, 12U, error);
    }
    if ((value->header.opcode == 0x04U) != value->has_stcon) {
        return fail(MSCPD_WIRE_INVALID, 12U, error);
    }
    if ((value->header.opcode == 0x09U || value->header.opcode == 0x0aU
            || (value->header.opcode == 0x03U && value->is_end))
        != value->has_unit_characteristics) {
        return fail(MSCPD_WIRE_INVALID, 12U, error);
    }
    if (output.size < value->wire_size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(bytes, 0, sizeof(bytes));
    (void)mscpd_wire_write_le32(temporary, 0U, value->header.command_reference);
    (void)mscpd_wire_write_le16(temporary, 4U, value->header.unit);
    (void)mscpd_wire_write_le16(temporary, 6U, value->header.sequence_number);
    bytes[8] = value->header.opcode | (value->is_end ? UINT8_C(0x80) : UINT8_C(0x00));
    bytes[9] = value->header.flags;
    (void)mscpd_wire_write_le16(temporary, 10U, value->header.modifier_status);
    if (value->has_transfer) {
        (void)mscpd_wire_write_le32(temporary, 12U, value->transfer.byte_count);
        (void)mscpd_wire_write_le32(temporary, 16U, value->transfer.buffer_offset);
        (void)mscpd_wire_write_le32(temporary, 20U, value->transfer.buffer_name);
        (void)mscpd_wire_write_le32(temporary, 24U, value->transfer.remote_connection);
        (void)mscpd_wire_write_le32(temporary, 28U, value->transfer.logical_block);
    }
    if (value->has_stcon) {
        (void)mscpd_wire_write_le16(temporary, 12U, value->stcon.version);
        (void)mscpd_wire_write_le16(temporary, 14U, value->stcon.controller_flags);
        (void)mscpd_wire_write_le16(temporary, 16U, value->stcon.timeout);
        bytes[18] = value->stcon.software_revision;
        bytes[19] = value->stcon.hardware_revision;
        (void)mscpd_wire_write_le64(temporary, 20U, value->stcon.identifier_or_time);
    }
    if (value->has_unit_characteristics) {
        (void)mscpd_wire_write_le16(temporary, 12U, value->unit_characteristics.multiple_unit);
        (void)mscpd_wire_write_le16(temporary, 14U, value->unit_characteristics.unit_flags);
        (void)mscpd_wire_write_le16(temporary, 16U, value->unit_characteristics.tape_characteristics);
        (void)mscpd_wire_write_le64(temporary, 20U, value->unit_characteristics.unit_identifier);
        (void)mscpd_wire_write_le32(temporary, 28U, value->unit_characteristics.media_identifier);
        (void)mscpd_wire_write_le16(temporary, 32U, value->unit_characteristics.shadow_unit);
        (void)mscpd_wire_write_le16(temporary, 34U, value->unit_characteristics.copy_shadow_status);
        if (value->header.opcode == 0x03U && value->is_end) {
            (void)mscpd_wire_write_le16(temporary, 36U, value->unit_characteristics.track);
            (void)mscpd_wire_write_le16(temporary, 38U, value->unit_characteristics.group);
            (void)mscpd_wire_write_le16(temporary, 40U, value->unit_characteristics.cylinder);
            bytes[42] = value->unit_characteristics.software_revision;
            bytes[43] = value->unit_characteristics.hardware_revision;
            (void)mscpd_wire_write_le16(temporary, 44U, value->unit_characteristics.replacement_table_size);
            bytes[46] = value->unit_characteristics.replacement_blocks_per_track;
            bytes[47] = value->unit_characteristics.replacement_table_copies;
            (void)mscpd_wire_write_le16(temporary, 48U, value->unit_characteristics.load_available);
        } else if (value->is_end) {
            (void)mscpd_wire_write_le32(temporary, 36U, value->unit_characteristics.unit_size);
            (void)mscpd_wire_write_le32(temporary, 40U, value->unit_characteristics.volume_serial);
        }
    }
    memcpy(output.data, bytes, value->wire_size);
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_mscp_encode_compare_log(
    const struct mscpd_mscp_compare_log *log, bool sequence_reset,
    struct mscpd_mut_span output, size_t *written, struct mscpd_wire_error *error)
{
    if (written == NULL || log == NULL || !log->attempt || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    bool disk_format = log->lbn <= UINT32_C(0x0fffffff);
    size_t size = disk_format ? 44U : 28U;
    if (output.size < size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(output.data, 0, size);
    (void)mscpd_wire_write_le32(output, 0U, log->command_reference);
    (void)mscpd_wire_write_le16(output, 6U, log->sequence);
    output.data[9] = (uint8_t)((log->continuing ? MSCPD_MSCP_LF_CONT : 0U)
        | (sequence_reset ? MSCPD_MSCP_LF_SQNRS : 0U));
    (void)mscpd_wire_write_le16(output, 10U, 7U); /* Compare Error, table B-4. */
    (void)mscpd_wire_write_le64(output, 12U, log->controller_id);
    output.data[20] = log->controller_software;
    output.data[21] = log->controller_hardware;
    if (disk_format) {
        /* Disk Transfer Errors, section 5.9.5. Header code is a 28-bit LBN. */
        output.data[8] = 2U;
        (void)mscpd_wire_write_le16(output, 4U, log->unit);
        (void)mscpd_wire_write_le16(output, 22U, log->multiunit);
        (void)mscpd_wire_write_le64(output, 24U, log->unit_id);
        output.data[32] = log->unit_software;
        output.data[35] = log->attempt;
        (void)mscpd_wire_write_le32(output, 36U, log->volume_serial);
        (void)mscpd_wire_write_le32(output, 40U, log->lbn);
    } else {
        /* Controller Errors, section 5.9.3. The controller-dependent tail
         * identifies the unit and full LBN of its failed verification. */
        (void)mscpd_wire_write_le16(output, 22U, log->unit);
        (void)mscpd_wire_write_le32(output, 24U, log->lbn);
    }
    *written = size;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

const char *mscpd_mscp_opcode_name(uint8_t opcode)
{
    switch (opcode) {
    case 0x01U: return "ABORT";
    case 0x02U: return "GTCMD";
    case 0x03U: return "GTUNT";
    case 0x04U: return "STCON";
    case 0x07U: return "GTUNM";
    case 0x08U: return "AVAIL";
    case 0x09U: return "ONLIN";
    case 0x0aU: return "STUNT";
    case 0x0bU: return "DTACP";
    case 0x10U: return "ACCESS";
    case 0x11U: return "CMPCD";
    case 0x12U: return "ERASE";
    case 0x13U: return "FLUSH";
    case 0x14U: return "REPLC";
    case 0x19U: return "WRHIM";
    case 0x20U: return "COMP";
    case 0x21U: return "READ";
    case 0x22U: return "WRITE";
    case 0x30U: return "TERCO";
    default: return "UNKNOWN";
    }
}
