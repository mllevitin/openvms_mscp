/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/storage/ra81.h"

#include <string.h>

#define DESCRIPTOR_BASE (2U * MSCPD_RA81_SECTOR)
#define DESCRIPTOR_MASK UINT32_C(0x0fffffff)

_Static_assert(MSCPD_RA81_SPARES * MSCPD_RA81_TRACK == MSCPD_RA81_HOST_BLOCKS,
    "Each user track has one spare");
_Static_assert(MSCPD_RA81_HOST_BLOCKS % 8U == 0U, "Exact bitmap length");
_Static_assert(MSCPD_RA81_HOST_BLOCKS + (MSCPD_RA81_COPIES - 1U) * MSCPD_RA81_STRIDE
    + MSCPD_RA81_RCT_SECTORS <= MSCPD_RA81_TOTAL_BLOCKS, "Last RCT must fit");
_Static_assert(MSCPD_RA81_HOST_BLOCKS + MSCPD_RA81_COPIES * MSCPD_RA81_STRIDE
    >= MSCPD_RA81_TOTAL_BLOCKS, "No extra copy in trailing padding");
_Static_assert(DESCRIPTOR_BASE + 4U * (MSCPD_RA81_SPARES + 1U) <= MSCPD_RA81_RCT_BYTES,
    "The last partial descriptor sector must include the terminator");

struct mscpd_ra81_address mscpd_ra81_classify(uint32_t lbn, uint32_t bytes)
{
    struct mscpd_ra81_address address = {.region = MSCPD_RA81_INVALID_LBN};

    if (lbn < MSCPD_RA81_HOST_BLOCKS) {
        address.region = bytes > 0U
            && (bytes - 1U) / MSCPD_RA81_SECTOR < MSCPD_RA81_HOST_BLOCKS - lbn
            ? MSCPD_RA81_USER : MSCPD_RA81_INVALID_COUNT;
    } else if (lbn < MSCPD_RA81_TOTAL_BLOCKS) {
        uint32_t offset = lbn - MSCPD_RA81_HOST_BLOCKS;
        uint32_t sector = offset % MSCPD_RA81_STRIDE;
        if (sector < MSCPD_RA81_RCT_SECTORS) {
            address.region = bytes == MSCPD_RA81_SECTOR
                ? MSCPD_RA81_RCT : MSCPD_RA81_INVALID_COUNT;
            address.copy = offset / MSCPD_RA81_STRIDE;
            address.sector = sector;
        }
    }
    return address;
}

static bool valid_control(const struct mscpd_rct_control *c)
{
    const uint16_t allowed = MSCPD_RCT_RP1 | MSCPD_RCT_RP2 | MSCPD_RCT_BR | MSCPD_RCT_FE;

    if ((c->flags & ~allowed) != 0U || c->lbn >= MSCPD_RA81_HOST_BLOCKS) {
        return false;
    }
    switch (c->flags & (MSCPD_RCT_RP1 | MSCPD_RCT_RP2)) {
    case 0:
        return c->flags == 0U && c->lbn == 0U && c->rbn == 0U && c->failed_rbn == 0U;
    case MSCPD_RCT_RP1:
        return (c->flags & MSCPD_RCT_BR) == 0U && c->rbn == 0U && c->failed_rbn == 0U;
    case MSCPD_RCT_RP2:
        if (c->rbn >= MSCPD_RA81_SPARES) {
            return false;
        }
        return (c->flags & MSCPD_RCT_BR) != 0U
            ? c->failed_rbn < MSCPD_RA81_SPARES && c->failed_rbn != c->rbn
            : c->failed_rbn == 0U;
    default:
        return false;
    }
}

bool mscpd_ra81_control_encode(struct mscpd_mut_span sector,
    const struct mscpd_rct_control *control)
{
    if (sector.data == NULL || sector.size != MSCPD_RA81_SECTOR
        || control == NULL || !valid_control(control)) {
        return false;
    }
    /* The image profile has no write-back cache. Canonicalize unused fields. */
    memset(sector.data + 24U, 0, sector.size - 24U);
    return mscpd_wire_write_le64(sector, 0U, control->volume_serial) == MSCPD_WIRE_OK
        && mscpd_wire_write_le16(sector, 8U, control->flags) == MSCPD_WIRE_OK
        && mscpd_wire_write_le16(sector, 10U, 0U) == MSCPD_WIRE_OK
        && mscpd_wire_write_le32(sector, 12U, control->lbn) == MSCPD_WIRE_OK
        && mscpd_wire_write_le32(sector, 16U, control->rbn) == MSCPD_WIRE_OK
        && mscpd_wire_write_le32(sector, 20U, control->failed_rbn) == MSCPD_WIRE_OK;
}

bool mscpd_ra81_control_decode(struct mscpd_span sector,
    struct mscpd_rct_control *control)
{
    struct mscpd_rct_control c;

