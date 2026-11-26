/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/tape/backend.h"

#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    struct mscpd_tape_config config;
    struct mscpd_tape *tape = NULL;
    struct mscpd_tape *duplicate = NULL;
    struct mscpd_tape_info info;
    struct mscpd_tape_result result;
    bool success = false;

    if (argc != 3 || argv[1][0] != '/'
        || strcmp(argv[2], "--acknowledge-empty-tape-drive") != 0) {
        (void)fprintf(stderr,
            "usage: %s /ABS/NONREWINDING-TAPE --acknowledge-empty-tape-drive\n",
            argv[0]);
        return 64;
    }
    config.path = argv[1];
    config.mode = MSCPD_TAPE_READ_WRITE;
    result = mscpd_tape_open(&config, &tape);
    if (result.status != MSCPD_TAPE_OK || tape == NULL) {
        (void)fprintf(stderr, "open failed: %s errno=%d\n",
            mscpd_tape_status_name(result.status), result.saved_errno);
        return 1;
    }
    result = mscpd_tape_probe(tape, &info);
    if (result.status != MSCPD_TAPE_NO_MEDIA || info.media_present) {
        (void)fprintf(stderr,
            "drive is not empty: status=%s media_present=%u; no tape operation attempted\n",
            mscpd_tape_status_name(result.status),
            info.media_present ? 1U : 0U);
        goto cleanup;
    }
    result = mscpd_tape_open(&config, &duplicate);
    if (result.status != MSCPD_TAPE_LOCKED || duplicate != NULL) {
        (void)fprintf(stderr,
            "exclusive duplicate open was not rejected: status=%s\n",
            mscpd_tape_status_name(result.status));
        goto cleanup;
    }
    success = true;

cleanup:
    if (duplicate != NULL) {
        (void)mscpd_tape_close(&duplicate);
    }
    if (mscpd_tape_close(&tape).status != MSCPD_TAPE_OK) {
        success = false;
    }
    if (success) {
        (void)printf("empty-tape-drive-ok path=%s device=%llu\n", argv[1],
            (unsigned long long)info.device);
    }
    return success ? 0 : 1;
}
