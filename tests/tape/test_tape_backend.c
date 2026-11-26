/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "backend_internal.h"
#include "mscpd/daemon/tape_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/sysmacros.h>

static unsigned int checks;
static unsigned int failures;

#define CHECK(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #expression); \
    } \
} while (0)

struct fake_io {
    dev_t path_device;
    dev_t descriptor_device;
    int stat_errno;
    int open_errno;
    int fstat_errno;
    int flock_errno;
    int status_errno;
    int operation_errno;
    int read_errno;
    int write_errno;
    int close_errno;
    unsigned int stat_interrupts;
    unsigned int status_interrupts;
    unsigned int read_interrupts;
    unsigned int write_interrupts;
    unsigned long gstat;
    int fileno;
    int operation_fileno_delta;
    uint8_t read_bytes[32];
    size_t read_size;
    size_t write_result;
    unsigned int open_calls;
    unsigned int status_calls;
    unsigned int operation_calls;
    unsigned int read_calls;
    unsigned int write_calls;
    unsigned int close_calls;
    short last_operation;
    int last_count;
};

static int fake_stat(void *context, const char *path, struct stat *status)
{
    struct fake_io *fake = context;

    CHECK(strcmp(path, "/dev/tape/by-id/test-nst") == 0);
    if (fake->stat_interrupts != 0U) {
        --fake->stat_interrupts;
        errno = EINTR;
        return -1;
    }
    if (fake->stat_errno != 0) {
        errno = fake->stat_errno;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->st_mode = S_IFCHR | S_IRUSR | S_IWUSR;
    status->st_rdev = fake->path_device;
    return 0;
}

static int fake_open(void *context, const char *path, int flags)
{
    struct fake_io *fake = context;

    CHECK(strcmp(path, "/dev/tape/by-id/test-nst") == 0);
    CHECK((flags & O_NONBLOCK) != 0 && (flags & O_CLOEXEC) != 0);
    ++fake->open_calls;
    if (fake->open_errno != 0) {
        errno = fake->open_errno;
        return -1;
    }
    return 17;
}

static int fake_fstat(void *context, int fd, struct stat *status)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    if (fake->fstat_errno != 0) {
        errno = fake->fstat_errno;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->st_mode = S_IFCHR | S_IRUSR | S_IWUSR;
    status->st_rdev = fake->descriptor_device;
    return 0;
}

static int fake_get_status(void *context, int fd, struct mtget *status)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    ++fake->status_calls;
    if (fake->status_interrupts != 0U) {
        --fake->status_interrupts;
        errno = EINTR;
        return -1;
    }
    if (fake->status_errno != 0) {
        errno = fake->status_errno;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->mt_gstat = (long)fake->gstat;
    status->mt_fileno = fake->fileno;
    return 0;
}

static int fake_operation(
    void *context,
    int fd,
    short operation,
    int count
)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    ++fake->operation_calls;
    fake->last_operation = operation;
    fake->last_count = count;
    fake->fileno += fake->operation_fileno_delta;
    if (fake->operation_errno != 0) {
        errno = fake->operation_errno;
        return -1;
    }
    return 0;
}

static ssize_t fake_read(
    void *context,
    int fd,
    void *buffer,
    size_t length
)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    ++fake->read_calls;
    if (fake->read_interrupts != 0U) {
        --fake->read_interrupts;
        errno = EINTR;
        return -1;
    }
    if (fake->read_errno != 0) {
        errno = fake->read_errno;
        return -1;
    }
    CHECK(fake->read_size <= length);
    memcpy(buffer, fake->read_bytes, fake->read_size);
    return (ssize_t)fake->read_size;
}

static ssize_t fake_write(
    void *context,
    int fd,
    const void *buffer,
    size_t length
)
{
    struct fake_io *fake = context;

    (void)buffer;
    CHECK(fd == 17);
    ++fake->write_calls;
    if (fake->write_interrupts != 0U) {
        --fake->write_interrupts;
        errno = EINTR;
        return -1;
    }
    if (fake->write_errno != 0) {
        errno = fake->write_errno;
        return -1;
    }
    return (ssize_t)(fake->write_result == 0U ? length : fake->write_result);
}

static int fake_flock(void *context, int fd, int operation)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    CHECK(operation == (LOCK_EX | LOCK_NB));
    if (fake->flock_errno != 0) {
        errno = fake->flock_errno;
        return -1;
    }
    return 0;
}

static int fake_close(void *context, int fd)
{
    struct fake_io *fake = context;

    CHECK(fd == 17);
    ++fake->close_calls;
    if (fake->close_errno != 0) {
        errno = fake->close_errno;
        return -1;
    }
    return 0;
}

static const struct mscpd_tape_io_ops operations = {
    fake_stat,
    fake_open,
    fake_fstat,
    fake_get_status,
    fake_operation,
    fake_read,
    fake_write,
    fake_flock,
    fake_close
};

