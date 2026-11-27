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
#define MSCPD_DUP_CONSOLE_OUTPUT_SIZE 2048U

struct mscpd_dup_console_info {
    const char *node_name;
    const char *model;
    const char *version;
    uint8_t system_id[6];
    uint64_t boot_seconds;
};

struct mscpd_dup_console {
    struct mscpd_dup_console_info info;
    uint8_t output[MSCPD_DUP_CONSOLE_OUTPUT_SIZE];
    size_t output_head;
    size_t output_length;
    char line[80];
    size_t line_length;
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
bool mscpd_dup_console_pending(const struct mscpd_dup_console *console);
/* Move up to capacity bytes of queued text to output; returns the count. */
size_t mscpd_dup_console_read(
    struct mscpd_dup_console *console,
    uint8_t *output,
    size_t capacity
);

#endif
