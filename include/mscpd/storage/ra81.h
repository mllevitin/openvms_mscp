/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_STORAGE_RA81_H
#define MSCPD_STORAGE_RA81_H

#include "mscpd/wire/base.h"

#define MSCPD_RA81_SECTOR 512U
#define MSCPD_RA81_TRACK 51U
#define MSCPD_RA81_HOST_BLOCKS 891072U
#define MSCPD_RA81_TOTAL_BLOCKS 893928U
#define MSCPD_RA81_SPARES (MSCPD_RA81_HOST_BLOCKS / MSCPD_RA81_TRACK)
#define MSCPD_RA81_COPIES 4U
#define MSCPD_RA81_STRIDE 765U
#define MSCPD_RA81_RCT_SECTORS 139U
#define MSCPD_RA81_RCT_BYTES (MSCPD_RA81_RCT_SECTORS * MSCPD_RA81_SECTOR)

enum mscpd_ra81_region {
    MSCPD_RA81_INVALID_LBN,
    MSCPD_RA81_INVALID_COUNT,
    MSCPD_RA81_USER,
    MSCPD_RA81_RCT
};

/* Physical address classification only. It does not grant access to a copy. */
struct mscpd_ra81_address {
    enum mscpd_ra81_region region;
    uint32_t copy;   /* Zero-based, valid only for RCT. */
    uint32_t sector; /* Relative to the selected copy. */
};

struct mscpd_ra81_address mscpd_ra81_classify(uint32_t lbn, uint32_t bytes);

#define MSCPD_RCT_FE  UINT16_C(0x0080)
#define MSCPD_RCT_BR  UINT16_C(0x2000)
#define MSCPD_RCT_RP2 UINT16_C(0x4000)
#define MSCPD_RCT_RP1 UINT16_C(0x8000)

struct mscpd_rct_control {
    uint64_t volume_serial;
    uint16_t flags;
    uint32_t lbn;
    uint32_t rbn;
    uint32_t failed_rbn;
};

enum mscpd_rct_code {
    MSCPD_RCT_FREE = 0,
    MSCPD_RCT_PRIMARY = 2,
    MSCPD_RCT_ALTERNATE = 3,
    MSCPD_RCT_UNUSABLE = 4,
    MSCPD_RCT_UNUSABLE_ALT = 5,
    MSCPD_RCT_END = 8
};

struct mscpd_rct_descriptor {
    enum mscpd_rct_code code;
    uint32_t lbn;
};

/* Sector zero is exactly 512 bytes. The saved data in sector one is opaque. */
bool mscpd_ra81_control_encode(struct mscpd_mut_span sector,
    const struct mscpd_rct_control *control);
bool mscpd_ra81_control_decode(struct mscpd_span sector,
    struct mscpd_rct_control *control);

/* These operations take one unpadded copy. SPARES is the terminator index. */
bool mscpd_ra81_descriptor_encode(struct mscpd_mut_span copy, uint32_t index,
    struct mscpd_rct_descriptor descriptor);
bool mscpd_ra81_descriptor_decode(struct mscpd_span copy, uint32_t index,
    struct mscpd_rct_descriptor *descriptor);
bool mscpd_ra81_format_copy(struct mscpd_mut_span copy, uint64_t volume_serial);

enum mscpd_rct_status {
    MSCPD_RCT_OK,
    MSCPD_RCT_BAD_SIZE,
    MSCPD_RCT_BAD_CONTROL,
    MSCPD_RCT_WRONG_VOLUME,
    MSCPD_RCT_RECOVERY_REQUIRED,
    MSCPD_RCT_BAD_DESCRIPTOR,
    MSCPD_RCT_DUPLICATE_LBN
};

/* Scratch space is reusable across copies and units. Keep it off the stack. */
struct mscpd_ra81_scratch {
    uint8_t mapped[MSCPD_RA81_HOST_BLOCKS / 8U];
};

/* Recovery requires a separate transaction check before online service. */
enum mscpd_rct_status mscpd_ra81_validate_copy(struct mscpd_span copy,
    uint64_t volume_serial, struct mscpd_ra81_scratch *scratch);

#endif