static unsigned long online_flag(void)
{
    unsigned int bit;

    for (bit = 0U; bit < sizeof(unsigned long) * 8U; ++bit) {
        unsigned long candidate = 1UL << bit;

        if (GMT_ONLINE(candidate) != 0 && GMT_WR_PROT(candidate) == 0
            && GMT_BOT(candidate) == 0 && GMT_EOT(candidate) == 0) {
            return candidate;
        }
    }
    return 0UL;
}

static unsigned long write_protect_flag(void)
{
    unsigned int bit;

    for (bit = 0U; bit < sizeof(unsigned long) * 8U; ++bit) {
        unsigned long candidate = 1UL << bit;

        if (GMT_WR_PROT(candidate) != 0) {
            return candidate;
        }
    }
    return 0UL;
}

static struct fake_io fake_init(void)
{
    struct fake_io fake;

    memset(&fake, 0, sizeof(fake));
    fake.path_device = makedev(9U, 128U);
    fake.descriptor_device = fake.path_device;
    fake.gstat = online_flag();
    return fake;
}

static struct mscpd_tape *open_tape(
    struct fake_io *fake,
    enum mscpd_tape_mode mode
)
{
    struct mscpd_tape_config config;
    struct mscpd_tape_result result;
    struct mscpd_tape *tape = NULL;

    config.path = "/dev/tape/by-id/test-nst";
    config.mode = mode;
    result = mscpd_tape_open_with_io(&config, &operations, fake, &tape);
    CHECK(result.status == MSCPD_TAPE_OK);
    CHECK(tape != NULL);
    return tape;
}

static void test_no_media(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape *tape = open_tape(&fake, MSCPD_TAPE_READ_WRITE);
    struct mscpd_tape_info info;
    uint8_t buffer[16];

    fake.status_errno = ENOMEDIUM;
    CHECK(mscpd_tape_probe(tape, &info).status == MSCPD_TAPE_NO_MEDIA);
    CHECK(!info.media_present);
    CHECK(mscpd_tape_read_record(tape, buffer, sizeof(buffer)).status
        == MSCPD_TAPE_NO_MEDIA);
    CHECK(fake.read_calls == 0U);
    CHECK(mscpd_tape_write_marks(tape, 1U).status == MSCPD_TAPE_NO_MEDIA);
    CHECK(fake.operation_calls == 0U);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);
    CHECK(tape == NULL && fake.close_calls == 1U);
}

static void test_records_and_position(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape *tape = open_tape(&fake, MSCPD_TAPE_READ_WRITE);
    struct mscpd_tape_info info;
    uint8_t buffer[16];
    const uint8_t output[3] = {7U, 8U, 9U};

    CHECK(fake.gstat != 0UL);
    CHECK(mscpd_tape_probe(tape, &info).status == MSCPD_TAPE_OK);
    CHECK(info.media_present && !info.write_protected);
    memcpy(fake.read_bytes, "record", 6U);
    fake.read_size = 6U;
    fake.read_interrupts = 1U;
    CHECK(mscpd_tape_read_record(tape, buffer, sizeof(buffer)).status
        == MSCPD_TAPE_OK);
    CHECK(memcmp(buffer, "record", 6U) == 0 && fake.read_calls == 2U);
    fake.read_size = 0U;
    CHECK(mscpd_tape_read_record(tape, buffer, sizeof(buffer)).status
        == MSCPD_TAPE_TAPE_MARK);
    fake.write_interrupts = 1U;
    CHECK(mscpd_tape_write_record(tape, output, sizeof(output)).status
        == MSCPD_TAPE_OK);
    CHECK(fake.write_calls == 2U);
    CHECK(mscpd_tape_write_marks(tape, 2U).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTWEOF && fake.last_count == 2);
    CHECK(mscpd_tape_space_records(tape, -3).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTBSR && fake.last_count == 3);
    CHECK(mscpd_tape_space_marks(tape, 4).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTFSF && fake.last_count == 4);
    CHECK(mscpd_tape_rewind(tape).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTREW);
    CHECK(mscpd_tape_unload(tape).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTOFFL);
    CHECK(mscpd_tape_erase(tape).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTERASE);
    CHECK(mscpd_tape_synchronize(tape).status == MSCPD_TAPE_OK);
    CHECK(fake.last_operation == MTWEOF && fake.last_count == 0);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);
}

static void test_protection_and_identity(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape *tape;
    const uint8_t byte = 1U;

    tape = open_tape(&fake, MSCPD_TAPE_READ_ONLY);
    CHECK(mscpd_tape_synchronize(tape).status == MSCPD_TAPE_OK);
    CHECK(fake.operation_calls == 0U);
    CHECK(mscpd_tape_write_record(tape, &byte, 1U).status
        == MSCPD_TAPE_WRITE_PROTECTED);
    CHECK(fake.write_calls == 0U);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);

    fake = fake_init();
    tape = open_tape(&fake, MSCPD_TAPE_READ_WRITE);
    fake.gstat |= write_protect_flag();
    CHECK(mscpd_tape_write_marks(tape, 1U).status
        == MSCPD_TAPE_WRITE_PROTECTED);
    CHECK(fake.operation_calls == 0U);
    fake.path_device = makedev(9U, 129U);
    CHECK(mscpd_tape_probe(tape, &(struct mscpd_tape_info){0}).status
        == MSCPD_TAPE_BACKEND_CHANGED);
    fake.path_device = fake.descriptor_device;
    CHECK(mscpd_tape_probe(tape, &(struct mscpd_tape_info){0}).status
        == MSCPD_TAPE_BACKEND_CHANGED);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);
}

