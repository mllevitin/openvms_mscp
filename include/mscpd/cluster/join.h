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

enum mscpd_join_barrier {
    MSCPD_JOIN_LOCAL_WORK, MSCPD_JOIN_WAIT_READY_REPLY, MSCPD_JOIN_WAIT_DOSTEP, MSCPD_JOIN_MERGE_COMPLETE
};

struct mscpd_cluster_member {
    struct mscpd_cluster_identity identity;
    uint32_t csid;
    uint16_t node_id;
    bool quorum_file_active; /* From current STATUS on this member incarnation. */
};

/* Staging for a node joining an existing cluster. The caller owns the
 * verified SCS connection to the coordinator.
 * Bind the staging object to that connection generation. Discard its state
 * on channel loss. A committed view still requires recovery and quorum. */
struct mscpd_join {
    enum mscpd_join_phase phase;
    uint32_t transaction;
    uint64_t timestamp;
    struct mscpd_cluster_identity local, coordinator;
    struct mscpd_cluster_member members[MSCPD_CLUSTER_SLOTS];
    uint16_t previous_sequence[MSCPD_CLUSTER_SLOTS];
    uint8_t vector_received[MSCPD_CLUSTER_VECTOR_BYTES];
    struct mscpd_cluster_join proposal; /* Original phase-one JOIN. */
    uint32_t membership_sequence;
    uint16_t next_csid, next_node; /* Committed slot cursor and next cluster node ID. */
    uint16_t quorum, expected_votes;
    uint16_t disk_vote_limit, disk_votes; /* Assigned votes and the current contribution. */
    uint32_t figure_of_merit;
    uint8_t rebuild_type;
    uint16_t rebuild_sequence, directory_sequence, partial_sequence; /* Committed generations. */
    enum mscpd_join_barrier barrier;
    uint32_t released_step, ready_response_id;
};

/* A merge finishes locally. A directory or full rebuild uses the numbered barriers. */
bool mscpd_join_recovered(const struct mscpd_join *view);

/* Compute the tentative IDs from a committed vector; a retry or cancellation
 * consumes neither ID. A free slot must have a known last sequence. */
enum mscpd_wire_status mscpd_join_assign_ids(const struct mscpd_join *view,
    uint32_t *csid, uint16_t *node_id);

/* STATUS belongs to the current incarnation in the corresponding occupied
 * slot, including the coordinator itself. The caller provides the current
 * quorum state and checks the incoming membership generation before selection. */
struct mscpd_join_selection {
    const struct mscpd_cluster_status *incumbent[MSCPD_CLUSTER_SLOTS];
    const struct mscpd_cluster_status *candidate;
    struct mscpd_cluster_identity identity;
    struct mscpd_cluster_enter enter;
    uint32_t transaction;
    uint64_t timestamp;
    bool quorate;
};

/* Build the provisional view and proposal before LOCK. A change that would
 * take the cluster below quorum is declined without modifying either view.
 * Fill the current time and time differential when sending phase one. */
enum mscpd_wire_status mscpd_join_select(const struct mscpd_join *view,
    const struct mscpd_join_selection *selection, struct mscpd_join *stage,
    uint32_t *candidate_csid, bool *accepted);

/* Share highest_seen across peer connections for the local incarnation.
 * A valid request can be declined while another transition is active.
 * On a decoding error, both the join and the observed transaction remain intact. */
enum mscpd_wire_status mscpd_join_receive_lock(struct mscpd_join *join,
    uint32_t *highest_seen, bool ready, const struct mscpd_cluster_identity *local,
    const struct mscpd_cluster_identity *peer, struct mscpd_span message, bool *accepted);
/* For DESC, supply the described endpoint's independently established identity
 * (including the local endpoint). VEC needs no endpoint argument. */
enum mscpd_wire_status mscpd_join_description(struct mscpd_join *join,
    struct mscpd_span message, const struct mscpd_cluster_identity *endpoint);
enum mscpd_wire_status mscpd_join_prepare(struct mscpd_join *join, struct mscpd_span message);
enum mscpd_wire_status mscpd_join_phase_two(struct mscpd_join *join, struct mscpd_span message);

/* Call only after the local recovery work for this transaction and step has
 * completed, with space reserved for sending. The caller allocates a fresh
 * response ID for each request, including retries after a negative reply.
 * On loss of the SCS connection discard the entire staging object. */
enum mscpd_wire_status mscpd_join_ready(struct mscpd_join *join, uint32_t transaction,
    uint32_t step, uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    struct mscpd_mut_span output);
/* Deliver only messages from the committed coordinator on the same SCS link.
 * A READY reply acknowledges the request. Only DOSTEP releases the barrier. */
enum mscpd_wire_status mscpd_join_receive_step(struct mscpd_join *join, struct mscpd_span input);

/* One coordinator transaction while this node is already a member. Keep
 * the last committed view available until phase two succeeds. */
struct mscpd_join_addition {
    struct mscpd_join staged;
    uint32_t base_transaction, coordinator;
};

enum mscpd_wire_status mscpd_addition_lock(struct mscpd_join_addition *change,
    const struct mscpd_join *view, uint32_t sender, uint32_t *highest_seen,
    bool ready, struct mscpd_span input, bool *accepted);
enum mscpd_wire_status mscpd_addition_description(struct mscpd_join_addition *change,
    uint32_t sender, const struct mscpd_cluster_identity *endpoint, struct mscpd_span input);
enum mscpd_wire_status mscpd_addition_prepare(struct mscpd_join_addition *change,
    const struct mscpd_join *view, uint32_t sender, struct mscpd_span input);
enum mscpd_wire_status mscpd_addition_commit(struct mscpd_join_addition *change,
    struct mscpd_join *view, uint32_t sender, struct mscpd_span input);
enum mscpd_wire_status mscpd_addition_cancel(struct mscpd_join_addition *change,
    uint32_t sender, struct mscpd_span input);

#endif
