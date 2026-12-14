/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_SCS_DIRECTORY_H
#define MSCPD_SCS_DIRECTORY_H

#include "mscpd/wire/base.h"

#define MSCPD_SCS_PROCESS_NAME_SIZE 16U
#define MSCPD_SCS_DIRECTORY_MESSAGE_SIZE 36U

enum mscpd_scs_directory_status {
    MSCPD_SCS_DIRECTORY_ABSENT = 0,
    MSCPD_SCS_DIRECTORY_PRESENT = 1,
    /* OpenVMS returns the low status word of SS$_NOSUCHOBJ for a missing name. */
    MSCPD_SCS_DIRECTORY_NO_SUCH_OBJECT = 0x20a4
};

struct mscpd_scs_directory_message {
    uint16_t status;
    uint16_t reserved;
    uint8_t process[MSCPD_SCS_PROCESS_NAME_SIZE];
    uint8_t information[MSCPD_SCS_PROCESS_NAME_SIZE];
};

enum mscpd_wire_status mscpd_scs_directory_decode(
    struct mscpd_span input,
    struct mscpd_scs_directory_message *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_directory_encode(
    const struct mscpd_scs_directory_message *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);

#endif
