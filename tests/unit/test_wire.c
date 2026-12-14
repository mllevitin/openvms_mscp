/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/range.h"
#include "mscpd/wire/base.h"
#include "mscpd/wire/mscp.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MSCPD_FIXTURE_DIR
#define MSCPD_FIXTURE_DIR "tests/fixtures"
#endif

#define TEST_BYTES_MAX 4096U

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
    } \
} while (false)

struct test_bytes {
    uint8_t data[TEST_BYTES_MAX];
    size_t size;
};

static int hex_value(int character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

static bool load_fixture(const char *name, struct test_bytes *result)
{
    char path[1024];
    FILE *input;
    bool valid;
    int character;
    int high = -1;

    {
        int written = snprintf(path, sizeof(path), "%s/%s", MSCPD_FIXTURE_DIR, name);

        if (written < 0 || (size_t)written >= sizeof(path)) {
            return false;
        }
    }
    input = fopen(path, "rb");
    if (input == NULL) {
        return false;
    }
    result->size = 0U;
    while ((character = fgetc(input)) != EOF) {
        int value;

        if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
            continue;
        }
        value = hex_value(character);
        if (value < 0 || result->size >= sizeof(result->data)) {
            (void)fclose(input);
            return false;
        }
        if (high < 0) {
            high = value;
        } else {
            result->data[result->size] = (uint8_t)((unsigned int)high << 4U | (unsigned int)value);
            ++result->size;
            high = -1;
        }
    }
    valid = ferror(input) == 0 && high < 0;
    if (fclose(input) != 0) {
        valid = false;
    }
    if (!valid) {
        return false;
    }
    return true;
}

static struct mscpd_span span_of(const struct test_bytes *bytes)
{
    const struct mscpd_span result = {bytes->data, bytes->size};
    return result;
}

static void test_primitives(void)
{
    const uint8_t wire[] = {
        0xffU, 0x34U, 0x12U, 0xefU, 0xcdU, 0xabU, 0x89U,
        0x08U, 0x07U, 0x06U, 0x05U, 0x04U, 0x03U, 0x02U, 0x01U
    };
    struct mscpd_span input = {wire + 1U, sizeof(wire) - 1U};
    uint8_t output_bytes[15];
    struct mscpd_mut_span output = {output_bytes + 1U, sizeof(output_bytes) - 1U};
    uint16_t value16 = 0U;
    uint32_t value32 = 0U;
    uint64_t value64 = 0U;
    size_t value_size = 0U;
    size_t index;

    CHECK(mscpd_wire_read_le16(input, 0U, &value16) == MSCPD_WIRE_OK);
    CHECK(value16 == UINT16_C(0x1234));
    CHECK(mscpd_wire_read_le32(input, 2U, &value32) == MSCPD_WIRE_OK);
    CHECK(value32 == UINT32_C(0x89abcdef));
    CHECK(mscpd_wire_read_le64(input, 6U, &value64) == MSCPD_WIRE_OK);
    CHECK(value64 == UINT64_C(0x0102030405060708));
    CHECK(mscpd_wire_read_le16(input, input.size - 1U, &value16) == MSCPD_WIRE_TRUNCATED);
    CHECK(mscpd_wire_read_le32(input, input.size - 3U, &value32) == MSCPD_WIRE_TRUNCATED);
    CHECK(mscpd_wire_read_le64(input, input.size - 7U, &value64) == MSCPD_WIRE_TRUNCATED);

    memset(output_bytes, 0xa5, sizeof(output_bytes));
    CHECK(mscpd_wire_write_le16(output, 0U, UINT16_C(0x1234)) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 2U, UINT32_C(0x89abcdef)) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le64(output, 6U, UINT64_C(0x0102030405060708)) == MSCPD_WIRE_OK);
    CHECK(output_bytes[0] == 0xa5U);
    CHECK(memcmp(output_bytes + 1U, wire + 1U, sizeof(wire) - 1U) == 0);
    memset(output_bytes, 0x5a, sizeof(output_bytes));
    output.size = 3U;
    CHECK(mscpd_wire_write_le32(output, 0U, UINT32_C(0x11223344)) == MSCPD_WIRE_NO_SPACE);
    for (index = 0U; index < sizeof(output_bytes); ++index) {
        CHECK(output_bytes[index] == 0x5aU);
    }
    CHECK(mscpd_checked_add_size(SIZE_MAX, 1U, &value_size) == false);
    CHECK(mscpd_checked_add_size(7U, 9U, &value_size));
    CHECK(value_size == 16U);
}

