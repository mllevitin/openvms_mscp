/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_QUORUM_H
#define MSCPD_CLUSTER_QUORUM_H

#include "mscpd/cluster/admission.h"
#include "mscpd/wire/quorum_file.h"

enum mscpd_quorum_owner {
    MSCPD_QOWNER_STALE, MSCPD_QOWNER_CURRENT, MSCPD_QOWNER_REFRESH_PENDING, MSCPD_QOWNER_FOREIGN
};

/* Pass only CSBs whose owner refresh is still outstanding. */
enum mscpd_quorum_owner mscpd_quorum_owner(const struct mscpd_join *view,
    const struct mscpd_quorum_record *record, const struct mscpd_cluster_member *refresh_pending, size_t count);

struct mscpd_quorum_change {
    uint8_t phase;
    uint32_t coordinator, transaction, base_transaction;
    uint64_t timestamp;
    uint16_t quorum, expected, disk_vote_limit, votes;
};

/* Returns a nonempty reply only for LOCK and phase one. Membership and
 * directory generations survive a quorum-only transition. */
enum mscpd_wire_status mscpd_quorum_change_receive(struct mscpd_quorum_change *change,
    struct mscpd_join *view, uint32_t coordinator, uint32_t *highest, bool ready,
    const struct mscpd_cm_stream *stream, struct mscpd_span input, struct mscpd_mut_span reply,
    bool *send_reply);

#endif
