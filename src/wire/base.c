/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/base.h"

#include <limits.h>

_Static_assert(CHAR_BIT == 8, "mscpd requires an 8-bit byte");
_Static_assert(sizeof(uint16_t) == 2, "mscpd requires exact uint16_t");
_Static_assert(sizeof(uint32_t) == 4, "mscpd requires exact uint32_t");
_Static_assert(sizeof(uint64_t) == 8, "mscpd requires exact uint64_t");

static bool span_has(size_t size, size_t offset, size_t width)
{
    return offset <= size && width <= size - offset;
}

const char *mscpd_wire_status_name(enum mscpd_wire_status status)
{
    switch (status) {
    case MSCPD_WIRE_OK:
        return "ok";
    case MSCPD_WIRE_TRUNCATED:
        return "truncated";
    case MSCPD_WIRE_NO_SPACE:
        return "no-space";
    case MSCPD_WIRE_INVALID:
        return "invalid";
    case MSCPD_WIRE_UNSUPPORTED:
        return "unsupported";
    case MSCPD_WIRE_OVERFLOW:
        return "overflow";
    }
    return "unknown-status";
}

bool mscpd_checked_add_size(size_t left, size_t right, size_t *result)
{
    if (result == NULL || right > SIZE_MAX - left) {
        return false;
    }
    *result = left + right;
    return true;
}

enum mscpd_wire_status mscpd_span_slice(
    struct mscpd_span input,
    size_t offset,
    size_t length,
    struct mscpd_span *output
)
{
    if (output == NULL || (input.data == NULL && input.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(input.size, offset, length)) {
        return MSCPD_WIRE_TRUNCATED;
    }
    output->data = input.data == NULL ? NULL : input.data + offset;
    output->size = length;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_read_le16(
    struct mscpd_span input,
    size_t offset,
    uint16_t *value
)
{
    if (value == NULL || (input.data == NULL && input.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(input.size, offset, 2U)) {
        return MSCPD_WIRE_TRUNCATED;
    }
    *value = (uint16_t)input.data[offset]
        | (uint16_t)((uint16_t)input.data[offset + 1U] << 8U);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_read_le32(
    struct mscpd_span input,
    size_t offset,
    uint32_t *value
)
{
    if (value == NULL || (input.data == NULL && input.size != 0U)) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(input.size, offset, 4U)) {
        return MSCPD_WIRE_TRUNCATED;
    }
    *value = (uint32_t)input.data[offset]
        | ((uint32_t)input.data[offset + 1U] << 8U)
        | ((uint32_t)input.data[offset + 2U] << 16U)
        | ((uint32_t)input.data[offset + 3U] << 24U);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_read_le64(
    struct mscpd_span input,
    size_t offset,
    uint64_t *value
)
{
    uint32_t low = 0U;
    uint32_t high = 0U;
    enum mscpd_wire_status status;

    status = mscpd_wire_read_le32(input, offset, &low);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    status = mscpd_wire_read_le32(input, offset + 4U, &high);
    if (status != MSCPD_WIRE_OK) {
        return status;
    }
    *value = (uint64_t)low | ((uint64_t)high << 32U);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_write_le16(
    struct mscpd_mut_span output,
    size_t offset,
    uint16_t value
)
{
    if (output.data == NULL && output.size != 0U) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(output.size, offset, 2U)) {
        return MSCPD_WIRE_NO_SPACE;
    }
    output.data[offset] = (uint8_t)(value & UINT16_C(0x00ff));
    output.data[offset + 1U] = (uint8_t)(value >> 8U);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_write_le32(
    struct mscpd_mut_span output,
    size_t offset,
    uint32_t value
)
{
    if (output.data == NULL && output.size != 0U) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(output.size, offset, 4U)) {
        return MSCPD_WIRE_NO_SPACE;
    }
    output.data[offset] = (uint8_t)(value & UINT32_C(0x000000ff));
    output.data[offset + 1U] = (uint8_t)((value >> 8U) & UINT32_C(0x000000ff));
    output.data[offset + 2U] = (uint8_t)((value >> 16U) & UINT32_C(0x000000ff));
    output.data[offset + 3U] = (uint8_t)(value >> 24U);
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_wire_write_le64(
    struct mscpd_mut_span output,
    size_t offset,
    uint64_t value
)
{
    if (output.data == NULL && output.size != 0U) {
        return MSCPD_WIRE_INVALID;
    }
    if (!span_has(output.size, offset, 8U)) {
        return MSCPD_WIRE_NO_SPACE;
    }
    (void)mscpd_wire_write_le32(output, offset, (uint32_t)value);
    (void)mscpd_wire_write_le32(output, offset + 4U, (uint32_t)(value >> 32U));
    return MSCPD_WIRE_OK;
}
