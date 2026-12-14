/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_RA81_IMAGE_H
#define MSCPD_STORAGE_RA81_IMAGE_H

#include "mscpd/storage/ra81.h"

/* V1 container offsets in bytes. Never expose them as disk addresses. */
#define MSCPD_RA81_ANCHOR_BYTES 4096U
#define MSCPD_RA81_BANK_BYTES 131072U
#define MSCPD_RA81_RAW_BYTES (MSCPD_RA81_HOST_BLOCKS * MSCPD_RA81_SECTOR)
#define MSCPD_RA81_USER_OFFSET MSCPD_RA81_ANCHOR_BYTES
#define MSCPD_RA81_RCT_OFFSET (MSCPD_RA81_USER_OFFSET + MSCPD_RA81_RAW_BYTES)
#define MSCPD_RA81_SPARE_OFFSET (MSCPD_RA81_USER_OFFSET + MSCPD_RA81_TOTAL_BLOCKS * MSCPD_RA81_SECTOR)
#define MSCPD_RA81_BANK_OFFSET (MSCPD_RA81_SPARE_OFFSET + MSCPD_RA81_SPARES * MSCPD_RA81_SECTOR)
#define MSCPD_RA81_MIRROR_OFFSET (MSCPD_RA81_BANK_OFFSET + 2U * MSCPD_RA81_BANK_BYTES)
#define MSCPD_RA81_IMAGE_BYTES (MSCPD_RA81_MIRROR_OFFSET + MSCPD_RA81_ANCHOR_BYTES)

struct mscpd_ra81_anchor {
    uint64_t volume_serial;
    uint64_t generation;
    uint32_t bank;
    uint32_t bank_crc;
};

uint32_t mscpd_ra81_crc32c(struct mscpd_span bytes);

/* Initial clean generation, four identical RCT copies and an empty FE bitmap. */
bool mscpd_ra81_init_metadata(struct mscpd_mut_span anchor, struct mscpd_mut_span bank,
    struct mscpd_span formatted_copy, uint64_t serial);
bool mscpd_ra81_read_anchor(struct mscpd_span bytes, struct mscpd_ra81_anchor *result);
bool mscpd_ra81_check_bank(struct mscpd_span bank, const struct mscpd_ra81_anchor *anchor,
    bool *has_forced_errors);
bool mscpd_ra81_check_sectors(struct mscpd_span bank, uint32_t copy_number,
    struct mscpd_span copy);

#endif
