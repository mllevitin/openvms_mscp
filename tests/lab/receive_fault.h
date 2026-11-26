/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_LAB_RECEIVE_FAULT_H
#define MSCPD_LAB_RECEIVE_FAULT_H

#include <stdbool.h>
#include <string.h>

static inline bool mscpd_lab_is_receive_fault(const char *mode)
{
    return mode != NULL && (strcmp(mode, "receive-crash-before") == 0
        || strcmp(mode, "receive-crash-partial") == 0);
}

#endif
