/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_WIRE_QUORUM_FILE_H
#define MSCPD_WIRE_QUORUM_FILE_H

#include "mscpd/wire/base.h"

/* QUORUM.DAT version 2 uses two consecutive 512-byte logical blocks. */
#define MSCPD_QUORUM_FILE_SIZE 1024U
#define MSCPD_QUORUM_RECORD_SIZE 516U /* Owner block and the activity longword. */
struct mscpd_quorum_record {
    uint16_t flags;
    uint64_t formation_time, last_transition_time, write_time, software_incarnation;
    uint32_t owner_csid;
    uint16_t quorum, votes;
    uint8_t owner_system_id[6], founder_system_id[6];
    bool ignore_owner;
    uint32_t activity;
};

/* Structural validity does not establish current ownership or grant disk votes. */
enum mscpd_wire_status mscpd_quorum_decode_record(struct mscpd_span input, struct mscpd_quorum_record *record);

/* Update the two blocks read from the disk in place. The caller supplies
 * the observed activity count and the current local ownership fields.
 * A fresh owner clears the ignore flag and advances activity once. */
enum mscpd_wire_status mscpd_quorum_build_owner(const struct mscpd_quorum_record *owner,
    struct mscpd_mut_span image);

#endif
