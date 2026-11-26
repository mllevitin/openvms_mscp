/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "backend_internal.h"
#include "block_backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct mscpd_block_backend {
    int fd;
    struct mscpd_storage_info info;
    uint64_t device;
    struct mscpd_block_io_ops io;
    void *io_context;
    bool backend_changed;
    char path[];
};

static void store_identity_u64(uint8_t output[8], uint64_t value)
{
    size_t index;

    for (index = 0U; index < 8U; ++index) {
        output[index] = (uint8_t)(value >> (index * 8U));
    }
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

static int posix_get_size(void *context, int fd, uint64_t *size)
{
    (void)context;
    return ioctl(fd, BLKGETSIZE64, size);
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

static int posix_fsync(void *context, int fd)
{
    (void)context;
    return fsync(fd);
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

static const struct mscpd_block_io_ops posix_io = {
    posix_stat,
    posix_open,
    posix_fstat,
    posix_get_size,
    posix_pread,
    posix_pwrite,
    posix_fsync,
    posix_flock,
    posix_close
};

static bool io_valid(const struct mscpd_block_io_ops *io)
{
    return io != NULL
        && io->stat_fn != NULL
        && io->open_fn != NULL
        && io->fstat_fn != NULL
        && io->get_size_fn != NULL
        && io->pread_fn != NULL
        && io->pwrite_fn != NULL
        && io->fsync_fn != NULL
        && io->flock_fn != NULL
        && io->close_fn != NULL;
}

static bool mode_valid(enum mscpd_storage_mode mode)
{
    return mode == MSCPD_STORAGE_READ_ONLY || mode == MSCPD_STORAGE_READ_WRITE;
}

static bool lock_error(int saved_errno)
{
    return saved_errno == EBUSY || saved_errno == EAGAIN
#if EWOULDBLOCK != EAGAIN
        || saved_errno == EWOULDBLOCK
#endif
        ;
}

static bool device_gone_error(int saved_errno)
{
    return saved_errno == ENODEV || saved_errno == ENXIO;
}

static struct mscpd_storage_result close_after_error(
    const struct mscpd_block_io_ops *io,
    void *io_context,
    int fd,
    struct mscpd_storage_result result
)
{
    int preserved_errno = result.saved_errno;

    (void)io->close_fn(io_context, fd);
    errno = preserved_errno;
    return result;
}

static struct mscpd_storage_result size_to_info(
    uint64_t device,
    uint64_t size,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    struct mscpd_storage_info *info
)
{
    uint64_t blocks;

    if (info == NULL || size == 0U || size > MSCPD_STORAGE_MAX_BACKEND_SIZE
        || size % block_size != 0U) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    blocks = size / block_size;
    if (blocks == 0U || blocks > (uint64_t)UINT32_MAX + UINT64_C(1)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EOVERFLOW);
    }
    memset(info, 0, sizeof(*info));
    info->type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE;
    info->media_type = MSCPD_STORAGE_MEDIA_FIXED;
    info->capabilities = MSCPD_STORAGE_CAP_READ;
    if (mode == MSCPD_STORAGE_READ_WRITE) {
        info->capabilities |= MSCPD_STORAGE_CAP_WRITE
            | MSCPD_STORAGE_CAP_SYNCHRONIZE;
    }
    info->identity.type = MSCPD_STORAGE_IDENTITY_DEVICE;
    store_identity_u64(info->identity.value, device);
    info->size = size;
    info->block_count = blocks;
    info->maximum_lbn = (uint32_t)(blocks - 1U);
    info->block_size = block_size;
    info->mode = mode;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result get_size(
    struct mscpd_block_backend *block,
    uint64_t *size
)
{
    int call_result;
    int saved_errno;

    do {
        errno = 0;
        call_result = block->io.get_size_fn(
            block->io_context, block->fd, size);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result check_path_identity(
    struct mscpd_block_backend *block
)
{
    struct stat path_status;
    int call_result;
    int saved_errno;

    if (block->backend_changed) {
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    do {
        errno = 0;
        call_result = block->io.stat_fn(
            block->io_context, block->path, &path_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        if (saved_errno == ENOENT || device_gone_error(saved_errno)) {
            block->backend_changed = true;
            return mscpd_storage_make_result(
                MSCPD_STORAGE_BACKEND_CHANGED, 0U, saved_errno);
        }
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (!S_ISBLK(path_status.st_mode)
        || (uint64_t)path_status.st_rdev != block->device) {
        block->backend_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result classify_operation_error(
    struct mscpd_block_backend *block,
    enum mscpd_storage_status fallback_status,
    uint64_t transferred,
    int saved_errno
)
{
    struct mscpd_storage_result path_result;

    if (device_gone_error(saved_errno)) {
        block->backend_changed = true;
        return mscpd_storage_make_result(
            MSCPD_STORAGE_BACKEND_CHANGED, transferred, saved_errno);
    }
    path_result = check_path_identity(block);
    if (path_result.status == MSCPD_STORAGE_BACKEND_CHANGED) {
        return mscpd_storage_make_result(
            MSCPD_STORAGE_BACKEND_CHANGED, transferred, saved_errno);
    }
    return mscpd_storage_make_result(
        fallback_status, transferred, saved_errno);
}

static struct mscpd_storage_result check_unchanged(
    struct mscpd_block_backend *block
)
{
    struct stat fd_status;
    struct mscpd_storage_result result;
    uint64_t size = 0U;
    int call_result;
    int saved_errno;

    result = check_path_identity(block);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    do {
        errno = 0;
        call_result = block->io.fstat_fn(
            block->io_context, block->fd, &fd_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return classify_operation_error(
            block, MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    result = get_size(block, &size);
    if (result.status != MSCPD_STORAGE_OK) {
        return classify_operation_error(
            block, MSCPD_STORAGE_IO, 0U, result.saved_errno);
    }
    if (!S_ISBLK(fd_status.st_mode)
        || (uint64_t)fd_status.st_rdev != block->device
        || size != block->info.size) {
        block->backend_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result block_read_exact(
    void *context,
    uint64_t offset,
    uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_block_backend *block = context;
    struct mscpd_storage_result result = check_unchanged(block);
    uint64_t transferred = 0U;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (transferred < length) {
        size_t remaining = (size_t)((uint64_t)length - transferred);
        ssize_t count;

        errno = 0;
        count = block->io.pread_fn(
            block->io_context,
            block->fd,
            buffer + (size_t)transferred,
            remaining,
            (off_t)(offset + transferred)
        );
        if (count < 0) {
            int saved_errno = errno;

            if (saved_errno == EINTR) {
                continue;
            }
            return classify_operation_error(
                block, MSCPD_STORAGE_IO, transferred, saved_errno);
        }
        if (count == 0) {
            block->backend_changed = true;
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

static struct mscpd_storage_result block_write_exact(
    void *context,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_block_backend *block = context;
    struct mscpd_storage_result result = check_unchanged(block);
    uint64_t transferred = 0U;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (transferred < length) {
        size_t remaining = (size_t)((uint64_t)length - transferred);
        ssize_t count;

        errno = 0;
        count = block->io.pwrite_fn(
            block->io_context,
            block->fd,
            buffer + (size_t)transferred,
            remaining,
            (off_t)(offset + transferred)
        );
        if (count < 0) {
            int saved_errno = errno;

            if (saved_errno == EINTR) {
                continue;
            }
            return classify_operation_error(
                block, write_error_status(saved_errno), transferred, saved_errno);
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

static struct mscpd_storage_result block_synchronize(void *context)
{
    struct mscpd_block_backend *block = context;
    struct mscpd_storage_result result = check_unchanged(block);
    int call_result;
    int saved_errno;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    do {
        errno = 0;
        call_result = block->io.fsync_fn(block->io_context, block->fd);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return classify_operation_error(
            block, MSCPD_STORAGE_SYNC_FAILED, 0U, saved_errno);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result block_close(void *context)
{
    struct mscpd_block_backend *block = context;
    struct mscpd_storage_result result = mscpd_storage_make_result(
        MSCPD_STORAGE_OK, 0U, 0);
    int call_result;

    do {
        errno = 0;
        call_result = block->io.flock_fn(
            block->io_context, block->fd, LOCK_UN);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    if (block->io.close_fn(block->io_context, block->fd) != 0
        && result.status == MSCPD_STORAGE_OK) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    free(block);
    return result;
}

static const struct mscpd_storage_backend_ops block_ops = {
    block_read_exact,
    block_write_exact,
    block_synchronize,
    block_close
};

struct mscpd_storage_result mscpd_block_backend_open_with_io(
    const struct mscpd_storage_config *config,
    const struct mscpd_block_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
)
{
    struct stat path_status;
    struct stat fd_status;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    struct mscpd_block_backend *block;
    uint64_t size = 0U;
    int call_result;
    int flags;
    int fd;
    int saved_errno;
    size_t path_length;

    if (storage != NULL) {
        *storage = NULL;
    }
    if (config == NULL || storage == NULL || config->path == NULL
        || config->path[0] != '/'
        || config->type != MSCPD_STORAGE_BACKEND_BLOCK_DEVICE
        || !mode_valid(config->mode)
        || config->block_size != MSCPD_STORAGE_BLOCK_SIZE || !io_valid(io)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    /*
     * Stable Linux device names are normally administrator-controlled
     * /dev/disk/by-id symlinks. Follow the configured alias here, then
     * require the opened descriptor to remain the same block st_rdev before
     * capacity, locking, or I/O is attempted.
     */
    do {
        errno = 0;
        call_result = io->stat_fn(io_context, config->path, &path_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (!S_ISBLK(path_status.st_mode)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    flags = (config->mode == MSCPD_STORAGE_READ_ONLY ? O_RDONLY : O_RDWR)
        | O_CLOEXEC | O_NONBLOCK | O_EXCL;
    do {
        errno = 0;
        fd = io->open_fn(io_context, config->path, flags);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        saved_errno = errno;
        return mscpd_storage_make_result(
            lock_error(saved_errno) ? MSCPD_STORAGE_LOCKED : MSCPD_STORAGE_IO,
            0U, saved_errno);
    }
    do {
        errno = 0;
        call_result = io->fstat_fn(io_context, fd, &fd_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno));
    }
    if (!S_ISBLK(fd_status.st_mode)
        || (uint64_t)fd_status.st_rdev != (uint64_t)path_status.st_rdev) {
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0));
    }
    do {
        errno = 0;
        call_result = io->get_size_fn(io_context, fd, &size);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno));
    }
    result = size_to_info((uint64_t)fd_status.st_rdev, size,
        config->mode, config->block_size, &info);
    if (result.status != MSCPD_STORAGE_OK) {
        return close_after_error(io, io_context, fd, result);
    }
    do {
        errno = 0;
        call_result = io->flock_fn(io_context, fd, LOCK_EX | LOCK_NB);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(
                lock_error(saved_errno) ? MSCPD_STORAGE_LOCKED : MSCPD_STORAGE_IO,
                0U, saved_errno));
    }
    path_length = strlen(config->path);
    if (path_length > SIZE_MAX - sizeof(*block) - 1U) {
        (void)io->flock_fn(io_context, fd, LOCK_UN);
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EOVERFLOW));
    }
    block = calloc(1U, sizeof(*block) + path_length + 1U);
    if (block == NULL) {
        saved_errno = errno;
        (void)io->flock_fn(io_context, fd, LOCK_UN);
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, saved_errno));
    }
    block->fd = fd;
    block->info = info;
    block->device = (uint64_t)fd_status.st_rdev;
    block->io = *io;
    block->io_context = io_context;
    block->backend_changed = false;
    memcpy(block->path, config->path, path_length + 1U);
    result = mscpd_storage_create(&info, &block_ops, block, storage);
    if (result.status != MSCPD_STORAGE_OK) {
        (void)block_close(block);
    }
    return result;
}

struct mscpd_storage_result mscpd_block_backend_open(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
)
{
    return mscpd_block_backend_open_with_io(config, &posix_io, NULL, storage);
}
