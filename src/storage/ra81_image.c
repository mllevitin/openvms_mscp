/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/ra81_image.h"

#include <string.h>

#define FE_OFFSET 4096U
#define FE_END (FE_OFFSET + MSCPD_RA81_HOST_BLOCKS / 8U)
#define CRC_OFFSET 118784U
#define CRC_END (CRC_OFFSET + 4U * MSCPD_RA81_COPIES * MSCPD_RA81_RCT_SECTORS)
#define ANCHOR_CRC (MSCPD_RA81_ANCHOR_BYTES - 4U)
#define BANK_CRC (MSCPD_RA81_BANK_BYTES - 4U)

_Static_assert(MSCPD_RA81_IMAGE_BYTES == 466907136U, "V1 image size");
_Static_assert(FE_END <= CRC_OFFSET && CRC_END <= 122880U, "V1 bank layout");

uint32_t mscpd_ra81_crc32c(struct mscpd_span bytes)
{
    /* Reflected Castagnoli, four bits per step, initial and final XOR all ones. */
    static const uint32_t table[16] = {
        0x00000000U, 0x105ec76fU, 0x20bd8edeU, 0x30e349b1U,
        0x417b1dbcU, 0x5125dad3U, 0x61c69362U, 0x7198540dU,
        0x82f63b78U, 0x92a8fc17U, 0xa24bb5a6U, 0xb21572c9U,
        0xc38d26c4U, 0xd3d3e1abU, 0xe330a81aU, 0xf36e6f75U
    };
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0U; i < bytes.size; ++i) {
        crc ^= bytes.data[i];
        crc = (crc >> 4U) ^ table[crc & 15U];
        crc = (crc >> 4U) ^ table[crc & 15U];
    }
    return ~crc;
}

static bool zero_range(const uint8_t *data, size_t start, size_t end)
{
    for (size_t i = start; i < end; ++i) {
        if (data[i] != 0U) {
            return false;
        }
    }
    return true;
}

static uint32_t sector_crc(struct mscpd_span copy, uint32_t sector)
{
    return mscpd_ra81_crc32c((struct mscpd_span){
        copy.data + sector * MSCPD_RA81_SECTOR, MSCPD_RA81_SECTOR});
}

static size_t crc_position(uint32_t copy_number, uint32_t sector)
{
    return CRC_OFFSET + 4U * (copy_number * MSCPD_RA81_RCT_SECTORS + sector);
}

bool mscpd_ra81_init_metadata(struct mscpd_mut_span anchor, struct mscpd_mut_span bank,
    struct mscpd_span formatted_copy, uint64_t serial)
{
    struct mscpd_rct_control c;
    if (anchor.data == NULL || anchor.size != MSCPD_RA81_ANCHOR_BYTES
        || bank.data == NULL || bank.size != MSCPD_RA81_BANK_BYTES
        || formatted_copy.size != MSCPD_RA81_RCT_BYTES
        || !mscpd_ra81_control_decode((struct mscpd_span){formatted_copy.data,
                MSCPD_RA81_SECTOR}, &c) || c.volume_serial != serial || c.flags != 0U) {
        return false;
    }

    memset(bank.data, 0, bank.size);
    memcpy(bank.data, "MSCPRCT1", 8U);
    (void)mscpd_wire_write_le64(bank, 8U, serial);
    (void)mscpd_wire_write_le64(bank, 16U, 1U);
    for (uint32_t i = 0U; i < MSCPD_RA81_RCT_SECTORS; ++i) {
        uint32_t crc = sector_crc(formatted_copy, i);
        for (uint32_t j = 0U; j < MSCPD_RA81_COPIES; ++j) {
            (void)mscpd_wire_write_le32(bank, crc_position(j, i), crc);
        }
    }
    uint32_t bank_crc = mscpd_ra81_crc32c((struct mscpd_span){bank.data, BANK_CRC});
    (void)mscpd_wire_write_le32(bank, BANK_CRC, bank_crc);

