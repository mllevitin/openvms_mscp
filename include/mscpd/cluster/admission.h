/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_ADMISSION_H
#define MSCPD_CLUSTER_ADMISSION_H

#include "mscpd/cluster/join.h"

struct mscpd_cm_stream {
    uint16_t sent, received, peer_ack, last_ack_sent;
};

/* Each direction on a fresh SCS connection starts at one, skipping zero on wrap.
 * Commit the transmit sequence only after SCS takes the outbound buffer. */
uint16_t mscpd_cm_next(uint16_t sequence);
bool mscpd_cm_received(struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *header);
/* Whether an accepted cumulative ACK newly covers this sequence. */
bool mscpd_cm_ack_covers(uint16_t previous, uint16_t acknowledged, uint16_t sequence);
bool mscpd_cm_ack_due(const struct mscpd_cm_stream *stream, uint8_t peer_limit);

struct mscpd_candidate_status {
    uint8_t software_version[8];
    uint64_t reference_time;
    uint32_t uptime_seconds, vc_timeout_seconds;
};

enum mscpd_wire_status mscpd_cm_candidate_status(const struct mscpd_candidate_status *node,
    const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
/* A first-time candidate has no previous cluster incarnation on disk. */
enum mscpd_wire_status mscpd_cm_first_enter(const struct mscpd_cm_stream *stream,
    struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_cm_ack(const struct mscpd_cm_stream *stream, struct mscpd_mut_span output);
/* The coordinator sends each occupied slot's identity and the previous
 * sequence for every slot that was empty before admission. */
bool mscpd_cm_slots_complete(const struct mscpd_join *join);
enum mscpd_wire_status mscpd_cm_join_response(const struct mscpd_join *join,
    const struct mscpd_cm_stream *stream, const struct mscpd_cluster_header *request,
    bool accepted, struct mscpd_mut_span output);

#endif
