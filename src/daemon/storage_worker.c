/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/storage_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

struct queued_job {
    struct mscpd_storage_job job;
    uint64_t group;
};

struct mscpd_storage_worker {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    struct mscpd_storage *storage;
    uint64_t next_group;
    struct queued_job work[MSCPD_STORAGE_WORKER_MAX_JOBS];
    struct mscpd_storage_completion completions[MSCPD_STORAGE_WORKER_MAX_JOBS];
    size_t work_head;
    size_t work_count;
    size_t completion_head;
    size_t completion_count;
    size_t outstanding;
    size_t queue_high_water;
    size_t capacity;
    int notification_pipe[2];
    bool running;
    bool accepting;
    bool stopping;
    bool stopped;
    bool joined;
};

static bool operation_valid(enum mscpd_storage_operation operation)
{
    return operation == MSCPD_STORAGE_JOB_READ
        || operation == MSCPD_STORAGE_JOB_WRITE
        || operation == MSCPD_STORAGE_JOB_WRITE_SYNC
        || operation == MSCPD_STORAGE_JOB_WRITE_SYNC_VERIFY
        || operation == MSCPD_STORAGE_JOB_COMPARE
        || operation == MSCPD_STORAGE_JOB_REFRESH_OPTICAL
        || operation == MSCPD_STORAGE_JOB_SYNC;
}

bool mscpd_storage_generation_equal(
    const struct mscpd_storage_generation *left,
    const struct mscpd_storage_generation *right
)
{
    return left != NULL && right != NULL
        && left->channel == right->channel
        && left->virtual_circuit == right->virtual_circuit
        && left->connection == right->connection
        && left->request == right->request;
}

static bool job_valid(const struct mscpd_storage_job *job)
{
    if (job == NULL || job->storage == NULL || !operation_valid(job->operation)) {
        return false;
    }
    if (job->operation == MSCPD_STORAGE_JOB_SYNC
        || job->operation == MSCPD_STORAGE_JOB_REFRESH_OPTICAL) {
        return job->buffer == NULL && job->length == 0U && job->offset == 0U;
    }
    return job->buffer != NULL || job->length == 0U;
}

static int configure_pipe_end(int fd)
{
    int status_flags = fcntl(fd, F_GETFL);
    int descriptor_flags;

    if (status_flags < 0 || fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) != 0) {
        return -1;
    }
    descriptor_flags = fcntl(fd, F_GETFD);
    if (descriptor_flags < 0 || fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) != 0) {
        return -1;
    }
    return 0;
}

static void notify_reactor(const struct mscpd_storage_worker *worker)
{
    const uint8_t marker = 1U;
    ssize_t written;

    do {
        written = write(worker->notification_pipe[1], &marker, sizeof(marker));
    } while (written < 0 && errno == EINTR);
    /* EAGAIN is safe: the pipe is already readable and the queue is bounded. */
}

static void consume_notification(const struct mscpd_storage_worker *worker)
{
    uint8_t marker;
    ssize_t count;

    do {
        count = read(worker->notification_pipe[0], &marker, sizeof(marker));
    } while (count < 0 && errno == EINTR);
}

static void push_completion_locked(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_completion *completion
)
{
    size_t tail = (worker->completion_head + worker->completion_count) % worker->capacity;

    worker->completions[tail] = *completion;
    ++worker->completion_count;
    /* Publish the readiness byte before a consumer can take this completion. */
    notify_reactor(worker);
}

static struct queued_job pop_work_locked(struct mscpd_storage_worker *worker)
{
    struct queued_job job = worker->work[worker->work_head];

    worker->work_head = (worker->work_head + 1U) % worker->capacity;
    --worker->work_count;
    return job;
}

