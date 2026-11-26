/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_DAEMON_TAPE_WORKER_H
#define MSCPD_DAEMON_TAPE_WORKER_H

#include "mscpd/tape/backend.h"

#include <stdbool.h>
#include <stdint.h>

#define MSCPD_TAPE_WORKER_MAX_JOBS 4U

enum mscpd_tape_operation {
    MSCPD_TAPE_JOB_READ_RECORD = 0,
    MSCPD_TAPE_JOB_WRITE_RECORD,
    MSCPD_TAPE_JOB_WRITE_MARKS,
    MSCPD_TAPE_JOB_SPACE_RECORDS,
    MSCPD_TAPE_JOB_SPACE_MARKS,
    MSCPD_TAPE_JOB_REWIND,
    MSCPD_TAPE_JOB_ERASE,
    MSCPD_TAPE_JOB_SYNC,
    MSCPD_TAPE_JOB_UNLOAD
};

struct mscpd_tape_generation {
    uint64_t channel;
    uint64_t connection;
    uint64_t request;
};

struct mscpd_tape_job {
    uint64_t local_id;
    struct mscpd_tape_generation generation;
    struct mscpd_tape *tape;
    enum mscpd_tape_operation operation;
    uint8_t *buffer;
    uint32_t length;
    int32_t count;
};

struct mscpd_tape_completion {
    struct mscpd_tape_job job;
    struct mscpd_tape_result result;
    bool cancelled;
};

enum mscpd_tape_worker_status {
    MSCPD_TAPE_WORKER_OK = 0,
    MSCPD_TAPE_WORKER_FULL,
    MSCPD_TAPE_WORKER_EMPTY,
    MSCPD_TAPE_WORKER_STOPPED,
    MSCPD_TAPE_WORKER_INVALID,
    MSCPD_TAPE_WORKER_BUSY,
    MSCPD_TAPE_WORKER_INTERNAL
};

struct mscpd_tape_worker_info {
    uint8_t capacity;
    uint8_t outstanding;
    uint8_t queued;
    uint8_t queue_high_water;
    bool running;
    bool accepting;
};

struct mscpd_tape_worker;

enum mscpd_tape_worker_status mscpd_tape_worker_start(
    struct mscpd_tape *tape,
    uint8_t capacity,
    struct mscpd_tape_worker **worker,
    int *saved_error
);
int mscpd_tape_worker_notification_fd(const struct mscpd_tape_worker *worker);
enum mscpd_tape_worker_status mscpd_tape_worker_submit(
    struct mscpd_tape_worker *worker,
    const struct mscpd_tape_job *job
);
enum mscpd_tape_worker_status mscpd_tape_worker_take_completion(
    struct mscpd_tape_worker *worker,
    struct mscpd_tape_completion *completion
);
enum mscpd_tape_worker_status mscpd_tape_worker_get_info(
    struct mscpd_tape_worker *worker,
    struct mscpd_tape_worker_info *info
);
enum mscpd_tape_worker_status mscpd_tape_worker_stop(
    struct mscpd_tape_worker *worker,
    int *saved_error
);
enum mscpd_tape_worker_status mscpd_tape_worker_destroy(
    struct mscpd_tape_worker **worker
);

#endif
