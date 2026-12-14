/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "backend_internal.h"
#include "optical_backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/cdrom.h>
#include <linux/fs.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct mscpd_optical_backend {
    int fd;
    struct mscpd_storage_info info;
    uint64_t device;
    struct mscpd_optical_io_ops io;
    void *io_context;
    bool backend_changed;
    bool media_changed;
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

static int posix_drive_status(void *context, int fd)
{
    (void)context;
    return ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT);
}

static int posix_media_changed(void *context, int fd)
{
    (void)context;
    return ioctl(fd, CDROM_MEDIA_CHANGED, CDSL_CURRENT);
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

static const struct mscpd_optical_io_ops posix_io = {
    posix_stat,
    posix_open,
    posix_fstat,
    posix_drive_status,
    posix_media_changed,
    posix_get_size,
    posix_pread,
    posix_flock,
    posix_close
};

static bool io_valid(const struct mscpd_optical_io_ops *io)
{
    return io != NULL
        && io->stat_fn != NULL
        && io->open_fn != NULL
        && io->fstat_fn != NULL
        && io->drive_status_fn != NULL
        && io->media_changed_fn != NULL
        && io->get_size_fn != NULL
        && io->pread_fn != NULL
        && io->flock_fn != NULL
        && io->close_fn != NULL;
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
    const struct mscpd_optical_io_ops *io,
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

static struct mscpd_storage_result optical_info(
    uint64_t device,
    uint64_t size,
    uint32_t block_size,
    struct mscpd_storage_info *info
)
{
    uint64_t blocks;

    if (info == NULL || size > MSCPD_STORAGE_MAX_BACKEND_SIZE
        || size % block_size != 0U) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    blocks = size / block_size;
    if (blocks > (uint64_t)UINT32_MAX + UINT64_C(1)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EOVERFLOW);
    }
    memset(info, 0, sizeof(*info));
    info->type = MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE;
    info->media_type = MSCPD_STORAGE_MEDIA_REMOVABLE;
    info->capabilities = MSCPD_STORAGE_CAP_READ;
    info->identity.type = MSCPD_STORAGE_IDENTITY_DEVICE;
    store_identity_u64(info->identity.value, device);
    info->size = size;
    info->block_count = blocks;
    info->maximum_lbn = blocks != 0U ? (uint32_t)(blocks - 1U) : 0U;
    info->block_size = block_size;
    info->mode = MSCPD_STORAGE_READ_ONLY;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result check_path_identity(
    struct mscpd_optical_backend *optical
)
{
    struct stat path_status;
    int call_result;
    int saved_errno;

    if (optical->backend_changed) {
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    if (optical->media_changed) {
        return mscpd_storage_make_result(MSCPD_STORAGE_MEDIA_CHANGED, 0U, 0);
    }
    do {
        errno = 0;
        call_result = optical->io.stat_fn(
            optical->io_context, optical->path, &path_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        if (saved_errno == ENOENT || device_gone_error(saved_errno)) {
            optical->backend_changed = true;
            return mscpd_storage_make_result(
                MSCPD_STORAGE_BACKEND_CHANGED, 0U, saved_errno);
        }
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, saved_errno);
    }
    if (!S_ISBLK(path_status.st_mode)
        || (uint64_t)path_status.st_rdev != optical->device) {
        optical->backend_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result get_drive_status(
    struct mscpd_optical_backend *optical,
    int *status
)
{
    int call_result;

    do {
        errno = 0;
        call_result = optical->io.drive_status_fn(
            optical->io_context, optical->fd);
    } while (call_result < 0 && errno == EINTR);
    if (call_result < 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    *status = call_result;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result get_media_changed(
    struct mscpd_optical_backend *optical,
    int *changed
)
{
    int call_result;

    do {
        errno = 0;
        call_result = optical->io.media_changed_fn(
            optical->io_context, optical->fd);
    } while (call_result < 0 && errno == EINTR);
    if (call_result < 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    if (call_result != 0 && call_result != 1) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EPROTO);
    }
    *changed = call_result;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result get_size(
    struct mscpd_optical_backend *optical,
    uint64_t *size
)
{
    int call_result;

    do {
        errno = 0;
        call_result = optical->io.get_size_fn(
            optical->io_context, optical->fd, size);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result classify_operation_error(
    struct mscpd_optical_backend *optical,
    uint64_t transferred,
    int saved_errno
);

static struct mscpd_storage_result check_unchanged(
    struct mscpd_optical_backend *optical
)
{
    struct stat fd_status;
    struct mscpd_storage_result result;
    uint64_t size = 0U;
    int drive_status = CDS_NO_INFO;
    int changed = 0;
    int call_result;
    int saved_errno;

    result = check_path_identity(optical);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    do {
        errno = 0;
        call_result = optical->io.fstat_fn(
            optical->io_context, optical->fd, &fd_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        saved_errno = errno;
        return classify_operation_error(optical, 0U, saved_errno);
    }
    result = get_drive_status(optical, &drive_status);
    if (result.status != MSCPD_STORAGE_OK) {
        return classify_operation_error(optical, 0U, result.saved_errno);
    }
    if (drive_status != CDS_DISC_OK) {
        optical->media_changed = true;
        return mscpd_storage_make_result(
            MSCPD_STORAGE_MEDIA_CHANGED, 0U, ENOMEDIUM);
    }
    result = get_media_changed(optical, &changed);
    if (result.status != MSCPD_STORAGE_OK) {
        return classify_operation_error(optical, 0U, result.saved_errno);
    }
    if (changed != 0) {
        optical->media_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_MEDIA_CHANGED, 0U, 0);
    }
    result = get_size(optical, &size);
    if (result.status != MSCPD_STORAGE_OK) {
        return classify_operation_error(optical, 0U, result.saved_errno);
    }
    if (!S_ISBLK(fd_status.st_mode)
        || (uint64_t)fd_status.st_rdev != optical->device) {
        optical->backend_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0);
    }
    if (size != optical->info.size) {
        optical->media_changed = true;
        return mscpd_storage_make_result(MSCPD_STORAGE_MEDIA_CHANGED, 0U, 0);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result classify_operation_error(
    struct mscpd_optical_backend *optical,
    uint64_t transferred,
    int saved_errno
)
{
    struct mscpd_storage_result result;

    if (saved_errno == ENOMEDIUM) {
        optical->media_changed = true;
        return mscpd_storage_make_result(
            MSCPD_STORAGE_MEDIA_CHANGED, transferred, saved_errno);
    }
    if (device_gone_error(saved_errno)) {
        optical->backend_changed = true;
        return mscpd_storage_make_result(
            MSCPD_STORAGE_BACKEND_CHANGED, transferred, saved_errno);
    }
    result = check_path_identity(optical);
    if (result.status == MSCPD_STORAGE_BACKEND_CHANGED) {
        return mscpd_storage_make_result(
            MSCPD_STORAGE_BACKEND_CHANGED, transferred, saved_errno);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_IO, transferred, saved_errno);
}

static struct mscpd_storage_result optical_read_exact(
    void *context,
    uint64_t offset,
    uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_optical_backend *optical = context;
    struct mscpd_storage_result result = check_unchanged(optical);
    uint64_t transferred = 0U;

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (transferred < length) {
        size_t remaining = (size_t)((uint64_t)length - transferred);
        ssize_t count;

        errno = 0;
        count = optical->io.pread_fn(
            optical->io_context,
            optical->fd,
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
                optical, transferred, saved_errno);
        }
        if (count == 0) {
            optical->media_changed = true;
            return mscpd_storage_make_result(
                MSCPD_STORAGE_MEDIA_CHANGED, transferred, 0);
        }
        if ((uint64_t)count > (uint64_t)remaining) {
            return mscpd_storage_make_result(
                MSCPD_STORAGE_INTERNAL, transferred, EOVERFLOW);
        }
        transferred += (uint64_t)count;
    }
    /* Never send a buffer across a change reported during pread. */
    result = check_unchanged(optical);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, transferred, 0);
}

static struct mscpd_storage_result optical_close(void *context)
{
    struct mscpd_optical_backend *optical = context;
    struct mscpd_storage_result result = mscpd_storage_make_result(
        MSCPD_STORAGE_OK, 0U, 0);
    int call_result;

    do {
        errno = 0;
        call_result = optical->io.flock_fn(
            optical->io_context, optical->fd, LOCK_UN);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    if (optical->io.close_fn(optical->io_context, optical->fd) != 0
        && result.status == MSCPD_STORAGE_OK) {
        result = mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    free(optical);
    return result;
}

static const struct mscpd_storage_backend_ops optical_ops = {
    optical_read_exact,
    NULL,
    NULL,
    optical_close
};

static struct mscpd_storage_result inspect_disc(struct mscpd_optical_backend *optical,
    struct mscpd_storage_info *info)
{
    int status = CDS_NO_INFO;
    int changed = 0;
    uint64_t size = 0U;
    struct mscpd_storage_result result = get_drive_status(optical, &status);

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    if (status == CDS_NO_DISC || status == CDS_TRAY_OPEN) {
        return optical_info(optical->device, 0U, MSCPD_STORAGE_BLOCK_SIZE, info);
    }
    if (status == CDS_NO_INFO) {
        return mscpd_storage_make_result(MSCPD_STORAGE_UNSUPPORTED, 0U, ENOTSUP);
    }
    if (status != CDS_DISC_OK) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, ENOMEDIUM);
    }
    /* Only initial open and an explicit refresh may accept a new baseline. */
    result = get_media_changed(optical, &changed);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    result = get_size(optical, &size);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    if (size == 0U) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    return optical_info(optical->device, size, MSCPD_STORAGE_BLOCK_SIZE, info);
}

struct mscpd_storage_result mscpd_storage_refresh_optical(struct mscpd_storage *storage)
{
    struct mscpd_optical_backend *optical;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    struct stat status;
    int fd;
    int rc;

    if (storage == NULL || storage->ops != &optical_ops) {
        return mscpd_storage_make_result(MSCPD_STORAGE_UNSUPPORTED, 0U, ENOTSUP);
    }
    optical = storage->context;
    optical->media_changed = false;
    result = check_path_identity(optical);
    optical->media_changed = true; /* Keep reads disabled on every failure. */
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    /* Opening the device again makes Linux revalidate its block cache and
     * capacity. Keep the original exclusive descriptor and flock throughout. */
    do {
        fd = optical->io.open_fn(optical->io_context, optical->path,
            O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    do {
        rc = optical->io.fstat_fn(optical->io_context, fd, &status);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        return close_after_error(&optical->io, optical->io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno));
    }
    if (!S_ISBLK(status.st_mode) || (uint64_t)status.st_rdev != optical->device) {
        optical->backend_changed = true;
        return close_after_error(&optical->io, optical->io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_BACKEND_CHANGED, 0U, 0));
    }
    if (optical->io.close_fn(optical->io_context, fd) != 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    result = inspect_disc(optical, &info);
    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    optical->info = info;
    optical->media_changed = false;
    if (info.block_count != 0U) {
        result = check_unchanged(optical);
        if (result.status != MSCPD_STORAGE_OK) {
            optical->media_changed = true;
            return result;
        }
    }
    storage->info = info;
    return result;
}

struct mscpd_storage_result mscpd_optical_backend_open_with_io(
    const struct mscpd_storage_config *config,
    const struct mscpd_optical_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
)
{
    struct mscpd_optical_backend probe;
    struct mscpd_optical_backend *optical;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    struct stat path_status;
    struct stat fd_status;
    int call_result;
    int fd;
    int saved_errno;
    size_t path_length;

    if (storage != NULL) {
        *storage = NULL;
    }
    if (config == NULL || storage == NULL || config->path == NULL
        || config->path[0] != '/'
        || config->type != MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE
        || config->mode != MSCPD_STORAGE_READ_ONLY
        || config->block_size != MSCPD_STORAGE_BLOCK_SIZE || !io_valid(io)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    do {
        errno = 0;
        call_result = io->stat_fn(io_context, config->path, &path_status);
    } while (call_result != 0 && errno == EINTR);
    if (call_result != 0) {
        return mscpd_storage_make_result(MSCPD_STORAGE_IO, 0U, errno);
    }
    if (!S_ISBLK(path_status.st_mode)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    do {
        errno = 0;
        fd = io->open_fn(io_context, config->path,
            O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_EXCL);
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
    memset(&probe, 0, sizeof(probe));
    probe.fd = fd;
    probe.io = *io;
    probe.io_context = io_context;
    probe.device = (uint64_t)fd_status.st_rdev;
    result = inspect_disc(&probe, &info);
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
    if (path_length > SIZE_MAX - sizeof(*optical) - 1U) {
        (void)io->flock_fn(io_context, fd, LOCK_UN);
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EOVERFLOW));
    }
    optical = calloc(1U, sizeof(*optical) + path_length + 1U);
    if (optical == NULL) {
        saved_errno = errno;
        (void)io->flock_fn(io_context, fd, LOCK_UN);
        return close_after_error(io, io_context, fd,
            mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, saved_errno));
    }
    optical->fd = fd;
    optical->info = info;
    optical->device = (uint64_t)fd_status.st_rdev;
    optical->io = *io;
    optical->io_context = io_context;
    memcpy(optical->path, config->path, path_length + 1U);
    result = mscpd_storage_create(&info, &optical_ops, optical, storage);
    if (result.status != MSCPD_STORAGE_OK) {
        (void)optical_close(optical);
    }
    return result;
}

struct mscpd_storage_result mscpd_optical_backend_open(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
)
{
    return mscpd_optical_backend_open_with_io(config, &posix_io, NULL, storage);
}
