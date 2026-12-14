/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/backend.h"

#include "backend_internal.h"
#include "mscpd/storage/range.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct mscpd_storage_result mscpd_storage_make_result(
    enum mscpd_storage_status status,
    uint64_t bytes_transferred,
    int saved_errno
)
{
    const struct mscpd_storage_result result = {
        status,
        bytes_transferred,
        saved_errno
    };
    return result;
}

static bool mode_valid(enum mscpd_storage_mode mode)
{
    return mode == MSCPD_STORAGE_READ_ONLY || mode == MSCPD_STORAGE_READ_WRITE;
}

static bool backend_type_valid(enum mscpd_storage_backend_type type)
{
    return type == MSCPD_STORAGE_BACKEND_FILE_IMAGE
        || type == MSCPD_STORAGE_BACKEND_BLOCK_DEVICE
        || type == MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE;
}

static bool media_type_valid(enum mscpd_storage_media_type type)
{
    return type == MSCPD_STORAGE_MEDIA_FIXED
        || type == MSCPD_STORAGE_MEDIA_REMOVABLE;
}

static bool info_valid(
    const struct mscpd_storage_info *info,
    const struct mscpd_storage_backend_ops *ops,
    const void *context
)
{
    if (info == NULL || ops == NULL || context == NULL
        || !backend_type_valid(info->type) || !media_type_valid(info->media_type)
        || !mode_valid(info->mode)
        || info->identity.type == MSCPD_STORAGE_IDENTITY_INVALID
        || info->block_size != MSCPD_STORAGE_BLOCK_SIZE
        || info->size > MSCPD_STORAGE_MAX_BACKEND_SIZE
        || info->size % info->block_size != 0U
        || info->block_count != info->size / info->block_size
        || (info->block_count == 0U
            && (info->type != MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE
                || info->mode != MSCPD_STORAGE_READ_ONLY
                || info->media_type != MSCPD_STORAGE_MEDIA_REMOVABLE))
        || info->block_count > (uint64_t)UINT32_MAX + UINT64_C(1)
        || info->maximum_lbn != (info->block_count ? (uint32_t)(info->block_count - 1U) : 0U)
        || (info->capabilities & ~(MSCPD_STORAGE_CAP_READ
            | MSCPD_STORAGE_CAP_WRITE | MSCPD_STORAGE_CAP_SYNCHRONIZE)) != 0U
        || (info->capabilities & MSCPD_STORAGE_CAP_READ) == 0U
        || ops->read_exact == NULL || ops->close == NULL) {
        return false;
    }
    if (info->mode == MSCPD_STORAGE_READ_WRITE) {
        if ((info->capabilities & MSCPD_STORAGE_CAP_WRITE) == 0U
            || (info->capabilities & MSCPD_STORAGE_CAP_SYNCHRONIZE) == 0U
            || ops->write_exact == NULL || ops->synchronize == NULL) {
            return false;
        }
    } else if ((info->capabilities
        & (MSCPD_STORAGE_CAP_WRITE | MSCPD_STORAGE_CAP_SYNCHRONIZE)) != 0U) {
        return false;
    }
    return true;
}

struct mscpd_storage_result mscpd_storage_create(
    const struct mscpd_storage_info *info,
    const struct mscpd_storage_backend_ops *ops,
    void *context,
    struct mscpd_storage **storage
)
{
    struct mscpd_storage *opened;

    if (storage != NULL) {
        *storage = NULL;
    }
    if (storage == NULL || !info_valid(info, ops, context)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    opened = calloc(1U, sizeof(*opened));
    if (opened == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, errno);
    }
    opened->info = *info;
    opened->ops = ops;
    opened->context = context;
    *storage = opened;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

struct mscpd_storage_result mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
)
{
    if (storage != NULL) {
        *storage = NULL;
    }
    if (config == NULL || storage == NULL || config->path == NULL
        || config->path[0] != '/' || !mode_valid(config->mode)
        || config->block_size != MSCPD_STORAGE_BLOCK_SIZE
        || !backend_type_valid(config->type)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
    switch (config->type) {
    case MSCPD_STORAGE_BACKEND_FILE_IMAGE:
        return mscpd_file_backend_open(
            config, mscpd_storage_posix_io(), NULL, storage);
#ifdef __linux__
    case MSCPD_STORAGE_BACKEND_BLOCK_DEVICE:
        return mscpd_block_backend_open(config, storage);
    case MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE:
        return mscpd_optical_backend_open(config, storage);
#else
    case MSCPD_STORAGE_BACKEND_BLOCK_DEVICE:
    case MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE:
        return mscpd_storage_make_result(MSCPD_STORAGE_UNSUPPORTED, 0U, ENOTSUP);
#endif
    default:
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, EINVAL);
    }
}