static void test_hello(void)
{
    struct test_bytes fixture;
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;
    uint8_t encoded_prefix[MSCPD_NISCA_PREFIX_SIZE];
    uint8_t encoded[MSCPD_NISCA_CC15_SIZE];
    uint8_t padded[MSCPD_NISCA_CC15_SIZE + 4U];
    uint8_t mutated[TEST_BYTES_MAX];
    size_t length;

    CHECK(load_fixture("synthetic-nisca-hello.hex", &fixture));
    CHECK(fixture.size == 134U);
    CHECK(mscpd_nisca_decode_envelope(span_of(&fixture), &envelope, &error) == MSCPD_WIRE_OK);
    CHECK(envelope.pdu_length == 118U);
    CHECK(envelope.dx.group == 42U);
    CHECK(envelope.dx.source_low == UINT32_C(0x00000002));
    CHECK(envelope.dx.source_high == UINT16_C(0x2200));
    CHECK(envelope.body_kind == MSCPD_NISCA_BODY_CC);
    CHECK(envelope.body.size == MSCPD_NISCA_CC15_SIZE);
    CHECK(mscpd_nisca_encode_prefix(
        &envelope,
        envelope.body.size,
        (struct mscpd_mut_span){encoded_prefix, sizeof(encoded_prefix)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_prefix, fixture.data, sizeof(encoded_prefix)) == 0);
    CHECK(mscpd_nisca_decode_cc15(envelope.body, &cc, &error) == MSCPD_WIRE_OK);
    CHECK(cc.type == MSCPD_CC_HELLO);
    CHECK(cc.major == 1U && cc.minor == 5U && cc.eco == 0U);
    CHECK(cc.bus_buffer_size == 1426U);
    CHECK(cc.pipe_quota == 31U);
    CHECK(cc.receive_cache == 0U);
    CHECK(memcmp(cc.node_name, "\x06" "CLIENT\0", 8U) == 0);
    CHECK(mscpd_nisca_encode_cc15(
        &cc,
        (struct mscpd_mut_span){encoded, sizeof(encoded)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded, fixture.data + 30U, sizeof(encoded)) == 0);
    memcpy(padded, fixture.data + 30U, MSCPD_NISCA_CC15_SIZE);
    padded[0] = 0xb3U;
    memset(padded + MSCPD_NISCA_CC15_SIZE, 0xa5,
        sizeof(padded) - MSCPD_NISCA_CC15_SIZE);
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){padded, sizeof(padded)}, &cc, &error
    ) == MSCPD_WIRE_OK);
    CHECK(cc.type == MSCPD_CC_VERF && cc.size_probe_pad_length == 4U);
    memset(padded, 0xa5, sizeof(padded));
    CHECK(mscpd_nisca_encode_cc15(
        &cc, (struct mscpd_mut_span){padded, sizeof(padded)}, &error
    ) == MSCPD_WIRE_OK);
    CHECK(padded[0] == 0xb3U);
    CHECK(padded[MSCPD_NISCA_CC15_SIZE] == 0U
        && padded[sizeof(padded) - 1U] == 0U);
    padded[0] = 0xb4U;
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){padded, sizeof(padded)}, &cc, &error
    ) == MSCPD_WIRE_INVALID);
    cc.size_probe_pad_length = 0U;
    memset(mutated, 0x5a, sizeof(encoded));
    CHECK(mscpd_nisca_encode_cc15(
        &cc,
        (struct mscpd_mut_span){mutated, sizeof(encoded) - 1U},
        &error
    ) == MSCPD_WIRE_NO_SPACE);
    for (length = 0U; length < sizeof(encoded); ++length) {
        CHECK(mutated[length] == 0x5aU);
    }

    for (length = 0U; length < fixture.size; ++length) {
        struct mscpd_span truncated = {fixture.data, length};
        CHECK(mscpd_nisca_decode_envelope(truncated, &envelope, &error) != MSCPD_WIRE_OK);
    }
    for (length = 0U; length < MSCPD_NISCA_CC15_SIZE; ++length) {
        struct mscpd_span truncated = {fixture.data + 30U, length};
        CHECK(mscpd_nisca_decode_cc15(truncated, &cc, &error) == MSCPD_WIRE_TRUNCATED);
    }
    memcpy(mutated, fixture.data, fixture.size);
    mutated[12] = 0U;
    CHECK(mscpd_nisca_decode_envelope(
        (struct mscpd_span){mutated, fixture.size}, &envelope, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(error.offset == 12U);
    memcpy(mutated, fixture.data + 30U, MSCPD_NISCA_CC15_SIZE);
    mutated[0] = UINT8_C(0x8f);
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){mutated, MSCPD_NISCA_CC15_SIZE}, &cc, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(error.offset == 0U);
    memcpy(mutated, fixture.data + 30U, MSCPD_NISCA_CC15_SIZE);
    mutated[6] = 4U;
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){mutated, MSCPD_NISCA_CC15_SIZE}, &cc, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(error.offset == 6U);
    mutated[6] = 6U;
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){mutated, MSCPD_NISCA_CC15_SIZE}, &cc, &error
    ) == MSCPD_WIRE_OK);
    CHECK(cc.minor == 6U);
    CHECK(mscpd_nisca_encode_cc15(&cc,
        (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error)
        == MSCPD_WIRE_UNSUPPORTED);
    mutated[6] = 7U;
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){mutated, MSCPD_NISCA_CC15_SIZE}, &cc, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    mutated[6] = 6U;
    mutated[7] = 2U;
    CHECK(mscpd_nisca_decode_cc15(
        (struct mscpd_span){mutated, MSCPD_NISCA_CC15_SIZE}, &cc, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
}

static void test_connect(void)
{
    struct test_bytes fixture;
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_ppc_view ppc;
    struct mscpd_scs_connect connect;
    struct mscpd_wire_error error;
    uint8_t encoded_tr[MSCPD_NISCA_TR15_SIZE];
    uint8_t encoded_ppc[69];
    uint8_t encoded_scs[68];
    uint8_t mutated[128];
    size_t length;

    CHECK(load_fixture("synthetic-scs-connect.hex", &fixture));
    CHECK(fixture.size == 124U);
    CHECK(mscpd_nisca_decode_envelope(span_of(&fixture), &envelope, &error) == MSCPD_WIRE_OK);
    CHECK(envelope.body_kind == MSCPD_NISCA_BODY_TR);
    CHECK(mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK);
    CHECK(tr.flags == UINT8_C(0x4b));
    CHECK(tr.ack_sequence == 13U && tr.message_sequence == 14U);
    CHECK(tr.remote_channel_sequence == 1U);
    CHECK(mscpd_nisca_encode_tr15(
        &tr,
        (struct mscpd_mut_span){encoded_tr, sizeof(encoded_tr)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_tr, fixture.data + 30U, sizeof(encoded_tr)) == 0);
    CHECK(mscpd_ppc_decode(tr.ppc, &ppc, &error) == MSCPD_WIRE_OK);
    CHECK(ppc.opcode == MSCPD_PPC_SNT_SEQ);
    CHECK(mscpd_ppc_encode(
        &ppc,
        (struct mscpd_mut_span){encoded_ppc, sizeof(encoded_ppc)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_ppc, tr.ppc.data, sizeof(encoded_ppc)) == 0);
    CHECK(mscpd_scs_decode_connect(ppc.payload, &connect, &error) == MSCPD_WIRE_OK);
    CHECK(connect.common.length == 66U);
    CHECK(connect.common.ppd_type == 4U);
    CHECK(connect.common.credit == 10U);
    CHECK(connect.common.source_connection == UINT32_C(0x00020006));
    CHECK(connect.minimum_credit == 2U);
    CHECK(connect.status == 1U);
    CHECK(memcmp(connect.destination_process, "MSCP$DISK       ", 16U) == 0);
    CHECK(memcmp(connect.source_process, "VMS$DISK_CL_DRVR", 16U) == 0);
    CHECK(mscpd_scs_encode_connect(
        &connect,
        (struct mscpd_mut_span){encoded_scs, sizeof(encoded_scs)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_scs, ppc.payload.data, sizeof(encoded_scs)) == 0);
    memset(mutated, 0x5a, sizeof(mutated));
    CHECK(mscpd_scs_encode_connect(
        &connect,
        (struct mscpd_mut_span){mutated, sizeof(encoded_scs) - 1U},
        &error
    ) == MSCPD_WIRE_NO_SPACE);
    for (length = 0U; length < sizeof(encoded_scs); ++length) {
        CHECK(mutated[length] == 0x5aU);
    }

    for (length = 0U; length < MSCPD_NISCA_TR15_SIZE; ++length) {
        CHECK(mscpd_nisca_decode_tr15(
            (struct mscpd_span){envelope.body.data, length}, &tr, &error
        ) == MSCPD_WIRE_TRUNCATED);
    }
    for (length = 0U; length < sizeof(encoded_scs); ++length) {
        CHECK(mscpd_scs_decode_connect(
            (struct mscpd_span){ppc.payload.data, length}, &connect, &error
        ) != MSCPD_WIRE_OK);
    }
    memcpy(mutated, envelope.body.data, envelope.body.size);
    mutated[1] = 0U;
    CHECK(mscpd_nisca_decode_tr15(
        (struct mscpd_span){mutated, envelope.body.size}, &tr, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(error.offset == 1U);
    memcpy(mutated, ppc.payload.data, ppc.payload.size);
    mutated[0] = 65U;
    CHECK(mscpd_scs_decode_connect(
        (struct mscpd_span){mutated, ppc.payload.size}, &connect, &error
    ) == MSCPD_WIRE_INVALID);
    memcpy(mutated, ppc.payload.data, ppc.payload.size);
    mutated[4] = 0xffU;
    mutated[5] = 0xffU;
    CHECK(mscpd_scs_decode_connect(
        (struct mscpd_span){mutated, ppc.payload.size}, &connect, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(mscpd_ppc_decode(
        (struct mscpd_span){(const uint8_t[]){0xffU}, 1U}, &ppc, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
}

static void test_pure_ack_ignores_inactive_sequence_compatibility(void)
{
    struct mscpd_nisca_tr15 tr;
    struct mscpd_nisca_tr15 decoded;
    struct mscpd_wire_error error;
    uint8_t encoded[MSCPD_NISCA_TR15_SIZE];

    memset(&tr, 0, sizeof(tr));
    tr.flags = UINT8_C(0x48);
    tr.ack_compat = 13U;
    tr.ack_sequence = 13U;
    tr.sequence_compat = 0U;
    tr.message_sequence = 9U;
    tr.remote_channel_sequence = 1U;
    tr.flags_extension = 1U;
    CHECK(mscpd_nisca_encode_tr15(
        &tr, (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error
    ) == MSCPD_WIRE_OK);
    CHECK(mscpd_nisca_decode_tr15(
        (struct mscpd_span){encoded, sizeof(encoded)}, &decoded, &error
    ) == MSCPD_WIRE_OK);
    CHECK(decoded.ack_sequence == 13U && decoded.message_sequence == 9U);

    tr.flags_extension = UINT16_C(0x0401);
    CHECK(mscpd_nisca_encode_tr15(
        &tr, (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error
    ) == MSCPD_WIRE_OK);
    CHECK(mscpd_nisca_decode_tr15(
        (struct mscpd_span){encoded, sizeof(encoded)}, &decoded, &error
    ) == MSCPD_WIRE_OK);
    CHECK(decoded.flags_extension == UINT16_C(0x0401));

    tr.flags_extension = UINT16_C(0x0002);
    CHECK(mscpd_nisca_encode_tr15(
        &tr, (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(error.offset == 22U);
    tr.flags_extension = UINT16_C(0x0001);

    tr.ack_compat = 12U;
    CHECK(mscpd_nisca_encode_tr15(
        &tr, (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error
    ) == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 2U);

    tr.flags = UINT8_C(0x42);
    tr.ack_compat = 12U;
    tr.sequence_compat = 8U;
    CHECK(mscpd_nisca_encode_tr15(
        &tr, (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error
    ) == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 4U);
}

static void test_ppd(void)
{
    struct test_bytes fixture;
    struct mscpd_ppd_start start;
    struct mscpd_wire_error error;
    uint8_t encoded[MSCPD_PPD_START_SIZE];
    uint8_t mutated[MSCPD_PPD_START_SIZE];
    const uint8_t ack[] = {0x02U, 0x00U, 0x02U, 0x00U};
    uint8_t encoded_ack[sizeof(ack)];
    size_t length;

    CHECK(load_fixture("synthetic-ppd-start-v15.hex", &fixture));
    CHECK(fixture.size == MSCPD_PPD_START_SIZE);
    CHECK(mscpd_ppd_decode_start(span_of(&fixture), &start, &error) == MSCPD_WIRE_OK);
    CHECK(start.type == MSCPD_PPD_START);
    CHECK(start.protocol == 1U);
    CHECK(start.max_datagram == 576U);
    CHECK(start.max_message == 216U);
    CHECK(start.software_incarnation == UINT64_C(0x0102030405060708));
    CHECK(start.current_time == UINT64_C(0x1122334455667788));
    CHECK(mscpd_ppd_encode_start(
        &start,
        (struct mscpd_mut_span){encoded, sizeof(encoded)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded, fixture.data, fixture.size) == 0);
    memset(mutated, 0x5a, sizeof(mutated));
    CHECK(mscpd_ppd_encode_start(
        &start,
        (struct mscpd_mut_span){mutated, sizeof(mutated) - 1U},
        &error
    ) == MSCPD_WIRE_NO_SPACE);
    for (length = 0U; length < sizeof(mutated); ++length) {
        CHECK(mutated[length] == 0x5aU);
    }
    for (length = 0U; length < fixture.size; ++length) {
        CHECK(mscpd_ppd_decode_start(
            (struct mscpd_span){fixture.data, length}, &start, &error
        ) == MSCPD_WIRE_TRUNCATED);
    }
    memcpy(mutated, fixture.data, fixture.size);
    mutated[2] = 2U;
    CHECK(mscpd_ppd_decode_start(
        (struct mscpd_span){mutated, sizeof(mutated)}, &start, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(mscpd_ppd_decode_ack(
        (struct mscpd_span){ack, sizeof(ack)}, &error
    ) == MSCPD_WIRE_OK);
    CHECK(mscpd_ppd_encode_ack(
        (struct mscpd_mut_span){encoded_ack, sizeof(encoded_ack)}, &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_ack, ack, sizeof(ack)) == 0);
    for (length = 0U; length < sizeof(ack); ++length) {
        CHECK(mscpd_ppd_decode_ack(
            (struct mscpd_span){ack, length}, &error
        ) == MSCPD_WIRE_TRUNCATED);
    }
}

static void test_mscp(void)
{
    struct test_bytes fixture;
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;
    uint8_t encoded[MSCPD_MSCP_MAX_MESSAGE_SIZE];
    uint8_t mutated[36];
    size_t length;
    size_t index;

    CHECK(load_fixture("synthetic-mscp-short-stcon.hex", &fixture));
    CHECK(fixture.size == 34U);
    CHECK(mscpd_mscp_decode(span_of(&fixture), &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.has_stcon && message.stcon.version == 0U);
    memcpy(mutated, fixture.data, fixture.size);
    mutated[28] = 1U;
    CHECK(mscpd_mscp_decode((struct mscpd_span){mutated, 34U}, &message, &error)
        == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 28U);
    CHECK(load_fixture("synthetic-mscp-short-gtunt.hex", &fixture));
    CHECK(fixture.size == 28U);
    CHECK(mscpd_mscp_decode(span_of(&fixture), &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.unit == 1U && message.header.modifier_status == 1U);
    CHECK(mscpd_mscp_decode((struct mscpd_span){fixture.data, 27U}, &message, &error)
        == MSCPD_WIRE_INVALID);
    memcpy(mutated, fixture.data, fixture.size);
    mutated[12] = 1U;
    CHECK(mscpd_mscp_decode((struct mscpd_span){mutated, 28U}, &message, &error)
        == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 12U);

    CHECK(load_fixture("synthetic-mscp-gtunt-command.hex", &fixture));
    CHECK(fixture.size == 36U);
    CHECK(mscpd_mscp_decode(span_of(&fixture), &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.command_reference == UINT32_C(0x00040001));
    CHECK(message.header.unit == 1U);
    CHECK(message.header.opcode == 0x03U);
    CHECK(!message.is_end && !message.is_attention);
    CHECK(message.header.modifier_status == 1U);
    CHECK(mscpd_mscp_encode(
        &message,
        (struct mscpd_mut_span){encoded, sizeof(encoded)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded, fixture.data, fixture.size) == 0);
    for (length = 0U; length < MSCPD_MSCP_BASIC_SIZE; ++length) {
        CHECK(mscpd_mscp_decode(
            (struct mscpd_span){fixture.data, length}, &message, &error
        ) == MSCPD_WIRE_TRUNCATED);
    }
    memcpy(mutated, fixture.data, sizeof(mutated));
    mutated[8] = 0x3fU;
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){mutated, sizeof(mutated)}, &message, &error
    ) == MSCPD_WIRE_UNSUPPORTED);
    memcpy(mutated, fixture.data, sizeof(mutated));
    mutated[9] = 1U;
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){mutated, sizeof(mutated)}, &message, &error
    ) == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 9U);
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){fixture.data, 13U}, &message, &error
    ) == MSCPD_WIRE_INVALID);

    CHECK(mscpd_mscp_decode(span_of(&fixture), &message, &error) == MSCPD_WIRE_OK);
    memset(encoded, 0xa5, sizeof(encoded));
    CHECK(mscpd_mscp_encode(
        &message,
        (struct mscpd_mut_span){encoded, 35U},
        &error
    ) == MSCPD_WIRE_NO_SPACE);
    for (index = 0U; index < sizeof(encoded); ++index) {
        CHECK(encoded[index] == 0xa5U);
    }
}

static void test_mscp_unit_characteristics(void)
{
    struct test_bytes fixture;
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;
    uint8_t encoded[MSCPD_MSCP_MAX_MESSAGE_SIZE];
    uint8_t mutated[MSCPD_MSCP_MAX_MESSAGE_SIZE];
    size_t length;

    CHECK(load_fixture("synthetic-mscp-gtunt-end-v73.hex", &fixture));
    CHECK(fixture.size == 52U);
    CHECK(mscpd_mscp_decode(span_of(&fixture), &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.opcode == 0x03U && message.is_end);
    CHECK(message.header.command_reference == UINT32_C(0x11223344));
    CHECK(message.has_unit_characteristics);
    CHECK(message.unit_characteristics.unit_identifier == UINT64_C(0x0102030405060708));
    CHECK(message.unit_characteristics.media_identifier == UINT32_C(0x11223344));
    CHECK(message.unit_characteristics.track == 16U);
    CHECK(message.unit_characteristics.group == 4U);
    CHECK(message.unit_characteristics.cylinder == 100U);
    CHECK(message.unit_characteristics.load_available == 1U);
    CHECK(mscpd_mscp_encode(
        &message,
        (struct mscpd_mut_span){encoded, sizeof(encoded)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded, fixture.data, fixture.size) == 0);
    for (length = MSCPD_MSCP_BASIC_SIZE; length < fixture.size; ++length) {
        CHECK(mscpd_mscp_decode(
            (struct mscpd_span){fixture.data, length}, &message, &error
        ) == MSCPD_WIRE_TRUNCATED);
    }
    memcpy(mutated, fixture.data, fixture.size);
    mutated[50] = 1U;
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){mutated, fixture.size}, &message, &error
    ) == MSCPD_WIRE_INVALID);
    CHECK(error.offset == 50U);
}

static void test_compare_host_data(void)
{
    struct mscpd_mscp_message cmd = {0}, decoded;
    struct mscpd_wire_error error;
    uint8_t data[37] = {0};
    struct mscpd_mut_span out = {data + 1U, 36U};
    cmd.header.opcode = 0x20U;
    cmd.header.modifier_status = 0x8300U;
    cmd.wire_size = 32U;
    cmd.has_transfer = true;
    cmd.transfer.byte_count = 1025U;
    cmd.transfer.buffer_offset = 7U;
    cmd.transfer.buffer_name = 0x76543210U;
    cmd.transfer.remote_connection = 0x81234567U;
    cmd.transfer.logical_block = 0x90919293U;
    CHECK(mscpd_mscp_encode(&cmd, out, &error) == MSCPD_WIRE_OK);
    CHECK(data[9] == 0x20U && data[12] == 0x83U && data[13] == 1U && data[14] == 4U);
    CHECK(mscpd_mscp_decode((struct mscpd_span){data + 1U, 32U}, &decoded, &error) == MSCPD_WIRE_OK);
    CHECK(decoded.has_transfer && decoded.transfer.byte_count == 1025U);
    CHECK(decoded.transfer.remote_connection == cmd.transfer.remote_connection);
    CHECK(decoded.transfer.buffer_name == cmd.transfer.buffer_name);
    CHECK(decoded.transfer.logical_block == cmd.transfer.logical_block);
    CHECK(mscpd_mscp_decode((struct mscpd_span){data + 1U, 31U}, &decoded, &error) == MSCPD_WIRE_TRUNCATED);
    cmd.is_end = true;
    cmd.wire_size = 36U;
    cmd.header.modifier_status = 0x0a01U;
    CHECK(mscpd_mscp_encode(&cmd, out, &error) == MSCPD_WIRE_OK);
    data[11] = 0U;
    CHECK(mscpd_mscp_decode((struct mscpd_span){data + 1U, 36U}, &decoded, &error) == MSCPD_WIRE_INVALID);
}

static void test_block_lp(void)
{
    struct test_bytes fixture;
    struct mscpd_ppc_view ppc;
    struct mscpd_scs_block_lp block;
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;
    uint8_t descriptor[MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE];
    uint8_t mscp[MSCPD_MSCP_TRANSFER_SIZE];
    uint8_t encoded_ppc[77];
    size_t length;

    CHECK(load_fixture("synthetic-read-datwm-lp-header.hex", &fixture));
    CHECK(fixture.size == 77U);
    CHECK(mscpd_ppc_decode(span_of(&fixture), &ppc, &error) == MSCPD_WIRE_OK);
    CHECK(ppc.opcode == MSCPD_PPC_SNT_DATWM_LP);
    CHECK(mscpd_ppc_encode(
        &ppc,
        (struct mscpd_mut_span){encoded_ppc, sizeof(encoded_ppc)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(encoded_ppc, fixture.data, sizeof(encoded_ppc)) == 0);
    CHECK(mscpd_scs_decode_block_lp(ppc.payload, &block, &error) == MSCPD_WIRE_OK);
    CHECK(block.message.length == 46U);
    CHECK(block.message.type == MSCPD_SCS_APPL_MSG);
    CHECK(block.message.credit == 1U);
    CHECK(block.descriptor_offset == 48U);
    CHECK(block.descriptor.local_connection == UINT32_C(0x00020008));
    CHECK(block.descriptor.response_id == UINT32_C(0x00030003));
    CHECK(block.descriptor.transfer_length == 512U);
    CHECK(block.descriptor.receive_offset == 0U);
    CHECK(block.data.size == 0U);
    CHECK(mscpd_mscp_decode(block.message.body, &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.header.opcode == 0x21U && message.is_end);
    CHECK(message.header.command_reference == UINT32_C(0x00040003));
    CHECK(message.transfer.byte_count == 512U);
    CHECK(message.transfer.logical_block == 1U);
    CHECK(mscpd_scs_encode_block_descriptor(
        &block.descriptor,
        (struct mscpd_mut_span){descriptor, sizeof(descriptor)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(descriptor, fixture.data + 49U, sizeof(descriptor)) == 0);
    CHECK(mscpd_mscp_encode(
        &message,
        (struct mscpd_mut_span){mscp, sizeof(mscp)},
        &error
    ) == MSCPD_WIRE_OK);
    CHECK(memcmp(mscp, block.message.body.data, sizeof(mscp)) == 0);
    for (length = 0U; length < ppc.payload.size; ++length) {
        CHECK(mscpd_scs_decode_block_lp(
            (struct mscpd_span){ppc.payload.data, length}, &block, &error
        ) != MSCPD_WIRE_OK);
    }
}

static const char *host_endian(void)
{
    const uint16_t value = UINT16_C(0x0102);
    uint8_t bytes[sizeof(value)];

    memcpy(bytes, &value, sizeof(bytes));
    if (bytes[0] == 0x02U && bytes[1] == 0x01U) {
        return "little";
    }
    if (bytes[0] == 0x01U && bytes[1] == 0x02U) {
        return "big";
    }
    return "unknown";
}

static void test_abi_and_ranges(void)
{
    CHECK(CHAR_BIT == 8);
    CHECK(sizeof(uint16_t) == 2U);
    CHECK(sizeof(uint32_t) == 4U);
    CHECK(sizeof(uint64_t) == 8U);
    CHECK(sizeof(size_t) == sizeof(void *));
    CHECK(mscpd_storage_off_t_bits() >= 64U);
    CHECK(mscpd_storage_range_valid(UINT64_C(0x100000000), UINT64_C(0x80000000), 512U));
    CHECK(mscpd_storage_range_valid(UINT64_C(0x100000000), UINT64_C(0xffffff00), 256U));
    CHECK(!mscpd_storage_range_valid(UINT64_C(0x100000000), UINT64_C(0xffffff00), 257U));
    CHECK(!mscpd_storage_range_valid(UINT64_MAX, UINT64_MAX - 1U, 2U));
    CHECK(mscpd_storage_range_valid(UINT64_MAX, UINT64_MAX, 0U));
}

static void test_compare_error_datagram(void)
{
    static const uint8_t expected[] = {
        0x78,0x56,0x34,0x12, 0x05,0x40,0xff,0xff, 0x02,0x41,0x07,0x00,
        0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01, 0x01,0x05,0x00,0x05,
        0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88, 0x01,0x00,0x00,0x01,
        0xef,0xcd,0xab,0x89, 0xff,0xff,0xff,0x0f
    };
    struct mscpd_mscp_compare_log log = {
        .command_reference = UINT32_C(0x12345678), .unit = 0x4005U, .sequence = UINT16_MAX,
        .controller_id = UINT64_C(0x0102030405060708), .controller_software = 1U, .controller_hardware = 5U,
        .unit_id = UINT64_C(0x8877665544332211), .multiunit = 0x0500U, .unit_software = 1U,
        .volume_serial = UINT32_C(0x89abcdef), .lbn = UINT32_C(0x0fffffff), .attempt = 1U, .continuing = true
    };
    uint8_t bytes[MSCPD_SCS_HEADER_SIZE + sizeof(expected) + 2U];
    size_t written = 0U;
    memset(bytes, 0xaa, sizeof(bytes));
    CHECK(mscpd_mscp_encode_compare_log(&log, true,
        (struct mscpd_mut_span){bytes + 1U, sizeof(expected) - 1U}, &written, NULL) == MSCPD_WIRE_NO_SPACE);
    CHECK(bytes[1] == 0xaaU && written == 0U);
    CHECK(mscpd_mscp_encode_compare_log(&log, true, (struct mscpd_mut_span){bytes + 1U, sizeof(expected)},
        &written, NULL) == MSCPD_WIRE_OK);
    CHECK(written == sizeof(expected) && memcmp(bytes + 1U, expected, sizeof(expected)) == 0);
    CHECK(bytes[0] == 0xaaU && bytes[written + 1U] == 0xaaU);

    struct mscpd_scs_message dg = {.ppd_type = 3U, .type = 11U, .length = 14U + sizeof(expected)};
    struct mscpd_scs_message decoded;
    struct mscpd_mut_span packet = {bytes + 1U, MSCPD_SCS_HEADER_SIZE + sizeof(expected)};
    struct mscpd_span body = {expected, sizeof(expected)};
    CHECK(mscpd_scs_encode_message(&dg, body, packet, NULL) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_decode_message((struct mscpd_span){packet.data, packet.size}, &decoded, NULL) == MSCPD_WIRE_OK);
    CHECK(decoded.body.size == sizeof(expected) && memcmp(decoded.body.data, expected, sizeof(expected)) == 0);
    dg.ppd_type = 4U;
    CHECK(mscpd_scs_encode_message(&dg, body, packet, NULL) == MSCPD_WIRE_UNSUPPORTED);
    packet.data[2] = 4U;
    CHECK(mscpd_scs_decode_message((struct mscpd_span){packet.data, packet.size}, &decoded, NULL)
        == MSCPD_WIRE_UNSUPPORTED);
}

int main(void)
{
    test_primitives();
    test_hello();
    test_connect();
    test_pure_ack_ignores_inactive_sequence_compatibility();
    test_ppd();
    test_mscp();
    test_compare_error_datagram();
    test_mscp_unit_characteristics();
    test_compare_host_data();
    test_block_lp();
    test_abi_and_ranges();

    (void)printf(
        "ABI endian=%s pointer=%zu size_t=%zu off_t_bits=%u checks=%u failures=%u\n",
        host_endian(),
        sizeof(void *) * 8U,
        sizeof(size_t) * 8U,
        mscpd_storage_off_t_bits(),
        checks,
        failures
    );
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
