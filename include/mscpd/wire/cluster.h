/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_WIRE_CLUSTER_H
#define MSCPD_WIRE_CLUSTER_H

#include "mscpd/wire/dlm.h"

#define MSCPD_CLUSTER_CONNECT_SIZE 16U
#define MSCPD_CLUSTER_VECTOR_BYTES 32U

/* The two SCS endpoints each advertise their own version and connection data. */
struct mscpd_cluster_connect {
    uint8_t eco, version, kind, ack_limit;
    uint16_t quorum, votes, members;
    uint8_t cluster_flags, connection_flags;
    uint16_t last_received;
    uint8_t cluster_version;
};
struct mscpd_cluster_join {
    struct mscpd_cluster_header header;
    uint32_t transaction;
    uint16_t next_csid, quorum;
    uint8_t rebuild_type;
    uint16_t quorum_disk_votes;
    uint64_t formation_time;
    uint8_t flags, founder[6], member_map[MSCPD_CLUSTER_VECTOR_BYTES];
    uint32_t generation, membership_sequence;
    uint16_t expected_votes, rebuild_sequence, directory_sequence, partial_sequence;
};

enum mscpd_wire_status mscpd_cluster_decode_connect(
    struct mscpd_span input, struct mscpd_cluster_connect *result);
enum mscpd_wire_status mscpd_cluster_encode_connect(
    const struct mscpd_cluster_connect *value, struct mscpd_mut_span output);
/* Read the phase-one join proposal. Acceptance and commit are distinct events. */
enum mscpd_wire_status mscpd_cluster_decode_join(
    struct mscpd_span input, struct mscpd_cluster_join *result);

#endif
