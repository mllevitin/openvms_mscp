/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Lab binary only: real POSIX I/O with one targeted error. Production still
 * performs file open, locking, and validation. */
#include "mscpd/storage/backend.h"
#include "storage_fault.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct mscpd_storage_result __real_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage);
struct mscpd_storage_result __wrap_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage);
struct mscpd_storage_result __real_mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage);
struct mscpd_storage_result __wrap_mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage);

struct fault_context {
    const char *mode;
    const char *arm_path;
    bool opened;
    bool fired;
    bool partial_pending;
    bool sync_pending;
};
/* After open, only the single storage worker uses this state. */
static struct fault_context fault;

static int armed(const struct fault_context *context)
{
    struct stat info;
    if (lstat(context->arm_path, &info) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISREG(info.st_mode)) { errno = EINVAL; return -1; }
    return 1;
}

static ssize_t read_io(void *context, int fd, void *buffer, size_t length, off_t offset)
{
    (void)context;
    return mscpd_storage_posix_io()->pread_fn(NULL, fd, buffer, length, offset);
}

static ssize_t write_io(void *opaque, int fd, const void *buffer, size_t length, off_t offset)
{
    struct fault_context *context = opaque;
    int ready;
    if (context->partial_pending) {
        context->partial_pending = false;
        (void)fprintf(stderr, "lab_fault=%s phase=error errno=ENOSPC offset=%" PRId64 "\n",
            context->mode, (int64_t)offset);
        errno = ENOSPC;
        return -1;
    }
    if (context->fired) {
        return mscpd_storage_posix_io()->pwrite_fn(NULL, fd, buffer, length, offset);
    }
    ready = armed(context);
    if (ready < 0) { return -1; }
    if (ready == 0) {
        return mscpd_storage_posix_io()->pwrite_fn(NULL, fd, buffer, length, offset);
    }
    context->fired = true;
    (void)fprintf(stderr, "lab_fault=%s phase=armed pid=%ld offset=%" PRId64
        " requested=%zu\n", context->mode, (long)getpid(), (int64_t)offset, length);
    (void)fflush(stderr);
    if (strcmp(context->mode, "storage-crash-before") == 0) {
        (void)raise(SIGKILL);
        errno = EIO;
        return -1;
    }
    if (strcmp(context->mode, "storage-eio") == 0) {
        errno = EIO;
        return -1;
    }
    if (strcmp(context->mode, "storage-sync-eio") == 0) {
        context->sync_pending = true;
        return mscpd_storage_posix_io()->pwrite_fn(NULL, fd, buffer, length, offset);
    }
    {
        size_t count = length > 257U ? 257U : length / 2U;
        ssize_t result;
        if (count == 0U) { errno = EIO; return -1; }
        result = mscpd_storage_posix_io()->pwrite_fn(NULL, fd, buffer, count, offset);
        if (result > 0) {
            (void)fprintf(stderr, "lab_fault=%s phase=partial written=%zd\n",
                context->mode, result);
            (void)fflush(stderr);
            if (strcmp(context->mode, "storage-crash-partial") == 0) {
                (void)raise(SIGKILL);
                errno = EIO;
                return -1;
            }
            context->partial_pending = true;
        }
        return result;
    }
}

static int sync_io(void *opaque, int fd)
{
    struct fault_context *context = opaque;
    if (context->sync_pending) {
        context->sync_pending = false;
        (void)fprintf(stderr, "lab_fault=%s phase=sync errno=EIO\n", context->mode);
        errno = EIO;
        return -1;
    }
    return mscpd_storage_posix_io()->fdatasync_fn(NULL, fd);
}

static int stat_io(void *context, int fd, struct stat *info)
{
    (void)context;
    return mscpd_storage_posix_io()->fstat_fn(NULL, fd, info);
}

struct mscpd_storage_result __wrap_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage)
{
    static const struct mscpd_storage_io_ops ops = {read_io, write_io, sync_io, stat_io};
    const char *name = getenv("MSCPD_LAB_FAULT");
    const char *arm_path = getenv("MSCPD_LAB_ARM_FILE");
    const char *target_path = getenv("MSCPD_LAB_STORAGE_PATH");
    if (!mscpd_lab_is_storage_fault(name)) {
        return __real_mscpd_storage_open(path, mode, block_size, storage);
    }
    if (target_path != NULL
        && (target_path[0] != '/' || target_path[1] == '\0')) {
        if (storage != NULL) { *storage = NULL; }
        return (struct mscpd_storage_result){MSCPD_STORAGE_INTERNAL, 0U, EINVAL};
    }
    if (target_path != NULL && strcmp(path, target_path) != 0) {
        return __real_mscpd_storage_open(path, mode, block_size, storage);
    }
    if (fault.opened || mode != MSCPD_STORAGE_READ_WRITE
        || arm_path == NULL || arm_path[0] != '/') {
        if (storage != NULL) { *storage = NULL; }
        return (struct mscpd_storage_result){MSCPD_STORAGE_INTERNAL, 0U, EINVAL};
    }
    fault.mode = name;
    fault.arm_path = arm_path;
    fault.opened = true;
    return mscpd_storage_open_with_io(path, mode, block_size, &ops, &fault, storage);
}

struct mscpd_storage_result __wrap_mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage)
{
    static const struct mscpd_storage_io_ops ops = {read_io, write_io, sync_io, stat_io};
    const char *name = getenv("MSCPD_LAB_FAULT");
    const char *arm_path = getenv("MSCPD_LAB_ARM_FILE");
    const char *target_path = getenv("MSCPD_LAB_STORAGE_PATH");

    if (!mscpd_lab_is_storage_fault(name)) {
        return __real_mscpd_storage_open_config(config, storage);
    }
    if (config == NULL || config->type != MSCPD_STORAGE_BACKEND_FILE_IMAGE
        || config->path == NULL) {
        return __real_mscpd_storage_open_config(config, storage);
    }
    if (target_path != NULL
        && (target_path[0] != '/' || target_path[1] == '\0')) {
        if (storage != NULL) { *storage = NULL; }
        return (struct mscpd_storage_result){MSCPD_STORAGE_INTERNAL, 0U, EINVAL};
    }
    if (target_path != NULL && strcmp(config->path, target_path) != 0) {
        return __real_mscpd_storage_open_config(config, storage);
    }
    if (fault.opened || config->mode != MSCPD_STORAGE_READ_WRITE
        || arm_path == NULL || arm_path[0] != '/') {
        if (storage != NULL) { *storage = NULL; }
        return (struct mscpd_storage_result){MSCPD_STORAGE_INTERNAL, 0U, EINVAL};
    }
    fault.mode = name;
    fault.arm_path = arm_path;
    fault.opened = true;
    return mscpd_storage_open_with_io(config->path, config->mode,
        config->block_size, &ops, &fault, storage);
}
