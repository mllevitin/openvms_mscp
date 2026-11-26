/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "../../src/storage/block_backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>

#define TEST_BLOCK_MODE ((mode_t)0060000)
#define TEST_REGULAR_MODE ((mode_t)0100000)
#define TEST_SIZE UINT64_C(4096)
#define TEST_FD 37

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #condition); \
    } \
} while (false)

struct fake_block {
    uint8_t data[TEST_SIZE];
    mode_t path_mode;
    mode_t fd_mode;
    uint64_t path_device;
    uint64_t fd_device;
    uint64_t size;
    int stat_error;
    int open_error;
    int fstat_error;
    int size_error;
    int flock_error;
    int close_error;
    int pread_error;
    int pwrite_error;
    int fsync_error;
    bool remove_path_on_pread_error;
    bool remove_path_on_pwrite_error;
    bool remove_path_on_fsync_error;
    unsigned int stat_eintr;
    unsigned int open_eintr;
    unsigned int flock_eintr;
    unsigned int pread_eintr;
    unsigned int pwrite_eintr;
    unsigned int fsync_eintr;
    size_t pread_limit;
    size_t pwrite_limit;
    uint64_t pwrite_fail_after;
    uint64_t pwrite_total;
    bool pread_zero;
    bool opened;
    bool locked;
    bool closed;
    int open_flags;
    unsigned int size_calls;
    unsigned int fsync_calls;
};

static void fake_init(struct fake_block *fake, uint64_t device)
{
    size_t index;

    memset(fake, 0, sizeof(*fake));
    fake->path_mode = TEST_BLOCK_MODE | (mode_t)0600;
    fake->fd_mode = TEST_BLOCK_MODE | (mode_t)0600;
    fake->path_device = device;
    fake->fd_device = device;
    fake->size = TEST_SIZE;
    fake->pwrite_fail_after = UINT64_MAX;
    for (index = 0U; index < sizeof(fake->data); ++index) {
        fake->data[index] = (uint8_t)(index ^ (index >> 8U));
    }
}

