/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_WIRE_BASE_H
#define MSCPD_WIRE_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum mscpd_wire_status {
    MSCPD_WIRE_OK = 0,
    MSCPD_WIRE_TRUNCATED,
    MSCPD_WIRE_NO_SPACE,
    MSCPD_WIRE_INVALID,
    MSCPD_WIRE_UNSUPPORTED,
    MSCPD_WIRE_OVERFLOW
};

struct mscpd_span {
    const uint8_t *data;
    size_t size;
};

struct mscpd_mut_span {
    uint8_t *data;
    size_t size;
};

struct mscpd_wire_error {
    enum mscpd_wire_status status;
    size_t offset;
};

const char *mscpd_wire_status_name(enum mscpd_wire_status status);
bool mscpd_checked_add_size(size_t left, size_t right, size_t *result);
enum mscpd_wire_status mscpd_span_slice(
    struct mscpd_span input,
    size_t offset,
    size_t length,
    struct mscpd_span *output
);
enum mscpd_wire_status mscpd_wire_read_le16(
    struct mscpd_span input,
    size_t offset,
    uint16_t *value
);
enum mscpd_wire_status mscpd_wire_read_le32(
    struct mscpd_span input,
    size_t offset,
    uint32_t *value
);
enum mscpd_wire_status mscpd_wire_read_le64(
    struct mscpd_span input,
    size_t offset,
    uint64_t *value
);
enum mscpd_wire_status mscpd_wire_write_le16(
    struct mscpd_mut_span output,
    size_t offset,
    uint16_t value
);
enum mscpd_wire_status mscpd_wire_write_le32(
    struct mscpd_mut_span output,
    size_t offset,
    uint32_t value
);
enum mscpd_wire_status mscpd_wire_write_le64(
    struct mscpd_mut_span output,
    size_t offset,
    uint64_t value
);

#endif
