/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/shutdown.h"

#include <errno.h>
#include <stddef.h>
#include <unistd.h>
#ifdef __NetBSD__
#include <sys/types.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#endif

int mscpd_restart_process(char *const argv[])
{
    if (!argv || !argv[0]) {
        errno = EINVAL;
        return -1;
    }
#if defined(__linux__)
    return execv("/proc/self/exe", argv);
#elif defined(__NetBSD__)
    int mib[] = {CTL_KERN, KERN_PROC_ARGS, (int)getpid(), KERN_PROC_PATHNAME};
    char path[MAXPATHLEN];
    size_t length = sizeof(path);
    if (sysctl(mib, 4U, path, &length, NULL, 0) < 0) {
        return -1;
    }
    if (length < 2U || length > sizeof(path) || path[0] != '/' || path[length - 1U] != '\0') {
        errno = ENOEXEC;
        return -1;
    }
    return execv(path, argv);
#else
    errno = ENOSYS;
    return -1;
#endif
}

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
