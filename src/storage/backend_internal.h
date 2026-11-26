/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_BACKEND_INTERNAL_H
#define MSCPD_STORAGE_BACKEND_INTERNAL_H

#include "mscpd/storage/backend.h"

struct mscpd_storage_backend_ops {
    struct mscpd_storage_result (*read_exact)(
        void *context,
        uint64_t offset,
        uint8_t *buffer,
        uint32_t length
    );
    struct mscpd_storage_result (*write_exact)(
        void *context,
        uint64_t offset,
        const uint8_t *buffer,
        uint32_t length
    );
    struct mscpd_storage_result (*synchronize)(void *context);
    struct mscpd_storage_result (*close)(void *context);
};

struct mscpd_storage {
    struct mscpd_storage_info info;
    const struct mscpd_storage_backend_ops *ops;
    void *context;
};

struct mscpd_storage_result mscpd_storage_make_result(
    enum mscpd_storage_status status,
    uint64_t bytes_transferred,
    int saved_errno
);
struct mscpd_storage_result mscpd_storage_create(
    const struct mscpd_storage_info *info,
    const struct mscpd_storage_backend_ops *ops,
    void *context,
    struct mscpd_storage **storage
);
struct mscpd_storage_result mscpd_file_backend_open(
    const struct mscpd_storage_config *config,
    const struct mscpd_storage_io_ops *io,
    void *io_context,
    struct mscpd_storage **storage
);
struct mscpd_storage_result mscpd_block_backend_open(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
);
struct mscpd_storage_result mscpd_optical_backend_open(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage
);

#endif
