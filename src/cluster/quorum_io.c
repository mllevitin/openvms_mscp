/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifdef __linux__
#define _GNU_SOURCE
#elif defined(__NetBSD__) && !defined(_NETBSD_SOURCE)
#define _NETBSD_SOURCE
#endif
#include "mscpd/cluster/quorum_io.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#elif defined(__NetBSD__)
#include <sys/dkio.h>
#endif

#define QUORUM_CYCLES 4U

static int cycle(struct mscpd_quorum_io *io, int fd)
{
    _Alignas(4096) uint8_t bytes[MSCPD_QUORUM_FILE_SIZE];
    off_t offset = (off_t)io->first_lbn * 512;
    struct stat st;
    if (fstat(fd, &st) < 0) return errno;
#ifdef __linux__
    if (!S_ISBLK(st.st_mode)) return ENOTBLK;
    int sector;
    if (ioctl(fd, BLKSSZGET, &sector) < 0) return errno;
    if (sector != 512) return EINVAL;
#elif defined(__NetBSD__)
    if (!S_ISCHR(st.st_mode)) return ENOTBLK;
    unsigned int sector;
    if (ioctl(fd, DIOCGSECTORSIZE, &sector) < 0) return errno;
    if (sector != 512U) return EINVAL;
#else
    return ENOTSUP;
#endif
    ssize_t n;
    do { n = pread(fd, bytes, sizeof(bytes), offset); } while (n < 0 && errno == EINTR);
    if (n < 0) return errno;
    if ((size_t)n != sizeof(bytes)) return EIO;
    struct mscpd_quorum_record record;
    if (mscpd_quorum_decode_record((struct mscpd_span){bytes, sizeof(bytes)}, &record) != MSCPD_WIRE_OK)
        return EBADMSG;
    enum mscpd_quorum_owner owner = mscpd_quorum_owner(&io->submitted, &record, NULL, 0);
    /* Only take over a valid owner from this formation, or an explicitly
     * stale record. Foreign ownership requires cluster arbitration. */
    if (owner == MSCPD_QOWNER_FOREIGN) return EXDEV;
    size_t count = 512U;
    uint8_t *data = bytes;
    if (!io->was_active || owner == MSCPD_QOWNER_STALE) {
        io->owner.activity = record.activity;
        if (mscpd_quorum_build_owner(&io->owner, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK)
            return EINVAL;
        count = sizeof(bytes);
        io->next_cycles = 0U;
    } else {
        data += 512U;
        offset += 512;
        (void)mscpd_wire_write_le32((struct mscpd_mut_span){data,count}, 0, record.activity + UINT32_C(1));
        io->next_cycles = io->submitted_cycles < QUORUM_CYCLES ? (uint8_t)(io->submitted_cycles + 1U) : QUORUM_CYCLES;
    }
    if (atomic_load(&io->cancel)) return ECANCELED;
    do { n = pwrite(fd, data, count, offset); } while (n < 0 && errno == EINTR && !atomic_load(&io->cancel));
    if (n < 0) return errno;
    if ((size_t)n != count) return EIO;
#ifdef __NetBSD__
    int force = 1;
    if (ioctl(fd, DIOCCACHESYNC, &force) < 0) return errno;
#else
    if (fsync(fd) < 0) return errno;
#endif
    return 0;
}

static void *run_cycle(void *opaque)
{
    struct mscpd_quorum_io *io = opaque;
    int flags = O_RDWR | O_CLOEXEC;
#ifdef __linux__
    flags |= O_DIRECT;
#endif
    int fd = open(io->path, flags);
    int result = fd < 0 ? errno : cycle(io, fd);
    if (fd >= 0 && close(fd) < 0 && !result) result = errno;
    io->error = result;
    atomic_store(&io->done, true);
    return NULL;
}

static void withdraw(struct mscpd_quorum_io *io)
{
    io->watcher = false;
    io->active = false;
    io->cycles = 0;
}

int mscpd_quorum_io_poll(struct mscpd_quorum_io *io, const char *path, uint32_t first_lbn,
    uint64_t now_ms, uint32_t interval_ms, const struct mscpd_join *view,
    const struct mscpd_quorum_record *owner)
{
    if (io->running) {
        if (!view || view->membership_sequence != io->membership_sequence || now_ms >= io->expires_ms) {
            atomic_store(&io->cancel, true);
            withdraw(io);
        }
        if (!atomic_load(&io->done)) return 0;
        int error = pthread_join(io->thread, NULL);
        if (error) return error;
        io->running = false;
        if (io->error || atomic_load(&io->cancel)) {
            withdraw(io);
            return io->error ? io->error : ECANCELED;
        }
        io->cycles = io->next_cycles;
        io->active = true;
        io->watcher = io->cycles == QUORUM_CYCLES;
    }
    if (!view || !owner || view->phase != MSCPD_JOIN_REBUILD) {
        withdraw(io);
        return 0;
    }
    if (io->active && (io->membership_sequence != view->membership_sequence
        || (now_ms >= io->next_ms && now_ms - io->next_ms >= interval_ms))) withdraw(io);
    if (now_ms < io->next_ms) return 0;
    io->was_active = io->active;
    io->submitted_cycles = io->cycles;
    io->submitted = *view;
    io->owner = *owner;
    io->path = path;
    io->first_lbn = first_lbn;
    io->membership_sequence = view->membership_sequence;
    io->next_ms = now_ms + interval_ms;
    io->expires_ms = io->next_ms;
    atomic_init(&io->done, false);
    atomic_init(&io->cancel, false);
    int error = pthread_create(&io->thread, NULL, run_cycle, io);
    if (error) withdraw(io);
    else io->running = true;
    return error;
}

int mscpd_quorum_io_stop(struct mscpd_quorum_io *io)
{
    if (io->running) {
        atomic_store(&io->cancel, true);
        int error = pthread_join(io->thread, NULL);
        if (error) return error;
        io->running = false;
    }
    withdraw(io);
    return 0;
}
