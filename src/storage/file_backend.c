/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>

struct mscpd_file_backend {
    int fd;
    struct mscpd_storage_info info;
    uint64_t device;
    uint64_t inode;
    struct mscpd_storage_io_ops io;
    void *io_context;
    bool file_changed;
};

static void store_identity_u64(uint8_t output[8], uint64_t value)
{
    size_t index;

    for (index = 0U; index < 8U; ++index) {
        output[index] = (uint8_t)(value >> (index * 8U));
    }
}

static ssize_t posix_pread(
    void *context,
    int fd,
    void *buffer,
    size_t length,
    off_t offset
)
{
    (void)context;
    return pread(fd, buffer, length, offset);
}

static ssize_t posix_pwrite(
    void *context,
    int fd,
    const void *buffer,
    size_t length,
    off_t offset
)
{
    (void)context;
    return pwrite(fd, buffer, length, offset);
}

static int posix_fdatasync(void *context, int fd)
{
    (void)context;
    return fdatasync(fd);
}

static int posix_fstat(void *context, int fd, struct stat *status)
{
    (void)context;
    return fstat(fd, status);
}

static const struct mscpd_storage_io_ops posix_io = {
    posix_pread,
    posix_pwrite,
    posix_fdatasync,
    posix_fstat
};

const struct mscpd_storage_io_ops *mscpd_storage_posix_io(void)
{
    return &posix_io;
}

static bool io_valid(const struct mscpd_storage_io_ops *io)
{
    return io != NULL
        && io->pread_fn != NULL
        && io->pwrite_fn != NULL
        && io->fdatasync_fn != NULL
        && io->fstat_fn != NULL;
}

