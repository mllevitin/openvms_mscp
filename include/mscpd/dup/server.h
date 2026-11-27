/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#ifndef MSCPD_DUP_SERVER_H
#define MSCPD_DUP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mscpd/dup/console.h"
#include "mscpd/wire/base.h"

/* The Diagnostic and Utility Protocol server (MSCP$DUP) for one host
 * connection. It runs one local program, PSEUDO, the HSC console that VMS
 * SET HOST/HSC asks for. The server decides what each command needs; the
 * caller moves the bytes. Commands and end messages use the DUP layout:
 * command reference at 0, opcode at 8, status at 10, byte count at 12 and
 * a buffer descriptor at 16, as in MSCP. */

#define MSCPD_DUP_END_SIZE 40U
#define MSCPD_DUP_DATA_MAX 512U

enum mscpd_dup_action_type {
    /* Send the end message now. */
    MSCPD_DUP_ACTION_REPLY = 0,
    /* Copy data to the host buffer, then send the end message. */
    MSCPD_DUP_ACTION_SEND_TO_HOST,
    /* Fetch data from the host buffer, then call
     * mscpd_dup_server_transfer_done. */
    MSCPD_DUP_ACTION_RECEIVE_FROM_HOST
};

struct mscpd_dup_action {
    enum mscpd_dup_action_type type;
    uint8_t end[MSCPD_DUP_END_SIZE];
    /* For the two transfer actions: local bytes and the host buffer. */
    uint8_t *data;
    uint32_t data_size;
    uint32_t buffer_offset;
    uint32_t buffer_name;
};

struct mscpd_dup_server {
    struct mscpd_dup_console_info program;
    struct mscpd_dup_console console;
    uint8_t data[MSCPD_DUP_DATA_MAX];
    uint8_t pending_end[MSCPD_DUP_END_SIZE];
    uint32_t data_size;
    uint32_t progress;
    bool active;
    bool busy;
    bool receiving;
};

/* program is copied; it describes the console PSEUDO starts. */
void mscpd_dup_server_init(
    struct mscpd_dup_server *server,
    const struct mscpd_dup_console_info *program
);
/* The connection closed: stop the program and forget any transfer. */
void mscpd_dup_server_reset(struct mscpd_dup_server *server);
void mscpd_dup_server_command(
    struct mscpd_dup_server *server,
    struct mscpd_span command,
    struct mscpd_dup_action *action
);
/* A transfer action finished. Returns true when action holds an end
 * message to send (after RECEIVE_FROM_HOST succeeds). On failure the
 * program stops. */
bool mscpd_dup_server_transfer_done(
    struct mscpd_dup_server *server,
    bool success,
    uint64_t now_seconds,
    struct mscpd_dup_action *action
);

#endif