struct mscpd_storage_result mscpd_storage_open(
    const char *path,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    struct mscpd_storage **storage
)
{
    const struct mscpd_storage_config config = {
        .type = MSCPD_STORAGE_BACKEND_FILE_IMAGE,
        .path = path,
        .mode = mode,
        .block_size = block_size
    };
    return mscpd_storage_open_config(&config, storage);
}

struct mscpd_storage_result mscpd_storage_open_with_io(
    const char *path,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    const struct mscpd_storage_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
)
{
    const struct mscpd_storage_config config = {
        .type = MSCPD_STORAGE_BACKEND_FILE_IMAGE,
        .path = path,
        .mode = mode,
        .block_size = block_size
    };
    return mscpd_file_backend_open(&config, io, io_context, storage);
}

#ifndef __linux__
struct mscpd_storage_result mscpd_storage_refresh_optical(struct mscpd_storage *storage)
{
    (void)storage;
    return mscpd_storage_make_result(MSCPD_STORAGE_UNSUPPORTED, 0U, ENOTSUP);
}
#endif

struct mscpd_storage_result mscpd_storage_info(
    const struct mscpd_storage *storage,
    struct mscpd_storage_info *info
)
{
    if (storage == NULL || info == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    *info = storage->info;
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

static struct mscpd_storage_result check_range(
    const struct mscpd_storage *storage,
    uint64_t offset,
    const void *buffer,
    uint32_t length
)
{
    if (storage == NULL || (buffer == NULL && length != 0U)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    if (length > MSCPD_STORAGE_MAX_TRANSFER
        || !mscpd_storage_range_valid(storage->info.size, offset, length)
        || offset > (uint64_t)INT64_MAX
        || (uint64_t)length > (uint64_t)INT64_MAX - offset) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INVALID_RANGE, 0U, ERANGE);
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, 0U, 0);
}

struct mscpd_storage_result mscpd_storage_read_exact(
    struct mscpd_storage *storage,
    uint64_t offset,
    uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_storage_result result = check_range(storage, offset, buffer, length);

    if (result.status != MSCPD_STORAGE_OK || length == 0U) {
        return result;
    }
    if ((storage->info.capabilities & MSCPD_STORAGE_CAP_READ) == 0U
        || storage->ops->read_exact == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_UNSUPPORTED, 0U, ENOTSUP);
    }
    return storage->ops->read_exact(storage->context, offset, buffer, length);
}

struct mscpd_storage_result mscpd_storage_write_exact(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_storage_result result;

    if (storage == NULL || (buffer == NULL && length != 0U)) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    if ((storage->info.capabilities & MSCPD_STORAGE_CAP_WRITE) == 0U
        || storage->ops->write_exact == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_READ_ONLY_ERROR, 0U, EROFS);
    }
    result = check_range(storage, offset, buffer, length);
    if (result.status != MSCPD_STORAGE_OK || length == 0U) {
        return result;
    }
    return storage->ops->write_exact(storage->context, offset, buffer, length);
}

struct mscpd_storage_result mscpd_storage_sync(struct mscpd_storage *storage)
{
    if (storage == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    if ((storage->info.capabilities & MSCPD_STORAGE_CAP_SYNCHRONIZE) == 0U
        || storage->ops->synchronize == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_READ_ONLY_ERROR, 0U, EROFS);
    }
    return storage->ops->synchronize(storage->context);
}

struct mscpd_storage_result mscpd_storage_write_sync(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    struct mscpd_storage_result write_result = mscpd_storage_write_exact(
        storage, offset, buffer, length);
    struct mscpd_storage_result sync_result;

    if (write_result.status != MSCPD_STORAGE_OK) {
        return write_result;
    }
    sync_result = mscpd_storage_sync(storage);
    if (sync_result.status != MSCPD_STORAGE_OK) {
        sync_result.bytes_transferred = write_result.bytes_transferred;
        return sync_result;
    }
    return write_result;
}