static struct mscpd_storage_result process_job(const struct mscpd_storage_job *job)
{
    switch (job->operation) {
    case MSCPD_STORAGE_JOB_READ:
        return mscpd_storage_read_exact(job->storage, job->offset, job->buffer, job->length);
    case MSCPD_STORAGE_JOB_WRITE:
        return mscpd_storage_write_exact(job->storage, job->offset, job->buffer, job->length);
    case MSCPD_STORAGE_JOB_WRITE_SYNC:
        return mscpd_storage_write_sync(job->storage, job->offset, job->buffer, job->length);
    case MSCPD_STORAGE_JOB_WRITE_SYNC_VERIFY:
        return mscpd_storage_write_sync_verify(job->storage, job->offset, job->buffer, job->length);
    case MSCPD_STORAGE_JOB_COMPARE:
        return mscpd_storage_compare(job->storage, job->offset, job->buffer, job->length);
    case MSCPD_STORAGE_JOB_REFRESH_OPTICAL:
        return mscpd_storage_refresh_optical(job->storage);
    case MSCPD_STORAGE_JOB_SYNC:
        return mscpd_storage_sync(job->storage);
    default:
        {
            const struct mscpd_storage_result result = {
                MSCPD_STORAGE_INTERNAL,
                0U,
                EINVAL
            };
            return result;
        }
    }
}

static void cancel_remaining_locked(struct mscpd_storage_worker *worker)
{
    while (worker->work_count != 0U) {
        const struct mscpd_storage_job job = pop_work_locked(worker).job;
        const struct mscpd_storage_completion completion = {
            job,
            {MSCPD_STORAGE_CANCELLED, 0U, 0}
        };

        push_completion_locked(worker, &completion);
    }
}

static void *worker_main(void *argument)
{
    struct mscpd_storage_worker *worker = argument;

    for (;;) {
        struct mscpd_storage_completion batch[MSCPD_STORAGE_WRITE_GROUP_MAX];
        size_t count = 1U;

        (void)pthread_mutex_lock(&worker->mutex);
        while (worker->work_count == 0U && !worker->stopping) {
            (void)pthread_cond_wait(&worker->condition, &worker->mutex);
        }
        if (worker->stopping) {
            cancel_remaining_locked(worker);
            worker->stopped = true;
            (void)pthread_mutex_unlock(&worker->mutex);
            return NULL;
        }
        struct queued_job first = pop_work_locked(worker);
        batch[0].job = first.job;
        while (worker->work_count != 0U && count < MSCPD_STORAGE_WRITE_GROUP_MAX
            && worker->work[worker->work_head].group == first.group) {
            batch[count++].job = pop_work_locked(worker).job;
        }
        worker->running = true;
        (void)pthread_mutex_unlock(&worker->mutex);

        if (count == 1U) {
            batch[0].result = process_job(&batch[0].job);
        } else {
            struct mscpd_storage_result result = {MSCPD_STORAGE_OK, 0U, 0};
            for (size_t i = 0U; i < count; ++i) {
                const struct mscpd_storage_job *job = &batch[i].job;
                result = mscpd_storage_write_exact(job->storage, job->offset,
                    job->buffer, job->length);
                if (result.status == MSCPD_STORAGE_OK && result.bytes_transferred != job->length) {
                    result = (struct mscpd_storage_result){MSCPD_STORAGE_IO, 0U, EIO};
                }
                if (result.status != MSCPD_STORAGE_OK) {
                    break;
                }
            }
            if (result.status == MSCPD_STORAGE_OK) {
                result = mscpd_storage_sync(worker->storage);
            }
            for (size_t i = 0U; i < count; ++i) {
                batch[i].result = result;
                batch[i].result.bytes_transferred = result.status == MSCPD_STORAGE_OK
                    ? batch[i].job.length : 0U;
            }
        }

        (void)pthread_mutex_lock(&worker->mutex);
        worker->running = false;
        for (size_t i = 0U; i < count; ++i) {
            push_completion_locked(worker, &batch[i]);
        }
        (void)pthread_mutex_unlock(&worker->mutex);
    }
}

