/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_BACKEND_H
#define MSCPD_STORAGE_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>

#define MSCPD_STORAGE_BLOCK_SIZE UINT32_C(512)
#define MSCPD_STORAGE_MAX_TRANSFER (UINT32_C(1024) * UINT32_C(1024))
#define MSCPD_STORAGE_MAX_BACKEND_SIZE (UINT64_C(1) << 41U)
#define MSCPD_STORAGE_IDENTITY_SIZE 16U

enum mscpd_storage_mode {
    MSCPD_STORAGE_READ_ONLY = 0,
    MSCPD_STORAGE_READ_WRITE
};

enum mscpd_storage_backend_type {
    /* A regular file whose contents are an opaque block image. */
    MSCPD_STORAGE_BACKEND_FILE_IMAGE = 0,
    /* A fixed Linux block device opened with exclusive ownership. */
    MSCPD_STORAGE_BACKEND_BLOCK_DEVICE,
    /* A read-only removable optical device with explicit media checks. */
    MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE
};

/* Effective operations allowed through this configured handle. */
#define MSCPD_STORAGE_CAP_READ UINT32_C(0x00000001)
#define MSCPD_STORAGE_CAP_WRITE UINT32_C(0x00000002)
#define MSCPD_STORAGE_CAP_SYNCHRONIZE UINT32_C(0x00000004)

enum mscpd_storage_media_type {
    MSCPD_STORAGE_MEDIA_FIXED = 0,
    MSCPD_STORAGE_MEDIA_REMOVABLE
};

enum mscpd_storage_identity_type {
    MSCPD_STORAGE_IDENTITY_INVALID = 0,
    MSCPD_STORAGE_IDENTITY_FILE_OBJECT,
    MSCPD_STORAGE_IDENTITY_DEVICE
};

struct mscpd_storage_identity {
    enum mscpd_storage_identity_type type;
    /* Opaque to consumers; compare only through mscpd_storage_same_identity. */
    uint8_t value[MSCPD_STORAGE_IDENTITY_SIZE];
};

struct mscpd_storage_config {
    /* Selects validation, identity, and I/O semantics; no type probing. */
    enum mscpd_storage_backend_type type;
    /* Absolute Linux path. Backends never infer or create this object. */
    const char *path;
    /* Administrative policy applied in addition to device capabilities. */
    enum mscpd_storage_mode mode;
    /* Logical block size expected by the current MSCP disk profile. */
    uint32_t block_size;
};

enum mscpd_storage_status {
    MSCPD_STORAGE_OK = 0,
    MSCPD_STORAGE_INVALID_RANGE,
    MSCPD_STORAGE_READ_ONLY_ERROR,
    MSCPD_STORAGE_IO,
    MSCPD_STORAGE_NO_SPACE,
    MSCPD_STORAGE_SYNC_FAILED,
    MSCPD_STORAGE_BACKEND_CHANGED,
    MSCPD_STORAGE_MEDIA_CHANGED,
    MSCPD_STORAGE_LOCKED,
    MSCPD_STORAGE_CANCELLED,
    MSCPD_STORAGE_INTERNAL,
    MSCPD_STORAGE_COMPARE_FAILED,
    MSCPD_STORAGE_UNSUPPORTED
};

struct mscpd_storage_result {
    enum mscpd_storage_status status;
    uint64_t bytes_transferred;
    int saved_errno;
};

struct mscpd_storage_info {
    enum mscpd_storage_backend_type type;
    enum mscpd_storage_media_type media_type;
    /* Effective handle capabilities after applying configured mode. */
    uint32_t capabilities;
    /* Stable object identity used to reject duplicate backend ownership. */
    struct mscpd_storage_identity identity;
    uint64_t size;
    uint64_t block_count;
    uint32_t maximum_lbn;
    uint32_t block_size;
    enum mscpd_storage_mode mode;
};

/*
 * This table is the fault-injection seam. The production open call uses only
 * system POSIX operations; the test variant does not replace open or locking.
 */
struct mscpd_storage_io_ops {
    ssize_t (*pread_fn)(void *context, int fd, void *buffer, size_t length, off_t offset);
    ssize_t (*pwrite_fn)(
        void *context,
        int fd,
        const void *buffer,
        size_t length,
        off_t offset
    );
    int (*fdatasync_fn)(void *context, int fd);
    int (*fstat_fn)(void *context, int fd, struct stat *status);
};

struct mscpd_storage;

struct mscpd_storage_result mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
);

struct mscpd_storage_result mscpd_storage_open(
    const char *path,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    struct mscpd_storage **storage
);
struct mscpd_storage_result mscpd_storage_open_with_io(
    const char *path,
    enum mscpd_storage_mode mode,
    uint32_t block_size,
    const struct mscpd_storage_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
);
/* An empty optical drive has zero blocks and no valid maximum LBN.
 * Run refresh on the idle drive's worker, never concurrently with I/O. */
struct mscpd_storage_result mscpd_storage_refresh_optical(struct mscpd_storage *storage);
struct mscpd_storage_result mscpd_storage_info(
    const struct mscpd_storage *storage,
    struct mscpd_storage_info *info
);
struct mscpd_storage_result mscpd_storage_read_exact(
    struct mscpd_storage *storage,
    uint64_t offset,
    uint8_t *buffer,
    uint32_t length
);
struct mscpd_storage_result mscpd_storage_write_exact(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
);
struct mscpd_storage_result mscpd_storage_sync(struct mscpd_storage *storage);
struct mscpd_storage_result mscpd_storage_write_sync(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
);
struct mscpd_storage_result mscpd_storage_close(struct mscpd_storage **storage);
/* MD_COMP is a logical read/compare after successful fdatasync. */
struct mscpd_storage_result mscpd_storage_write_sync_verify(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
);
/* Compare a fresh unit read with the supplied bytes. On COMPARE_FAILED,
 * bytes_transferred is the offset of the first differing byte in the range. */
struct mscpd_storage_result mscpd_storage_compare(
    struct mscpd_storage *storage,
    uint64_t offset,
    const uint8_t *buffer,
    uint32_t length
);
const char *mscpd_storage_status_name(enum mscpd_storage_status status);
const char *mscpd_storage_backend_type_name(enum mscpd_storage_backend_type type);
const char *mscpd_storage_media_type_name(enum mscpd_storage_media_type type);
bool mscpd_storage_same_identity(
    const struct mscpd_storage_info *left,
    const struct mscpd_storage_info *right
);
const struct mscpd_storage_io_ops *mscpd_storage_posix_io(void);

#endif
