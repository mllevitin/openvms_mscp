/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/tape/backend.h"

#include "backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mtio.h>
#include <unistd.h>

struct mscpd_tape {
    int fd;
    enum mscpd_tape_mode mode;
    uint64_t device;
    struct mscpd_tape_io_ops io;
    void *io_context;
    bool backend_changed;
    char path[];
};

static struct mscpd_tape_result make_result(
    enum mscpd_tape_status status,
    uint32_t bytes_transferred,
    int saved_errno
)
{
    struct mscpd_tape_result result;

    result.status = status;
    result.bytes_transferred = bytes_transferred;
    result.saved_errno = saved_errno;
    return result;
}

static int posix_stat(void *context, const char *path, struct stat *status)
{
    (void)context;
    return stat(path, status);
}

static int posix_open(void *context, const char *path, int flags)
{
    (void)context;
    return open(path, flags);
}

static int posix_fstat(void *context, int fd, struct stat *status)
{
    (void)context;
    return fstat(fd, status);
}

static int posix_get_status(void *context, int fd, struct mtget *status)
{
    (void)context;
    return ioctl(fd, MTIOCGET, status);
}

static int posix_operation(
    void *context,
    int fd,
    short operation,
    int count
)
{
    struct mtop command;

    (void)context;
    command.mt_op = operation;
    command.mt_count = count;
    return ioctl(fd, MTIOCTOP, &command);
}

static ssize_t posix_read(
    void *context,
    int fd,
    void *buffer,
    size_t length
)
{
    (void)context;
    return read(fd, buffer, length);
}

static ssize_t posix_write(
    void *context,
    int fd,
    const void *buffer,
    size_t length
)
{
    (void)context;
    return write(fd, buffer, length);
}

static int posix_flock(void *context, int fd, int operation)
{
    (void)context;
    return flock(fd, operation);
}

static int posix_close(void *context, int fd)
{
    (void)context;
    return close(fd);
}

static const struct mscpd_tape_io_ops posix_io = {
    posix_stat,
    posix_open,
    posix_fstat,
    posix_get_status,
    posix_operation,
    posix_read,
    posix_write,
    posix_flock,
    posix_close
};

static bool io_valid(const struct mscpd_tape_io_ops *io)
{
    return io != NULL && io->stat_fn != NULL && io->open_fn != NULL
        && io->fstat_fn != NULL && io->get_status_fn != NULL
        && io->operation_fn != NULL && io->read_fn != NULL
        && io->write_fn != NULL && io->flock_fn != NULL
        && io->close_fn != NULL;
}

static bool mode_valid(enum mscpd_tape_mode mode)
{
    return mode == MSCPD_TAPE_READ_ONLY || mode == MSCPD_TAPE_READ_WRITE;
}

static bool lock_error(int saved_errno)
{
    return saved_errno == EBUSY || saved_errno == EAGAIN
#if EWOULDBLOCK != EAGAIN
        || saved_errno == EWOULDBLOCK
#endif
        ;
}

static bool no_media_error(int saved_errno)
{
#ifdef ENOMEDIUM
    if (saved_errno == ENOMEDIUM) {
        return true;
    }
#endif
    return saved_errno == ENXIO;
}

static bool gone_error(int saved_errno)
{
    return saved_errno == ENODEV || saved_errno == ENOENT;
}

static struct mscpd_tape_result check_identity(struct mscpd_tape *tape)
{
    struct stat status;
    int call_result;
    int saved_errno;

