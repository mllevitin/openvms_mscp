/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_ADMISSION_H
#define MSCPD_CLUSTER_ADMISSION_H

#include "mscpd/cluster/join.h"

typedef bool (*mscpd_cm_emit)(void *context, struct mscpd_span message);

/* Owned by one pair of CM incarnations. Zero-initialize, never shallow-copy. */
struct mscpd_cm_stream {
    uint16_t sent, received, peer_ack, last_ack_sent;
    uint8_t (*saved)[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    size_t capacity, head, count, replay_remaining;
};

/* Each direction on a fresh SCS connection starts at one, skipping zero on wrap.
 * Commit the transmit sequence only after SCS takes the outbound buffer. */
uint16_t mscpd_cm_next(uint16_t sequence);
void mscpd_cm_stream_clear(struct mscpd_cm_stream *stream);
bool mscpd_cm_send(struct mscpd_cm_stream *stream, struct mscpd_span message,
    mscpd_cm_emit emit, void *context);
/* While waiting for the same peer, sequence new work behind previous sends.
 * The peer cannot acknowledge a queued message before SCS has taken it. */
bool mscpd_cm_queue(struct mscpd_cm_stream *stream, struct mscpd_span message);
bool mscpd_cm_can_resume(const struct mscpd_cm_stream *stream, uint16_t last_received);
/* Call only after a short reconnect to the same committed member incarnation.
 * This cumulative ACK retires transport copies, independent of DLM replies. */
bool mscpd_cm_resume(struct mscpd_cm_stream *stream, uint16_t last_received);
/* Retry from the first unsent copy if the transport stops accepting data. */
bool mscpd_cm_replay_one(struct mscpd_cm_stream *stream, mscpd_cm_emit emit, void *context);
bool mscpd_cm_replay(struct mscpd_cm_stream *stream, mscpd_cm_emit emit, void *context);
bool mscpd_cm_received(struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *header);
/* Whether an accepted cumulative ACK newly covers this sequence. */
bool mscpd_cm_ack_covers(uint16_t previous, uint16_t acknowledged, uint16_t sequence);
bool mscpd_cm_ack_due(const struct mscpd_cm_stream *stream, uint8_t peer_limit);

/* The last finished transition remains visible in standard CM replies, even
 * after a canceled JOIN leaves the committed membership unchanged. */
struct mscpd_cm_transition {
    uint32_t transaction;
    uint8_t phase, code;
};

#define MSCPD_CM_IDLE_PHASE 0x10U
#define MSCPD_CM_RESLOCK 18U

/* One acquisition per local CM incarnation. The member CSID includes its
 * generation. A competing accepted LOCK cancels by clearing this object.
 * Discard it on send failure or loss of the peer incarnation. */
struct mscpd_cm_reservation {
    uint32_t member_csid, response_id;
};

enum mscpd_cm_reply_result {
    MSCPD_CM_REPLY_STALE, MSCPD_CM_REPLY_DECLINED, MSCPD_CM_REPLY_GRANTED
};

enum mscpd_wire_status mscpd_cm_request_join_reservation(struct mscpd_cm_reservation *pending,
    uint32_t member_csid, uint32_t response_id, const struct mscpd_cm_stream *stream,
    const struct mscpd_cm_transition *current, struct mscpd_mut_span request);
/* An ACK starts the next transaction. A NAK or a canceled request leaves
 * highest_seen intact. A reply reports the responder's own transition. */
enum mscpd_wire_status mscpd_cm_finish_reservation(struct mscpd_cm_reservation *pending,
    uint32_t sender_csid, struct mscpd_span reply, uint32_t *highest_seen,
    enum mscpd_cm_reply_result *result);
/* A coordinator reserving itself uses the same allocation without a packet. */
uint32_t mscpd_cm_next_transaction(uint32_t highest_seen);

/* CM scans system IDs as six signed bytes in wire order. */
bool mscpd_cm_system_precedes(const uint8_t first[6], const uint8_t second[6]);
/* Before assignment, reserve the first eligible incumbent, including self. */
uint32_t mscpd_cm_first_reserver(const struct mscpd_join *view,
    const uint8_t long_break[MSCPD_CLUSTER_VECTOR_BYTES]);

struct mscpd_cm_lock_sequence {
    uint32_t transaction, pending_response;
    uint64_t timestamp;
    size_t count, granted, released;
    uint32_t target[MSCPD_CLUSTER_SLOTS - 1U];
    bool canceling;
};

/* The selected view contains the candidate with its provisional CSID.
 * The local node takes its own lock immediately. Remote requests follow
 * in system ID order. Keep the sequence for the entire transaction. */
enum mscpd_wire_status mscpd_cm_begin_locks(struct mscpd_cm_lock_sequence *locks,
    const struct mscpd_join *selected, uint32_t transaction, uint64_t timestamp);
enum mscpd_wire_status mscpd_cm_request_lock(struct mscpd_cm_lock_sequence *locks,
    uint32_t member_csid, uint32_t response_id, const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_finish_lock(struct mscpd_cm_lock_sequence *locks,
    uint32_t sender_csid, struct mscpd_span reply, enum mscpd_cm_reply_result *result);
/* Set canceling when a transition is abandoned. Resolve any in-flight
 * request before releasing all acknowledged peers in their original order.
 * Advance released only after the send has been accepted by the CM stream. */
enum mscpd_wire_status mscpd_cm_unlock(const struct mscpd_cm_lock_sequence *locks,
    uint32_t member_csid, const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);

/* Keep the selected view immutable from LOCK through both DESC rounds.
 * A zero target means the round is waiting for replies or has finished.
 * A declined DESC or failed transmission requires cancellation of the LOCKs. */
enum mscpd_cm_description_phase {
    MSCPD_CM_DESC_IDLE, MSCPD_CM_DESC_MEMBERS, MSCPD_CM_DESC_JOINER,
    MSCPD_CM_DESC_VECTOR, MSCPD_CM_DESC_COMPLETE, MSCPD_CM_DESC_REJECTED
};

struct mscpd_cm_descriptions {
    enum mscpd_cm_description_phase phase;
    uint32_t transaction, joiner, target;
    size_t slot, pending;
    uint32_t response[MSCPD_CLUSTER_SLOTS];
};

enum mscpd_wire_status mscpd_cm_begin_descriptions(struct mscpd_cm_descriptions *state,
    const struct mscpd_cm_lock_sequence *locks, const struct mscpd_join *selected, uint32_t joiner);
/* Use the target's stream. Supply a fresh response ID for DESC and zero
 * for VEC. Reserve space to send or queue the result before advancing. */
enum mscpd_wire_status mscpd_cm_describe(struct mscpd_cm_descriptions *state,
    const struct mscpd_join *selected, const struct mscpd_cm_stream *stream,
    uint32_t response_id, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_description_reply(struct mscpd_cm_descriptions *state,
    const struct mscpd_join *selected, uint32_t sender_csid, struct mscpd_span reply,
    enum mscpd_cm_reply_result *result);

/* One vote per locked remote participant. A refusal waits for the remaining
 * replies before UNLOCK. After a unanimous vote the decision is irrevocable.
 * The caller counts a PH2 notification only once the stream owns its bytes. */
struct mscpd_cm_commit {
    uint32_t transaction;
    size_t proposed, pending, notified;
    uint32_t response[MSCPD_CLUSTER_SLOTS - 1U];
    bool declined;
};

enum mscpd_wire_status mscpd_cm_begin_commit(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_descriptions *descriptions, struct mscpd_join *stage);
enum mscpd_wire_status mscpd_cm_propose(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, const struct mscpd_join *stage,
    uint32_t target, const struct mscpd_cm_stream *stream, uint32_t response_id,
    uint64_t current_time, uint64_t time_differential, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_proposal_reply(struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, uint32_t sender, struct mscpd_span input,
    enum mscpd_cm_reply_result *result);
enum mscpd_wire_status mscpd_cm_phase_two(const struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, uint32_t target,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_commit_local(const struct mscpd_cm_commit *commit,
    const struct mscpd_cm_lock_sequence *locks, struct mscpd_join *stage);

enum mscpd_wire_status mscpd_cm_reserve_transition(const struct mscpd_cm_stream *stream,
    struct mscpd_span request, const struct mscpd_cm_transition *current, uint32_t highest_seen,
    uint64_t now_ms, uint64_t *reserved_until_ms, struct mscpd_mut_span reply);

struct mscpd_candidate_status {
    uint8_t quorum_disk_name[16];
    uint16_t quorum_disk_votes;
    bool quorum_direct, quorum_active, quorum_watcher;
    uint8_t software_version[8];
    uint64_t reference_time, formation_time, last_transition;
    uint16_t members;
    uint8_t lock_directory_weight;
    bool quorate;
    uint32_t highest_transaction;
    uint32_t uptime_seconds, vc_timeout_seconds;
    uint16_t node_votes, expected_votes; /* Zero-initialized callers use EXPECTED_VOTES=1. */
};

/* A member without a clusterwide logical name database acknowledges ACTIVE
 * with its own inactive capability and uninitialized database sequence. */
enum mscpd_wire_status mscpd_cm_cwlnm_inactive_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cluster_header *request, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_candidate_status(const struct mscpd_candidate_status *node,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
/* A first-time candidate has no previous cluster incarnation on disk. */
/* Reply to a quorum disk inquiry on the requesting member's CM stream. */
enum mscpd_wire_status mscpd_cm_quorum_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cluster_header *request, uint16_t membership_sequence,
    bool trusted, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_first_enter(const struct mscpd_cm_stream *stream,
    struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_transition_reply(const struct mscpd_cm_stream *stream,
    const struct mscpd_cm_transition *current, const struct mscpd_cluster_header *request,
    bool accepted, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_dostep(const struct mscpd_cm_stream *stream,
    uint32_t transaction, uint32_t step, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_ack(const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
/* The coordinator sends each occupied slot's identity and the previous
 * sequence for every slot that was empty before admission. */
bool mscpd_cm_slots_complete(const struct mscpd_join *join);
enum mscpd_wire_status mscpd_cm_join_response(const struct mscpd_join *join,
    const struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *request,
    bool accepted, struct mscpd_mut_span output);

#endif
