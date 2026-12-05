/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_JOIN_H
#define MSCPD_CLUSTER_JOIN_H

#include "mscpd/wire/cluster.h"

#define MSCPD_CLUSTER_SLOTS (MSCPD_CLUSTER_VECTOR_BYTES * 8U)

struct mscpd_cluster_identity {
    uint8_t system_id[6];
    uint64_t incarnation;
};

enum mscpd_join_phase {
    MSCPD_JOIN_IDLE, MSCPD_JOIN_COLLECTING, MSCPD_JOIN_PREPARED, MSCPD_JOIN_REBUILD
};

struct mscpd_cluster_member {
    struct mscpd_cluster_identity identity;
    uint32_t csid;
    uint16_t node_id;
};

/* Staging for a node joining an existing cluster. The caller owns the
 * coordinator connection and validates the coordination lock before begin.
 * Bind the staging object to that connection generation. Discard its state
 * on channel loss. A committed view still requires recovery and quorum. */
struct mscpd_join {
    enum mscpd_join_phase phase;
    uint32_t transaction;
    struct mscpd_cluster_identity local, coordinator;
    struct mscpd_cluster_member members[MSCPD_CLUSTER_SLOTS];
    uint16_t previous_sequence[MSCPD_CLUSTER_SLOTS];
    uint8_t vector_received[MSCPD_CLUSTER_VECTOR_BYTES];
    struct mscpd_cluster_join proposal;
};

bool mscpd_join_begin(struct mscpd_join *join, uint32_t transaction,
    const struct mscpd_cluster_identity *local, const struct mscpd_cluster_identity *coordinator);
/* For DESC, supply the described endpoint's independently established identity
 * (including the local endpoint). VEC needs no endpoint argument. */
enum mscpd_wire_status mscpd_join_description(struct mscpd_join *join,
    struct mscpd_span message, const struct mscpd_cluster_identity *endpoint);
enum mscpd_wire_status mscpd_join_prepare(struct mscpd_join *join, struct mscpd_span message);
enum mscpd_wire_status mscpd_join_phase_two(struct mscpd_join *join, struct mscpd_span message);

#endif
