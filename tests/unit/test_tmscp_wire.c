/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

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

static void test_stcon(void)
{
    static const uint8_t vax_v73_stcon[36] = {
        0x05U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x04U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0xd0U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x08U, 0x07U, 0x06U, 0x05U,
        0x04U, 0x03U, 0x02U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    struct mscpd_tmscp_message message;
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t unaligned[MSCPD_TMSCP_MAX_MESSAGE_SIZE + 1U];
    uint8_t *bytes = &unaligned[1];

    memset(&message, 0, sizeof(message));
    memset(unaligned, 0xa5, sizeof(unaligned));
    message.header.command_reference = UINT32_C(0x12345678);
    message.header.unit = UINT16_C(0x4000);
    message.header.sequence_number = UINT16_C(0x89ab);
    message.header.opcode = 0x04U;
    message.header.modifier_status = UINT16_C(0x1357);
    message.has_stcon = true;
    message.stcon.version = UINT16_C(0x2468);
    message.stcon.controller_flags = UINT16_C(0xabcd);
    message.stcon.timeout = UINT16_C(0x1122);
    message.stcon.software_revision = 0x33U;
    message.stcon.hardware_revision = 0x44U;
    message.stcon.identifier_or_time = UINT64_C(0x0102030405060708);
    message.stcon.maximum_byte_count = UINT32_C(0x55667788);
    message.wire_size = 32U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, 32U}, &error) == MSCPD_WIRE_OK);
    CHECK(bytes[0] == 0x78U && bytes[3] == 0x12U);
    CHECK(bytes[20] == 0x08U && bytes[27] == 0x01U);
    CHECK(bytes[28] == 0x88U && bytes[31] == 0x55U);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 32U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.has_stcon && !decoded.is_end);
    CHECK(decoded.stcon.maximum_byte_count == UINT32_C(0x55667788));
    CHECK(decoded.stcon.identifier_or_time == UINT64_C(0x0102030405060708));
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 31U},
        &decoded, &error) == MSCPD_WIRE_TRUNCATED);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 33U},
        &decoded, &error) == MSCPD_WIRE_INVALID);

    /* A synthetic command with four zero bytes after the body. */
    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){vax_v73_stcon, sizeof(vax_v73_stcon)},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.header.opcode == 0x04U && decoded.wire_size == 36U);
    CHECK(decoded.stcon.controller_flags == UINT16_C(0x00d0));
    memcpy(bytes, vax_v73_stcon, sizeof(vax_v73_stcon));
    bytes[35] = 1U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 36U},
        &decoded, &error) == MSCPD_WIRE_INVALID);

    message.wire_size = 36U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(unaligned) - 1U}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[32] == 0U && bytes[33] == 0U
        && bytes[34] == 0U && bytes[35] == 0U);
}

static void test_gtunt_no_media_end(void)
{
    struct mscpd_tmscp_message message;
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_TMSCP_MAX_MESSAGE_SIZE];

    memset(&message, 0, sizeof(message));
    message.header.command_reference = 7U;
    message.header.unit = 6U;
    message.header.sequence_number = 9U;
    message.header.opcode = 0x03U;
    message.header.modifier_status = UINT16_C(0x0403);
    message.is_end = true;
    message.has_unit_characteristics = true;
    message.unit_characteristics.multiple_unit = UINT16_C(0x4006);
    message.unit_characteristics.unit_flags = UINT16_C(0x2000);
    message.unit_characteristics.tape_characteristics = UINT16_C(1);
    message.unit_characteristics.unit_identifier =
        UINT64_C(0x123456789abcdef0);
    message.unit_characteristics.media_identifier = UINT32_C(0x4c544f34);
    message.unit_characteristics.format = UINT16_C(0x0501);
    message.unit_characteristics.speed = UINT16_C(120);
    message.unit_characteristics.format_menu = UINT16_C(0x0503);
    message.unit_characteristics.free_capacity = 0U;
    message.wire_size = 44U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[8] == 0x83U);
    CHECK(bytes[10] == 0x03U && bytes[11] == 0x04U);
    CHECK(bytes[36] == 0x03U && bytes[37] == 0x05U);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 44U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.is_end && decoded.has_unit_characteristics);
    CHECK(decoded.unit_characteristics.unit_identifier
        == UINT64_C(0x123456789abcdef0));
    CHECK(decoded.unit_characteristics.format_menu == UINT16_C(0x0503));
}

