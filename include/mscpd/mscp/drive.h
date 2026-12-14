/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_MSCP_DRIVE_H
#define MSCPD_MSCP_DRIVE_H

#include <stdint.h>

/* Fixed disks use one track per group. Only user blocks are addressable. */
struct mscpd_drive_profile {
    const char *name;
    uint32_t blocks;
    uint32_t media_identifier;
    uint8_t model;
    uint8_t sectors_per_track;
    uint8_t tracks_per_cylinder;
};

#endif
