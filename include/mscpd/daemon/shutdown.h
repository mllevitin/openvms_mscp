/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_DAEMON_SHUTDOWN_H
#define MSCPD_DAEMON_SHUTDOWN_H

#include <stdbool.h>
#include <stdint.h>

/* Project drain limit, not a VMS wire timeout. */
#define MSCPD_SHUTDOWN_DRAIN_MS UINT32_C(5000)

struct mscpd_shutdown {
    bool requested;
    uint64_t started_ms;
};

enum mscpd_shutdown_action {
    MSCPD_SHUTDOWN_RUN = 0,
    MSCPD_SHUTDOWN_DRAIN,
    MSCPD_SHUTDOWN_DONE,
    MSCPD_SHUTDOWN_TIMEOUT,
    MSCPD_SHUTDOWN_INVALID
};

enum mscpd_shutdown_action mscpd_shutdown_step(
    struct mscpd_shutdown *state, bool requested, uint64_t now_ms, bool busy);

/* Called after the old member has closed its transports and backends.
 * On success the new process image begins at main. On failure return -1
 * with errno set, so the caller can report the failure to its supervisor. */
int mscpd_restart_process(char *const argv[]);

#endif
