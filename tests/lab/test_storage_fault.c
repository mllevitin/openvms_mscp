/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Actual temporary-file bytes after injection; this is not live VMS proof. */
#include "mscpd/storage/backend.h"
#include "storage_fault.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

struct mscpd_storage_result __real_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage);
struct mscpd_storage_result __wrap_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage);
struct mscpd_storage_result __real_mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage);

struct mscpd_storage_result __real_mscpd_storage_open(
    const char *path, enum mscpd_storage_mode mode, uint32_t block_size,
    struct mscpd_storage **storage)
{
    return mscpd_storage_open(path, mode, block_size, storage);
}

struct mscpd_storage_result __real_mscpd_storage_open_config(
    const struct mscpd_storage_config *config,
    struct mscpd_storage **storage)
{
    return mscpd_storage_open_config(config, storage);
}

static void require_at(bool condition, unsigned int line)
{
    if (!condition) {
        (void)fprintf(stderr, "storage_lab_test_failed line=%u\n", line);
        _exit(10);
    }
}
#define require(condition) require_at((condition), __LINE__)

static void child_run(const char *mode, const char *image, const char *arm_path)
{
    uint8_t bytes[512];
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_result result;
    int marker;
    (void)alarm(5U);
    require(setenv("MSCPD_LAB_FAULT", mode, 1) == 0);
    if (mscpd_lab_is_storage_fault(mode)) {
        require(unsetenv("MSCPD_LAB_ARM_FILE") == 0);
        result = __wrap_mscpd_storage_open(image, MSCPD_STORAGE_READ_WRITE, 512U, &storage);
        require(result.status == MSCPD_STORAGE_INTERNAL && storage == NULL);
        require(setenv("MSCPD_LAB_ARM_FILE", arm_path, 1) == 0);
        result = __wrap_mscpd_storage_open(image, MSCPD_STORAGE_READ_ONLY, 512U, &storage);
        require(result.status == MSCPD_STORAGE_INTERNAL && storage == NULL);
    }
    require(setenv("MSCPD_LAB_ARM_FILE", arm_path, 1) == 0);
    result = __wrap_mscpd_storage_open(image, MSCPD_STORAGE_READ_WRITE, 512U, &storage);
    require(result.status == MSCPD_STORAGE_OK && storage != NULL);
    memset(bytes, 0x41, sizeof(bytes));
    result = mscpd_storage_write_sync(storage, 0U, bytes, sizeof(bytes));
    require(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == sizeof(bytes));
    marker = open(arm_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(marker >= 0 && close(marker) == 0);
    memset(bytes, 0x42, sizeof(bytes));
    result = mscpd_storage_write_sync(storage, 512U, bytes, sizeof(bytes));
    if (strcmp(mode, "storage-eio") == 0) {
        require(result.status == MSCPD_STORAGE_IO && result.bytes_transferred == 0U
            && result.saved_errno == EIO);
    } else if (strcmp(mode, "storage-partial-enospc") == 0) {
        require(result.status == MSCPD_STORAGE_NO_SPACE && result.bytes_transferred == 257U
            && result.saved_errno == ENOSPC);
    } else if (strcmp(mode, "storage-sync-eio") == 0) {
        require(result.status == MSCPD_STORAGE_SYNC_FAILED && result.bytes_transferred == 512U
            && result.saved_errno == EIO);
    } else {
        require(strcmp(mode, "none") == 0 && result.status == MSCPD_STORAGE_OK);
    }
    require(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    _exit(0);
}

static void child_target_run(
    const char *target_image,
    const char *other_image,
    const char *arm_path
)
{
    uint8_t bytes[512];
    struct mscpd_storage *target = NULL;
    struct mscpd_storage *other = NULL;
    struct mscpd_storage_result result;
    int marker;

    (void)alarm(5U);
    require(setenv("MSCPD_LAB_FAULT", "storage-eio", 1) == 0);
    require(setenv("MSCPD_LAB_ARM_FILE", arm_path, 1) == 0);
    require(setenv("MSCPD_LAB_STORAGE_PATH", target_image, 1) == 0);
    result = __wrap_mscpd_storage_open(other_image,
        MSCPD_STORAGE_READ_WRITE, 512U, &other);
    require(result.status == MSCPD_STORAGE_OK && other != NULL);
    result = __wrap_mscpd_storage_open(target_image,
        MSCPD_STORAGE_READ_WRITE, 512U, &target);
    require(result.status == MSCPD_STORAGE_OK && target != NULL);

    memset(bytes, 0x41, sizeof(bytes));
    result = mscpd_storage_write_sync(target, 0U, bytes, sizeof(bytes));
    require(result.status == MSCPD_STORAGE_OK);
    marker = open(arm_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    require(marker >= 0 && close(marker) == 0);
    result = mscpd_storage_write_sync(other, 0U, bytes, sizeof(bytes));
    require(result.status == MSCPD_STORAGE_OK);
    result = mscpd_storage_write_sync(target, 512U, bytes, sizeof(bytes));
    require(result.status == MSCPD_STORAGE_IO
        && result.bytes_transferred == 0U && result.saved_errno == EIO);
    require(mscpd_storage_close(&target).status == MSCPD_STORAGE_OK);
    require(mscpd_storage_close(&other).status == MSCPD_STORAGE_OK);
    _exit(0);
}

int main(void)
{
    const char *modes[] = {"none", "storage-eio", "storage-partial-enospc",
        "storage-sync-eio", "storage-crash-before", "storage-crash-partial"};
    size_t index;
    for (index = 0U; index < sizeof(modes) / sizeof(modes[0]); ++index) {
        char directory[] = "/tmp/mscpd-storage-fault-XXXXXX";
        char image[256];
        char arm_path[256];
        uint8_t actual[1024];
        int fd;
        int status;
        pid_t child;
        size_t byte;
        size_t written = strcmp(modes[index], "storage-eio") == 0
            || strcmp(modes[index], "storage-crash-before") == 0 ? 0U
            : strstr(modes[index], "partial") != NULL ? 257U : 512U;
        bool crash = strstr(modes[index], "crash") != NULL;
        require(mkdtemp(directory) != NULL);
        (void)snprintf(image, sizeof(image), "%s/image", directory);
        (void)snprintf(arm_path, sizeof(arm_path), "%s/arm", directory);
        fd = open(image, O_RDWR | O_CREAT | O_EXCL, 0600);
        require(fd >= 0 && ftruncate(fd, 1024) == 0 && close(fd) == 0);
        child = fork();
        if (child == 0) { child_run(modes[index], image, arm_path); }
        require(child > 0 && waitpid(child, &status, 0) == child);
        require(crash ? WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL
            : WIFEXITED(status) && WEXITSTATUS(status) == 0);
        /* Open the verification reader only after the owner has stopped. */
        fd = open(image, O_RDONLY);
        require(fd >= 0 && read(fd, actual, sizeof(actual)) == (ssize_t)sizeof(actual)
            && close(fd) == 0);
        for (byte = 0U; byte < sizeof(actual); ++byte) {
            uint8_t expected = byte < 512U ? 0x41U
                : byte < 512U + written ? 0x42U : 0U;
            require(actual[byte] == expected);
        }
        require(unlink(arm_path) == 0 && unlink(image) == 0 && rmdir(directory) == 0);
    }
    {
        char directory[] = "/tmp/mscpd-storage-target-fault-XXXXXX";
        char target_image[256];
        char other_image[256];
        char arm_path[256];
        int fd;
        int status;
        pid_t child;

        require(mkdtemp(directory) != NULL);
        (void)snprintf(target_image, sizeof(target_image), "%s/target", directory);
        (void)snprintf(other_image, sizeof(other_image), "%s/other", directory);
        (void)snprintf(arm_path, sizeof(arm_path), "%s/arm", directory);
        fd = open(target_image, O_RDWR | O_CREAT | O_EXCL, 0600);
        require(fd >= 0 && ftruncate(fd, 1024) == 0 && close(fd) == 0);
        fd = open(other_image, O_RDWR | O_CREAT | O_EXCL, 0600);
        require(fd >= 0 && ftruncate(fd, 1024) == 0 && close(fd) == 0);
        child = fork();
        if (child == 0) {
            child_target_run(target_image, other_image, arm_path);
        }
        require(child > 0 && waitpid(child, &status, 0) == child);
        require(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        require(unlink(arm_path) == 0 && unlink(target_image) == 0
            && unlink(other_image) == 0 && rmdir(directory) == 0);
    }
    (void)printf("lab storage fault scenarios=7 failures=0\n");
    return EXIT_SUCCESS;
}