static void test_gtcmd_progress(void)
{
    struct mscpd_tmscp_message message;
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_TMSCP_MAX_MESSAGE_SIZE];

    memset(&message, 0, sizeof(message));
    message.header.command_reference = UINT32_C(0x01020304);
    message.header.unit = UINT16_C(0x4006);
    message.header.opcode = 0x02U;
    message.has_command_status = true;
    message.command_status.outstanding_reference = UINT32_C(0xa1b2c3d4);
    message.wire_size = 16U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[12] == 0xd4U && bytes[15] == 0xa1U);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 16U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.has_command_status && !decoded.is_end);
    CHECK(decoded.command_status.outstanding_reference
        == UINT32_C(0xa1b2c3d4));
    CHECK(decoded.command_status.command_status == 0U);

    message.is_end = true;
    message.header.modifier_status = 0U;
    message.command_status.command_status = UINT32_C(0xfffffffe);
    message.wire_size = 20U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[16] == 0xfeU && bytes[19] == 0xffU);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 20U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.is_end && decoded.has_command_status);
    CHECK(decoded.command_status.command_status == UINT32_C(0xfffffffe));
}

static void test_alpha_v84_gtunt_command(void)
{
    static const uint8_t alpha_v84_gtunt[28] = {
        0x08U, 0x00U, 0x51U, 0x58U, 0x01U, 0x00U, 0x00U, 0x00U,
        0x03U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    struct mscpd_tmscp_message message;
    struct mscpd_wire_error error;
    uint8_t bytes[sizeof(alpha_v84_gtunt)];

    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){alpha_v84_gtunt, sizeof(alpha_v84_gtunt)},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.command_reference == UINT32_C(0x58510008));
    CHECK(message.header.unit == 1U);
    CHECK(message.header.opcode == 0x03U);
    CHECK(message.header.modifier_status == 1U);
    CHECK(message.wire_size == sizeof(alpha_v84_gtunt));

    memcpy(bytes, alpha_v84_gtunt, sizeof(bytes));
    bytes[27] = 1U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, sizeof(bytes)},
        &message, &error) == MSCPD_WIRE_INVALID);

    memset(&message, 0, sizeof(message));
    message.header.command_reference = UINT32_C(0x58510008);
    message.header.unit = 1U;
    message.header.opcode = 0x03U;
    message.header.modifier_status = 1U;
    message.wire_size = sizeof(bytes);
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(memcmp(bytes, alpha_v84_gtunt, sizeof(bytes)) == 0);
}

static void test_gtunm_end(void)
{
    struct mscpd_tmscp_message message;
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_TMSCP_MAX_MESSAGE_SIZE];

    memset(&message, 0, sizeof(message));
    message.header.command_reference = UINT32_C(0x01020304);
    message.header.unit = UINT16_C(0x4006);
    message.header.opcode = 0x07U;
    message.is_end = true;
    message.has_unit_name = true;
    message.unit_name.length = 5U;
    memcpy(message.unit_name.name, "MKX00", 5U);
    message.wire_size = 44U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[8] == 0x87U);
    CHECK(bytes[12] == 5U && bytes[13] == 0U);
    CHECK(memcmp(bytes + 16U, "MKX00", 5U) == 0);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 44U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.has_unit_name && !decoded.has_unit_characteristics);
    CHECK(decoded.unit_name.length == 5U);
    CHECK(memcmp(decoded.unit_name.name, "MKX00", 5U) == 0);

    bytes[12] = 29U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 44U},
        &decoded, &error) == MSCPD_WIRE_INVALID);
}

static void test_vax_v73_gtunt_command(void)
{
    static const uint8_t vax_v73_gtunt[36] = {
        0x0eU, 0x00U, 0x92U, 0x23U, 0x01U, 0x00U, 0x00U, 0x00U,
        0x03U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    struct mscpd_tmscp_message message;
    struct mscpd_wire_error error;
    uint8_t bytes[sizeof(vax_v73_gtunt)];

    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){vax_v73_gtunt, sizeof(vax_v73_gtunt)},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.command_reference == UINT32_C(0x2392000e));
    CHECK(message.header.unit == 1U);
    CHECK(message.header.modifier_status == 1U);
    CHECK(message.wire_size == sizeof(vax_v73_gtunt));

    memcpy(bytes, vax_v73_gtunt, sizeof(bytes));
    bytes[35] = 1U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, sizeof(bytes)},
        &message, &error) == MSCPD_WIRE_INVALID);

    memset(&message, 0, sizeof(message));
    message.header.command_reference = UINT32_C(0x2392000e);
    message.header.unit = 1U;
    message.header.opcode = 0x03U;
    message.header.modifier_status = 1U;
    message.wire_size = sizeof(bytes);
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(memcmp(bytes, vax_v73_gtunt, sizeof(bytes)) == 0);
}