    if (tape == NULL) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    if (tape->backend_changed) {
        return make_result(MSCPD_TAPE_BACKEND_CHANGED, 0U, 0);
    }
    do {
        errno = 0;
        call_result = tape->io.stat_fn(tape->io_context, tape->path, &status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        if (gone_error(saved_errno)) {
            tape->backend_changed = true;
            return make_result(MSCPD_TAPE_BACKEND_CHANGED, 0U, saved_errno);
        }
        return make_result(MSCPD_TAPE_IO, 0U, saved_errno);
    }
    if (!S_ISCHR(status.st_mode) || (uint64_t)status.st_rdev != tape->device) {
        tape->backend_changed = true;
        return make_result(MSCPD_TAPE_BACKEND_CHANGED, 0U, 0);
    }
    return make_result(MSCPD_TAPE_OK, 0U, 0);
}

static struct mscpd_tape_result classify_error(
    struct mscpd_tape *tape,
    int saved_errno
)
{
    struct mscpd_tape_result identity;

    if (no_media_error(saved_errno)) {
        return make_result(MSCPD_TAPE_NO_MEDIA, 0U, saved_errno);
    }
    if (saved_errno == EROFS || saved_errno == EACCES) {
        return make_result(MSCPD_TAPE_WRITE_PROTECTED, 0U, saved_errno);
    }
    if (gone_error(saved_errno)) {
        tape->backend_changed = true;
        return make_result(MSCPD_TAPE_BACKEND_CHANGED, 0U, saved_errno);
    }
    identity = check_identity(tape);
    if (identity.status != MSCPD_TAPE_OK) {
        return identity;
    }
    return make_result(MSCPD_TAPE_IO, 0U, saved_errno);
}

static struct mscpd_tape_result get_status(
    struct mscpd_tape *tape,
    struct mtget *status
)
{
    struct mscpd_tape_result identity = check_identity(tape);
    int call_result;
    int saved_errno;

    if (identity.status != MSCPD_TAPE_OK) {
        return identity;
    }
    memset(status, 0, sizeof(*status));
    do {
        errno = 0;
        call_result = tape->io.get_status_fn(tape->io_context,
            tape->fd, status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return classify_error(tape, saved_errno);
    }
    return make_result(MSCPD_TAPE_OK, 0U, 0);
}

struct mscpd_tape_result mscpd_tape_open_with_io(
    const struct mscpd_tape_config *config,
    const struct mscpd_tape_io_ops *io,
    void *io_context,
    struct mscpd_tape **result
)
{
    struct mscpd_tape *tape;
    struct stat path_status;
    struct stat descriptor_status;
    size_t path_size;
    int flags;
    int fd;
    int call_result;
    int saved_errno;

    if (result == NULL) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    *result = NULL;
    if (config == NULL || config->path == NULL || config->path[0] != '/'
        || !mode_valid(config->mode) || !io_valid(io)) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    path_size = strlen(config->path);
    if (path_size == 0U || path_size >= 4096U) {
        return make_result(MSCPD_TAPE_INVALID, 0U, ENAMETOOLONG);
    }
    do {
        errno = 0;
        call_result = io->stat_fn(io_context, config->path, &path_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0 || !S_ISCHR(path_status.st_mode)) {
        saved_errno = call_result == 0 ? ENOTTY : errno;
        return make_result(MSCPD_TAPE_INVALID, 0U, saved_errno);
    }
    flags = (config->mode == MSCPD_TAPE_READ_WRITE ? O_RDWR : O_RDONLY)
        | O_NONBLOCK | O_CLOEXEC;
    do {
        errno = 0;
        fd = io->open_fn(io_context, config->path, flags);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        saved_errno = errno;
        if (no_media_error(saved_errno)) {
            return make_result(MSCPD_TAPE_NO_MEDIA, 0U, saved_errno);
        }
        return make_result(lock_error(saved_errno)
            ? MSCPD_TAPE_LOCKED : MSCPD_TAPE_IO, 0U, saved_errno);
    }
    do {
        errno = 0;
        call_result = io->fstat_fn(io_context, fd, &descriptor_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0 || !S_ISCHR(descriptor_status.st_mode)
        || descriptor_status.st_rdev != path_status.st_rdev) {
        saved_errno = call_result == 0 ? ENODEV : errno;
        (void)io->close_fn(io_context, fd);
        return make_result(MSCPD_TAPE_BACKEND_CHANGED, 0U, saved_errno);
    }
    do {
        errno = 0;
        call_result = io->flock_fn(io_context, fd, LOCK_EX | LOCK_NB);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        (void)io->close_fn(io_context, fd);
        return make_result(lock_error(saved_errno)
            ? MSCPD_TAPE_LOCKED : MSCPD_TAPE_IO, 0U, saved_errno);
    }
    tape = calloc(1U, sizeof(*tape) + path_size + 1U);
    if (tape == NULL) {
        (void)io->close_fn(io_context, fd);
        return make_result(MSCPD_TAPE_IO, 0U, ENOMEM);
    }
    tape->fd = fd;
    tape->mode = config->mode;
    tape->device = (uint64_t)descriptor_status.st_rdev;
    tape->io = *io;
    tape->io_context = io_context;
    memcpy(tape->path, config->path, path_size + 1U);
    *result = tape;
    return make_result(MSCPD_TAPE_OK, 0U, 0);
}

struct mscpd_tape_result mscpd_tape_open(
    const struct mscpd_tape_config *config,
    struct mscpd_tape **tape
)
{
#ifdef __linux__
    return mscpd_tape_open_with_io(config, &posix_io, NULL, tape);
#else
    /* Drive status uses Linux mt_gstat bits. */
    (void)posix_io;
    (void)config;
    (void)tape;
    return make_result(MSCPD_TAPE_UNSUPPORTED, 0U, ENOTSUP);
#endif
}

struct mscpd_tape_result mscpd_tape_probe(
    struct mscpd_tape *tape,
    struct mscpd_tape_info *info
)
{
    struct mtget status;
    struct mscpd_tape_result result;

    if (info == NULL) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    memset(info, 0, sizeof(*info));
    result = get_status(tape, &status);
    if (tape != NULL) {
        info->mode = tape->mode;
        info->device = tape->device;
    }
    if (result.status == MSCPD_TAPE_NO_MEDIA) {
        return result;
    }
    if (result.status != MSCPD_TAPE_OK) {
        return result;
    }
#ifdef __linux__
    info->media_present = GMT_ONLINE(status.mt_gstat) != 0;
    info->write_protected = GMT_WR_PROT(status.mt_gstat) != 0;
    info->beginning_of_tape = GMT_BOT(status.mt_gstat) != 0;
    info->end_of_tape = GMT_EOT(status.mt_gstat) != 0;
#else
    return make_result(MSCPD_TAPE_UNSUPPORTED, 0U, ENOTSUP);
#endif
    if (!info->media_present) {
        return make_result(MSCPD_TAPE_NO_MEDIA, 0U, 0);
    }
    return result;
}

static struct mscpd_tape_result prepare_data_operation(
    struct mscpd_tape *tape,
    bool write_operation
)
{
    struct mscpd_tape_info info;
    struct mscpd_tape_result result = mscpd_tape_probe(tape, &info);

    if (result.status != MSCPD_TAPE_OK) {
        return result;
    }
    if (write_operation && (tape->mode != MSCPD_TAPE_READ_WRITE
            || info.write_protected)) {
        return make_result(MSCPD_TAPE_WRITE_PROTECTED, 0U, EROFS);
    }
    return result;
}

struct mscpd_tape_result mscpd_tape_read_record(
    struct mscpd_tape *tape,
    uint8_t *buffer,
    uint32_t capacity
)
{
    struct mscpd_tape_result prepared;
    ssize_t bytes;
    int saved_errno;

    if (buffer == NULL || capacity == 0U || capacity > MSCPD_TAPE_MAX_RECORD) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    prepared = prepare_data_operation(tape, false);
    if (prepared.status != MSCPD_TAPE_OK) {
        return prepared;
    }
    do {
        errno = 0;
        bytes = tape->io.read_fn(tape->io_context, tape->fd, buffer, capacity);
    } while (bytes < 0 && errno == EINTR);
    if (bytes < 0) {
        saved_errno = errno;
        return classify_error(tape, saved_errno);
    }
    if (bytes == 0) {
        return make_result(MSCPD_TAPE_TAPE_MARK, 0U, 0);
    }
    if ((uint64_t)bytes > capacity) {
        return make_result(MSCPD_TAPE_IO, 0U, EOVERFLOW);
    }
    return make_result(MSCPD_TAPE_OK, (uint32_t)bytes, 0);
}

struct mscpd_tape_result mscpd_tape_write_record(
    struct mscpd_tape *tape,
    const uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_tape_result prepared;
    ssize_t bytes;
    int saved_errno;

    if (buffer == NULL || length == 0U || length > MSCPD_TAPE_MAX_RECORD) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    prepared = prepare_data_operation(tape, true);
    if (prepared.status != MSCPD_TAPE_OK) {
        return prepared;
    }
    do {
        errno = 0;
        bytes = tape->io.write_fn(tape->io_context, tape->fd, buffer, length);
    } while (bytes < 0 && errno == EINTR);
    if (bytes < 0) {
        saved_errno = errno;
        return classify_error(tape, saved_errno);
    }
    if ((uint64_t)bytes != length) {
        return make_result(MSCPD_TAPE_IO,
            bytes > 0 ? (uint32_t)bytes : 0U, EIO);
    }
    return make_result(MSCPD_TAPE_OK, length, 0);
}

static struct mscpd_tape_result run_operation(
    struct mscpd_tape *tape,
    short operation,
    int count,
    bool write_operation
)
{
    struct mscpd_tape_result prepared =
        prepare_data_operation(tape, write_operation);
    int call_result;
    int saved_errno;

    if (prepared.status != MSCPD_TAPE_OK) {
        return prepared;
    }
    do {
        errno = 0;
        call_result = tape->io.operation_fn(tape->io_context, tape->fd,
            operation, count);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return classify_error(tape, saved_errno);
    }
    return make_result(MSCPD_TAPE_OK, 0U, 0);
}

struct mscpd_tape_result mscpd_tape_write_marks(
    struct mscpd_tape *tape,
    uint32_t count
)
{
    if (count == 0U || count > (uint32_t)INT_MAX) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    return run_operation(tape, MTWEOF, (int)count, true);
}

struct mscpd_tape_result mscpd_tape_space_records(
    struct mscpd_tape *tape,
    int32_t count
)
{
    struct mscpd_tape_info info;
    struct mscpd_tape_result prepared;
    struct mscpd_tape_result status_result;
    struct mtget before;
    struct mtget after;
    int call_result;
    int saved_errno;
    int operation_count;
    int64_t before_file;
    int64_t after_file;

    if (count == 0 || count == INT32_MIN) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    prepared = mscpd_tape_probe(tape, &info);
    if (prepared.status != MSCPD_TAPE_OK) {
        return prepared;
    }
    status_result = get_status(tape, &before);
    if (status_result.status != MSCPD_TAPE_OK) {
        return status_result;
    }
    operation_count = count > 0 ? (int)count : (int)-count;
    do {
        errno = 0;
        call_result = tape->io.operation_fn(tape->io_context, tape->fd,
            count > 0 ? MTFSR : MTBSR, operation_count);
    } while (call_result != 0 && errno == EINTR);
    if (call_result == 0) {
        return make_result(MSCPD_TAPE_OK, 0U, 0);
    }
    saved_errno = errno;

    /* Linux st reports EIO when SCSI SPACE BLOCKS stops at a filemark.
     * In that case its public MTIOCGET state advances exactly one file in
     * the requested direction.  Preserve real EIO when the file numbers
     * are unknown or the position did not cross a filemark. */
    if (saved_errno == EIO) {
        status_result = get_status(tape, &after);
        if (status_result.status != MSCPD_TAPE_OK) {
            return status_result;
        }
        before_file = (int64_t)before.mt_fileno;
        after_file = (int64_t)after.mt_fileno;
        if (before_file >= 0 && after_file >= 0
            && ((count > 0 && after_file == before_file + 1)
                || (count < 0 && after_file + 1 == before_file))) {
            return make_result(MSCPD_TAPE_TAPE_MARK, 0U, saved_errno);
        }
    }
    return classify_error(tape, saved_errno);
}

struct mscpd_tape_result mscpd_tape_space_marks(
    struct mscpd_tape *tape,
    int32_t count
)
{
    if (count == 0 || count == INT32_MIN) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    return run_operation(tape, count > 0 ? MTFSF : MTBSF,
        count > 0 ? (int)count : (int)-count, false);
}

struct mscpd_tape_result mscpd_tape_rewind(struct mscpd_tape *tape)
{
    return run_operation(tape, MTREW, 1, false);
}

struct mscpd_tape_result mscpd_tape_erase(struct mscpd_tape *tape)
{
    return run_operation(tape, MTERASE, 1, true);
}

struct mscpd_tape_result mscpd_tape_unload(struct mscpd_tape *tape)
{
    return run_operation(tape, MTOFFL, 1, false);
}

struct mscpd_tape_result mscpd_tape_synchronize(struct mscpd_tape *tape)
{
    struct mscpd_tape_info info;
    struct mscpd_tape_result prepared = mscpd_tape_probe(tape, &info);

    if (prepared.status != MSCPD_TAPE_OK) {
        return prepared;
    }
    if (tape->mode == MSCPD_TAPE_READ_ONLY) {
        return make_result(MSCPD_TAPE_OK, 0U, 0);
    }
    /* A non-immediate SCSI WRITE FILEMARKS with count zero flushes the
     * device buffer without changing the recorded tape format. */
    return run_operation(tape, MTWEOF, 0, true);
}

struct mscpd_tape_result mscpd_tape_close(struct mscpd_tape **tape)
{
    struct mscpd_tape *owned;
    int call_result;
    int saved_errno = 0;

    if (tape == NULL || *tape == NULL) {
        return make_result(MSCPD_TAPE_INVALID, 0U, EINVAL);
    }
    owned = *tape;
    *tape = NULL;
    do {
        errno = 0;
        call_result = owned->io.close_fn(owned->io_context, owned->fd);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
    }
    memset(owned, 0, sizeof(*owned));
    free(owned);
    return call_result == 0 ? make_result(MSCPD_TAPE_OK, 0U, 0)
        : make_result(MSCPD_TAPE_IO, 0U, saved_errno);
}

const char *mscpd_tape_status_name(enum mscpd_tape_status status)
{
    switch (status) {
    case MSCPD_TAPE_OK: return "OK";
    case MSCPD_TAPE_INVALID: return "INVALID";
    case MSCPD_TAPE_NO_MEDIA: return "NO_MEDIA";
    case MSCPD_TAPE_WRITE_PROTECTED: return "WRITE_PROTECTED";
    case MSCPD_TAPE_TAPE_MARK: return "TAPE_MARK";
    case MSCPD_TAPE_BEGINNING_OF_TAPE: return "BEGINNING_OF_TAPE";
    case MSCPD_TAPE_END_OF_TAPE: return "END_OF_TAPE";
    case MSCPD_TAPE_POSITION_LOST: return "POSITION_LOST";
    case MSCPD_TAPE_IO: return "IO";
    case MSCPD_TAPE_LOCKED: return "LOCKED";
    case MSCPD_TAPE_BACKEND_CHANGED: return "BACKEND_CHANGED";
    case MSCPD_TAPE_UNSUPPORTED: return "UNSUPPORTED";
    default: return "UNKNOWN";
    }
}
