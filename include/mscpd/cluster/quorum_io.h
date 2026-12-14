/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_QUORUM_IO_H
#define MSCPD_CLUSTER_QUORUM_IO_H

#include "mscpd/cluster/quorum.h"
#include <pthread.h>
#include <stdatomic.h>

/* At most one direct-disk operation is outstanding. The event loop owns the
 * published state. The worker owns the submitted view and disk buffers. */
struct mscpd_quorum_io {
    pthread_t thread;
    atomic_bool done, cancel;
    bool running, active, watcher, was_active;
    uint8_t cycles, submitted_cycles, next_cycles;
    uint32_t membership_sequence;
    uint64_t expires_ms, next_ms;
    const char *path;
    uint32_t first_lbn;
    struct mscpd_join submitted;
    struct mscpd_quorum_record owner;
    int error;
};

int mscpd_quorum_io_poll(struct mscpd_quorum_io *io, const char *path, uint32_t first_lbn,
    uint64_t now_ms, uint32_t interval_ms, const struct mscpd_join *committed,
    const struct mscpd_quorum_record *owner);
int mscpd_quorum_io_stop(struct mscpd_quorum_io *io);

#endif
