/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "../../src/storage/optical_backend_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/cdrom.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>

#define TEST_BLOCK_MODE ((mode_t)0060000)
#define TEST_REGULAR_MODE ((mode_t)0100000)
#define TEST_SIZE UINT64_C(4096)
#define TEST_FD 41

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

struct fake_optical {
    uint8_t data[TEST_SIZE];
    mode_t path_mode;
    mode_t fd_mode;
    uint64_t path_device;
    uint64_t fd_device;
    uint64_t size;
    int drive_status;
    int changed;
    int stat_error;
    int open_error;
    int fstat_error;
    int drive_status_error;
    int changed_error;
    int size_error;
    int pread_error;
    int flock_error;
    int close_error;
    unsigned int stat_eintr;
    unsigned int open_eintr;
    unsigned int drive_status_eintr;
    unsigned int changed_eintr;
    unsigned int size_eintr;
    unsigned int pread_eintr;
    unsigned int flock_eintr;
    size_t pread_limit;
    bool pread_zero;
    bool change_on_read;
    bool remove_path_on_pread_error;
    bool opened;
    bool locked;
    bool closed;
    int open_flags;
    unsigned int changed_calls;
    unsigned int size_calls;
};

static void fake_init(struct fake_optical *fake, uint64_t device)
{
    size_t index;

    memset(fake, 0, sizeof(*fake));
    fake->path_mode = TEST_BLOCK_MODE | (mode_t)0440;
    fake->fd_mode = TEST_BLOCK_MODE | (mode_t)0440;
    fake->path_device = device;
    fake->fd_device = device;
    fake->size = TEST_SIZE;
    fake->drive_status = CDS_DISC_OK;
    for (index = 0U; index < sizeof(fake->data); ++index) {
        fake->data[index] = (uint8_t)(index ^ (index >> 8U) ^ 0xa5U);
    }
}

static int fake_stat(void *context, const char *path, struct stat *status)
{
    struct fake_optical *fake = context;

    CHECK(strcmp(path, "/dev/fake-cdrom") == 0);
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
    struct fake_optical *fake = context;

    CHECK(strcmp(path, "/dev/fake-cdrom") == 0);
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
    return (flags & O_EXCL) != 0 ? TEST_FD : TEST_FD + 1;
}

static int fake_fstat(void *context, int fd, struct stat *status)
{
    struct fake_optical *fake = context;

    CHECK(fd == TEST_FD || fd == TEST_FD + 1);
    if (fake->fstat_error != 0) {
        errno = fake->fstat_error;
        return -1;
    }
    memset(status, 0, sizeof(*status));
    status->st_mode = fake->fd_mode;
    status->st_rdev = (dev_t)fake->fd_device;
    return 0;
}

static int fake_drive_status(void *context, int fd)
{
    struct fake_optical *fake = context;

    CHECK(fd == TEST_FD);
    if (fake->drive_status_eintr != 0U) {
        --fake->drive_status_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->drive_status_error != 0) {
        errno = fake->drive_status_error;
        return -1;
    }
    return fake->drive_status;
}

static int fake_media_changed(void *context, int fd)
{
    struct fake_optical *fake = context;
    int changed;

    CHECK(fd == TEST_FD);
    ++fake->changed_calls;
    if (fake->changed_eintr != 0U) {
        --fake->changed_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->changed_error != 0) {
        errno = fake->changed_error;
        return -1;
    }
    changed = fake->changed;
    fake->changed = 0;
    return changed;
}

