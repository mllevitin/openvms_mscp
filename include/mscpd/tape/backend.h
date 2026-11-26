/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_TAPE_BACKEND_H
#define MSCPD_TAPE_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_TAPE_MAX_RECORD (UINT32_C(1024) * UINT32_C(1024))

enum mscpd_tape_mode {
    MSCPD_TAPE_READ_ONLY = 0,
    MSCPD_TAPE_READ_WRITE
};

enum mscpd_tape_status {
    MSCPD_TAPE_OK = 0,
    MSCPD_TAPE_INVALID,
    MSCPD_TAPE_NO_MEDIA,
    MSCPD_TAPE_WRITE_PROTECTED,
    MSCPD_TAPE_TAPE_MARK,
    MSCPD_TAPE_BEGINNING_OF_TAPE,
    MSCPD_TAPE_END_OF_TAPE,
    MSCPD_TAPE_POSITION_LOST,
    MSCPD_TAPE_IO,
    MSCPD_TAPE_LOCKED,
    MSCPD_TAPE_BACKEND_CHANGED,
    MSCPD_TAPE_UNSUPPORTED
};

struct mscpd_tape_config {
    /* Stable non-rewinding character-device path, for example *-nst. */
    const char *path;
    enum mscpd_tape_mode mode;
};

struct mscpd_tape_result {
    enum mscpd_tape_status status;
    uint32_t bytes_transferred;
    int saved_errno;
};

struct mscpd_tape_info {
    enum mscpd_tape_mode mode;
    uint64_t device;
    bool media_present;
    bool write_protected;
    bool beginning_of_tape;
    bool end_of_tape;
};

struct mscpd_tape;

struct mscpd_tape_result mscpd_tape_open(
    const struct mscpd_tape_config *config,
    struct mscpd_tape **tape
);
struct mscpd_tape_result mscpd_tape_probe(
    struct mscpd_tape *tape,
    struct mscpd_tape_info *info
);
struct mscpd_tape_result mscpd_tape_read_record(
    struct mscpd_tape *tape,
    uint8_t *buffer,
    uint32_t capacity
);
struct mscpd_tape_result mscpd_tape_write_record(
    struct mscpd_tape *tape,
    const uint8_t *buffer,
    uint32_t length
);
struct mscpd_tape_result mscpd_tape_write_marks(
    struct mscpd_tape *tape,
    uint32_t count
);
struct mscpd_tape_result mscpd_tape_space_records(
    struct mscpd_tape *tape,
    int32_t count
);
struct mscpd_tape_result mscpd_tape_space_marks(
    struct mscpd_tape *tape,
    int32_t count
);
struct mscpd_tape_result mscpd_tape_rewind(struct mscpd_tape *tape);
struct mscpd_tape_result mscpd_tape_erase(struct mscpd_tape *tape);
struct mscpd_tape_result mscpd_tape_synchronize(struct mscpd_tape *tape);
struct mscpd_tape_result mscpd_tape_unload(struct mscpd_tape *tape);
struct mscpd_tape_result mscpd_tape_close(struct mscpd_tape **tape);
const char *mscpd_tape_status_name(enum mscpd_tape_status status);

#endif
