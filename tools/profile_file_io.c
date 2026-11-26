/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/storage_worker.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { WRITES = 512, READS = 4096, MAX_BYTES = 65536, IMAGE_BYTES = WRITES * MAX_BYTES };

struct timing {
    uint64_t stat_ns;
    uint64_t sync_ns;
    unsigned stats;
    unsigned syncs;
};

static uint64_t now_ns(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) < 0) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

static int timed_stat(void *context, int fd, struct stat *st)
{
    struct timing *timing = context;
    uint64_t start = now_ns();
    int rc = fstat(fd, st);
    int saved_errno = errno;
    timing->stat_ns += now_ns() - start;
    ++timing->stats;
    errno = saved_errno;
    return rc;
}

static int timed_sync(void *context, int fd)
{
    struct timing *timing = context;
    uint64_t start = now_ns();
    int rc = fdatasync(fd);
    int saved_errno = errno;
    timing->sync_ns += now_ns() - start;
    ++timing->syncs;
    errno = saved_errno;
    return rc;
}

static void check_io(struct mscpd_storage_result result, uint32_t bytes)
{
    if (result.status != MSCPD_STORAGE_OK || result.bytes_transferred != bytes) {
        fprintf(stderr, "Storage %s, errno %d, transferred %" PRIu64 " of %" PRIu32 "\n",
                mscpd_storage_status_name(result.status), result.saved_errno,
                result.bytes_transferred, bytes);
        exit(EXIT_FAILURE);
    }
}

