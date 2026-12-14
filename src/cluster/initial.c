/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/initial.h"

#include <string.h>

/* A nonfatal SYSAP refusal lets the other endpoint finish its own attempt. */
#define CLUSTER_PROTOCOL_REFUSAL UINT16_C(0x8004)
#define CLUSTER_P27 27U
#define CLUSTER_P30 30U

#define CLUSTER_REASON_PRESENT UINT16_C(0x8000)
#define CLUSTER_REASON_FATAL UINT16_C(0x0100)
#define CLUSTER_REASON_REMOVED UINT8_C(0x0a)

bool mscpd_cluster_restart_required(uint16_t reason, bool disconnected)
{
    if (!(reason & CLUSTER_REASON_PRESENT)) return false;
    return (reason & CLUSTER_REASON_FATAL) != 0U
        || (disconnected && (uint8_t)reason == CLUSTER_REASON_REMOVED);
}

bool mscpd_cluster_incarnation_conflict(const struct mscpd_cluster_initial *link,
    uint64_t established_incarnation)
{
    return link && link->connected && link->open_incarnation && established_incarnation
        && link->open_incarnation != established_incarnation;
}

static bool valid_endpoints(const struct mscpd_cluster_initial *link)
{
    static const uint8_t zero[6] = {0};
    return link != NULL && !link->connected
        && memcmp(link->local_system, zero, sizeof(zero)) != 0
        && memcmp(link->remote_system, zero, sizeof(zero)) != 0
        && memcmp(link->local_system, link->remote_system, sizeof(zero)) != 0
        && link->local_max_message >= MSCPD_CLUSTER_P27_MESSAGE_SIZE
        && link->remote_max_message >= MSCPD_CLUSTER_P27_MESSAGE_SIZE
        && link->local.kind == MSCPD_CM_INITIAL
        && link->local.version == CLUSTER_P27;
}

static bool compatible_offer(const struct mscpd_cluster_initial *link,
    const struct mscpd_cluster_connect *peer)
{
    /* The supported mixed-version profile uses a P27 initiating endpoint.
     * Each side retains the other's advertised protocol and ECO. */
    return peer->kind == MSCPD_CM_INITIAL
        && (peer->version == CLUSTER_P27 || peer->version == CLUSTER_P30)
        && (unsigned int)link->local.cluster_version <= (unsigned int)peer->cluster_version + 1U;
}

bool mscpd_cluster_initial_peer(const struct mscpd_cluster_initial *link, struct mscpd_span data,
    bool inbound, struct mscpd_cluster_connect *peer)
{
    struct mscpd_cluster_connect offer;
    if (!valid_endpoints(link) || peer == NULL
        || mscpd_cluster_decode_connect(data, &offer) != MSCPD_WIRE_OK
        || !compatible_offer(link, &offer) || (inbound && offer.version > link->local.version)) {
        return false;
    }
    *peer = offer;
    return true;
}

uint16_t mscpd_cluster_initial_accept(void *context,
    const uint8_t remote_process[16], const uint8_t remote_data[16], uint8_t local_data[16])
{
    static const uint8_t process[16] = "VMS$VAXcluster  ";
    const struct mscpd_cluster_initial *link = context;
    struct mscpd_cluster_connect peer;
    if (!valid_endpoints(link) || remote_process == NULL || local_data == NULL
        || memcmp(process, remote_process, sizeof(process)) != 0
        || (link->outbound_pending && memcmp(link->remote_system, link->local_system, 6U) >= 0)
        || !mscpd_cluster_initial_peer(link, (struct mscpd_span){remote_data, 16U}, true, &peer)) {
        return CLUSTER_PROTOCOL_REFUSAL;
    }
    return mscpd_cluster_encode_connect(&link->local, (struct mscpd_mut_span){local_data, 16U})
        == MSCPD_WIRE_OK ? 0U : CLUSTER_PROTOCOL_REFUSAL;
}

bool mscpd_cluster_initial_confirm(const struct mscpd_cluster_initial *link,
    struct mscpd_span peer_data, struct mscpd_cluster_connect *peer)
{
    return link != NULL && link->outbound_pending && mscpd_cluster_initial_peer(link, peer_data, false, peer);
}
