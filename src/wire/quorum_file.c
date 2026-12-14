/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/quorum_file.h"

#include <string.h>

static const char identifier[] = "QUORUM  FILE";

static uint32_t owner_checksum(struct mscpd_span input)
{
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 72U; offset += 4U) {
        uint32_t word;
        (void)mscpd_wire_read_le32(input, offset, &word);
        sum ^= word;
    }
    return sum;
}

enum mscpd_wire_status mscpd_quorum_decode_record(struct mscpd_span input, struct mscpd_quorum_record *record)
{
    if (!record || (!input.data && input.size)) return MSCPD_WIRE_INVALID;
    if (input.size != MSCPD_QUORUM_RECORD_SIZE && input.size < MSCPD_QUORUM_FILE_SIZE)
        return MSCPD_WIRE_TRUNCATED;
    if (input.size > MSCPD_QUORUM_FILE_SIZE) return MSCPD_WIRE_INVALID;

    /* The owner checksum includes its stored checksum. The ignore byte and
     * the second block's activity counter are outside the checksum. */
    if (owner_checksum(input) || memcmp(input.data, identifier, sizeof(identifier) - 1U)) return MSCPD_WIRE_INVALID;
    uint16_t version;
    (void)mscpd_wire_read_le16(input, 12U, &version);
    if (version != 2U) return MSCPD_WIRE_UNSUPPORTED;

    struct mscpd_quorum_record decoded = {0};
    (void)mscpd_wire_read_le16(input, 14U, &decoded.flags);
    (void)mscpd_wire_read_le64(input, 16U, &decoded.formation_time);
    (void)mscpd_wire_read_le64(input, 24U, &decoded.last_transition_time);
    (void)mscpd_wire_read_le64(input, 32U, &decoded.write_time);
    (void)mscpd_wire_read_le64(input, 40U, &decoded.software_incarnation);
    (void)mscpd_wire_read_le32(input, 48U, &decoded.owner_csid);
    (void)mscpd_wire_read_le16(input, 52U, &decoded.quorum);
    (void)mscpd_wire_read_le16(input, 54U, &decoded.votes);
    memcpy(decoded.owner_system_id, input.data + 56U, sizeof(decoded.owner_system_id));
    memcpy(decoded.founder_system_id, input.data + 62U, sizeof(decoded.founder_system_id));
    decoded.ignore_owner = input.data[72U] != 0;
    (void)mscpd_wire_read_le32(input, 512U, &decoded.activity);
    *record = decoded;
    return MSCPD_WIRE_OK;
}

enum mscpd_wire_status mscpd_quorum_build_owner(const struct mscpd_quorum_record *owner,
    struct mscpd_mut_span image)
{
    if (!owner || !image.data || !owner->owner_csid || (owner->flags & ~UINT16_C(1)))
        return MSCPD_WIRE_INVALID;
    if (image.size < MSCPD_QUORUM_RECORD_SIZE) return MSCPD_WIRE_NO_SPACE;
    memcpy(image.data, identifier, sizeof(identifier) - 1U);
    (void)mscpd_wire_write_le16(image, 12U, 2U);
    (void)mscpd_wire_write_le16(image, 14U, owner->flags);
    (void)mscpd_wire_write_le64(image, 16U, owner->formation_time);
    (void)mscpd_wire_write_le64(image, 24U, owner->last_transition_time);
    (void)mscpd_wire_write_le64(image, 32U, owner->write_time);
    (void)mscpd_wire_write_le64(image, 40U, owner->software_incarnation);
    (void)mscpd_wire_write_le32(image, 48U, owner->owner_csid);
    (void)mscpd_wire_write_le16(image, 52U, owner->quorum);
    (void)mscpd_wire_write_le16(image, 54U, owner->votes);
    memcpy(image.data + 56U, owner->owner_system_id, sizeof(owner->owner_system_id));
    memcpy(image.data + 62U, owner->founder_system_id, sizeof(owner->founder_system_id));
    (void)mscpd_wire_write_le32(image, 68U, 0U);
    (void)mscpd_wire_write_le32(image, 68U, owner_checksum((struct mscpd_span){image.data, image.size}));
    image.data[72] = 0U;
    return mscpd_wire_write_le32(image, 512U, owner->activity + UINT32_C(1));
}
