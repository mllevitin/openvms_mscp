/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#include "mscpd/dup/server.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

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

enum {
    GET_DUST_STATUS = 1,
    EXECUTE_LOCAL = 3,
    SEND_DATA = 4,
    RECEIVE_DATA = 5,
    ABORT_PROGRAM = 6
};

static struct mscpd_dup_server server;
static struct mscpd_dup_action action;
static uint32_t next_reference = 0x100U;

static void put32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t get32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Send one command; a transfer command carries a byte count and a buffer
 * descriptor (offset, name, connection). */
static void command(uint8_t opcode, uint32_t count, size_t size)
{
    uint8_t bytes[36];

    memset(bytes, 0, sizeof(bytes));
    put32(bytes, ++next_reference);
    bytes[8] = opcode;
    if (opcode == EXECUTE_LOCAL) {
        memcpy(bytes + 12, count != 0U ? "PSEUDO" : "FOOBAR", 6U);
    } else {
        put32(bytes + 12, count);
        put32(bytes + 16, 0x40U);
        put32(bytes + 20, UINT32_C(0x07083079));
        put32(bytes + 24, UINT32_C(0x00010003));
    }
    mscpd_dup_server_command(&server, (struct mscpd_span){bytes, size},
        &action);
}

/* The end message echoes the command reference and opcode | 0x80. */
static bool ended(uint8_t opcode, uint8_t status)
{
    return action.type == MSCPD_DUP_ACTION_REPLY
        && get32(action.end) == next_reference
        && action.end[8] == (uint8_t)(0x80U | opcode)
        && action.end[10] == status;
}

static void start(void)
{
    struct mscpd_dup_console_info program;

    memset(&program, 0, sizeof(program));
    program.node_name = "TESTC";
    program.model = "HS50";
    program.version = "V1.0";
    mscpd_dup_server_init(&server, &program);
}

static void check_idle_server(void)
{
    uint8_t short_command[4] = {1U, 2U, 3U, 4U};

    start();
    mscpd_dup_server_command(&server,
        (struct mscpd_span){short_command, sizeof(short_command)}, &action);
    CHECK(action.type == MSCPD_DUP_ACTION_REPLY && action.end[10] == 1U);

    command(GET_DUST_STATUS, 0U, 36U);
    CHECK(ended(GET_DUST_STATUS, 0U));
    CHECK(action.end[15] == 0x06U && action.end[20] == 30U);

    /* No program yet: data commands and ABORT are invalid. */
    command(RECEIVE_DATA, 512U, 28U);
    CHECK(ended(RECEIVE_DATA, 1U));
    command(ABORT_PROGRAM, 0U, 12U);
    CHECK(ended(ABORT_PROGRAM, 1U));
    command(EXECUTE_LOCAL, 0U, 36U);
    CHECK(ended(EXECUTE_LOCAL, 4U));
    command(2U, 0U, 36U);
    CHECK(ended(2U, 1U));
}

static void check_console_session(void)
{
    start();
    command(EXECUTE_LOCAL, 1U, 36U);
    CHECK(ended(EXECUTE_LOCAL, 0U));
    CHECK(action.end[12] == 1U && action.end[15] == 0U);
    command(EXECUTE_LOCAL, 1U, 36U);
    CHECK(ended(EXECUTE_LOCAL, 1U));
    command(GET_DUST_STATUS, 0U, 36U);
    CHECK(action.end[15] == 0x0eU);

    /* Nothing to say yet: an immediate zero count. */
    command(RECEIVE_DATA, 512U, 28U);
    CHECK(ended(RECEIVE_DATA, 0U) && get32(action.end + 12) == 0U);

    /* The host types Ctrl/C. */
    command(SEND_DATA, 1U, 28U);
    CHECK(action.type == MSCPD_DUP_ACTION_RECEIVE_FROM_HOST);
    CHECK(action.data_size == 1U && action.buffer_offset == 0x40U
        && action.buffer_name == UINT32_C(0x07083079));
    action.data[0] = 0x03U;
    {
        struct mscpd_dup_action busy;
        uint8_t bytes[12] = {0};

        bytes[8] = GET_DUST_STATUS;
        mscpd_dup_server_command(&server,
            (struct mscpd_span){bytes, sizeof(bytes)}, &busy);
        CHECK(busy.type == MSCPD_DUP_ACTION_REPLY && busy.end[10] == 1U);
    }
    CHECK(mscpd_dup_server_transfer_done(&server, true, 0U, &action));
    CHECK(ended(SEND_DATA, 0U) && get32(action.end + 12) == 1U);

    /* The prompt goes to the host buffer, the end message after it. */
    command(RECEIVE_DATA, 512U, 28U);
    CHECK(action.type == MSCPD_DUP_ACTION_SEND_TO_HOST);
    CHECK(action.data_size == 5U && memcmp(action.data, "HSC> ", 5U) == 0);
    CHECK(action.end[8] == 0x85U && action.end[10] == 0U
        && get32(action.end + 12) == 5U);
    CHECK(!mscpd_dup_server_transfer_done(&server, true, 0U, &action));

    /* A small host buffer gets the output in pieces. */
    command(SEND_DATA, 4U, 28U);
    memcpy(action.data, "XY\r\x03", 4U);
    CHECK(mscpd_dup_server_transfer_done(&server, true, 0U, &action));
    command(RECEIVE_DATA, 10U, 28U);
    CHECK(action.type == MSCPD_DUP_ACTION_SEND_TO_HOST
        && action.data_size == 10U
        && memcmp(action.data, "KMON-F Inv", 10U) == 0);
    CHECK(!mscpd_dup_server_transfer_done(&server, true, 0U, &action));

    command(SEND_DATA, 0U, 28U);
    CHECK(ended(SEND_DATA, 0U) && get32(action.end + 12) == 0U);

    command(ABORT_PROGRAM, 0U, 12U);
    CHECK(ended(ABORT_PROGRAM, 0U));
    command(GET_DUST_STATUS, 0U, 36U);
    CHECK(action.end[15] == 0x06U && get32(action.end + 16) == 4U);
}

static void check_failure_and_reset(void)
{
    start();
    command(EXECUTE_LOCAL, 1U, 36U);
    command(SEND_DATA, 2U, 28U);
    CHECK(action.type == MSCPD_DUP_ACTION_RECEIVE_FROM_HOST);
    CHECK(!mscpd_dup_server_transfer_done(&server, false, 0U, &action));
    command(RECEIVE_DATA, 512U, 28U);
    CHECK(ended(RECEIVE_DATA, 1U));

    command(EXECUTE_LOCAL, 1U, 36U);
    command(SEND_DATA, 2U, 28U);
    mscpd_dup_server_reset(&server);
    command(GET_DUST_STATUS, 0U, 36U);
    CHECK(ended(GET_DUST_STATUS, 0U) && action.end[15] == 0x06U);
}

int main(void)
{
    check_idle_server();
    check_console_session();
    check_failure_and_reset();
    if (failures != 0U) {
        (void)fprintf(stderr, "%u of %u checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("%u checks passed\n", checks);
    return 0;
}