struct mscpd_storage_result mscpd_storage_write_sync_verify(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    uint8_t check[4096];
    uint32_t done = 0U;
    struct mscpd_storage_result result = mscpd_storage_write_sync(
        storage, offset, buffer, length);

    if (result.status != MSCPD_STORAGE_OK) {
        return result;
    }
    while (done < length) {
        uint32_t count = length - done;
        if (count > sizeof(check)) {
            count = (uint32_t)sizeof(check);
        }
        result = mscpd_storage_read_exact(storage, offset + done, check, count);
        if (result.status != MSCPD_STORAGE_OK) {
            return result;
        }
        if (memcmp(check, buffer + done, count) != 0) {
            return mscpd_storage_make_result(MSCPD_STORAGE_COMPARE_FAILED, done, 0);
        }
        done += count;
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, length, 0);
}

struct mscpd_storage_result mscpd_storage_compare(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
)
{
    uint8_t check[4096];
    uint32_t done = 0U;

    while (done < length) {
        uint32_t count = length - done;
        struct mscpd_storage_result result;

        if (count > sizeof(check)) {
            count = (uint32_t)sizeof(check);
        }
        result = mscpd_storage_read_exact(storage, offset + done, check, count);
        if (result.status != MSCPD_STORAGE_OK) {
            return result;
        }
        if (memcmp(check, buffer + done, count) != 0) {
            uint32_t first = 0U;
            while (check[first] == buffer[done + first]) {
                ++first;
            }
            return mscpd_storage_make_result(MSCPD_STORAGE_COMPARE_FAILED, done + first, 0);
        }
        done += count;
    }
    return mscpd_storage_make_result(MSCPD_STORAGE_OK, length, 0);
}

struct mscpd_storage_result mscpd_storage_close(struct mscpd_storage **storage)
{
    struct mscpd_storage *closing;
    struct mscpd_storage_result result;

    if (storage == NULL || *storage == NULL) {
        return mscpd_storage_make_result(MSCPD_STORAGE_INTERNAL, 0U, EINVAL);
    }
    closing = *storage;
    *storage = NULL;
    result = closing->ops->close(closing->context);
    free(closing);
    return result;
}

bool mscpd_storage_same_identity(
    const struct mscpd_storage_info *left,
    const struct mscpd_storage_info *right
)
{
    return left != NULL && right != NULL
        && left->identity.type != MSCPD_STORAGE_IDENTITY_INVALID
        && left->identity.type == right->identity.type
        && memcmp(left->identity.value, right->identity.value,
            sizeof(left->identity.value)) == 0;
}

const char *mscpd_storage_backend_type_name(enum mscpd_storage_backend_type type)
{
    switch (type) {
    case MSCPD_STORAGE_BACKEND_FILE_IMAGE: return "file-image";
    case MSCPD_STORAGE_BACKEND_BLOCK_DEVICE: return "block-device";
    case MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE: return "optical-device";
    default: return "unknown";
    }
}

const char *mscpd_storage_media_type_name(enum mscpd_storage_media_type type)
{
    switch (type) {
    case MSCPD_STORAGE_MEDIA_FIXED: return "fixed";
    case MSCPD_STORAGE_MEDIA_REMOVABLE: return "removable";
    default: return "unknown";
    }
}

const char *mscpd_storage_status_name(enum mscpd_storage_status status)
{
    switch (status) {
    case MSCPD_STORAGE_OK: return "ok";
    case MSCPD_STORAGE_INVALID_RANGE: return "invalid-range";
    case MSCPD_STORAGE_READ_ONLY_ERROR: return "read-only";
    case MSCPD_STORAGE_IO: return "io";
    case MSCPD_STORAGE_NO_SPACE: return "no-space";
    case MSCPD_STORAGE_SYNC_FAILED: return "sync-failed";
    case MSCPD_STORAGE_BACKEND_CHANGED: return "backend-changed";
    case MSCPD_STORAGE_MEDIA_CHANGED: return "media-changed";
    case MSCPD_STORAGE_LOCKED: return "locked";
    case MSCPD_STORAGE_CANCELLED: return "cancelled";
    case MSCPD_STORAGE_INTERNAL: return "internal";
    case MSCPD_STORAGE_COMPARE_FAILED: return "compare-failed";
    case MSCPD_STORAGE_UNSUPPORTED: return "unsupported";
    default: return "unknown";
    }
}
