/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/nisca.h"

#include <string.h>

#define CC_FLAG_MASK UINT8_C(0xf0)
#define CC_FLAG_FORMAT UINT8_C(0x80)
#define TR_FLAG_EXTENSION UINT8_C(0x40)
#define TR_FLAG_ACK UINT8_C(0x08)
#define TR_FLAG_SEQUENCE UINT8_C(0x02)
#define TR_FLAG_DATA UINT8_C(0x01)
#define TR_EXTENSION_COMPRESSION UINT16_C(0x0002)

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

static enum mscpd_wire_status require_size(
    struct mscpd_span input,
    size_t size,
    struct mscpd_wire_error *error
)
{
    if (input.data == NULL && input.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < size) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    return MSCPD_WIRE_OK;
}

static enum mscpd_wire_status validate_cc15(
    const struct mscpd_nisca_cc15 *value,
    bool receive,
    struct mscpd_wire_error *error
)
{
    if (value == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (value->type > MSCPD_CC_SOLICIT_SRV) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 0U, error);
    }
    if ((value->flags & (uint8_t)~CC_FLAG_MASK) != 0U
        || (value->flags & CC_FLAG_FORMAT) == 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    /* CC 1.6 has the same 104-byte prefix; transmit profile is 1.5. */
    if (value->major != 1U
        || (value->minor != 5U && !(receive && value->minor == 6U))
        || value->eco != 0U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 6U, error);
    }
    if (value->size_probe_pad_length != 0U && value->type != MSCPD_CC_VERF) {
        return fail(MSCPD_WIRE_INVALID, MSCPD_NISCA_CC15_SIZE, error);
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_nisca_decode_envelope(
    struct mscpd_span frame,
    struct mscpd_nisca_envelope *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_nisca_envelope temporary;
    struct mscpd_span pdu;
    size_t pdu_end = 0U;
    uint16_t ether_type;
    enum mscpd_wire_status status;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    status = require_size(frame, MSCPD_ETHERNET_HEADER_SIZE + MSCPD_NISCA_LENGTH_SIZE, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    ether_type = (uint16_t)((uint16_t)frame.data[12] << 8U) | frame.data[13];
    if (ether_type != MSCPD_NISCA_ETHERTYPE) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 12U, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    memcpy(temporary.destination_mac, frame.data, sizeof(temporary.destination_mac));
    memcpy(temporary.source_mac, frame.data + 6U, sizeof(temporary.source_mac));
    (void)mscpd_wire_read_le16(frame, 14U, &temporary.pdu_length);
    if (temporary.pdu_length < MSCPD_NISCA_DX_SIZE + 1U) {
        return fail(MSCPD_WIRE_INVALID, 14U, error);
    }
    if (!mscpd_checked_add_size(16U, temporary.pdu_length, &pdu_end)) {
        return fail(MSCPD_WIRE_OVERFLOW, 14U, error);
    }
    if (pdu_end > frame.size) {
        return fail(MSCPD_WIRE_TRUNCATED, frame.size, error);
    }
    status = mscpd_span_slice(frame, 16U, temporary.pdu_length, &pdu);
    if (status != MSCPD_WIRE_OK) {
        return fail(status, 16U, error);
    }
    (void)mscpd_wire_read_le32(pdu, 0U, &temporary.dx.destination_low);
    (void)mscpd_wire_read_le16(pdu, 4U, &temporary.dx.destination_high);
    (void)mscpd_wire_read_le16(pdu, 6U, &temporary.dx.group);
    (void)mscpd_wire_read_le32(pdu, 8U, &temporary.dx.source_low);
    (void)mscpd_wire_read_le16(pdu, 12U, &temporary.dx.source_high);
    temporary.body.data = pdu.data + MSCPD_NISCA_DX_SIZE;
    temporary.body.size = pdu.size - MSCPD_NISCA_DX_SIZE;
    temporary.body_kind = (temporary.body.data[0] & CC_FLAG_FORMAT) != 0U
        ? MSCPD_NISCA_BODY_CC
        : MSCPD_NISCA_BODY_TR;
    temporary.pdu_end = pdu_end;
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_nisca_encode_prefix(
    const struct mscpd_nisca_envelope *value,
    size_t body_size,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_NISCA_PREFIX_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};
    size_t pdu_size;

    if (value == NULL || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (!mscpd_checked_add_size(MSCPD_NISCA_DX_SIZE, body_size, &pdu_size)
        || pdu_size > UINT16_MAX) {
        return fail(MSCPD_WIRE_OVERFLOW, 14U, error);
    }
    if (value->pdu_length != (uint16_t)pdu_size) {
        return fail(MSCPD_WIRE_INVALID, 14U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memcpy(bytes, value->destination_mac, sizeof(value->destination_mac));
    memcpy(bytes + 6U, value->source_mac, sizeof(value->source_mac));
    bytes[12] = 0x60U;
    bytes[13] = 0x07U;
    (void)mscpd_wire_write_le16(temporary, 14U, value->pdu_length);
    (void)mscpd_wire_write_le32(temporary, 16U, value->dx.destination_low);
    (void)mscpd_wire_write_le16(temporary, 20U, value->dx.destination_high);
    (void)mscpd_wire_write_le16(temporary, 22U, value->dx.group);
    (void)mscpd_wire_write_le32(temporary, 24U, value->dx.source_low);
    (void)mscpd_wire_write_le16(temporary, 28U, value->dx.source_high);
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_nisca_decode_cc15(
    struct mscpd_span body,
    struct mscpd_nisca_cc15 *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_nisca_cc15 temporary;
    enum mscpd_wire_status status;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    status = require_size(body, MSCPD_NISCA_CC15_SIZE, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (body.size - MSCPD_NISCA_CC15_SIZE > UINT16_MAX) {
        return fail(MSCPD_WIRE_OVERFLOW, MSCPD_NISCA_CC15_SIZE, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    temporary.type = body.data[0] & UINT8_C(0x0f);
    temporary.flags = body.data[0] & CC_FLAG_MASK;
    temporary.reason = body.data[1];
    (void)mscpd_wire_read_le32(body, 2U, &temporary.maintenance);
    temporary.minor = body.data[6];
    temporary.major = body.data[7];
    (void)mscpd_wire_read_le16(body, 8U, &temporary.eco);
    memcpy(temporary.node_name, body.data + 10U, sizeof(temporary.node_name));
    (void)mscpd_wire_read_le32(body, 18U, &temporary.port_functions);
    (void)mscpd_wire_read_le32(body, 22U, &temporary.station_info);
    memcpy(temporary.reset_port, body.data + 26U, sizeof(temporary.reset_port));
    if (body.data[32] != 0U) {
        return fail(MSCPD_WIRE_INVALID, 32U, error);
    }
    temporary.pipe_quota = body.data[33];
    (void)mscpd_wire_read_le16(body, 34U, &temporary.protocol_services);
    (void)mscpd_wire_read_le16(body, 36U, &temporary.remote_services);
    memcpy(temporary.authorization, body.data + 38U, sizeof(temporary.authorization));
    memcpy(temporary.service, body.data + 46U, sizeof(temporary.service));
    (void)mscpd_wire_read_le16(body, 62U, &temporary.channel_sequence);
    (void)mscpd_wire_read_le16(body, 64U, &temporary.bus_buffer_size);
    (void)mscpd_wire_read_le64(body, 66U, &temporary.transmit_time);
    memcpy(temporary.device_name, body.data + 74U, sizeof(temporary.device_name));
    memcpy(temporary.lan_address, body.data + 90U, sizeof(temporary.lan_address));
    temporary.device_type = body.data[96];
    temporary.node_hardware_type = body.data[97];
    (void)mscpd_wire_read_le16(body, 98U, &temporary.receive_cache);
    (void)mscpd_wire_read_le32(body, 100U, &temporary.load_class);
    temporary.size_probe_pad_length =
        (uint16_t)(body.size - MSCPD_NISCA_CC15_SIZE);
    status = validate_cc15(&temporary, true, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_nisca_encode_cc15(
    const struct mscpd_nisca_cc15 *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_NISCA_CC15_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};
    enum mscpd_wire_status status = validate_cc15(value, false, error);
    size_t encoded_size;

    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (output.data == NULL && output.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (!mscpd_checked_add_size(sizeof(bytes), value->size_probe_pad_length,
        &encoded_size)) {
        return fail(MSCPD_WIRE_OVERFLOW, MSCPD_NISCA_CC15_SIZE, error);
    }
    if (output.size < encoded_size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(bytes, 0, sizeof(bytes));
    bytes[0] = value->flags | value->type;
    bytes[1] = value->reason;
    (void)mscpd_wire_write_le32(temporary, 2U, value->maintenance);
    bytes[6] = value->minor;
    bytes[7] = value->major;
    (void)mscpd_wire_write_le16(temporary, 8U, value->eco);
    memcpy(bytes + 10U, value->node_name, sizeof(value->node_name));
    (void)mscpd_wire_write_le32(temporary, 18U, value->port_functions);
    (void)mscpd_wire_write_le32(temporary, 22U, value->station_info);
    memcpy(bytes + 26U, value->reset_port, sizeof(value->reset_port));
    bytes[33] = value->pipe_quota;
    (void)mscpd_wire_write_le16(temporary, 34U, value->protocol_services);
    (void)mscpd_wire_write_le16(temporary, 36U, value->remote_services);
    memcpy(bytes + 38U, value->authorization, sizeof(value->authorization));
    memcpy(bytes + 46U, value->service, sizeof(value->service));
    (void)mscpd_wire_write_le16(temporary, 62U, value->channel_sequence);
    (void)mscpd_wire_write_le16(temporary, 64U, value->bus_buffer_size);
    (void)mscpd_wire_write_le64(temporary, 66U, value->transmit_time);
    memcpy(bytes + 74U, value->device_name, sizeof(value->device_name));
    memcpy(bytes + 90U, value->lan_address, sizeof(value->lan_address));
    bytes[96] = value->device_type;
    bytes[97] = value->node_hardware_type;
    (void)mscpd_wire_write_le16(temporary, 98U, value->receive_cache);
    (void)mscpd_wire_write_le32(temporary, 100U, value->load_class);
    memcpy(output.data, bytes, sizeof(bytes));
    if (value->size_probe_pad_length != 0U) {
        memset(output.data + sizeof(bytes), 0, value->size_probe_pad_length);
    }
    return fail(MSCPD_WIRE_OK, 0U, error);
}

static enum mscpd_wire_status validate_tr15(
    const struct mscpd_nisca_tr15 *value,
    struct mscpd_wire_error *error
)
{
    if (value == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if ((value->flags & UINT8_C(0x80)) != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if ((value->flags & TR_FLAG_EXTENSION) == 0U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 0U, error);
    }
    /*
     * OpenVMS checks only the extension bits it recognizes. VAX/VMS 7.3
     * leaves unrelated bits in this word (0x0401 was observed), so unknown
     * bits are safely ignored. Compression changes the wire body and remains
     * explicitly unsupported.
 */
    if ((value->flags_extension & TR_EXTENSION_COMPRESSION) != 0U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 22U, error);
    }
    if ((value->flags & TR_FLAG_ACK) != 0U
        && value->ack_compat != (uint16_t)value->ack_sequence) {
        return fail(MSCPD_WIRE_INVALID, 2U, error);
    }
    if ((value->flags & TR_FLAG_SEQUENCE) != 0U
        && value->sequence_compat != (uint16_t)value->message_sequence) {
        return fail(MSCPD_WIRE_INVALID, 4U, error);
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_nisca_decode_tr15(
    struct mscpd_span body,
    struct mscpd_nisca_tr15 *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_nisca_tr15 temporary;
    enum mscpd_wire_status status;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    status = require_size(body, MSCPD_NISCA_TR15_SIZE, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (body.data[1] != 19U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 1U, error);
    }
    if (body.data[8] != 18U) {
        return fail(MSCPD_WIRE_UNSUPPORTED, 8U, error);
    }
    if (body.data[9] != 0U || body.data[24] != 0U) {
        return fail(MSCPD_WIRE_INVALID, body.data[9] != 0U ? 9U : 24U, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    temporary.flags = body.data[0];
    (void)mscpd_wire_read_le16(body, 2U, &temporary.ack_compat);
    (void)mscpd_wire_read_le16(body, 4U, &temporary.sequence_compat);
    (void)mscpd_wire_read_le16(body, 6U, &temporary.remote_channel_sequence);
    (void)mscpd_wire_read_le32(body, 10U, &temporary.ack_sequence);
    (void)mscpd_wire_read_le32(body, 14U, &temporary.message_sequence);
    (void)mscpd_wire_read_le32(body, 18U, &temporary.last_accepted);
    (void)mscpd_wire_read_le16(body, 22U, &temporary.flags_extension);
    temporary.ppc.data = body.data + MSCPD_NISCA_TR15_SIZE;
    temporary.ppc.size = body.size - MSCPD_NISCA_TR15_SIZE;
    status = validate_tr15(&temporary, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if ((temporary.flags & TR_FLAG_DATA) != 0U && temporary.ppc.size == 0U) {
        return fail(MSCPD_WIRE_TRUNCATED, MSCPD_NISCA_TR15_SIZE, error);
    }
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_nisca_encode_tr15(
    const struct mscpd_nisca_tr15 *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_NISCA_TR15_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};
    enum mscpd_wire_status status = validate_tr15(value, error);

    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (output.data == NULL && output.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(bytes, 0, sizeof(bytes));
    bytes[0] = value->flags;
    bytes[1] = 19U;
    (void)mscpd_wire_write_le16(temporary, 2U, value->ack_compat);
    (void)mscpd_wire_write_le16(temporary, 4U, value->sequence_compat);
    (void)mscpd_wire_write_le16(temporary, 6U, value->remote_channel_sequence);
    bytes[8] = 18U;
    (void)mscpd_wire_write_le32(temporary, 10U, value->ack_sequence);
    (void)mscpd_wire_write_le32(temporary, 14U, value->message_sequence);
    (void)mscpd_wire_write_le32(temporary, 18U, value->last_accepted);
    (void)mscpd_wire_write_le16(temporary, 22U, value->flags_extension);
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}

static bool ppc_is_descriptor_and_data(uint8_t opcode)
{
    return opcode == MSCPD_PPC_SNT_DAT || opcode == MSCPD_PPC_SNT_DAT_LP
        || opcode == MSCPD_PPC_RET_DAT || opcode == MSCPD_PPC_RET_DAT_LP
        || opcode == MSCPD_PPC_SNT_DATWM;
}

static bool ppc_is_descriptor_only(uint8_t opcode)
{
    return opcode == MSCPD_PPC_REQ_DATM || opcode == MSCPD_PPC_REQ_DAT0
        || opcode == MSCPD_PPC_REQ_DAT1 || opcode == MSCPD_PPC_REQ_DAT2;
}

static bool ppc_is_xct_id(uint8_t opcode)
{
    return opcode == MSCPD_PPC_REQ_ID || opcode == MSCPD_PPC_RET_CNFM
        || opcode == MSCPD_PPC_RET_CNF || opcode == MSCPD_PPC_RESET
        || opcode == MSCPD_PPC_START || opcode == MSCPD_PPC_RET_CNFWM;
}

static enum mscpd_wire_status validate_ppc_payload(
    uint8_t opcode,
    size_t payload_size,
    struct mscpd_wire_error *error
)
{
    size_t minimum = 0U;
    bool exact = false;

    if (opcode == MSCPD_PPC_SNT_DG) {
        minimum = 4U;
    } else if (opcode == MSCPD_PPC_SNT_SEQ) {
        minimum = 16U;
    } else if (ppc_is_descriptor_and_data(opcode)) {
        minimum = 28U;
    } else if (ppc_is_descriptor_only(opcode)) {
        minimum = 28U;
        exact = true;
    } else if (ppc_is_xct_id(opcode)) {
        minimum = 8U;
        exact = true;
    } else if (opcode == MSCPD_PPC_RET_ID) {
        minimum = 30U;
        exact = true;
    } else if (opcode == MSCPD_PPC_SNT_DATWM_LP) {
        minimum = 44U;
    } else {
        return fail(MSCPD_WIRE_UNSUPPORTED, 0U, error);
    }
    if (payload_size < minimum) {
        return fail(MSCPD_WIRE_TRUNCATED, 1U + payload_size, error);
    }
    if (exact && payload_size != minimum) {
        return fail(MSCPD_WIRE_INVALID, 1U + minimum, error);
    }
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_ppc_decode(
    struct mscpd_span input,
    struct mscpd_ppc_view *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_ppc_view temporary;
    enum mscpd_wire_status status;

    if (result == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.data == NULL && input.size != 0U) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < 1U) {
        return fail(MSCPD_WIRE_TRUNCATED, 0U, error);
    }
    temporary.opcode = input.data[0];
    temporary.payload.data = input.data + 1U;
    temporary.payload.size = input.size - 1U;
    status = validate_ppc_payload(temporary.opcode, temporary.payload.size, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_ppc_encode(
    const struct mscpd_ppc_view *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    size_t wire_size;
    enum mscpd_wire_status status;

    if (value == NULL || (value->payload.data == NULL && value->payload.size != 0U)
        || (output.data == NULL && output.size != 0U)) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    status = validate_ppc_payload(value->opcode, value->payload.size, error);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    if (!mscpd_checked_add_size(1U, value->payload.size, &wire_size)) {
        return fail(MSCPD_WIRE_OVERFLOW, 0U, error);
    }
    if (output.size < wire_size) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    if (value->payload.size != 0U) {
        memmove(output.data + 1U, value->payload.data, value->payload.size);
    }
    output.data[0] = value->opcode;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

const char *mscpd_cc_type_name(uint8_t type)
{
    static const char *const names[] = {
        "HELLO", "BYE", "CCSTART", "VERF", "VACK", "DONE", "SOLICIT_SRV"
    };
    if (type >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[type];
}

const char *mscpd_ppc_opcode_name(uint8_t opcode)
{
    static const char *const names[] = {
        "SNT_DG", "SNT_LB", "SNT_SEQ", "SNT_DATM", "SNT_DAT", "SNT_DAT_LP",
        "REQ_ID", "REQ_DATM", "REQ_DAT0", "REQ_DAT1", "REQ_DAT2", "RET_DATM",
        "RET_DAT", "RET_DAT_LP", "RET_CNFM", "RET_CNF", "RET_ID", "RET_LB",
        "RESET", "START", "SNT_DATWM", "SNT_DATWM_LP", "RET_CNFWM"
    };
    if (opcode >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[opcode];
}
