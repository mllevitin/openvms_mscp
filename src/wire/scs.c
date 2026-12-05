/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/scs.h"

#include <string.h>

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

static enum mscpd_wire_status validate_scs_length(
    uint16_t type,
    uint16_t length,
    struct mscpd_wire_error *error
)
{
    uint16_t expected;

    switch (type) {
    case MSCPD_SCS_CON_REQ:
    case MSCPD_SCS_ACCP_REQ:
        expected = 66U;
        break;
    case MSCPD_SCS_CON_RSP:
        expected = 22U;
        break;
    case MSCPD_SCS_ACCP_RSP:
    case MSCPD_SCS_REJ_REQ:
    case MSCPD_SCS_DISC_REQ:
        expected = 18U;
        break;
    case MSCPD_SCS_REJ_RSP:
    case MSCPD_SCS_DISC_RSP:
    case MSCPD_SCS_CR_REQ:
    case MSCPD_SCS_CR_RSP:
        expected = 14U;
        break;
    case MSCPD_SCS_APPL_MSG:
    case MSCPD_SCS_APPL_DG:
        if (length < 14U) {
            return fail(MSCPD_WIRE_INVALID, 0U, error);
        }
        return MSCPD_WIRE_OK;
    default:
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    if (length != expected) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_ppd_decode_start(
    struct mscpd_span input,
    struct mscpd_ppd_start *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_ppd_start temporary;
    uint16_t length;

    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_PPD_START_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    if (input.size != MSCPD_PPD_START_SIZE) {
        return fail(MSCPD_WIRE_INVALID, MSCPD_PPD_START_SIZE, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    (void)mscpd_wire_read_le16(input, 0U, &length);
    (void)mscpd_wire_read_le16(input, 2U, &temporary.type);
    if (length != 62U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (temporary.type != MSCPD_PPD_START && temporary.type != MSCPD_PPD_STACK) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 2U, error);
    }
    if (input.data[11] != 0U) {
        return fail(MSCPD_WIRE_INVALID, 11U, error);
    }
    memcpy(temporary.system_id, input.data + 4U, sizeof(temporary.system_id));
    temporary.protocol = input.data[10];
    (void)mscpd_wire_read_le16(input, 12U, &temporary.max_datagram);
    (void)mscpd_wire_read_le16(input, 14U, &temporary.max_message);
    memcpy(temporary.software_type, input.data + 16U, sizeof(temporary.software_type));
    memcpy(temporary.software_version, input.data + 20U, sizeof(temporary.software_version));
    (void)mscpd_wire_read_le64(input, 24U, &temporary.software_incarnation);
    memcpy(temporary.hardware_type, input.data + 32U, sizeof(temporary.hardware_type));
    memcpy(temporary.hardware_version, input.data + 36U, sizeof(temporary.hardware_version));
    memcpy(temporary.node_name, input.data + 48U, sizeof(temporary.node_name));
    (void)mscpd_wire_read_le64(input, 56U, &temporary.current_time);
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_ppd_encode_start(
    const struct mscpd_ppd_start *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_PPD_START_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};

    if (value == NULL || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (value->type != MSCPD_PPD_START && value->type != MSCPD_PPD_STACK) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 2U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(bytes, 0, sizeof(bytes));
    (void)mscpd_wire_write_le16(temporary, 0U, 62U);
    (void)mscpd_wire_write_le16(temporary, 2U, value->type);
    memcpy(bytes + 4U, value->system_id, sizeof(value->system_id));
    bytes[10] = value->protocol;
    (void)mscpd_wire_write_le16(temporary, 12U, value->max_datagram);
    (void)mscpd_wire_write_le16(temporary, 14U, value->max_message);
    memcpy(bytes + 16U, value->software_type, sizeof(value->software_type));
    memcpy(bytes + 20U, value->software_version, sizeof(value->software_version));
    (void)mscpd_wire_write_le64(temporary, 24U, value->software_incarnation);
    memcpy(bytes + 32U, value->hardware_type, sizeof(value->hardware_type));
    memcpy(bytes + 36U, value->hardware_version, sizeof(value->hardware_version));
    memcpy(bytes + 48U, value->node_name, sizeof(value->node_name));
    (void)mscpd_wire_write_le64(temporary, 56U, value->current_time);
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_ppd_decode_ack(
    struct mscpd_span input,
    struct mscpd_wire_error *error
)
{
    uint16_t length;
    uint16_t type;

    if (input.data == NULL && input.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < 4U) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    if (input.size != 4U) {
        return fail(MSCPD_WIRE_INVALID, 4U, error);
    }
    (void)mscpd_wire_read_le16(input, 0U, &length);
    (void)mscpd_wire_read_le16(input, 2U, &type);
    if (length != 2U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (type != MSCPD_PPD_ACK) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 2U, error);
    }
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_ppd_encode_ack(
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[4];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};

    if (output.data == NULL && output.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    (void)mscpd_wire_write_le16(temporary, 0U, 2U);
    (void)mscpd_wire_write_le16(temporary, 2U, MSCPD_PPD_ACK);
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_decode_message(
    struct mscpd_span input,
    struct mscpd_scs_message *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_message temporary;
    size_t wire_size;
    enum mscpd_wire_status status;

    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_SCS_HEADER_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    (void)mscpd_wire_read_le16(input, 0U, &temporary.length);
    (void)mscpd_wire_read_le16(input, 2U, &temporary.ppd_type);
    (void)mscpd_wire_read_le16(input, 4U, &temporary.type);
    (void)mscpd_wire_read_le16(input, 6U, &temporary.credit);
    (void)mscpd_wire_read_le32(input, 8U, &temporary.destination_connection);
    (void)mscpd_wire_read_le32(input, 12U, &temporary.source_connection);
    if (temporary.ppd_type != (temporary.type == MSCPD_SCS_APPL_DG
            ? MSCPD_PPD_SCS_DG : MSCPD_PPD_SCS_MSG)) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 2U, error);
    }
    status = validate_scs_length(temporary.type, temporary.length, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (!mscpd_checked_add_size(2U, temporary.length, &wire_size)) {
        return fail(MSCPD_WIRE_OVERFLOW, 0U, error);
    }
    if (wire_size > input.size) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    temporary.body.data = input.data + MSCPD_SCS_HEADER_SIZE;
    temporary.body.size = (size_t)temporary.length - 14U;
    temporary.wire_size = wire_size;
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_encode_message(
    const struct mscpd_scs_message *value,
    struct mscpd_span body,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t header[MSCPD_SCS_HEADER_SIZE];
    struct mscpd_mut_span header_span = {header, sizeof(header)};
    size_t body_length;
    size_t wire_size;
    enum mscpd_wire_status status;

    if (value == NULL || (body.data == NULL && body.size != 0U)
        || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (!mscpd_checked_add_size(14U, body.size, &body_length)
        || body_length > UINT16_MAX) {
        return fail(MSCPD_WIRE_OVERFLOW, 0U, error);
    }
    if (value->length != (uint16_t)body_length) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    status = validate_scs_length(value->type, value->length, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (value->ppd_type != (value->type == MSCPD_SCS_APPL_DG
            ? MSCPD_PPD_SCS_DG : MSCPD_PPD_SCS_MSG)) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 2U, error);
    }
    if (!mscpd_checked_add_size(MSCPD_SCS_HEADER_SIZE, body.size, &wire_size)) {
        return fail(MSCPD_WIRE_OVERFLOW, 0U, error);
    }
    if (output.size < wire_size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(header, 0, sizeof(header));
    (void)mscpd_wire_write_le16(header_span, 0U, value->length);
    (void)mscpd_wire_write_le16(header_span, 2U, value->ppd_type);
    (void)mscpd_wire_write_le16(header_span, 4U, value->type);
    (void)mscpd_wire_write_le16(header_span, 6U, value->credit);
    (void)mscpd_wire_write_le32(header_span, 8U, value->destination_connection);
    (void)mscpd_wire_write_le32(header_span, 12U, value->source_connection);
    if (body.size != 0U) {
        memmove(output.data + MSCPD_SCS_HEADER_SIZE, body.data, body.size);
    }
    memcpy(output.data, header, sizeof(header));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_decode_connect(
    struct mscpd_span input,
    struct mscpd_scs_connect *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_connect temporary;
    enum mscpd_wire_status status;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    status = mscpd_scs_decode_message(input, &temporary.common, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (temporary.common.type != MSCPD_SCS_CON_REQ
        && temporary.common.type != MSCPD_SCS_ACCP_REQ) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    (void)mscpd_wire_read_le16(input, 16U, &temporary.minimum_credit);
    (void)mscpd_wire_read_le16(input, 18U, &temporary.status);
    memcpy(temporary.destination_process, input.data + 20U, sizeof(temporary.destination_process));
    memcpy(temporary.source_process, input.data + 36U, sizeof(temporary.source_process));
    memcpy(temporary.connection_data, input.data + 52U, sizeof(temporary.connection_data));
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_encode_connect(
    const struct mscpd_scs_connect *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t body[52];
    struct mscpd_mut_span body_output = {body, sizeof(body)};
    struct mscpd_span body_input = {body, sizeof(body)};

    if (value == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (value->common.type != MSCPD_SCS_CON_REQ
        && value->common.type != MSCPD_SCS_ACCP_REQ) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    memset(body, 0, sizeof(body));
    (void)mscpd_wire_write_le16(body_output, 0U, value->minimum_credit);
    (void)mscpd_wire_write_le16(body_output, 2U, value->status);
    memcpy(body + 4U, value->destination_process, sizeof(value->destination_process));
    memcpy(body + 20U, value->source_process, sizeof(value->source_process));
    memcpy(body + 36U, value->connection_data, sizeof(value->connection_data));
    return mscpd_scs_encode_message(&value->common, body_input, output, error);
}

static bool control_body_size(uint16_t type, size_t *result)
{
    switch (type) {
    case MSCPD_SCS_CON_RSP:
        *result = 8U;
        return true;
    case MSCPD_SCS_ACCP_RSP:
    case MSCPD_SCS_REJ_REQ:
    case MSCPD_SCS_DISC_REQ:
        *result = 4U;
        return true;
    case MSCPD_SCS_REJ_RSP:
    case MSCPD_SCS_DISC_RSP:
    case MSCPD_SCS_CR_REQ:
    case MSCPD_SCS_CR_RSP:
        *result = 0U;
        return true;
    default:
        return false;
    }
}

enum mscpd_wire_status mscpd_scs_decode_control(
    struct mscpd_span input,
    struct mscpd_scs_control *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_control temporary;
    enum mscpd_wire_status status;
    size_t body_size;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    status = mscpd_scs_decode_message(input, &temporary.common, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (!control_body_size(temporary.common.type, &body_size)) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    if (body_size >= 4U) {
        (void)mscpd_wire_read_le16(input, 16U, &temporary.minimum_credit);
        (void)mscpd_wire_read_le16(input, 18U, &temporary.status);
    }
    if (body_size == 8U) {
        (void)mscpd_wire_read_le32(input, 20U, &temporary.response);
    }
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_encode_control(
    const struct mscpd_scs_control *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t body[8];
    struct mscpd_mut_span body_output = {body, sizeof(body)};
    struct mscpd_span body_input;
    size_t body_size;

    if (value == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (!control_body_size(value->common.type, &body_size)) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    memset(body, 0, sizeof(body));
    if (body_size >= 4U) {
        (void)mscpd_wire_write_le16(body_output, 0U, value->minimum_credit);
        (void)mscpd_wire_write_le16(body_output, 2U, value->status);
    }
    if (body_size == 8U) {
        (void)mscpd_wire_write_le32(body_output, 4U, value->response);
    }
    body_input.data = body;
    body_input.size = body_size;
    return mscpd_scs_encode_message(&value->common, body_input, output, error);
}

enum mscpd_wire_status mscpd_scs_decode_block_descriptor(
    struct mscpd_span input,
    struct mscpd_scs_block_descriptor *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_block_descriptor temporary;

    if (result == NULL || (input.data == NULL && input.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    (void)mscpd_wire_read_le32(input, 0U, &temporary.local_connection);
    (void)mscpd_wire_read_le32(input, 4U, &temporary.response_id);
    (void)mscpd_wire_read_le32(input, 8U, &temporary.transfer_length);
    (void)mscpd_wire_read_le32(input, 12U, &temporary.send_name);
    (void)mscpd_wire_read_le32(input, 16U, &temporary.send_offset);
    (void)mscpd_wire_read_le32(input, 20U, &temporary.receive_name);
    (void)mscpd_wire_read_le32(input, 24U, &temporary.receive_offset);
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_encode_block_descriptor(
    const struct mscpd_scs_block_descriptor *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};

    if (value == NULL || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    (void)mscpd_wire_write_le32(temporary, 0U, value->local_connection);
    (void)mscpd_wire_write_le32(temporary, 4U, value->response_id);
    (void)mscpd_wire_write_le32(temporary, 8U, value->transfer_length);
    (void)mscpd_wire_write_le32(temporary, 12U, value->send_name);
    (void)mscpd_wire_write_le32(temporary, 16U, value->send_offset);
    (void)mscpd_wire_write_le32(temporary, 20U, value->receive_name);
    (void)mscpd_wire_write_le32(temporary, 24U, value->receive_offset);
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_decode_block_lp(
    struct mscpd_span input,
    struct mscpd_scs_block_lp *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_block_lp temporary;
    struct mscpd_span descriptor;
    enum mscpd_wire_status status;
    size_t data_offset;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    status = mscpd_scs_decode_message(input, &temporary.message, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (temporary.message.type != MSCPD_SCS_APPL_MSG) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 4U, error);
    }
    temporary.descriptor_offset = temporary.message.wire_size;
    if (!mscpd_checked_add_size(
            temporary.descriptor_offset,
            MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE,
            &data_offset)) {
        return fail(MSCPD_WIRE_OVERFLOW, temporary.descriptor_offset, error);
    }
    if (data_offset > input.size) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    descriptor.data = input.data + temporary.descriptor_offset;
    descriptor.size = input.size - temporary.descriptor_offset;
    status = mscpd_scs_decode_block_descriptor(descriptor, &temporary.descriptor, error);
    if (status != MSCPD_WIRE_OK) {
        if (error != NULL) {
            error->offset += temporary.descriptor_offset;
        }
        return status;
    }
    temporary.data.data = input.data + data_offset;
    temporary.data.size = input.size - data_offset;
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

const char *mscpd_scs_type_name(uint16_t type)
{
    static const char *const names[] = {
        "CON_REQ", "CON_RSP", "ACCP_REQ", "ACCP_RSP", "REJ_REQ", "REJ_RSP",
        "DISC_REQ", "DISC_RSP", "CR_REQ", "CR_RSP", "APPL_MSG", "APPL_DG"
    };
    if (type >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[type];
}
