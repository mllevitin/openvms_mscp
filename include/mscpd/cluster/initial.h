/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_INITIAL_H
#define MSCPD_CLUSTER_INITIAL_H

#include "mscpd/wire/cluster.h"

/* One pair of endpoints with established SCS identities. Use only during
 * fresh connection setup. Reconnect has separate sequencing and recovery. */
struct mscpd_cluster_initial {
    uint8_t local_system[6], remote_system[6];
    uint16_t local_max_message, remote_max_message;
    struct mscpd_cluster_connect local;
    uint64_t open_incarnation; /* Identity of the confirmed CM connection. */
    bool outbound_pending;
    bool connected;
};

/* Only a disconnect can signal removal. A fatal cluster status also
 * applies to a rejected connection attempt. */
bool mscpd_cluster_restart_required(uint16_t reason, bool disconnected);

/* Both identities come from locally established paths to the same SCS
 * system. A closed connection retains no claim on the next incarnation. */
bool mscpd_cluster_incarnation_conflict(const struct mscpd_cluster_initial *link,
    uint64_t established_incarnation);

/* SCS negotiation callback. On success, the local endpoint's own data is
 * returned. Record a connected peer only after the SCS ACCEPT completes. */
uint16_t mscpd_cluster_initial_accept(void *context,
    const uint8_t remote_process[16], const uint8_t remote_data[16],
    uint8_t local_data[16]);

/* Verify the offered protocol on a confirmed incoming or outgoing initial path. */
bool mscpd_cluster_initial_peer(const struct mscpd_cluster_initial *link, struct mscpd_span data,
    bool inbound, struct mscpd_cluster_connect *peer);

/* Validate the peer data received by a successful outbound CONNECT. */
bool mscpd_cluster_initial_confirm(const struct mscpd_cluster_initial *link,
    struct mscpd_span peer_data, struct mscpd_cluster_connect *peer);

#endif