static struct mscpd_storage_result stat_to_info(
    const struct stat *status,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    struct mscpd_storage_info *info
)
{
    uint64_t size;
    uint64_t blocks;

    if (status == NULL || info == NULL || !S_ISREG(status->st_mode)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    if (status->st_size <= 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    size = (uint64_t)status->st_size;
    if (size > MSCPD_STORAGE_MAX_BACKEND_SIZE || size % block_size != 0U) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    blocks = size / block_size;
    if (blocks == 0U || blocks > (uint64_t)UINT32_MAX + UINT64_C(1)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EOVERFLOW);
    }
    info->type = MSCPD_STORAGE_BACKEND_FILE_IMAGE;
    info->media_type = MSCPD_STORAGE_MEDIA_FIXED;
    info->capabilities = MSCPD_STORAGE_CAP_READ;
    if (mode == MSCPD_STORAGE_READ_WRITE) {
        info->capabilities |= MSCPD_STORAGE_CAP_WRITE
            | MSCPD_STORAGE_CAP_SYNCHRONIZE;
    }
    info->identity.type = MSCPD_STORAGE_IDENTITY_FILE_OBJECT;
    store_identity_u64(info->identity.value, (uint64_t)status->st_dev);
    store_identity_u64(info->identity.value + 8U, (uint64_t)status->st_ino);
    info->size = size;
    info->block_count = blocks;
    info->maximum_lbn = (uint32_t)(blocks - 1U);
    info->block_size = block_size;
    info->mode = mode;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result close_after_error(
    int fd,
    struct mscpd_storage_result result
)
{
    int preserved_errno = result.saved_errno;

    (void)close(fd);
    errno = preserved_errno;
    return result;
}

static struct mscpd_storage_result check_unchanged(struct mscpd_file_backend *file)
{
    struct stat status;
    int call_result;
    int saved_errno;

    if (file->file_changed) {
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    do {
        errno = 0;
        call_result = file->io.fstat_fn(file->io_context, file->fd, &status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (!S_ISREG(status.st_mode)
        || (uint64_t)status.st_dev != file->device
        || (uint64_t)status.st_ino != file->inode
        || status.st_size < 0
        || (uint64_t)status.st_size != file->info.size) {
        file->file_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result file_read_exact(
    void *context,
    uint64_t offset,
    uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_file_backend *file = context;
    struct mscpd_storage_result result = check_unchanged(file);
    uint64_t transferred = 0U;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (transferred < length) {
        size_t remaining = (size_t)((uint64_t)length - transferred);
        ssize_t count;

        errno = 0;
        count = file->io.pread_fn(
            file->io_context,
            file->fd,
            buffer + (size_t)transferred,
            remaining,
            (off_t)(offset + transferred)
        );
        if (count < 0) {
            int saved_errno = errno;

            if (saved_errno == EINTR) {
                continue;
            }
            return mscpd_storage_make_result(MSCPD_STORAGE_IO, transferred, saved_errno);
        }
        if (count == 0) {
            file->file_changed = true;
            return mscpd_storage_make_result(
                MSCPD_STORAGE_BACKEND_CHANGED, transferred, 0);
        }
        if ((uint64_t)count > (uint64_t)remaining) {
            return mscpd_storage_make_result(
                MSCPD_STORAGE_INTERNAL, transferred, EOVERFLOW);
        }
        transferred += (uint64_t)count;
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, transferred, 0);
}

static enum mscpd_storage_status write_error_status(int saved_errno)
{
    if (saved_errno == ENOSPC || saved_errno == EDQUOT || saved_errno == EFBIG) {
        return MSCPD_STORAGE_NO_SPACE;
    }
    return MSCPD_STORAGE_IO;
}

static struct mscpd_storage_result file_write_exact(
    void *context,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_file_backend *file = context;
    struct mscpd_storage_result result = check_unchanged(file);
    uint64_t transferred = 0U;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (transferred < length) {
        size_t remaining = (size_t)((uint64_t)length - transferred);
        ssize_t count;

        errno = 0;
        count = file->io.pwrite_fn(
            file->io_context,
            file->fd,
            buffer + (size_t)transferred,
            remaining,
            (off_t)(offset + transferred)
        );
        if (count < 0) {
            int saved_errno = errno;

            if (saved_errno == EINTR) {
                continue;
            }
            return mscpd_storage_make_result(
                write_error_status(saved_errno), transferred, saved_errno);
        }
        if (count == 0) {
            return mscpd_storage_make_result(MSCPD_STORAGE_IO, transferred, 0);
        }
        if ((uint64_t)count > (uint64_t)remaining) {
            return mscpd_storage_make_result(
                MSCPD_STORAGE_INTERNAL, transferred, EOVERFLOW);
        }
        transferred += (uint64_t)count;
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, transferred, 0);
}

static struct mscpd_storage_result file_synchronize(void *context)
{
    struct mscpd_file_backend *file = context;
    struct mscpd_storage_result result = check_unchanged(file);
    int call_result;
    int saved_errno;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    do {
        errno = 0;
        call_result = file->io.fdatasync_fn(file->io_context, file->fd);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_SYNC_FAILED, 0U, saved_errno);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result file_close(void *context)
{
    struct mscpd_file_backend *file = context;
    struct mscpd_storage_result result = mscpd_storage_make_result(
        MSCPD_STORAGE_OK, 0U, 0);

    if (flock(file->fd, LOCK_UN) != 0) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    if (close(file->fd) != 0 && result.status == MSCPD_STORAGE_OK) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    free(file);
    return result;
}

static const struct mscpd_storage_backend_ops file_ops = {
    file_read_exact,
    file_write_exact,
    file_synchronize,
    file_close
};

struct mscpd_storage_result mscpd_file_backend_open(
    const struct mscpd_storage_config *config,
    const struct mscpd_storage_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
)
{
    struct stat path_status;
    struct stat fd_status;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    struct mscpd_file_backend *file;
    int flags;
    int fd;
    int saved_errno;

    if (storage != NULL) {
        *storage = NULL;
    }
    if (config == NULL || storage == NULL || config->path == NULL
        || config->path[0] != '/'
        || config->type != MSCPD_STORAGE_BACKEND_FILE_IMAGE
        || (config->mode != MSCPD_STORAGE_READ_ONLY
            && config->mode != MSCPD_STORAGE_READ_WRITE)
        || config->block_size != MSCPD_STORAGE_BLOCK_SIZE || !io_valid(io)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    if (lstat(config->path, &path_status) != 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (!S_ISREG(path_status.st_mode)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    flags = (config->mode == MSCPD_STORAGE_READ_ONLY ? O_RDONLY : O_RDWR)
        | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    fd = open(config->path, flags);
    if (fd < 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (io->fstat_fn(io_context, fd, &fd_status) != 0) {
        saved_errno = errno;
        return close_after_error(
            fd, mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno));
    }
    result = stat_to_info(&fd_status, config->mode, config->block_size, &info);
    if (result.status != MSCPD_STORAGE_OK) {
        return close_after_error(fd, result);
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        saved_errno = errno;
        if (saved_errno == EAGAIN
#if EWOULDBLOCK != EAGAIN
            || saved_errno == EWOULDBLOCK
#endif
        ) {
            return close_after_error(
                fd, mscpd_storage_make_result(MSCPD_STORAGE_LOCKED, 0U, saved_errno));
        }
        return close_after_error(
            fd, mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno));
    }
    file = calloc(1U, sizeof(*file));
    if (file == NULL) {
        saved_errno = errno;
        (void)flock(fd, LOCK_UN);
        return close_after_error(
            fd, mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, saved_errno));
    }
    file->fd = fd;
    file->info = info;
    file->device = (uint64_t)fd_status.st_dev;
    file->inode = (uint64_t)fd_status.st_ino;
    file->io = *io;
    file->io_context = io_context;
    file->file_changed = false;
    result = mscpd_storage_create(&info, &file_ops, file, storage);
    if (result.status != MSCPD_STORAGE_OK) {
        (void)file_close(file);
    }
    return result;
}