static void test_transfer_and_reposition(void)
{
    struct mscpd_tmscp_message message;
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_TMSCP_MAX_MESSAGE_SIZE];

    memset(&message, 0, sizeof(message));
    message.header.opcode = 0x21U;
    message.has_transfer = true;
    message.transfer.byte_count = UINT32_C(65536);
    message.transfer.buffer_offset = UINT32_C(0x10203040);
    message.transfer.buffer_name = UINT32_C(0x50607080);
    message.transfer.remote_connection = UINT32_C(0x90a0b0c0);
    message.wire_size = 28U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 28U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.transfer.byte_count == UINT32_C(65536));
    CHECK(decoded.transfer.remote_connection == UINT32_C(0x90a0b0c0));
    message.is_end = true;
    message.transfer.position = UINT32_C(0x11223344);
    message.transfer.tape_record = 77U;
    message.wire_size = 36U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 36U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.transfer.position == UINT32_C(0x11223344));
    CHECK(decoded.transfer.tape_record == 77U);

    memset(&message, 0, sizeof(message));
    message.header.opcode = 0x25U;
    message.has_reposition = true;
    message.reposition.record_count = UINT32_C(23);
    message.reposition.tape_mark_count = UINT32_C(4);
    message.wire_size = 20U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 20U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.has_reposition);
    CHECK(decoded.reposition.record_count == 23U);
    CHECK(decoded.reposition.tape_mark_count == 4U);

    memset(&message, 0, sizeof(message));
    message.header.opcode = 0x24U;
    message.is_end = true;
    message.transfer.position = UINT32_C(0x55667788);
    message.wire_size = 32U;
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 32U},
        &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.transfer.position == UINT32_C(0x55667788));
}

static void test_vax_v73_display_and_padded_commands(void)
{
    static const uint8_t display_command[36] = {
        0x0dU, 0x00U, 0x66U, 0xf8U, 0x01U, 0x40U, 0x00U, 0x00U,
        0x06U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U,
        0x04U, 'T', 'E', 'S', 'T', 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    static const uint8_t online_command[36] = {
        0x0dU, 0x00U, 0x59U, 0xf8U, 0x01U, 0x40U, 0x00U, 0x00U,
        0x09U, 0x00U, 0x20U, 0x20U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x02U, 0x1cU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U
    };
    struct mscpd_tmscp_message message;
    struct mscpd_wire_error error;
    uint8_t bytes[36];

    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){display_command, sizeof(display_command)},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.has_display && message.display.item == 1U);
    CHECK(message.display.mode == 1U);
    CHECK(memcmp(message.display.text, "\004TEST", 5U) == 0);
    message.is_end = true;
    message.header.modifier_status = UINT16_C(0x0801);
    CHECK(mscpd_tmscp_encode(&message,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(bytes[8] == UINT8_C(0x86));
    CHECK(memcmp(bytes + 12U, display_command + 12U, 24U) == 0);

    CHECK(mscpd_tmscp_decode(
        (struct mscpd_span){online_command, sizeof(online_command)},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.has_unit_characteristics);
    CHECK(message.unit_characteristics.tape_characteristics
        == UINT16_C(0x1c02));
    CHECK(message.unit_characteristics.reserved == UINT16_C(0x0800));
}

static void test_rejections(void)
{
    struct mscpd_tmscp_message decoded;
    struct mscpd_wire_error error;
    uint8_t bytes[45U];

    memset(bytes, 0, sizeof(bytes));
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 11U},
        &decoded, &error) == MSCPD_WIRE_TRUNCATED);
    bytes[8] = 0x3fU;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 12U},
        &decoded, &error) == MSCPD_WIRE_UNSUPPORTED);
    bytes[8] = 0x43U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 44U},
        &decoded, &error) == MSCPD_WIRE_UNSUPPORTED);
    bytes[8] = 0x03U;
    bytes[9] = 1U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 12U},
        &decoded, &error) == MSCPD_WIRE_INVALID);
    bytes[9] = 0U;
    CHECK(mscpd_tmscp_decode((struct mscpd_span){bytes, 45U},
        &decoded, &error) == MSCPD_WIRE_INVALID);
}

int main(void)
{
    test_stcon();
    test_gtcmd_progress();
    test_gtunt_no_media_end();
    test_alpha_v84_gtunt_command();
    test_gtunm_end();
    test_vax_v73_gtunt_command();
    test_transfer_and_reposition();
    test_vax_v73_display_and_padded_commands();
    test_rejections();
    (void)printf("tmscp/wire: %u checks, %u failures\n", checks, failures);
    return failures == 0U ? 0 : 1;
}
