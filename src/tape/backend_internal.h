/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_TAPE_BACKEND_INTERNAL_H
#define MSCPD_TAPE_BACKEND_INTERNAL_H

#include "mscpd/tape/backend.h"

#include <sys/mtio.h>
#include <sys/stat.h>
#include <sys/types.h>

struct mscpd_tape_io_ops {
    int (*stat_fn)(void *context, const char *path, struct stat *status);
    int (*open_fn)(void *context, const char *path, int flags);
    int (*fstat_fn)(void *context, int fd, struct stat *status);
    int (*get_status_fn)(void *context, int fd, struct mtget *status);
    int (*operation_fn)(void *context, int fd, short operation, int count);
    ssize_t (*read_fn)(void *context, int fd, void *buffer, size_t length);
    ssize_t (*write_fn)(
        void *context,
        int fd,
        const void *buffer,
        size_t length
    );
    int (*flock_fn)(void *context, int fd, int operation);
    int (*close_fn)(void *context, int fd);
};

struct mscpd_tape_result mscpd_tape_open_with_io(
    const struct mscpd_tape_config *config,
    const struct mscpd_tape_io_ops *io,
    void *io_context,
    struct mscpd_tape **tape
);

#endif
