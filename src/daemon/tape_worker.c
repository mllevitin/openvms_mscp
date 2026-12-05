/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/tape_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

struct mscpd_tape_worker {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    struct mscpd_tape *tape;
    struct mscpd_tape_job work[MSCPD_TAPE_WORKER_MAX_JOBS];
    struct mscpd_tape_completion completions[MSCPD_TAPE_WORKER_MAX_JOBS];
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

static bool operation_valid(enum mscpd_tape_operation operation)
{
    return operation >= MSCPD_TAPE_JOB_READ_RECORD
        && operation <= MSCPD_TAPE_JOB_UNLOAD;
}

static bool job_valid(const struct mscpd_tape_job *job)
{
    if (job == NULL || job->tape == NULL || !operation_valid(job->operation)) {
        return false;
    }
    switch (job->operation) {
    case MSCPD_TAPE_JOB_READ_RECORD:
    case MSCPD_TAPE_JOB_WRITE_RECORD:
        return job->buffer != NULL && job->length != 0U
            && job->length <= MSCPD_TAPE_MAX_RECORD && job->count == 0;
    case MSCPD_TAPE_JOB_WRITE_MARKS:
        return job->buffer == NULL && job->length == 0U && job->count > 0;
    case MSCPD_TAPE_JOB_SPACE_RECORDS:
    case MSCPD_TAPE_JOB_SPACE_MARKS:
        return job->buffer == NULL && job->length == 0U && job->count != 0;
    case MSCPD_TAPE_JOB_REWIND:
    case MSCPD_TAPE_JOB_ERASE:
    case MSCPD_TAPE_JOB_SYNC:
    case MSCPD_TAPE_JOB_UNLOAD:
        return job->buffer == NULL && job->length == 0U && job->count == 0;
    default:
        return false;
    }
}

static int configure_pipe_end(int fd)
{
    int status_flags = fcntl(fd, F_GETFL);
    int descriptor_flags;

    if (status_flags < 0 || fcntl(fd, F_SETFL, status_flags | O_NONBLOCK) != 0) {
        return -1;
    }
    descriptor_flags = fcntl(fd, F_GETFD);
    if (descriptor_flags < 0
        || fcntl(fd, F_SETFD, descriptor_flags | FD_CLOEXEC) != 0) {
        return -1;
    }
    return 0;
}

static void notify_reactor(const struct mscpd_tape_worker *worker)
{
    const uint8_t marker = 1U;
    ssize_t written;

    do {
        written = write(worker->notification_pipe[1], &marker, sizeof(marker));
    } while (written < 0 && errno == EINTR);
}

static void consume_notification(const struct mscpd_tape_worker *worker)
{
    uint8_t marker;
    ssize_t count;

    do {
        count = read(worker->notification_pipe[0], &marker, sizeof(marker));
    } while (count < 0 && errno == EINTR);
}

static void push_completion_locked(
    struct mscpd_tape_worker *worker,
    const struct mscpd_tape_completion *completion
)
{
    size_t tail = (worker->completion_head + worker->completion_count)
        % worker->capacity;

    worker->completions[tail] = *completion;
    ++worker->completion_count;
    /* Publish the readiness byte before a consumer can take this completion. */
    notify_reactor(worker);
}

static struct mscpd_tape_job pop_work_locked(struct mscpd_tape_worker *worker)
{
    struct mscpd_tape_job job = worker->work[worker->work_head];

