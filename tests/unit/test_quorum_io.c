/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/quorum_io.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

struct stalled {
    struct mscpd_quorum_io io;
    atomic_bool release;
};

static void *late_success(void *arg)
{
    struct stalled *s = arg;
    while (!atomic_load(&s->release)) sched_yield();
    s->io.next_cycles = 4U;
    s->io.error = 0;
    atomic_store(&s->io.done, true);
    return NULL;
}

int main(void)
{
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .membership_sequence = 7};
    struct mscpd_quorum_record owner = {.owner_csid = 3};
    char path[] = "/tmp/mscpd-qd-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && close(fd) == 0);
    struct stalled s = {.io = {.running = true, .active = true, .watcher = true,
        .expires_ms = 2000, .membership_sequence = 7, .cycles = 4}};
    CHECK(!pthread_create(&s.io.thread, NULL, late_success, &s));
    CHECK(!mscpd_quorum_io_poll(&s.io, path, 10, 1999, 1000, &view, &owner));
    CHECK(s.io.watcher);
    CHECK(!mscpd_quorum_io_poll(&s.io, path, 10, 2000, 1000, &view, &owner));
    CHECK(!s.io.watcher && !s.io.active && !s.io.cycles && atomic_load(&s.io.cancel));
    atomic_store(&s.release, true);
    while (!atomic_load(&s.io.done)) sched_yield();
    CHECK(mscpd_quorum_io_poll(&s.io, path, 10, 2001, 1000, &view, &owner) == ECANCELED);
    CHECK(!s.io.running && !s.io.watcher);
    s.io.active = true;
    s.io.watcher = true;
    s.io.cycles = 4;
    s.io.next_ms = 3500;
    CHECK(!mscpd_quorum_io_poll(&s.io, path, 10, 4500, 1000, &view, &owner));
    CHECK(!s.io.active && !s.io.watcher && s.io.running);
    while (!atomic_load(&s.io.done)) sched_yield();
    CHECK(mscpd_quorum_io_poll(&s.io, path, 10, 4501, 1000, &view, &owner) != 0);
    CHECK(!s.io.running && !s.io.active && !s.io.watcher);
    CHECK(unlink(path) == 0);
    CHECK(mscpd_quorum_io_stop(&s.io) == 0);
    return 0;
}
