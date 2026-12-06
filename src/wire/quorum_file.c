/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/quorum_file.h"

#include <string.h>

enum mscpd_wire_status mscpd_quorum_decode_record(struct mscpd_span input, struct mscpd_quorum_record *record)
{
    static const char identifier[] = "QUORUM  FILE";
    if (!record || (!input.data && input.size)) return MSCPD_WIRE_INVALID;
    if (input.size != MSCPD_QUORUM_RECORD_SIZE && input.size < MSCPD_QUORUM_FILE_SIZE)
        return MSCPD_WIRE_TRUNCATED;
    if (input.size > MSCPD_QUORUM_FILE_SIZE) return MSCPD_WIRE_INVALID;

    /* The owner checksum includes its stored checksum. The ignore byte and
     * the second block's activity counter are outside the checksum. */
    uint32_t sum = 0;
    for (size_t offset = 0; offset < 72U; offset += 4U) {
        uint32_t word;
        (void)mscpd_wire_read_le32(input, offset, &word);
        sum ^= word;
    }
    if (sum || memcmp(input.data, identifier, sizeof(identifier) - 1U)) return MSCPD_WIRE_INVALID;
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
