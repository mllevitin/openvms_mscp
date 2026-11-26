/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/backend.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    struct mscpd_storage_config config;
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_info info;
    struct mscpd_storage_result result;
    uint8_t first[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t last[MSCPD_STORAGE_BLOCK_SIZE];

    if (argc != 3 || strcmp(argv[2], "--acknowledge-read-only-optical") != 0) {
        (void)fprintf(stderr,
            "usage: %s /ABS/OPTICAL-DEVICE --acknowledge-read-only-optical\n",
            argv[0]);
        return 64;
    }
    memset(&config, 0, sizeof(config));
    config.type = MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE;
    config.path = argv[1];
    config.mode = MSCPD_STORAGE_READ_ONLY;
    config.block_size = MSCPD_STORAGE_BLOCK_SIZE;
    result = mscpd_storage_open_config(&config, &storage);
    if (result.status != MSCPD_STORAGE_OK) {
        (void)fprintf(stderr, "open failed: %s errno=%d\n",
            mscpd_storage_status_name(result.status), result.saved_errno);
        return 1;
    }
    result = mscpd_storage_info(storage, &info);
    if (result.status != MSCPD_STORAGE_OK) {
        (void)fprintf(stderr, "info failed: %s\n",
            mscpd_storage_status_name(result.status));
        (void)mscpd_storage_close(&storage);
        return 1;
    }
    result = mscpd_storage_read_exact(storage, 0U, first, sizeof(first));
    if (result.status == MSCPD_STORAGE_OK) {
        result = mscpd_storage_read_exact(storage,
            info.size - MSCPD_STORAGE_BLOCK_SIZE, last, sizeof(last));
    }
    if (result.status != MSCPD_STORAGE_OK) {
        (void)fprintf(stderr, "read failed: %s errno=%d\n",
            mscpd_storage_status_name(result.status), result.saved_errno);
        (void)mscpd_storage_close(&storage);
        return 1;
    }
    result = mscpd_storage_write_exact(storage, 0U, first, sizeof(first));
    if (result.status != MSCPD_STORAGE_READ_ONLY_ERROR) {
        (void)fprintf(stderr, "write was not rejected: %s\n",
            mscpd_storage_status_name(result.status));
        (void)mscpd_storage_close(&storage);
        return 1;
    }
    (void)printf("optical-read-only-ok blocks=%llu maximum_lbn=%u first=%02x last=%02x\n",
        (unsigned long long)info.block_count, info.maximum_lbn,
        (unsigned int)first[0], (unsigned int)last[sizeof(last) - 1U]);
    return mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK ? 0 : 1;
}