static void test_record_space_filemark(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape *tape = open_tape(&fake, MSCPD_TAPE_READ_WRITE);
    struct mscpd_tape_result result;

    fake.fileno = 2;
    fake.operation_fileno_delta = -1;
    fake.operation_errno = EIO;
    result = mscpd_tape_space_records(tape, -1);
    CHECK(result.status == MSCPD_TAPE_TAPE_MARK);
    CHECK(result.saved_errno == EIO);
    CHECK(fake.last_operation == MTBSR && fake.last_count == 1);
    CHECK(fake.fileno == 1);

    fake.operation_fileno_delta = 0;
    result = mscpd_tape_space_records(tape, -1);
    CHECK(result.status == MSCPD_TAPE_IO);
    CHECK(result.saved_errno == EIO);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);
}

static void test_open_failures(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape_config config = {
        "/dev/tape/by-id/test-nst", MSCPD_TAPE_READ_WRITE
    };
    struct mscpd_tape *tape = NULL;

    fake.open_errno = EBUSY;
    CHECK(mscpd_tape_open_with_io(&config, &operations, &fake, &tape).status
        == MSCPD_TAPE_LOCKED);
    CHECK(tape == NULL && fake.close_calls == 0U);
    fake = fake_init();
    fake.flock_errno = EBUSY;
    CHECK(mscpd_tape_open_with_io(&config, &operations, &fake, &tape).status
        == MSCPD_TAPE_LOCKED);
    CHECK(tape == NULL && fake.close_calls == 1U);
    fake = fake_init();
    fake.descriptor_device = makedev(9U, 129U);
    CHECK(mscpd_tape_open_with_io(&config, &operations, &fake, &tape).status
        == MSCPD_TAPE_BACKEND_CHANGED);
    CHECK(tape == NULL && fake.close_calls == 1U);
    config.path = "relative";
    CHECK(mscpd_tape_open_with_io(&config, &operations, &fake, &tape).status
        == MSCPD_TAPE_INVALID);
}

static void test_worker(void)
{
    struct fake_io fake = fake_init();
    struct mscpd_tape *tape = open_tape(&fake, MSCPD_TAPE_READ_WRITE);
    struct mscpd_tape_worker *worker = NULL;
    struct mscpd_tape_job job;
    struct mscpd_tape_completion completion;
    struct mscpd_tape_worker_info info;
    struct pollfd descriptor;
    uint8_t buffer[16];
    int saved_error = 0;

    memcpy(fake.read_bytes, "worker", 6U);
    fake.read_size = 6U;
    CHECK(mscpd_tape_worker_start(tape, 2U, &worker, &saved_error)
        == MSCPD_TAPE_WORKER_OK);
    CHECK(worker != NULL && saved_error == 0);
    memset(&job, 0, sizeof(job));
    job.local_id = 1U;
    job.generation.request = 7U;
    job.tape = tape;
    job.operation = MSCPD_TAPE_JOB_READ_RECORD;
    job.buffer = buffer;
    job.length = sizeof(buffer);
    CHECK(mscpd_tape_worker_submit(worker, &job) == MSCPD_TAPE_WORKER_OK);
    descriptor.fd = mscpd_tape_worker_notification_fd(worker);
    descriptor.events = POLLIN;
    descriptor.revents = 0;
    CHECK(poll(&descriptor, 1U, 1000) == 1);
    CHECK(mscpd_tape_worker_take_completion(worker, &completion)
        == MSCPD_TAPE_WORKER_OK);
    CHECK(!completion.cancelled && completion.job.local_id == 1U);
    CHECK(completion.result.status == MSCPD_TAPE_OK
        && completion.result.bytes_transferred == 6U);
    CHECK(memcmp(buffer, "worker", 6U) == 0);
    CHECK(mscpd_tape_worker_get_info(worker, &info)
        == MSCPD_TAPE_WORKER_OK);
    CHECK(info.outstanding == 0U && info.queued == 0U && !info.running);
    CHECK(mscpd_tape_worker_stop(worker, &saved_error)
        == MSCPD_TAPE_WORKER_OK);
    CHECK(mscpd_tape_worker_take_completion(worker, &completion)
        == MSCPD_TAPE_WORKER_STOPPED);
    CHECK(poll(&descriptor, 1U, 0) == 0);
    CHECK(mscpd_tape_worker_destroy(&worker) == MSCPD_TAPE_WORKER_OK);
    CHECK(worker == NULL);
    CHECK(mscpd_tape_close(&tape).status == MSCPD_TAPE_OK);
}

int main(void)
{
    test_no_media();
    test_records_and_position();
    test_record_space_filemark();
    test_protection_and_identity();
    test_open_failures();
    test_worker();
    (void)printf("tape/backend: %u checks, %u failures\n", checks, failures);
    return failures == 0U ? 0 : 1;
}