static int fake_get_size(void *context, int fd, uint64_t *size)
{
    struct fake_optical *fake = context;

    CHECK(fd == TEST_FD && size != NULL);
    ++fake->size_calls;
    if (fake->size_eintr != 0U) {
        --fake->size_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->size_error != 0) {
        errno = fake->size_error;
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
    struct fake_optical *fake = context;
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
    if (fake->change_on_read) {
        fake->changed = 1;
    }
    memcpy(buffer, fake->data + (size_t)offset, count);
    return (ssize_t)count;
}

static int fake_flock(void *context, int fd, int operation)
{
    struct fake_optical *fake = context;

    CHECK(fd == TEST_FD);
    if (fake->flock_eintr != 0U) {
        --fake->flock_eintr;
        errno = EINTR;
        return -1;
    }
    if (fake->flock_error != 0) {
        errno = fake->flock_error;
        return -1;
    }
    if (operation == (LOCK_EX | LOCK_NB)) {
        fake->locked = true;
    } else if (operation == LOCK_UN) {
        fake->locked = false;
    } else {
        CHECK(false);
    }
    return 0;
}

static int fake_close(void *context, int fd)
{
    struct fake_optical *fake = context;

    CHECK(fd == TEST_FD || fd == TEST_FD + 1);
    if (fd == TEST_FD) {
        fake->closed = true;
    }
    if (fake->close_error != 0) {
        errno = fake->close_error;
        return -1;
    }
    return 0;
}

static const struct mscpd_optical_io_ops fake_io = {
    fake_stat,
    fake_open,
    fake_fstat,
    fake_drive_status,
    fake_media_changed,
    fake_get_size,
    fake_pread,
    fake_flock,
    fake_close
};

static struct mscpd_storage_config config(enum mscpd_storage_mode mode)
{
    const struct mscpd_storage_config result = {
        .type = MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE,
        .path = "/dev/fake-cdrom",
        .mode = mode,
        .block_size = MSCPD_STORAGE_BLOCK_SIZE
    };
    return result;
}

static struct mscpd_storage_result open_fake(
    struct fake_optical *fake,
    struct mscpd_storage **storage
)
{
    const struct mscpd_storage_config optical = config(MSCPD_STORAGE_READ_ONLY);

    return mscpd_optical_backend_open_with_io(
        &optical, &fake_io, fake, storage);
}

static void test_read_only_open_and_read(void)
{
    struct fake_optical fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t bytes[257];

    fake_init(&fake, UINT64_C(0x0b01));
    fake.changed = 1;
    fake.stat_eintr = 1U;
    fake.open_eintr = 1U;
    fake.drive_status_eintr = 1U;
    fake.changed_eintr = 1U;
    fake.size_eintr = 1U;
    fake.flock_eintr = 1U;
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    CHECK(storage != NULL && fake.opened && fake.locked && !fake.closed);
    CHECK((fake.open_flags & O_ACCMODE) == O_RDONLY);
    CHECK((fake.open_flags & (O_CLOEXEC | O_NONBLOCK | O_EXCL))
        == (O_CLOEXEC | O_NONBLOCK | O_EXCL));
    CHECK(fake.changed_calls == 2U);
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.type == MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE);
    CHECK(info.media_type == MSCPD_STORAGE_MEDIA_REMOVABLE);
    CHECK(info.mode == MSCPD_STORAGE_READ_ONLY);
    CHECK(info.capabilities == MSCPD_STORAGE_CAP_READ);
    CHECK(info.identity.type == MSCPD_STORAGE_IDENTITY_DEVICE);
    CHECK(info.size == TEST_SIZE && info.block_count == 8U);
    CHECK(info.maximum_lbn == 7U && info.block_size == 512U);

    fake.pread_limit = 19U;
    fake.pread_eintr = 2U;
    result = mscpd_storage_read_exact(storage, 700U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_OK);
    CHECK(result.bytes_transferred == sizeof(bytes));
    CHECK(memcmp(bytes, fake.data + 700U, sizeof(bytes)) == 0);
    CHECK(mscpd_storage_write_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_sync(storage).status
        == MSCPD_STORAGE_READ_ONLY_ERROR);
    CHECK(mscpd_storage_read_exact(storage, TEST_SIZE - 4U,
        bytes, 5U).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(storage == NULL && !fake.locked && fake.closed);
}

static void test_open_rejections(void)
{
    struct fake_optical fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_config optical;
    struct mscpd_storage_result result;

    fake_init(&fake, UINT64_C(0x0b02));
    optical = config(MSCPD_STORAGE_READ_WRITE);
    CHECK(mscpd_optical_backend_open_with_io(
        &optical, &fake_io, &fake, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(!fake.opened && storage == NULL);

    optical = config(MSCPD_STORAGE_READ_ONLY);
    optical.type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE;
    CHECK(mscpd_optical_backend_open_with_io(
        &optical, &fake_io, &fake, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);
    optical = config(MSCPD_STORAGE_READ_ONLY);
    optical.path = "relative";
    CHECK(mscpd_optical_backend_open_with_io(
        &optical, &fake_io, &fake, &storage).status
        == MSCPD_STORAGE_INVALID_RANGE);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.path_mode = TEST_REGULAR_MODE | (mode_t)0440;
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(!fake.opened);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.fd_device = UINT64_C(0x0b03);
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.drive_status = CDS_NO_INFO;
    result = open_fake(&fake, &storage);
    CHECK(result.status == MSCPD_STORAGE_UNSUPPORTED);
    CHECK(result.saved_errno == ENOTSUP && fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.drive_status = CDS_DRIVE_NOT_READY;
    result = open_fake(&fake, &storage);
    CHECK(result.status == MSCPD_STORAGE_IO);
    CHECK(result.saved_errno == ENOMEDIUM && fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.drive_status_error = ENOTTY;
    result = open_fake(&fake, &storage);
    CHECK(result.status == MSCPD_STORAGE_IO);
    CHECK(result.saved_errno == ENOTTY && fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.changed = 2;
    result = open_fake(&fake, &storage);
    CHECK(result.status == MSCPD_STORAGE_INTERNAL);
    CHECK(result.saved_errno == EPROTO && fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.size = TEST_SIZE - 1U;
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_INVALID_RANGE);
    CHECK(fake.closed);

    fake_init(&fake, UINT64_C(0x0b02));
    fake.flock_error = EWOULDBLOCK;
    result = open_fake(&fake, &storage);
    CHECK(result.status == MSCPD_STORAGE_LOCKED);
    CHECK(result.saved_errno == EWOULDBLOCK && fake.closed);
}

static void test_media_and_device_changes(void)
{
    struct fake_optical fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;
    uint8_t bytes[32];

    fake_init(&fake, UINT64_C(0x0b04));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.changed = 1;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_MEDIA_CHANGED);
    fake.changed = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b04));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.drive_status = CDS_TRAY_OPEN;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(result.saved_errno == ENOMEDIUM);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b04));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.size = TEST_SIZE * 2U;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b04));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.path_device = UINT64_C(0x0b05);
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
}

