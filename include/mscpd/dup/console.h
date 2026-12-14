/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#ifndef MSCPD_DUP_CONSOLE_H
#define MSCPD_DUP_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A minimal HSC command monitor (KMON), the program VMS runs as PSEUDO when
 * a user types SET HOST/HSC. The host sends typed bytes and echoes them
 * itself; the console keeps the line, runs it on a carriage return, and
 * queues terminal text for the host to collect. */

#define MSCPD_DUP_CONSOLE_LINE_MAX 96U
#define MSCPD_DUP_CONSOLE_OUTPUT_SIZE 8192U

#define MSCPD_DUP_STATUS_MAX_DISKS 8U
#define MSCPD_DUP_STATUS_MAX_NODES 8U
#define MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS 3U

/* A snapshot of the controller, taken when a SHOW command runs. Columns
 * that describe CI or HSC hardware mscpd does not have (requestor, port,
 * CI node number) are printed as "--". */
struct mscpd_dup_disk {
    uint16_t unit;
    char type[8];
    bool online;
    bool offline;
    uint16_t microcode_version;
    uint16_t hardware_version;
};

struct mscpd_dup_connection {
    char local_process[17];
    char remote_process[17];
    const char *state;
    uint16_t credits;
    bool open;
};

struct mscpd_dup_node {
    uint8_t system_id[6];
    char name[9];
    bool open;
    size_t connection_count;
    struct mscpd_dup_connection connections[MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS];
};

struct mscpd_dup_status {
    size_t disk_count;
    struct mscpd_dup_disk disks[MSCPD_DUP_STATUS_MAX_DISKS];
    size_t node_count;
    struct mscpd_dup_node nodes[MSCPD_DUP_STATUS_MAX_NODES];
};

/* Fills the snapshot; the console zeroes it first. */
typedef void (*mscpd_dup_status_fn)(void *context, struct mscpd_dup_status *status);

enum mscpd_dup_refresh_result {
    MSCPD_DUP_REFRESH_STARTED,
    MSCPD_DUP_REFRESH_BUSY,
    MSCPD_DUP_REFRESH_NOT_OPTICAL,
    MSCPD_DUP_REFRESH_FAILED
};

/* A successful submission returns a nonzero ID unique across sessions. */
typedef enum mscpd_dup_refresh_result (*mscpd_dup_refresh_fn)(
    void *context, uint16_t unit, uint64_t *id);

struct mscpd_dup_console_info {
    const char *node_name;
    const char *model;
    const char *version;
    uint8_t system_id[6];
    uint64_t boot_seconds;
    /* Optional source for SHOW DISKS and SHOW CONNECTIONS. */
    mscpd_dup_status_fn status;
    void *status_context;
    mscpd_dup_refresh_fn refresh;
    void *refresh_context;
};

struct mscpd_dup_console {
    struct mscpd_dup_console_info info;
    uint8_t output[MSCPD_DUP_CONSOLE_OUTPUT_SIZE];
    size_t output_head;
    size_t output_length;
    char line[80];
    size_t line_length;
    bool line_overflow;
    uint64_t refresh_id;
    uint16_t refresh_unit;
};

/* The console stays silent until the host's first Ctrl/C or Ctrl/Y. */
void mscpd_dup_console_start(
    struct mscpd_dup_console *console,
    const struct mscpd_dup_console_info *info
);
void mscpd_dup_console_input(
    struct mscpd_dup_console *console,
    const uint8_t *bytes,
    size_t size,
    uint64_t now_seconds
);
enum mscpd_dup_refresh_status {
    MSCPD_DUP_DISC_CHECKED,
    MSCPD_DUP_DISC_CHANGED,
    MSCPD_DUP_DISC_ERROR
};

/* Ignore completions from a previous or different console session. */
void mscpd_dup_console_refresh_done(struct mscpd_dup_console *console,
    uint64_t id, enum mscpd_dup_refresh_status status, uint64_t blocks);
bool mscpd_dup_console_pending(const struct mscpd_dup_console *console);
/* Move up to capacity bytes of queued text to output; returns the count. */
size_t mscpd_dup_console_read(
    struct mscpd_dup_console *console,
    uint8_t *output,
    size_t capacity
);

/* Spell an MSCP media identifier as a drive type, for example "RA81". */
void mscpd_dup_media_name(uint32_t media_identifier, char output[8]);

#endif
