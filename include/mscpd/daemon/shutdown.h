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

#endif
