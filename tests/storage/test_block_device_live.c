/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/backend.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static bool loop_path_valid(const char *path)
{
    static const char prefix[] = "/dev/loop";
    size_t index;

    if (path == NULL || strncmp(path, prefix, sizeof(prefix) - 1U) != 0
        || path[sizeof(prefix) - 1U] == '\0') {
        return false;
    }
    for (index = sizeof(prefix) - 1U; path[index] != '\0'; ++index) {
        if (path[index] < '0' || path[index] > '9') {
            return false;
        }
    }
    return true;
}

static bool parse_size(const char *text, uint64_t *value)
{
    char *end = NULL;
    unsigned long long parsed;

    if (text == NULL || value == NULL || text[0] == '\0') {
        return false;
    }
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0'
        || parsed > UINT64_MAX) {
        return false;
    }
    *value = (uint64_t)parsed;
    return true;
}

static bool all_zero(const uint8_t *bytes, size_t length)
{
    size_t index;

    for (index = 0U; index < length; ++index) {
        if (bytes[index] != 0U) {
            return false;
        }
    }
    return true;
}

static bool storage_ok(
    const char *action,
    struct mscpd_storage_result result,
    uint64_t expected_bytes
)
{
    if (result.status == MSCPD_STORAGE_OK
        && result.bytes_transferred == expected_bytes) {
        return true;
    }
    (void)fprintf(stderr,
        "%s failed: status=%s bytes=%" PRIu64 " errno=%d\n",
        action, mscpd_storage_status_name(result.status),
        result.bytes_transferred, result.saved_errno);
    return false;
}

int main(int argc, char **argv)
{
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage *duplicate = NULL;
    struct mscpd_storage_info info;
    struct stat status;
    struct mscpd_storage_result result;
    struct mscpd_storage_config config;
    uint8_t first[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t last[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t pattern[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t zero[MSCPD_STORAGE_BLOCK_SIZE];
    uint64_t expected_size = 0U;
    uint64_t last_offset = 0U;
    bool first_dirty = false;
    bool last_dirty = false;
    bool success = false;
    size_t index;

    if (argc != 4 || strcmp(argv[1], "--destructive-loop-device") != 0
        || !loop_path_valid(argv[2])
        || !parse_size(argv[3], &expected_size)
        || expected_size < UINT64_C(1024)
        || expected_size > MSCPD_STORAGE_MAX_BACKEND_SIZE
        || expected_size % MSCPD_STORAGE_BLOCK_SIZE != 0U
        || lstat(argv[2], &status) != 0 || !S_ISBLK(status.st_mode)
        || major(status.st_rdev) != 7U) {
        (void)fprintf(stderr,
            "Usage: %s --destructive-loop-device /dev/loopN EXACT_SIZE\n",
            argv[0]);
        return EXIT_FAILURE;
    }
    config.type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE;
    config.path = argv[2];
    config.mode = MSCPD_STORAGE_READ_WRITE;
    config.block_size = MSCPD_STORAGE_BLOCK_SIZE;
    result = mscpd_storage_open_config(&config, &storage);
    if (!storage_ok("open", result, 0U) || storage == NULL) {
        return EXIT_FAILURE;
    }
    result = mscpd_storage_info(storage, &info);
    if (!storage_ok("info", result, 0U)
        || info.type != MSCPD_STORAGE_BACKEND_BLOCK_DEVICE
        || info.media_type != MSCPD_STORAGE_MEDIA_FIXED
        || info.size != expected_size
        || info.capabilities != (MSCPD_STORAGE_CAP_READ
            | MSCPD_STORAGE_CAP_WRITE | MSCPD_STORAGE_CAP_SYNCHRONIZE)) {
        (void)fprintf(stderr, "Unexpected block-device metadata\n");
        goto cleanup;
    }
    result = mscpd_storage_open_config(&config, &duplicate);
    if (result.status != MSCPD_STORAGE_LOCKED || duplicate != NULL) {
        (void)fprintf(stderr,
            "Exclusive duplicate open was not rejected: status=%s\n",
            mscpd_storage_status_name(result.status));
        goto cleanup;
    }
    last_offset = expected_size - MSCPD_STORAGE_BLOCK_SIZE;
    if (!storage_ok("initial first read",
            mscpd_storage_read_exact(storage, 0U, first, sizeof(first)),
            sizeof(first))
        || !storage_ok("initial last read",
            mscpd_storage_read_exact(storage, last_offset, last, sizeof(last)),
            sizeof(last))
        || !all_zero(first, sizeof(first)) || !all_zero(last, sizeof(last))) {
        (void)fprintf(stderr, "Loop boundary blocks are not empty; refusing write\n");
        goto cleanup;
    }
    memset(zero, 0, sizeof(zero));
    for (index = 0U; index < sizeof(pattern); ++index) {
        pattern[index] = (uint8_t)(UINT8_C(0xa5) ^ (uint8_t)index
            ^ (uint8_t)(index >> 8U));
    }
    first_dirty = true;
    if (!storage_ok("first write/sync/verify",
            mscpd_storage_write_sync_verify(
                storage, 0U, pattern, sizeof(pattern)), sizeof(pattern))) {
        goto cleanup;
    }
    last_dirty = true;
    if (!storage_ok("last write/sync/verify",
            mscpd_storage_write_sync_verify(
                storage, last_offset, pattern, sizeof(pattern)),
            sizeof(pattern))) {
        goto cleanup;
    }
    if (!storage_ok("first zero restore",
            mscpd_storage_write_sync_verify(
                storage, 0U, zero, sizeof(zero)), sizeof(zero))) {
        goto cleanup;
    }
    first_dirty = false;
    if (!storage_ok("last zero restore",
            mscpd_storage_write_sync_verify(
                storage, last_offset, zero, sizeof(zero)), sizeof(zero))) {
        goto cleanup;
    }
    last_dirty = false;
    success = true;

cleanup:
    if (duplicate != NULL) {
        (void)mscpd_storage_close(&duplicate);
    }
    if (storage != NULL && first_dirty) {
        (void)storage_ok("cleanup first zero restore",
            mscpd_storage_write_sync_verify(
                storage, 0U, zero, sizeof(zero)), sizeof(zero));
    }
    if (storage != NULL && last_dirty) {
        (void)storage_ok("cleanup last zero restore",
            mscpd_storage_write_sync_verify(
                storage, last_offset, zero, sizeof(zero)), sizeof(zero));
    }
    if (storage != NULL
        && mscpd_storage_close(&storage).status != MSCPD_STORAGE_OK) {
        success = false;
    }
    if (success) {
        (void)printf(
            "live block-device checks passed device=%s size=%" PRIu64 "\n",
            argv[2], expected_size);
    }
    return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
