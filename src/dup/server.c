/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#include "mscpd/dup/server.h"

#include <string.h>

/* Opcodes, status codes and flags from the DUP specification
 * (AA-L620A-TK, 1982). */
enum {
    DUP_GET_DUST_STATUS = 1,
    DUP_EXECUTE_LOCAL = 3,
    DUP_SEND_DATA = 4,
    DUP_RECEIVE_DATA = 5,
    DUP_ABORT_PROGRAM = 6,
    DUP_END_FLAG = 0x80
};

enum {
    DUP_STATUS_SUCCESS = 0,
    DUP_STATUS_INVALID = 1,
    DUP_STATUS_UNKNOWN_PROGRAM = 4
};

enum {
    /* GET DUST STATUS flags: local programs only, one running. */
    DUP_DUST_LOCAL_MEDIA = 0x02,
    DUP_DUST_NO_SUPPLIED = 0x04,
    DUP_DUST_ACTIVE = 0x08,
    /* Seconds the host may wait before it polls. */
    DUP_DUST_TIMEOUT = 30
};

enum {
    COMMAND_HEADER_SIZE = 12,
    COMMAND_TRANSFER_SIZE = 28,
    OFFSET_OPCODE = 8,
    OFFSET_STATUS = 10,
    OFFSET_BYTE_COUNT = 12,
    OFFSET_BUFFER = 16,
    OFFSET_PROGRAM = 12,
    PROGRAM_NAME_SIZE = 6
};

static const uint8_t console_program[PROGRAM_NAME_SIZE] = {
    'P', 'S', 'E', 'U', 'D', 'O'
};

static uint32_t read_le32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static void write_le32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

void mscpd_dup_server_init(
    struct mscpd_dup_server *server,
    const struct mscpd_dup_console_info *program
)
{
    memset(server, 0, sizeof(*server));
    server->program = *program;
}

void mscpd_dup_server_reset(struct mscpd_dup_server *server)
{
    server->active = false;
    server->busy = false;
    server->receiving = false;
}

static void reply(struct mscpd_dup_action *action, uint8_t status)
{
    action->type = MSCPD_DUP_ACTION_REPLY;
    action->end[OFFSET_STATUS] = status;
}

static void get_dust_status(
    const struct mscpd_dup_server *server,
    struct mscpd_dup_action *action
)
{
    uint8_t *end = action->end;

    end[12] = (uint8_t)' ';
    end[13] = (uint8_t)' ';
    end[14] = (uint8_t)' ';
    end[15] = DUP_DUST_LOCAL_MEDIA | DUP_DUST_NO_SUPPLIED
        | (server->active ? DUP_DUST_ACTIVE : 0U);
    write_le32(end + 16, server->progress);
    end[20] = DUP_DUST_TIMEOUT;
    reply(action, DUP_STATUS_SUCCESS);
}

static void execute_local(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    struct mscpd_dup_action *action
)
{
    if (server->active) {
        reply(action, DUP_STATUS_INVALID);
    } else if (command.size < OFFSET_PROGRAM + PROGRAM_NAME_SIZE
        || memcmp(command.data + OFFSET_PROGRAM, console_program,
            PROGRAM_NAME_SIZE) != 0) {
        reply(action, DUP_STATUS_UNKNOWN_PROGRAM);
    } else {
        mscpd_dup_console_start(&server->console, &server->program);
        server->active = true;
        /* Program version 1; flags 0, a plain terminal stream rather than
         * standard dialogue. */
        action->end[12] = 1U;
        action->end[15] = 0U;
        reply(action, DUP_STATUS_SUCCESS);
    }
}

static void set_transfer(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    enum mscpd_dup_action_type type,
    uint32_t size,
    struct mscpd_dup_action *action
)
{
    const uint8_t *buffer = command.data + OFFSET_BUFFER;

    action->type = type;
    action->data = server->data;
    action->data_size = size;
    action->buffer_offset = read_le32(buffer);
    action->buffer_name = read_le32(buffer + 4);
    server->data_size = size;
    server->busy = true;
    ++server->progress;
}

/* RECEIVE DATA: the host collects console output. The host sends nothing
 * else while a RECEIVE DATA is outstanding, so with no output the answer
 * is an immediate zero count. */
static void receive_data(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    struct mscpd_dup_action *action
)
{
    uint32_t capacity = read_le32(command.data + OFFSET_BYTE_COUNT);
    uint32_t size;

    if (capacity > sizeof(server->data)) {
        capacity = sizeof(server->data);
    }
    size = (uint32_t)mscpd_dup_console_read(&server->console, server->data,
        capacity);
    write_le32(action->end + OFFSET_BYTE_COUNT, size);
    if (size == 0U) {
        reply(action, DUP_STATUS_SUCCESS);
        return;
    }
    set_transfer(server, command, MSCPD_DUP_ACTION_SEND_TO_HOST, size,
        action);
    server->receiving = false;
}

/* SEND DATA: the host delivers typed bytes; the end message waits until
 * they have arrived. */
static void send_data(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    struct mscpd_dup_action *action
)
{
    uint32_t size = read_le32(command.data + OFFSET_BYTE_COUNT);

    if (size > sizeof(server->data)) {
        size = sizeof(server->data);
    }
    write_le32(action->end + OFFSET_BYTE_COUNT, size);
    if (size == 0U) {
        reply(action, DUP_STATUS_SUCCESS);
        return;
    }
    memcpy(server->pending_end, action->end, sizeof(server->pending_end));
    set_transfer(server, command, MSCPD_DUP_ACTION_RECEIVE_FROM_HOST, size,
        action);
    server->receiving = true;
}

void mscpd_dup_server_command(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    struct mscpd_dup_action *action
)
{
    uint8_t opcode;

    memset(action, 0, sizeof(*action));
    if (command.size < COMMAND_HEADER_SIZE) {
        reply(action, DUP_STATUS_INVALID);
        return;
    }
    memcpy(action->end, command.data, 4U);
    opcode = command.data[OFFSET_OPCODE];
    action->end[OFFSET_OPCODE] = (uint8_t)(DUP_END_FLAG | opcode);
    if (server->busy) {
        /* The host must not overlap DUP commands on one connection. */
        reply(action, DUP_STATUS_INVALID);
    } else if (opcode == DUP_GET_DUST_STATUS) {
        get_dust_status(server, action);
    } else if (opcode == DUP_EXECUTE_LOCAL) {
        execute_local(server, command, action);
    } else if (opcode == DUP_RECEIVE_DATA && server->active
        && command.size >= COMMAND_TRANSFER_SIZE) {
        receive_data(server, command, action);
    } else if (opcode == DUP_SEND_DATA && server->active
        && command.size >= COMMAND_TRANSFER_SIZE) {
        send_data(server, command, action);
    } else if (opcode == DUP_ABORT_PROGRAM && server->active) {
        server->active = false;
        reply(action, DUP_STATUS_SUCCESS);
    } else {
        reply(action, DUP_STATUS_INVALID);
    }
}

bool mscpd_dup_server_transfer_done(
    struct mscpd_dup_server *server,
    bool success,
    uint64_t now_seconds,
    struct mscpd_dup_action *action
)
{
    bool receiving = server->receiving;

    server->busy = false;
    server->receiving = false;
    if (!success) {
        server->active = false;
        return false;
    }
    if (!receiving) {
        return false;
    }
    mscpd_dup_console_input(&server->console, server->data,
        server->data_size, now_seconds);
    memset(action, 0, sizeof(*action));
    action->type = MSCPD_DUP_ACTION_REPLY;
    memcpy(action->end, server->pending_end, sizeof(action->end));
    return true;
}