static void test_read_fault_classification(void)
{
    struct fake_optical fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;
    uint8_t bytes[32];

    fake_init(&fake, UINT64_C(0x0b06));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.pread_error = EIO;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_IO);
    CHECK(result.saved_errno == EIO);
    fake.pread_error = 0;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b06));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.pread_error = ENOMEDIUM;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(result.saved_errno == ENOMEDIUM);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b06));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.pread_error = EIO;
    fake.remove_path_on_pread_error = true;
    result = mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes));
    CHECK(result.status == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(result.saved_errno == EIO);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);

    fake_init(&fake, UINT64_C(0x0b06));
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    fake.pread_zero = true;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
}

static void test_operator_refresh(void)
{
    struct fake_optical fake;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    uint8_t bytes[512];

    fake_init(&fake, UINT64_C(0x0b04));
    fake.drive_status = CDS_NO_DISC;
    CHECK(open_fake(&fake, &storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.block_count == 0U && info.size == 0U && fake.size_calls == 0U);
    CHECK(fake.locked && !fake.closed);
    fake.drive_status = CDS_DISC_OK;
    fake.changed = 1;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        != MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.block_count == 8U && info.maximum_lbn == 7U && fake.locked && !fake.closed);
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status == MSCPD_STORAGE_OK);
    fake.change_on_read = true;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    fake.change_on_read = false;
    fake.data[0] = 42U;
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status == MSCPD_STORAGE_OK);
    CHECK(bytes[0] == 42U);
    fake.size = TEST_SIZE / 2U;
    fake.size_error = EIO;
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_IO);
    CHECK(mscpd_storage_read_exact(storage, 0U, bytes, sizeof(bytes)).status
        == MSCPD_STORAGE_MEDIA_CHANGED);
    fake.size_error = 0;
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.block_count == 4U && info.maximum_lbn == 3U);
    fake.drive_status = CDS_TRAY_OPEN;
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(storage, &info).status == MSCPD_STORAGE_OK);
    CHECK(info.block_count == 0U && fake.locked && !fake.closed);
    fake.fd_device++;
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_BACKEND_CHANGED);
    fake.fd_device--;
    CHECK(mscpd_storage_refresh_optical(storage).status == MSCPD_STORAGE_BACKEND_CHANGED);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(!fake.locked && fake.closed);
}

static void test_identity(void)
{
    struct fake_optical first;
    struct fake_optical second;
    struct fake_optical third;
    struct mscpd_storage *first_storage = NULL;
    struct mscpd_storage *second_storage = NULL;
    struct mscpd_storage *third_storage = NULL;
    struct mscpd_storage_info first_info;
    struct mscpd_storage_info second_info;
    struct mscpd_storage_info third_info;

    fake_init(&first, UINT64_C(0x0b07));
    fake_init(&second, UINT64_C(0x0b07));
    fake_init(&third, UINT64_C(0x0b08));
    CHECK(open_fake(&first, &first_storage).status == MSCPD_STORAGE_OK);
    CHECK(open_fake(&second, &second_storage).status == MSCPD_STORAGE_OK);
    CHECK(open_fake(&third, &third_storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(first_storage, &first_info).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(second_storage, &second_info).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(third_storage, &third_info).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_same_identity(&first_info, &second_info));
    CHECK(!mscpd_storage_same_identity(&first_info, &third_info));
    CHECK(mscpd_storage_close(&first_storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&second_storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_close(&third_storage).status == MSCPD_STORAGE_OK);
}

int main(void)
{
    test_read_only_open_and_read();
    test_open_rejections();
    test_media_and_device_changes();
    test_read_fault_classification();
    test_identity();
    test_operator_refresh();

    (void)printf("optical backend checks: %u, failures: %u\n", checks, failures);
    return failures == 0U ? 0 : 1;
}
