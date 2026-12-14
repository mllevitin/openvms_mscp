/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_RECONFIG_H
#define MSCPD_CLUSTER_RECONFIG_H

#include "mscpd/cluster/join.h"

/* Connectivity is per incarnation. The local row is the current local map.
 * For other members use their maintained CM maps and node vote counts.
 * Slot zero is reserved for the quorum disk. */
struct mscpd_reconfig_node {
    uint32_t csid;
    uint16_t votes;
    uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES];
};

enum mscpd_reconfig_phase {
    MSCPD_RECONFIG_IDLE, MSCPD_RECONFIG_LOCKED, MSCPD_RECONFIG_TOPOLOGY, MSCPD_RECONFIG_PREPARED
};

/* The application retains its committed view and stalls lock traffic while
 * staging a replacement. A successful PH2 starts recovery at barrier zero.
 * Only independently verified current paths belong in the reachable map. */
struct mscpd_reconfig {
    enum mscpd_reconfig_phase phase;
    uint32_t coordinator, transaction, previous_transaction;
    uint64_t timestamp;
    uint8_t remote_map[MSCPD_CLUSTER_VECTOR_BYTES];
    struct mscpd_cluster_reconfig proposal;
};

enum mscpd_wire_status mscpd_reconfig_begin(struct mscpd_reconfig *change,
    const struct mscpd_join *view, uint32_t sender, uint32_t *highest_seen, struct mscpd_span input, bool *accepted);
enum mscpd_wire_status mscpd_reconfig_topology(struct mscpd_reconfig *change, uint32_t sender,
    const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], struct mscpd_span input, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_reconfig_prepare(struct mscpd_reconfig *change, const struct mscpd_join *view,
    uint32_t sender, const struct mscpd_reconfig_node nodes[MSCPD_CLUSTER_SLOTS],
    struct mscpd_span input, bool *accepted);
enum mscpd_wire_status mscpd_reconfig_directory(struct mscpd_reconfig *change,
    const struct mscpd_join *view, uint32_t sender, const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES],
    uint16_t node_votes, struct mscpd_span input, bool *accepted);
enum mscpd_wire_status mscpd_reconfig_finish(struct mscpd_reconfig *change, struct mscpd_join *view,
    uint32_t sender, const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], struct mscpd_span input);

#endif