enum mscpd_storage_worker_status mscpd_storage_worker_start(
    struct mscpd_storage *storage,
    uint8_t capacity,
    struct mscpd_storage_worker **worker,
    int *saved_error
)
{
    struct mscpd_storage_worker *started;
    int error;

    if (worker != NULL) {
        *worker = NULL;
    }
    if (saved_error != NULL) {
        *saved_error = 0;
    }
    if (storage == NULL || worker == NULL || capacity == 0U
        || capacity > MSCPD_STORAGE_WORKER_MAX_JOBS) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    started = calloc(1U, sizeof(*started));
    if (started == NULL) {
        if (saved_error != NULL) {
            *saved_error = errno;
        }
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    started->notification_pipe[0] = -1;
    started->notification_pipe[1] = -1;
    started->storage = storage;
    error = pthread_mutex_init(&started->mutex, NULL);
    if (error != 0) {
        if (saved_error != NULL) {
            *saved_error = error;
        }
        free(started);
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    error = pthread_cond_init(&started->condition, NULL);
    if (error != 0) {
        if (saved_error != NULL) {
            *saved_error = error;
        }
        (void)pthread_mutex_destroy(&started->mutex);
        free(started);
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    if (pipe(started->notification_pipe) != 0
        || configure_pipe_end(started->notification_pipe[0]) != 0
        || configure_pipe_end(started->notification_pipe[1]) != 0) {
        int pipe_error = errno;

        if (started->notification_pipe[0] >= 0) {
            (void)close(started->notification_pipe[0]);
        }
        if (started->notification_pipe[1] >= 0) {
            (void)close(started->notification_pipe[1]);
        }
        (void)pthread_cond_destroy(&started->condition);
        (void)pthread_mutex_destroy(&started->mutex);
        free(started);
        if (saved_error != NULL) {
            *saved_error = pipe_error;
        }
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    started->capacity = capacity;
    started->accepting = true;
    error = pthread_create(&started->thread, NULL, worker_main, started);
    if (error != 0) {
        (void)close(started->notification_pipe[0]);
        (void)close(started->notification_pipe[1]);
        (void)pthread_cond_destroy(&started->condition);
        (void)pthread_mutex_destroy(&started->mutex);
        free(started);
        if (saved_error != NULL) {
            *saved_error = error;
        }
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    *worker = started;
    return MSCPD_STORAGE_WORKER_OK;
}

int mscpd_storage_worker_notification_fd(const struct mscpd_storage_worker *worker)
{
    return worker == NULL ? -1 : worker->notification_pipe[0];
}

static enum mscpd_storage_worker_status submit_jobs(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_job *jobs,
    size_t count
)
{
    if (worker == NULL || jobs == NULL || count == 0U
        || count > MSCPD_STORAGE_WRITE_GROUP_MAX) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (!job_valid(&jobs[i]) || jobs[i].storage != worker->storage
            || (count > 1U && jobs[i].operation != MSCPD_STORAGE_JOB_WRITE_SYNC)) {
            return MSCPD_STORAGE_WORKER_INVALID;
        }
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (!worker->accepting) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_STORAGE_WORKER_STOPPED;
    }
    if (count > worker->capacity - worker->outstanding) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_STORAGE_WORKER_FULL;
    }
    ++worker->next_group;
    for (size_t i = 0U; i < count; ++i) {
        size_t tail = (worker->work_head + worker->work_count) % worker->capacity;
        worker->work[tail].job = jobs[i];
        worker->work[tail].group = worker->next_group;
        ++worker->work_count;
    }
    worker->outstanding += count;
    if (worker->work_count > worker->queue_high_water) {
        worker->queue_high_water = worker->work_count;
    }
    (void)pthread_cond_signal(&worker->condition);
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_STORAGE_WORKER_OK;
}

enum mscpd_storage_worker_status mscpd_storage_worker_submit(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_job *job
)
{
    return submit_jobs(worker, job, 1U);
}

enum mscpd_storage_worker_status mscpd_storage_worker_submit_writes(
    struct mscpd_storage_worker *worker,
    const struct mscpd_storage_job *jobs,
    size_t count
)
{
    if (count < 2U) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    return submit_jobs(worker, jobs, count);
}

enum mscpd_storage_worker_status mscpd_storage_worker_cancel_queued(
    struct mscpd_storage_worker *worker,
    uint64_t local_id,
    const struct mscpd_storage_generation *generation
)
{
    size_t index;

    if (worker == NULL || generation == NULL) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    for (index = 0U; index < worker->work_count; ++index) {
        size_t position = (worker->work_head + index) % worker->capacity;
        struct mscpd_storage_job job = worker->work[position].job;

        if (job.local_id == local_id
            && mscpd_storage_generation_equal(&job.generation, generation)) {
            size_t shift;
            struct mscpd_storage_completion completion;

            for (shift = index; shift + 1U < worker->work_count; ++shift) {
                size_t destination = (worker->work_head + shift) % worker->capacity;
                size_t source = (worker->work_head + shift + 1U) % worker->capacity;

                worker->work[destination] = worker->work[source];
            }
            --worker->work_count;
            completion.job = job;
            completion.result.status = MSCPD_STORAGE_CANCELLED;
            completion.result.bytes_transferred = 0U;
            completion.result.saved_errno = 0;
            push_completion_locked(worker, &completion);
            (void)pthread_mutex_unlock(&worker->mutex);
            return MSCPD_STORAGE_WORKER_OK;
        }
    }
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_STORAGE_WORKER_EMPTY;
}

enum mscpd_storage_worker_status mscpd_storage_worker_take_completion(
    struct mscpd_storage_worker *worker,
    struct mscpd_storage_completion *completion
)
{
    bool stopped;

    if (worker == NULL || completion == NULL) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (worker->completion_count == 0U) {
        stopped = worker->stopped;
        (void)pthread_mutex_unlock(&worker->mutex);
        return stopped ? MSCPD_STORAGE_WORKER_STOPPED : MSCPD_STORAGE_WORKER_EMPTY;
    }
    *completion = worker->completions[worker->completion_head];
    worker->completion_head = (worker->completion_head + 1U) % worker->capacity;
    --worker->completion_count;
    --worker->outstanding;
    consume_notification(worker);
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_STORAGE_WORKER_OK;
}

enum mscpd_storage_worker_status mscpd_storage_worker_get_info(
    struct mscpd_storage_worker *worker,
    struct mscpd_storage_worker_info *info
)
{
    if (worker == NULL || info == NULL) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    info->capacity = (uint8_t)worker->capacity;
    info->outstanding = (uint8_t)worker->outstanding;
    info->queued = (uint8_t)worker->work_count;
    info->queue_high_water = (uint8_t)worker->queue_high_water;
    info->running = worker->running;
    info->accepting = worker->accepting;
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_STORAGE_WORKER_OK;
}

enum mscpd_storage_worker_status mscpd_storage_worker_stop(
    struct mscpd_storage_worker *worker,
    int *saved_error
)
{
    int error;

    if (saved_error != NULL) {
        *saved_error = 0;
    }
    if (worker == NULL) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (worker->joined) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_STORAGE_WORKER_OK;
    }
    worker->accepting = false;
    worker->stopping = true;
    (void)pthread_cond_signal(&worker->condition);
    (void)pthread_mutex_unlock(&worker->mutex);
    error = pthread_join(worker->thread, NULL);
    if (error != 0) {
        if (saved_error != NULL) {
            *saved_error = error;
        }
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    worker->joined = true;
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_STORAGE_WORKER_OK;
}

enum mscpd_storage_worker_status mscpd_storage_worker_destroy(
    struct mscpd_storage_worker **worker
)
{
    struct mscpd_storage_worker *destroying;
    int error;

    if (worker == NULL || *worker == NULL) {
        return MSCPD_STORAGE_WORKER_INVALID;
    }
    destroying = *worker;
    (void)pthread_mutex_lock(&destroying->mutex);
    if (!destroying->joined || destroying->outstanding != 0U) {
        (void)pthread_mutex_unlock(&destroying->mutex);
        return MSCPD_STORAGE_WORKER_BUSY;
    }
    (void)pthread_mutex_unlock(&destroying->mutex);
    error = pthread_cond_destroy(&destroying->condition);
    if (error != 0) {
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    error = pthread_mutex_destroy(&destroying->mutex);
    if (error != 0) {
        return MSCPD_STORAGE_WORKER_INTERNAL;
    }
    (void)close(destroying->notification_pipe[0]);
    (void)close(destroying->notification_pipe[1]);
    free(destroying);
    *worker = NULL;
    return MSCPD_STORAGE_WORKER_OK;
}
