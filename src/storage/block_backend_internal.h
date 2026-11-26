/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_BLOCK_BACKEND_INTERNAL_H
#define MSCPD_STORAGE_BLOCK_BACKEND_INTERNAL_H

#include "mscpd/storage/backend.h"

/* System-call boundary used only by deterministic block-backend tests. */
struct mscpd_block_io_ops {
    int (*stat_fn)(void *context, const char *path, struct stat *status);
    int (*open_fn)(void *context, const char *path, int flags);
    int (*fstat_fn)(void *context, int fd, struct stat *status);
    int (*get_size_fn)(void *context, int fd, uint64_t *size);
    ssize_t (*pread_fn)(
        void *context,
        int fd,
        void *buffer,
        size_t length,
        off_t offset
    );
    ssize_t (*pwrite_fn)(
        void *context,
        int fd,
        const void *buffer,
        size_t length,
        off_t offset
    );
    int (*fsync_fn)(void *context, int fd);
    int (*flock_fn)(void *context, int fd, int operation);
    int (*close_fn)(void *context, int fd);
};

struct mscpd_storage_result mscpd_block_backend_open_with_io(
    const struct mscpd_storage_config *config,
    const struct mscpd_block_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
);

#endif