    memset(anchor.data, 0, anchor.size);
    memcpy(anchor.data, "MSCPRA81", 8U);
    (void)mscpd_wire_write_le32(anchor, 8U, 1U);
    (void)mscpd_wire_write_le64(anchor, 16U, serial);
    (void)mscpd_wire_write_le64(anchor, 24U, 1U);
    (void)mscpd_wire_write_le32(anchor, 36U, bank_crc);
    (void)mscpd_wire_write_le32(anchor, ANCHOR_CRC,
        mscpd_ra81_crc32c((struct mscpd_span){anchor.data, ANCHOR_CRC}));
    return true;
}

bool mscpd_ra81_read_anchor(struct mscpd_span bytes, struct mscpd_ra81_anchor *result)
{
    struct mscpd_ra81_anchor a;
    uint32_t version, crc;
    if (bytes.data == NULL || bytes.size != MSCPD_RA81_ANCHOR_BYTES || result == NULL
        || memcmp(bytes.data, "MSCPRA81", 8U) != 0
        || mscpd_wire_read_le32(bytes, 8U, &version) != MSCPD_WIRE_OK || version != 1U
        || !zero_range(bytes.data, 12U, 16U)
        || mscpd_wire_read_le64(bytes, 16U, &a.volume_serial) != MSCPD_WIRE_OK
        || mscpd_wire_read_le64(bytes, 24U, &a.generation) != MSCPD_WIRE_OK
        || a.generation == 0U
        || mscpd_wire_read_le32(bytes, 32U, &a.bank) != MSCPD_WIRE_OK || a.bank > 1U
        || mscpd_wire_read_le32(bytes, 36U, &a.bank_crc) != MSCPD_WIRE_OK
        || !zero_range(bytes.data, 40U, ANCHOR_CRC)
        || mscpd_wire_read_le32(bytes, ANCHOR_CRC, &crc) != MSCPD_WIRE_OK
        || crc != mscpd_ra81_crc32c((struct mscpd_span){bytes.data, ANCHOR_CRC})) {
        return false;
    }
    *result = a;
    return true;
}

bool mscpd_ra81_check_bank(struct mscpd_span bank, const struct mscpd_ra81_anchor *anchor,
    bool *has_forced_errors)
{
    uint64_t serial, generation;
    uint32_t crc;
    if (bank.data == NULL || bank.size != MSCPD_RA81_BANK_BYTES
        || anchor == NULL || has_forced_errors == NULL
        || memcmp(bank.data, "MSCPRCT1", 8U) != 0
        || mscpd_wire_read_le64(bank, 8U, &serial) != MSCPD_WIRE_OK
        || mscpd_wire_read_le64(bank, 16U, &generation) != MSCPD_WIRE_OK
        || serial != anchor->volume_serial || generation != anchor->generation
        || !zero_range(bank.data, 24U, FE_OFFSET)
        || !zero_range(bank.data, FE_END, CRC_OFFSET)
        || !zero_range(bank.data, CRC_END, BANK_CRC)
        || mscpd_wire_read_le32(bank, BANK_CRC, &crc) != MSCPD_WIRE_OK
        || crc != anchor->bank_crc
        || crc != mscpd_ra81_crc32c((struct mscpd_span){bank.data, BANK_CRC})) {
        return false;
    }
    *has_forced_errors = !zero_range(bank.data, FE_OFFSET, FE_END);
    return true;
}

bool mscpd_ra81_check_sectors(struct mscpd_span bank, uint32_t copy_number,
    struct mscpd_span copy)
{
    if (bank.data == NULL || bank.size != MSCPD_RA81_BANK_BYTES
        || copy.data == NULL || copy.size != MSCPD_RA81_RCT_BYTES
        || copy_number >= MSCPD_RA81_COPIES) {
        return false;
    }
    for (uint32_t i = 0U; i < MSCPD_RA81_RCT_SECTORS; ++i) {
        uint32_t expected;
        if (mscpd_wire_read_le32(bank, crc_position(copy_number, i), &expected) != MSCPD_WIRE_OK
            || expected != sector_crc(copy, i)) {
            return false;
        }
    }
    return true;
}