static int compare_duration(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left;
    uint64_t b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static void report(unsigned round, const char *operation, unsigned bytes,
                   unsigned group, unsigned commands, uint64_t elapsed,
                   const struct timing *timing, uint64_t p95)
{
    printf("%u,%s,%u,%u,%u,%" PRIu64 ",%u,%" PRIu64 ",%u,%" PRIu64 ",%" PRIu64 "\n",
           round, operation, bytes, group, commands, elapsed, timing->stats,
           timing->stat_ns, timing->syncs, timing->sync_ns, p95);
}

static void measure_reads(struct mscpd_storage *disk, struct timing *timing,
                          unsigned round, unsigned bytes)
{
    uint8_t data[MAX_BYTES];
    *timing = (struct timing){0};
    uint64_t start = now_ns();
    for (unsigned i = 0; i < READS; ++i) {
        uint64_t offset = (uint64_t)i * bytes % IMAGE_BYTES;
        check_io(mscpd_storage_read_exact(disk, offset, data, bytes), bytes);
    }
    report(round, "read", bytes, 1, READS, now_ns() - start, timing, 0);
}

static void tag(uint8_t *data, unsigned command)
{
    data[0] = (uint8_t)command;
    data[1] = (uint8_t)(command >> 8);
}

static void check_worker(enum mscpd_storage_worker_status status)
{
    if (status != MSCPD_STORAGE_WORKER_OK) {
        fprintf(stderr, "Disk worker returned status %u\n", (unsigned)status);
        exit(EXIT_FAILURE);
    }
}

static void run_worker_group(struct mscpd_storage_worker *worker,
                             struct mscpd_storage_job *jobs, unsigned group)
{
    struct pollfd notification = {mscpd_storage_worker_notification_fd(worker), POLLIN, 0};
    if (group == 1U) {
        check_worker(mscpd_storage_worker_submit(worker, jobs));
    } else {
        check_worker(mscpd_storage_worker_submit_writes(worker, jobs, group));
    }
    int ready;
    do {
        ready = poll(&notification, 1U, -1);
    } while (ready < 0 && errno == EINTR);
    if (ready != 1 || (notification.revents & POLLIN) == 0) {
        fputs("Failed to wait for disk worker completion\n", stderr);
        exit(EXIT_FAILURE);
    }
    for (unsigned j = 0; j < group; ++j) {
        struct mscpd_storage_completion completion;
        check_worker(mscpd_storage_worker_take_completion(worker, &completion));
        if (completion.job.local_id != jobs[j].local_id) {
            fputs("Out-of-order disk worker completion\n", stderr);
            exit(EXIT_FAILURE);
        }
        check_io(completion.result, jobs[j].length);
    }
}

static void measure_writes(struct mscpd_storage *disk, struct timing *timing,
                           unsigned round, unsigned bytes, unsigned group,
                           struct mscpd_storage_worker *worker)
{
    struct mscpd_storage_job jobs[MSCPD_STORAGE_WRITE_GROUP_MAX] = {0};
    uint8_t readback[MAX_BYTES];
    uint8_t *data = malloc((size_t)group * bytes);
    if (data == NULL) {
        perror("allocate group buffers");
        exit(EXIT_FAILURE);
    }
    uint64_t samples[WRITES];
    unsigned count = WRITES / group;
    memset(data, (int)(round * 16U + group), (size_t)group * bytes);
    for (unsigned j = 0; j < group; ++j) {
        jobs[j].operation = MSCPD_STORAGE_JOB_WRITE_SYNC;
        jobs[j].storage = disk;
        jobs[j].length = bytes;
        jobs[j].buffer = data + (size_t)j * bytes;
    }
    *timing = (struct timing){0};
    uint64_t start = now_ns();
    for (unsigned n = 0; n < count; ++n) {
        uint64_t ready = now_ns();
        for (unsigned j = 0; j < group; ++j) {
            unsigned i = n * group + j;
            uint64_t offset = (uint64_t)i * bytes;
            tag(jobs[j].buffer, i);
            if (worker != NULL) {
                jobs[j].offset = offset;
                jobs[j].local_id = i + 1U;
            } else if (group == 1U) {
                check_io(mscpd_storage_write_sync(disk, offset, jobs[j].buffer, bytes), bytes);
            } else {
                check_io(mscpd_storage_write_exact(disk, offset, jobs[j].buffer, bytes), bytes);
            }
        }
        if (worker != NULL) {
            run_worker_group(worker, jobs, group);
        } else if (group > 1U) {
            check_io(mscpd_storage_sync(disk), 0);
        }
        samples[n] = now_ns() - ready;
    }
    uint64_t elapsed = now_ns() - start;
    qsort(samples, count, sizeof(samples[0]), compare_duration);
    report(round, "write", bytes, group, WRITES, elapsed, timing,
           samples[(95U * count + 99U) / 100U - 1U]);

    for (unsigned i = 0; i < WRITES; ++i) {
        tag(data, i);
        check_io(mscpd_storage_read_exact(disk, (uint64_t)i * bytes, readback, bytes), bytes);
        if (memcmp(readback, data, bytes) != 0) {
            fprintf(stderr, "Readback mismatch at command %u\n", i);
            exit(EXIT_FAILURE);
        }
    }
    free(data);
}

static char image_path[PATH_MAX];

static void cleanup_image(void)
{
    if (unlink(image_path) < 0) {
        perror("unlink scratch image");
        _Exit(EXIT_FAILURE);
    }
}

int main(int argc, char **argv)
{
    struct mscpd_storage *disk = NULL;
    struct mscpd_storage_worker *worker = NULL;
    int worker_error = 0;
    struct timing timing = {0};
    struct mscpd_storage_io_ops ops = *mscpd_storage_posix_io();
    const unsigned sizes[] = {512, 4096, MAX_BYTES};
    const unsigned groups[] = {1, 2, 4, 8, 16};
    const size_t group_count = sizeof(groups) / sizeof(groups[0]);
    uint8_t initial[MAX_BYTES] = {0};

    if ((argc != 2 && argc != 3) || argv[1][0] != '/'
        || (argc == 3 && strcmp(argv[2], "--worker") != 0)) {
        fprintf(stderr, "Usage: %s /absolute/scratch/directory [--worker]\n", argv[0]);
        return EXIT_FAILURE;
    }
    int length = snprintf(image_path, sizeof(image_path), "%s/mscp-profile-XXXXXX", argv[1]);
    if (length < 0 || (size_t)length >= sizeof(image_path)) {
        fputs("Scratch path too long\n", stderr);
        return EXIT_FAILURE;
    }
    int fd = mkstemp(image_path);
    if (fd < 0) {
        perror("mkstemp");
        return EXIT_FAILURE;
    }
    if (atexit(cleanup_image) != 0) {
        fputs("Cannot register scratch image cleanup\n", stderr);
        cleanup_image();
        return EXIT_FAILURE;
    }
    if (ftruncate(fd, IMAGE_BYTES) < 0) {
        perror("ftruncate");
        return EXIT_FAILURE;
    }
    if (close(fd) < 0) {
        perror("close scratch image");
        return EXIT_FAILURE;
    }
    ops.fstat_fn = timed_stat;
    ops.fdatasync_fn = timed_sync;
    check_io(mscpd_storage_open_with_io(image_path, MSCPD_STORAGE_READ_WRITE,
                                        MSCPD_STORAGE_BLOCK_SIZE, &ops, &timing, &disk), 0);
    for (unsigned offset = 0; offset < IMAGE_BYTES; offset += MAX_BYTES) {
        check_io(mscpd_storage_write_exact(disk, offset, initial, MAX_BYTES), MAX_BYTES);
    }
    check_io(mscpd_storage_sync(disk), 0);
    if (argc == 3) {
        check_worker(mscpd_storage_worker_start(disk, MSCPD_STORAGE_WRITE_GROUP_MAX,
                                                &worker, &worker_error));
    }
    puts("round,operation,bytes,group,commands,elapsed_ns,fstat_calls,fstat_ns,fdatasync_calls,fdatasync_ns,group_p95_ns");
    for (unsigned round = 0; round < 3U; ++round) {
        for (unsigned s = 0; s < 3U; ++s) {
            unsigned bytes = sizes[(s + round) % 3U];
            measure_reads(disk, &timing, round, bytes);
            for (size_t g = 0; g < group_count; ++g) {
                unsigned group = groups[(g + round) % group_count];
                measure_writes(disk, &timing, round, bytes, group, worker);
            }
        }
    }
    if (worker != NULL) {
        check_worker(mscpd_storage_worker_stop(worker, &worker_error));
        check_worker(mscpd_storage_worker_destroy(&worker));
    }
    check_io(mscpd_storage_close(&disk), 0);
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fputs("Failed to write benchmark results\n", stderr);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