    worker->work_head = (worker->work_head + 1U) % worker->capacity;
    --worker->work_count;
    return job;
}

static struct mscpd_tape_result process_job(const struct mscpd_tape_job *job)
{
    switch (job->operation) {
    case MSCPD_TAPE_JOB_READ_RECORD:
        return mscpd_tape_read_record(job->tape, job->buffer, job->length);
    case MSCPD_TAPE_JOB_WRITE_RECORD:
        return mscpd_tape_write_record(job->tape, job->buffer, job->length);
    case MSCPD_TAPE_JOB_WRITE_MARKS:
        return mscpd_tape_write_marks(job->tape, (uint32_t)job->count);
    case MSCPD_TAPE_JOB_SPACE_RECORDS:
        return mscpd_tape_space_records(job->tape, job->count);
    case MSCPD_TAPE_JOB_SPACE_MARKS:
        return mscpd_tape_space_marks(job->tape, job->count);
    case MSCPD_TAPE_JOB_REWIND:
        return mscpd_tape_rewind(job->tape);
    case MSCPD_TAPE_JOB_ERASE:
        return mscpd_tape_erase(job->tape);
    case MSCPD_TAPE_JOB_SYNC:
        return mscpd_tape_synchronize(job->tape);
    case MSCPD_TAPE_JOB_UNLOAD:
        return mscpd_tape_unload(job->tape);
    default:
        {
            const struct mscpd_tape_result result = {
                MSCPD_TAPE_INVALID, 0U, EINVAL
            };
            return result;
        }
    }
}

static void cancel_queued_locked(struct mscpd_tape_worker *worker)
{
    while (worker->work_count != 0U) {
        const struct mscpd_tape_job job = pop_work_locked(worker);
        const struct mscpd_tape_completion completion = {
            job, {MSCPD_TAPE_INVALID, 0U, 0}, true
        };

        push_completion_locked(worker, &completion);
    }
}

static void *worker_main(void *argument)
{
    struct mscpd_tape_worker *worker = argument;

    for (;;) {
        struct mscpd_tape_job job;
        struct mscpd_tape_completion completion;

        (void)pthread_mutex_lock(&worker->mutex);
        while (worker->work_count == 0U && !worker->stopping) {
            (void)pthread_cond_wait(&worker->condition, &worker->mutex);
        }
        if (worker->stopping) {
            cancel_queued_locked(worker);
            worker->stopped = true;
            (void)pthread_mutex_unlock(&worker->mutex);
            return NULL;
        }
        job = pop_work_locked(worker);
        worker->running = true;
        (void)pthread_mutex_unlock(&worker->mutex);

        completion.job = job;
        completion.result = process_job(&job);
        completion.cancelled = false;

        (void)pthread_mutex_lock(&worker->mutex);
        worker->running = false;
        push_completion_locked(worker, &completion);
        (void)pthread_mutex_unlock(&worker->mutex);
    }
}

enum mscpd_tape_worker_status mscpd_tape_worker_start(
    struct mscpd_tape *tape,
    uint8_t capacity,
    struct mscpd_tape_worker **worker,
    int *saved_error
)
{
    struct mscpd_tape_worker *started;
    int error;

    if (worker != NULL) {
        *worker = NULL;
    }
    if (saved_error != NULL) {
        *saved_error = 0;
    }
    if (tape == NULL || worker == NULL || capacity == 0U
        || capacity > MSCPD_TAPE_WORKER_MAX_JOBS) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    started = calloc(1U, sizeof(*started));
    if (started == NULL) {
        if (saved_error != NULL) {
            *saved_error = errno;
        }
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    started->notification_pipe[0] = -1;
    started->notification_pipe[1] = -1;
    started->tape = tape;
    error = pthread_mutex_init(&started->mutex, NULL);
    if (error != 0) {
        if (saved_error != NULL) {
            *saved_error = error;
        }
        free(started);
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    error = pthread_cond_init(&started->condition, NULL);
    if (error != 0) {
        if (saved_error != NULL) {
            *saved_error = error;
        }
        (void)pthread_mutex_destroy(&started->mutex);
        free(started);
        return MSCPD_TAPE_WORKER_INTERNAL;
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
        return MSCPD_TAPE_WORKER_INTERNAL;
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
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    *worker = started;
    return MSCPD_TAPE_WORKER_OK;
}

int mscpd_tape_worker_notification_fd(const struct mscpd_tape_worker *worker)
{
    return worker == NULL ? -1 : worker->notification_pipe[0];
}

enum mscpd_tape_worker_status mscpd_tape_worker_submit(
    struct mscpd_tape_worker *worker,
    const struct mscpd_tape_job *job
)
{
    size_t tail;

    if (worker == NULL || !job_valid(job) || job->tape != worker->tape) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (!worker->accepting) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_TAPE_WORKER_STOPPED;
    }
    if (worker->outstanding >= worker->capacity) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_TAPE_WORKER_FULL;
    }
    tail = (worker->work_head + worker->work_count) % worker->capacity;
    worker->work[tail] = *job;
    ++worker->work_count;
    ++worker->outstanding;
    if (worker->work_count > worker->queue_high_water) {
        worker->queue_high_water = worker->work_count;
    }
    (void)pthread_cond_signal(&worker->condition);
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_TAPE_WORKER_OK;
}

enum mscpd_tape_worker_status mscpd_tape_worker_take_completion(
    struct mscpd_tape_worker *worker,
    struct mscpd_tape_completion *completion
)
{
    bool stopped;

    if (worker == NULL || completion == NULL) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (worker->completion_count == 0U) {
        stopped = worker->stopped;
        (void)pthread_mutex_unlock(&worker->mutex);
        return stopped ? MSCPD_TAPE_WORKER_STOPPED : MSCPD_TAPE_WORKER_EMPTY;
    }
    *completion = worker->completions[worker->completion_head];
    worker->completion_head = (worker->completion_head + 1U) % worker->capacity;
    --worker->completion_count;
    --worker->outstanding;
    consume_notification(worker);
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_TAPE_WORKER_OK;
}

enum mscpd_tape_worker_status mscpd_tape_worker_get_info(
    struct mscpd_tape_worker *worker,
    struct mscpd_tape_worker_info *info
)
{
    if (worker == NULL || info == NULL) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    info->capacity = (uint8_t)worker->capacity;
    info->outstanding = (uint8_t)worker->outstanding;
    info->queued = (uint8_t)worker->work_count;
    info->queue_high_water = (uint8_t)worker->queue_high_water;
    info->running = worker->running;
    info->accepting = worker->accepting;
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_TAPE_WORKER_OK;
}

enum mscpd_tape_worker_status mscpd_tape_worker_stop(
    struct mscpd_tape_worker *worker,
    int *saved_error
)
{
    int error;

    if (saved_error != NULL) {
        *saved_error = 0;
    }
    if (worker == NULL) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    if (worker->joined) {
        (void)pthread_mutex_unlock(&worker->mutex);
        return MSCPD_TAPE_WORKER_OK;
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
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    (void)pthread_mutex_lock(&worker->mutex);
    worker->joined = true;
    (void)pthread_mutex_unlock(&worker->mutex);
    return MSCPD_TAPE_WORKER_OK;
}

enum mscpd_tape_worker_status mscpd_tape_worker_destroy(
    struct mscpd_tape_worker **worker
)
{
    struct mscpd_tape_worker *destroying;
    int error;

    if (worker == NULL || *worker == NULL) {
        return MSCPD_TAPE_WORKER_INVALID;
    }
    destroying = *worker;
    (void)pthread_mutex_lock(&destroying->mutex);
    if (!destroying->joined || destroying->outstanding != 0U) {
        (void)pthread_mutex_unlock(&destroying->mutex);
        return MSCPD_TAPE_WORKER_BUSY;
    }
    (void)pthread_mutex_unlock(&destroying->mutex);
    error = pthread_cond_destroy(&destroying->condition);
    if (error != 0) {
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    error = pthread_mutex_destroy(&destroying->mutex);
    if (error != 0) {
        return MSCPD_TAPE_WORKER_INTERNAL;
    }
    (void)close(destroying->notification_pipe[0]);
    (void)close(destroying->notification_pipe[1]);
    free(destroying);
    *worker = NULL;
    return MSCPD_TAPE_WORKER_OK;
}
