/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_WIRE_CLUSTER_H
#define MSCPD_WIRE_CLUSTER_H

#include "mscpd/wire/dlm.h"

#define MSCPD_CLUSTER_CONNECT_SIZE 16U
#define MSCPD_CLUSTER_VECTOR_BYTES 32U
#define MSCPD_CLUSTER_P27_MESSAGE_SIZE 132U

#define MSCPD_CLUSTER_CSP 6U
#define MSCPD_CSP_NO_SERVER 3U

#define MSCPD_CLUSTER_CWLNM 11U
#define MSCPD_CWLNM_ACTIVE 1U

struct mscpd_cluster_csp {
    struct mscpd_cluster_header header;
    uint8_t client, server;      /* Request only. */
    uint32_t descriptor_size;    /* Request only, in bytes. */
    uint8_t result;              /* Response only. */
};
enum mscpd_wire_status mscpd_cluster_decode_csp(struct mscpd_span input, struct mscpd_cluster_csp *result);
/* A Unix member without a Cluster Server Process returns NOCSP without
 * initiating an SCS block transfer or dereferencing the remote descriptor. */
enum mscpd_wire_status mscpd_cluster_no_csp(struct mscpd_span request, uint16_t sequence,
    uint16_t acknowledged, struct mscpd_mut_span output);

enum mscpd_cluster_step_kind {
    MSCPD_CLUSTER_READY, MSCPD_CLUSTER_READY_REPLY, MSCPD_CLUSTER_DOSTEP
};

struct mscpd_cluster_step {
    struct mscpd_cluster_header header;
    enum mscpd_cluster_step_kind kind;
    uint32_t transaction;
    uint32_t step;  /* READY and DOSTEP only */
    bool accepted;  /* READY reply only */
};

enum mscpd_wire_status mscpd_cluster_decode_step(
    struct mscpd_span input, struct mscpd_cluster_step *result);
/* Write the full P27 message, including its cluster sequence and acknowledgment. */
enum mscpd_wire_status mscpd_cluster_encode_ready(uint32_t transaction, uint32_t step,
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id, struct mscpd_mut_span output);

/* The two SCS endpoints each advertise their own version and connection data. */
enum mscpd_cm_connect_kind { MSCPD_CM_INITIAL = 1U, MSCPD_CM_RECONNECT = 2U };
#define MSCPD_CM_CLUSTER_MEMBER 0x01U /* cluster_flags */
#define MSCPD_CM_LONG_BREAK 0x01U     /* connection_flags */
#define MSCPD_CM_PEER_MEMBER 0x02U
#define MSCPD_CM_REMOVED 0x04U

struct mscpd_cluster_connect {
    uint8_t eco, version, kind, ack_limit;
    uint16_t quorum, votes, members;
    uint8_t cluster_flags, connection_flags;
    uint16_t last_received;
    uint8_t cluster_version;
};
/* Standard Connection Manager status on a negotiated P27 connection. */
#define MSCPD_CM_STATUS_MEMBER       0x01U
#define MSCPD_CM_STATUS_QF_ACTIVE    0x02U
#define MSCPD_CM_STATUS_SHUTDOWN     0x04U
#define MSCPD_CM_STATUS_QF_WATCHER   0x08U
#define MSCPD_CM_STATUS_QF_NOACCESS  0x10U
#define MSCPD_CM_STATUS_DYN_QUORUM   0x20U

struct mscpd_cluster_status {
    struct mscpd_cluster_header header;
    bool member, shutting_down, dynamic_quorum;
    bool quorum_file_active, quorum_file_watcher, quorum_file_noaccess;
    uint16_t quorum_disk_votes;
    uint8_t quorum_disk_name[16]; /* One length byte followed by up to 15 bytes. */
    uint32_t highest_transaction, max_vc_timeout_seconds;
    uint16_t members, node_quorum, node_votes, expected_votes, lock_directory_weight;
    uint64_t formation_time;
    uint8_t software_version[8];
};

enum mscpd_wire_status mscpd_cluster_decode_p27_status(
    struct mscpd_span input, struct mscpd_cluster_status *result);

struct mscpd_cluster_enter {
    uint8_t founder[6];
    uint64_t formation_time;
    uint32_t generation;
    bool generation_valid;
};
enum mscpd_wire_status mscpd_cluster_decode_enter(struct mscpd_span input, struct mscpd_cluster_enter *result);

#define MSCPD_CM_PROPOSE_DISK_VOTE 0x01U
#define MSCPD_CM_PROPOSE_GENERATION_VALID 0x02U

/* P27 phase one after the loss of an existing member. Its membership
 * sequence and expected votes have different offsets from a JOIN proposal. */
struct mscpd_cluster_reconfig {
    struct mscpd_cluster_header header;
    uint32_t transaction, figure_of_merit, membership_sequence;
    uint16_t quorum, expected_votes, quorum_disk_votes, next_csid, next_node;
    uint8_t flags, rebuild_type, founder[6], member_map[MSCPD_CLUSTER_VECTOR_BYTES];
    uint64_t formation_time;
};

struct mscpd_cluster_topology {
    struct mscpd_cluster_header header;
    uint32_t transaction;
    uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES];
};

enum mscpd_wire_status mscpd_cluster_decode_reconfig(
    struct mscpd_span input, struct mscpd_cluster_reconfig *proposal);
enum mscpd_wire_status mscpd_cluster_decode_topology(
    struct mscpd_span input, struct mscpd_cluster_topology *topology);
enum mscpd_wire_status mscpd_cluster_topology_reply(const struct mscpd_cluster_topology *request,
    const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES], uint16_t sequence, uint16_t acknowledged,
    struct mscpd_mut_span output);

struct mscpd_cluster_join {
    struct mscpd_cluster_header header;
    uint32_t transaction;
    uint32_t figure_of_merit;
    uint16_t next_csid, next_node, quorum;
    uint8_t rebuild_type;
    uint16_t quorum_disk_votes;
    uint64_t formation_time, current_time, time_differential;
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
/* Emit a phase-one JOIN on the coordinator's current CM stream. */
enum mscpd_wire_status mscpd_cluster_encode_join(const struct mscpd_cluster_join *proposal,
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id, struct mscpd_mut_span output);

#endif
