/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/shutdown.h"

#include <stddef.h>

enum mscpd_shutdown_action mscpd_shutdown_step(
    struct mscpd_shutdown *state, bool requested, uint64_t now_ms, bool busy)
{
    if (state == NULL) { return MSCPD_SHUTDOWN_INVALID; }
    if (!state->requested && requested) {
        state->requested = true;
        state->started_ms = now_ms;
    }
    if (!state->requested) { return MSCPD_SHUTDOWN_RUN; }
    if (now_ms < state->started_ms) { return MSCPD_SHUTDOWN_INVALID; }
    if (!busy) { return MSCPD_SHUTDOWN_DONE; }
    /* Use a difference instead of deadline=now+timeout to avoid overflow. */
    return now_ms - state->started_ms >= MSCPD_SHUTDOWN_DRAIN_MS
        ? MSCPD_SHUTDOWN_TIMEOUT : MSCPD_SHUTDOWN_DRAIN;
}
