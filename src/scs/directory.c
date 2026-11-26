/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/scs/directory.h"

#include <string.h>

static enum mscpd_wire_status fail(
    enum mscpd_wire_status status,
    size_t offset,
    struct mscpd_wire_error *error
)
{
    if (error != NULL) {
        error->status = status;
        error->offset = offset;
    }
    return status;
}

enum mscpd_wire_status mscpd_scs_directory_decode(
    struct mscpd_span input,
    struct mscpd_scs_directory_message *result,
    struct mscpd_wire_error *error
)
{
    struct mscpd_scs_directory_message temporary;

    if (result == NULL || input.data == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (input.size < MSCPD_SCS_DIRECTORY_MESSAGE_SIZE) {
        return fail(MSCPD_WIRE_TRUNCATED, input.size, error);
    }
    if (input.size != MSCPD_SCS_DIRECTORY_MESSAGE_SIZE) {
        return fail(MSCPD_WIRE_INVALID, MSCPD_SCS_DIRECTORY_MESSAGE_SIZE, error);
    }
    memset(&temporary, 0, sizeof(temporary));
    (void)mscpd_wire_read_le16(input, 0U, &temporary.status);
    (void)mscpd_wire_read_le16(input, 2U, &temporary.reserved);
    memcpy(temporary.process, input.data + 4U, sizeof(temporary.process));
    memcpy(temporary.information, input.data + 20U, sizeof(temporary.information));
    *result = temporary;
    return fail(MSCPD_WIRE_OK, 0U, error);
}

enum mscpd_wire_status mscpd_scs_directory_encode(
    const struct mscpd_scs_directory_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
)
{
    uint8_t bytes[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE];
    struct mscpd_mut_span temporary = {bytes, sizeof(bytes)};

    if (value == NULL || output.data == NULL) {
        return fail(MSCPD_WIRE_INVALID, 0U, error);
    }
    if (output.size < sizeof(bytes)) {
        return fail(MSCPD_WIRE_NO_SPACE, output.size, error);
    }
    memset(bytes, 0, sizeof(bytes));
    (void)mscpd_wire_write_le16(temporary, 0U, value->status);
    (void)mscpd_wire_write_le16(temporary, 2U, value->reserved);
    memcpy(bytes + 4U, value->process, sizeof(value->process));
    memcpy(bytes + 20U, value->information, sizeof(value->information));
    memcpy(output.data, bytes, sizeof(bytes));
    return fail(MSCPD_WIRE_OK, 0U, error);
}