    if (sector.data == NULL || sector.size != MSCPD_RA81_SECTOR || control == NULL
        || sector.data[10] != 0U || sector.data[11] != 0U
        || mscpd_wire_read_le64(sector, 0U, &c.volume_serial) != MSCPD_WIRE_OK
        || mscpd_wire_read_le16(sector, 8U, &c.flags) != MSCPD_WIRE_OK
        || mscpd_wire_read_le32(sector, 12U, &c.lbn) != MSCPD_WIRE_OK
        || mscpd_wire_read_le32(sector, 16U, &c.rbn) != MSCPD_WIRE_OK
        || mscpd_wire_read_le32(sector, 20U, &c.failed_rbn) != MSCPD_WIRE_OK
        || !valid_control(&c)) {
        return false;
    }
    for (size_t i = 24U; i < sector.size; ++i) {
        if (sector.data[i] != 0U) {
            return false;
        }
    }
    *control = c;
    return true;
}

static bool valid_descriptor(uint32_t index, struct mscpd_rct_descriptor d)
{
    if (index == MSCPD_RA81_SPARES) {
        return d.code == MSCPD_RCT_END && d.lbn == 0U;
    }
    if (index > MSCPD_RA81_SPARES || d.lbn >= MSCPD_RA81_HOST_BLOCKS) {
        return false;
    }
    switch (d.code) {
    case MSCPD_RCT_FREE:
    case MSCPD_RCT_UNUSABLE:
    case MSCPD_RCT_UNUSABLE_ALT:
        return d.lbn == 0U;
    case MSCPD_RCT_PRIMARY:
        return d.lbn / MSCPD_RA81_TRACK == index;
    case MSCPD_RCT_ALTERNATE:
        return d.lbn / MSCPD_RA81_TRACK != index;
    default:
        return false;
    }
}

bool mscpd_ra81_descriptor_encode(struct mscpd_mut_span copy, uint32_t index,
    struct mscpd_rct_descriptor descriptor)
{
    if (copy.data == NULL || copy.size != MSCPD_RA81_RCT_BYTES
        || !valid_descriptor(index, descriptor)) {
        return false;
    }
    uint32_t bits = ((uint32_t)descriptor.code << 28U) | descriptor.lbn;
    return mscpd_wire_write_le32(copy, DESCRIPTOR_BASE + 4U * index, bits) == MSCPD_WIRE_OK;
}

bool mscpd_ra81_descriptor_decode(struct mscpd_span copy, uint32_t index,
    struct mscpd_rct_descriptor *descriptor)
{
    uint32_t bits;

    if (copy.data == NULL || copy.size != MSCPD_RA81_RCT_BYTES
        || descriptor == NULL || index > MSCPD_RA81_SPARES
        || mscpd_wire_read_le32(copy, DESCRIPTOR_BASE + 4U * index, &bits) != MSCPD_WIRE_OK) {
        return false;
    }
    struct mscpd_rct_descriptor d = {
        .code = (enum mscpd_rct_code)(bits >> 28U), .lbn = bits & DESCRIPTOR_MASK
    };
    if (!valid_descriptor(index, d)) {
        return false;
    }
    *descriptor = d;
    return true;
}

bool mscpd_ra81_format_copy(struct mscpd_mut_span copy, uint64_t volume_serial)
{
    if (copy.data == NULL || copy.size != MSCPD_RA81_RCT_BYTES) {
        return false;
    }
    const struct mscpd_rct_control c = {.volume_serial = volume_serial};
    const struct mscpd_rct_descriptor end = {.code = MSCPD_RCT_END};

    memset(copy.data + MSCPD_RA81_SECTOR, 0, copy.size - MSCPD_RA81_SECTOR);
    return mscpd_ra81_control_encode((struct mscpd_mut_span){copy.data, MSCPD_RA81_SECTOR}, &c)
        && mscpd_ra81_descriptor_encode(copy, MSCPD_RA81_SPARES, end);
}

enum mscpd_rct_status mscpd_ra81_validate_copy(struct mscpd_span copy,
    uint64_t volume_serial, struct mscpd_ra81_scratch *scratch)
{
    struct mscpd_rct_control c;

    if (copy.data == NULL || copy.size != MSCPD_RA81_RCT_BYTES || scratch == NULL) {
        return MSCPD_RCT_BAD_SIZE;
    }
    if (!mscpd_ra81_control_decode((struct mscpd_span){copy.data, MSCPD_RA81_SECTOR}, &c)) {
        return MSCPD_RCT_BAD_CONTROL;
    }
    if (c.volume_serial != volume_serial) {
        return MSCPD_RCT_WRONG_VOLUME;
    }
    if (c.flags != 0U) {
        return MSCPD_RCT_RECOVERY_REQUIRED;
    }
    memset(scratch->mapped, 0, sizeof(scratch->mapped));
    for (uint32_t i = 0U; i <= MSCPD_RA81_SPARES; ++i) {
        struct mscpd_rct_descriptor d;
        if (!mscpd_ra81_descriptor_decode(copy, i, &d)) {
            return MSCPD_RCT_BAD_DESCRIPTOR;
        }
        if (d.code == MSCPD_RCT_PRIMARY || d.code == MSCPD_RCT_ALTERNATE) {
            uint8_t *byte = &scratch->mapped[d.lbn / 8U];
            uint8_t mask = (uint8_t)(1U << (d.lbn % 8U));
            if ((*byte & mask) != 0U) {
                return MSCPD_RCT_DUPLICATE_LBN;
            }
            *byte |= mask;
        }
    }
    return MSCPD_RCT_OK;
}
