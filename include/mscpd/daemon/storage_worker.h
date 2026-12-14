/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_DAEMON_STORAGE_WORKER_H
#define MSCPD_DAEMON_STORAGE_WORKER_H

#include "mscpd/storage/backend.h"

#include <stdbool.h>
#include <stdint.h>

#define MSCPD_STORAGE_WRITE_GROUP_MAX 16U
#define MSCPD_STORAGE_WORKER_MAX_JOBS (2U * MSCPD_STORAGE_WRITE_GROUP_MAX)

enum mscpd_storage_operation {
    MSCPD_STORAGE_JOB_READ = 0,
    MSCPD_STORAGE_JOB_WRITE,
    MSCPD_STORAGE_JOB_WRITE_SYNC,
    MSCPD_STORAGE_JOB_SYNC,
    MSCPD_STORAGE_JOB_WRITE_SYNC_VERIFY,
    MSCPD_STORAGE_JOB_COMPARE,
    MSCPD_STORAGE_JOB_REFRESH_OPTICAL
};

struct mscpd_storage_generation {
    uint64_t channel;
    uint64_t virtual_circuit;
    uint64_t connection;
    uint64_t request;
};

struct mscpd_storage_job {
    uint64_t local_id;
    struct mscpd_storage_generation generation;
    struct mscpd_storage *storage;
    enum mscpd_storage_operation operation;
    uint64_t offset;
    uint8_t *buffer;
    uint32_t length;
};

struct mscpd_storage_completion {
    struct mscpd_storage_job job;
    struct mscpd_storage_result result;
};

enum mscpd_storage_worker_status {
    MSCPD_STORAGE_WORKER_OK = 0,
    MSCPD_STORAGE_WORKER_FULL,
    MSCPD_STORAGE_WORKER_EMPTY,
    MSCPD_STORAGE_WORKER_STOPPED,
    MSCPD_STORAGE_WORKER_INVALID,
    MSCPD_STORAGE_WORKER_BUSY,
    MSCPD_STORAGE_WORKER_INTERNAL
};

struct mscpd_storage_worker_info {
    uint8_t capacity;
    uint8_t outstanding;
    uint8_t queued;
    uint8_t queue_high_water;
    bool running;
    bool accepting;
};

struct mscpd_storage_worker;

enum mscpd_storage_worker_status mscpd_storage_worker_start(
    struct mscpd_storage *storage,
    uint8_t capacity,
    struct mscpd_storage_worker **worker,
    int *saved_error
);
int mscpd_storage_worker_notification_fd(const struct mscpd_storage_worker *worker);
enum mscpd_storage_worker_status mscpd_storage_worker_submit(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_job *job
);
/* Enqueue the entire group or none. A group shares one synchronization. */
enum mscpd_storage_worker_status mscpd_storage_worker_submit_writes(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_job *jobs,
    size_t count
);
enum mscpd_storage_worker_status mscpd_storage_worker_cancel_queued(
    struct mscpd_storage_worker *worker,
    uint64_t local_id,
    const struct mscpd_storage_generation *generation
);
enum mscpd_storage_worker_status mscpd_storage_worker_take_completion(
    struct mscpd_storage_worker *worker,
    struct mscpd_storage_completion *completion
);
enum mscpd_storage_worker_status mscpd_storage_worker_get_info(
    struct mscpd_storage_worker *worker,
    struct mscpd_storage_worker_info *info
);
enum mscpd_storage_worker_status mscpd_storage_worker_stop(
    struct mscpd_storage_worker *worker,
    int *saved_error
);
enum mscpd_storage_worker_status mscpd_storage_worker_destroy(
    struct mscpd_storage_worker **worker
);
bool mscpd_storage_generation_equal(
    const struct mscpd_storage_generation *left,
    const struct mscpd_storage_generation *right
);

#endif