static int fake_stat(void *context, const char *path, struct stat *status)
{
    struct fake_block *fake = context;

    CHECK(strcmp(path, "/dev/fake-mscp") == 0);
    if (fake->stat_eintr != 0U) {
        --fake->stat_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->stat_error != 0) {
        errno = fake->stat_error;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->st_mode = fake->path_mode;
    status->st_rdev = (dev_t)fake->path_device;
    return 0;
}

static int fake_open(void *context, const char *path, int flags)
{
    struct fake_block *fake = context;

    CHECK(strcmp(path, "/dev/fake-mscp") == 0);
    fake->open_flags = flags;
    if (fake->open_eintr != 0U) {
        --fake->open_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->open_error != 0) {
        errno = fake->open_error;
        return -1;
    }
    fake->opened = true;
    return TEST_FD;
}

static int fake_fstat(void *context, int fd, struct stat *status)
{
    struct fake_block *fake = context;

    CHECK(fd == TEST_FD);
    if (fake->fstat_error != 0) {
        errno = fake->fstat_error;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->st_mode = fake->fd_mode;
    status->st_rdev = (dev_t)fake->fd_device;
    return 0;
}

static int fake_get_size(void *context, int fd, uint64_t *size)
{
    struct fake_block *fake = context;

    CHECK(fd == TEST_FD && size != NULL);
    ++fake->size_calls;
    if (fake->size_error != 0) {
        int saved_errno = fake->size_error;

        if (saved_errno == EINTR) {
            fake->size_error = 0;
        }
        errno = saved_errno;
        return -1;
    }
    *size = fake->size;
    return 0;
}

static ssize_t fake_pread(
    void *context,
    int fd,
    void *buffer,
    size_t length,
    off_t offset
)
{
    struct fake_block *fake = context;
    size_t count = length;

    CHECK(fd == TEST_FD && offset >= 0);
    if (fake->pread_eintr != 0U) {
        --fake->pread_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->pread_error != 0) {
        if (fake->remove_path_on_pread_error) {
            fake->stat_error = ENOENT;
        }
        errno = fake->pread_error;
        return -1;
    }
    if (fake->pread_zero) {
        return 0;
    }
    if (fake->pread_limit != 0U && count > fake->pread_limit) {
        count = fake->pread_limit;
    }
    if ((uint64_t)offset >= fake->size) {
        return 0;
    }
    if ((uint64_t)count > fake->size - (uint64_t)offset) {
        count = (size_t)(fake->size - (uint64_t)offset);
    }
    memcpy(buffer, fake->data + (size_t)offset, count);
    return (ssize_t)count;
}

static ssize_t fake_pwrite(
    void *context,
    int fd,
    const void *buffer,
    size_t length,
    off_t offset
)
{
    struct fake_block *fake = context;
    size_t count = length;

    CHECK(fd == TEST_FD && offset >= 0);
    if (fake->pwrite_eintr != 0U) {
        --fake->pwrite_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->pwrite_error != 0
        && fake->pwrite_total >= fake->pwrite_fail_after) {
        if (fake->remove_path_on_pwrite_error) {
            fake->stat_error = ENOENT;
        }
        errno = fake->pwrite_error;
        return -1;
    }
    if (fake->pwrite_limit != 0U && count > fake->pwrite_limit) {
        count = fake->pwrite_limit;
    }
    if ((uint64_t)offset >= fake->size) {
        return 0;
    }
    if ((uint64_t)count > fake->size - (uint64_t)offset) {
        count = (size_t)(fake->size - (uint64_t)offset);
    }
    memcpy(fake->data + (size_t)offset, buffer, count);
    fake->pwrite_total += count;
    return (ssize_t)count;
}

static int fake_fsync(void *context, int fd)
{
    struct fake_block *fake = context;

    CHECK(fd == TEST_FD);
    ++fake->fsync_calls;
    if (fake->fsync_eintr != 0U) {
        --fake->fsync_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->fsync_error != 0) {
        if (fake->remove_path_on_fsync_error) {
            fake->stat_error = ENOENT;
        }
        errno = fake->fsync_error;
        return -1;
    }
    return 0;
}

static int fake_flock(void *context, int fd, int operation)
{
    struct fake_block *fake = context;

    CHECK(fd == TEST_FD);
    if (operation == (LOCK_EX | LOCK_NB)) {
        if (fake->flock_eintr != 0U) {
            --fake->flock_eintr;
            errno = EINTR;
            return -1;
        }
        if (fake->flock_error != 0) {
            errno = fake->flock_error;
            return -1;
        }
        CHECK(!fake->locked);
        fake->locked = true;
        return 0;
    }
    CHECK(operation == LOCK_UN && fake->locked);
    fake->locked = false;
    return 0;
}

static int fake_close(void *context, int fd)
{
    struct fake_block *fake = context;

    CHECK(fd == TEST_FD);
    fake->closed = true;
    if (fake->close_error != 0) {
        errno = fake->close_error;
        return -1;
    }
    return 0;
}

static const struct mscpd_block_io_ops fake_io = {
    fake_stat,
    fake_open,
    fake_fstat,
    fake_get_size,
    fake_pread,
    fake_pwrite,
    fake_fsync,
    fake_flock,
    fake_close
};

static struct mscpd_storage_result open_fake(
    struct fake_block *fake,
    enum mscpd_storage_mode mode,
    struct mscpd_storage **storage
)
{
    const struct mscpd_storage_config config = {
        .type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE,
        .path = "/dev/fake-mscp",
        .mode = mode,
        .block_size = MSCPD_STORAGE_BLOCK_SIZE
    };

    return mscpd_block_backend_open_with_io(
        &config, &fake_io, fake, storage);
}

static void test_rejected_open(void)
{
    struct fake_block fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;

    fake_init(&fake, UINT64_C(0x1234));
    fake.path_mode = TEST_REGULAR_MODE | (mode_t)0600;
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(!fake.opened && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.open_error = EBUSY;
    result = open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage);
    CHECK(result.status == MSCPD_STORAGE_LOCKED
        && result.saved_errno == EBUSY && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.fd_mode = TEST_REGULAR_MODE | (mode_t)0600;
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(fake.closed && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.fd_device = UINT64_C(0x5678);
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(fake.closed && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.size = 513U;
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(fake.closed && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.size_error = EIO;
    result = open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage);
    CHECK(result.status == MSCPD_STORAGE_IO
        && result.saved_errno == EIO && fake.closed && storage == NULL);

    fake_init(&fake, UINT64_C(0x1234));
    fake.flock_error = EAGAIN;
    result = open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage);
    CHECK(result.status == MSCPD_STORAGE_LOCKED
        && result.saved_errno == EAGAIN && fake.closed && storage == NULL);
}

static void test_read_only(void)
{
    struct fake_block fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t actual[73];
    uint8_t expected[73];

    fake_init(&fake, UINT64_C(0x11223344));
    memcpy(expected, fake.data + 19U, sizeof(expected));
    fake.pread_limit = 11U;
    fake.pread_eintr = 2U;
    fake.stat_eintr = 1U;
    fake.open_eintr = 1U;
    fake.flock_eintr = 1U;
    result = open_fake(&fake, MSCPD_STORAGE_READ_ONLY, &storage);
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    CHECK((fake.open_flags & O_ACCMODE) == O_RDONLY);
    CHECK((fake.open_flags & (O_CLOEXEC | O_NONBLOCK | O_EXCL))
        == (O_CLOEXEC | O_NONBLOCK | O_EXCL));
    CHECK((fake.open_flags & O_NOFOLLOW) == 0);
    CHECK((fake.open_flags & (O_CREAT | O_TRUNC)) == 0);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.type == MSCPD_STORAGE_BACKEND_BLOCK_DEVICE
        && info.media_type == MSCPD_STORAGE_MEDIA_FIXED
        && info.identity.type == MSCPD_STORAGE_IDENTITY_DEVICE);
    CHECK(info.size == TEST_SIZE && info.block_count == 8U
        && info.maximum_lbn == 7U);
    CHECK(info.capabilities == MSCPD_STORAGE_CAP_READ);
    memset(actual, 0, sizeof(actual));
    result = mscpd_storage_read_exact(storage, 19U, actual, sizeof(actual));
    CHECK(result.status == MSCPD_STORAGE_OK
        && result.bytes_transferred == sizeof(actual));
    CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
    CHECK(mscpd_storage_write_exact(storage, 0U, actual, sizeof(actual)).status
        == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_sync(storage).status == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(storage == NULL && fake.closed && !fake.locked);
}

static void test_write_and_faults(void)
{
    struct fake_block fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t bytes[91];

    memset(bytes, 0xa7, sizeof(bytes));
    fake_init(&fake, UINT64_C(0x99887766));
    fake.pwrite_limit = 13U;
    fake.pwrite_eintr = 2U;
    fake.fsync_eintr = 1U;
    result = open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage);
    CHECK(result.status == MSCPD_STORAGE_OK && storage != NULL);
    CHECK((fake.open_flags & O_ACCMODE) == O_RDWR);
    if (storage == NULL) {
        return;
    }
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.capabilities == (MSCPD_STORAGE_CAP_READ
        | MSCPD_STORAGE_CAP_WRITE | MSCPD_STORAGE_CAP_SYNCHRONIZE));
    result = mscpd_storage_write_sync(storage, 700U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_OK
        && result.bytes_transferred == sizeof(bytes));
    CHECK(memcmp(fake.data + 700U, bytes, sizeof(bytes)) == 0);
    CHECK(fake.fsync_calls == 2U);
    fake.size = TEST_SIZE + MSCPD_STORAGE_BLOCK_SIZE;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED);
    fake.size = TEST_SIZE;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.pread_error = EIO;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_IO
        && result.saved_errno == EIO);
    fake.pread_error = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.pread_error = EIO;
    fake.remove_path_on_pread_error = true;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED
        && result.saved_errno == EIO);
    fake.stat_error = 0;
    fake.pread_error = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.stat_error = ENOENT;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED
        && result.saved_errno == ENOENT);
    fake.stat_error = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.path_device = UINT64_C(0x99887767);
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.stat_error = EACCES;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_IO
        && result.saved_errno == EACCES);
    fake.stat_error = 0;
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.size_error = ENODEV;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED
        && result.saved_errno == ENODEV);
    fake.size_error = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.pwrite_limit = 17U;
    fake.pwrite_error = ENOSPC;
    fake.pwrite_fail_after = 17U;
    result = mscpd_storage_write_sync(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_NO_SPACE
        && result.bytes_transferred == 17U && result.saved_errno == ENOSPC);
    CHECK(fake.fsync_calls == 0U);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.pwrite_error = EIO;
    fake.pwrite_fail_after = 0U;
    fake.remove_path_on_pwrite_error = true;
    result = mscpd_storage_write_sync(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED
        && result.saved_errno == EIO);
    CHECK(fake.fsync_calls == 0U);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.fsync_error = EIO;
    result = mscpd_storage_write_sync(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_SYNC_FAILED
        && result.bytes_transferred == sizeof(bytes)
        && result.saved_errno == EIO);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x99887766));
    CHECK(open_fake(&fake, MSCPD_STORAGE_READ_WRITE, &storage).status
        == MSCPD_STORAGE_OK);
    if (storage == NULL) {
        return;
    }
    fake.fsync_error = EIO;
    fake.remove_path_on_fsync_error = true;
    result = mscpd_storage_write_sync(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED
        && result.bytes_transferred == sizeof(bytes)
        && result.saved_errno == EIO);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
}

static void test_identity(void)
{
    struct fake_block first_fake;
    struct fake_block same_fake;
    struct fake_block other_fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info first;
    struct mscpd_storage_info same;
    struct mscpd_storage_info other;

    fake_init(&first_fake, UINT64_C(0x01020304));
    fake_init(&same_fake, UINT64_C(0x01020304));
    fake_init(&other_fake, UINT64_C(0x01020305));
    CHECK(open_fake(&first_fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &first).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(open_fake(&same_fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &same).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(open_fake(&other_fake, MSCPD_STORAGE_READ_ONLY, &storage).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &other).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_same_identity(&first, &same));
    CHECK(!mscpd_storage_same_identity(&first, &other));
}

int main(void)
{
    test_rejected_open();
    test_read_only();
    test_write_and_faults();
    test_identity();
    (void)printf("block backend checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
