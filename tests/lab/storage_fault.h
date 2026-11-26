/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_LAB_STORAGE_FAULT_H
#define MSCPD_LAB_STORAGE_FAULT_H

#include <stdbool.h>
#include <string.h>

/* Shared allow-list for the packet shim and the separate storage shim. */
static inline bool mscpd_lab_is_storage_fault(const char *mode)
{
    return mode != NULL && (strcmp(mode, "storage-eio") == 0
        || strcmp(mode, "storage-partial-enospc") == 0
        || strcmp(mode, "storage-sync-eio") == 0
        || strcmp(mode, "storage-crash-before") == 0
        || strcmp(mode, "storage-crash-partial") == 0);
}

#endif
