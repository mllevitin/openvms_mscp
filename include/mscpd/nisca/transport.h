/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_NISCA_TRANSPORT_H
#define MSCPD_NISCA_TRANSPORT_H

#include "mscpd/wire/base.h"
#include "mscpd/wire/nisca.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_NISCA_CACHE_HARD_MAX 31U
#define MSCPD_NISCA_FRAME_HARD_MAX 2048U

enum mscpd_nisca_status {
    MSCPD_NISCA_OK = 0,
    MSCPD_NISCA_INVALID,
    MSCPD_NISCA_BAD_STATE,
    MSCPD_NISCA_CAPACITY
};

enum mscpd_nisca_channel_state {
    MSCPD_NISCA_CHANNEL_CLOSED = 0,
    MSCPD_NISCA_CHANNEL_HELLO_DELAY,
    MSCPD_NISCA_CHANNEL_START_SENT,
    MSCPD_NISCA_CHANNEL_START_RECEIVED,
    MSCPD_NISCA_CHANNEL_OPEN
};

enum mscpd_nisca_action_type {
    MSCPD_NISCA_ACTION_DROP = 0,
    MSCPD_NISCA_ACTION_SEND_CC,
    MSCPD_NISCA_ACTION_SEND_ACK,
    MSCPD_NISCA_ACTION_RETRANSMIT,
    MSCPD_NISCA_ACTION_TRANSMIT_ACKED,
    MSCPD_NISCA_ACTION_DELIVER_PPC,
    MSCPD_NISCA_ACTION_CHANNEL_OPENED,
    MSCPD_NISCA_ACTION_CHANNEL_CLOSED
};

enum mscpd_nisca_drop_reason {
    MSCPD_NISCA_DROP_NONE = 0,
    MSCPD_NISCA_DROP_DECODE,
    MSCPD_NISCA_DROP_OUTGOING,
    MSCPD_NISCA_DROP_GROUP,
    MSCPD_NISCA_DROP_SOURCE,
    MSCPD_NISCA_DROP_DESTINATION,
    MSCPD_NISCA_DROP_MULTICAST_TYPE,
    MSCPD_NISCA_DROP_AUTHORIZATION,
    MSCPD_NISCA_DROP_STATE,
    MSCPD_NISCA_DROP_EPOCH,
    MSCPD_NISCA_DROP_DUPLICATE,
    MSCPD_NISCA_DROP_REORDER_FULL,
    MSCPD_NISCA_DROP_TOO_FAR,
    MSCPD_NISCA_DROP_ACK_RANGE,
    MSCPD_NISCA_DROP_TIMEOUT,
    MSCPD_NISCA_DROP_UPPER_LAYER
};

struct mscpd_nisca_config {
    uint16_t group;
    uint8_t local_ethernet[6];
    uint8_t remote_ethernet[6];
    uint8_t local_system_id[6];
    uint8_t remote_system_id[6];
    bool authorization_required;
    uint8_t authorization[8];
    uint16_t local_channel_sequence;
    uint32_t initial_transmit_sequence;
    uint32_t initial_receive_sequence;
    uint8_t transmit_cache;
    uint8_t receive_cache;
    uint8_t maximum_retransmits;
    uint32_t hello_delay_ms;
    uint32_t handshake_timeout_ms;
    uint32_t listen_timeout_ms;
    uint32_t delayed_ack_ms;
    uint32_t retransmit_initial_ms;
    uint32_t retransmit_maximum_ms;
    uint16_t maximum_frame_bytes;
};

struct mscpd_nisca_action {
    enum mscpd_nisca_action_type type;
    enum mscpd_nisca_drop_reason reason;
    uint8_t cc_type;
    uint32_t sequence;
    uint32_t channel_generation;
    uint32_t vc_generation;
    struct mscpd_span bytes;
};

typedef void (*mscpd_nisca_action_fn)(
    void *context,
    const struct mscpd_nisca_action *action
);

struct mscpd_nisca_counters {
    uint64_t frames_received;
    uint64_t frames_invalid;
    uint64_t frames_outgoing;
    uint64_t frames_wrong_group;
    uint64_t frames_wrong_source;
    uint64_t frames_wrong_destination;
    uint64_t cc_received;
    uint64_t tr_received;
    uint64_t channel_opens;
    uint64_t channel_closes;
    uint64_t authorization_failures;
    uint64_t size_probes_received;
    uint64_t ppc_delivered;
    uint64_t duplicates;
    uint64_t reordered;
    uint64_t reorder_high_water;
    uint64_t tx_cached;
    uint64_t tx_cache_high_water;
    uint64_t tx_acked;
    uint64_t retransmitted;
    uint64_t acknowledgements;
    uint64_t timeout_closes;
    uint64_t transmit_window_increases;
    uint64_t transmit_window_reductions;
    uint64_t transmit_window_high_water;
};

struct mscpd_nisca_peer;

bool mscpd_nisca_config_valid(const struct mscpd_nisca_config *config);
enum mscpd_nisca_status mscpd_nisca_peer_create(
    const struct mscpd_nisca_config *config,
    struct mscpd_nisca_peer **result
);
void mscpd_nisca_peer_destroy(struct mscpd_nisca_peer *peer);
enum mscpd_nisca_status mscpd_nisca_peer_close(
    struct mscpd_nisca_peer *peer,
    mscpd_nisca_action_fn action,
    void *action_context
);
enum mscpd_nisca_status mscpd_nisca_peer_receive_frame(
    struct mscpd_nisca_peer *peer,
    struct mscpd_span frame,
    bool own_outgoing,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
);
enum mscpd_nisca_status mscpd_nisca_peer_on_cc(
    struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_cc15 *cc,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
);
enum mscpd_nisca_status mscpd_nisca_peer_on_tr(
    struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_tr15 *tr,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
);
/* Encode synchronously into one free cache slot. The callback must not
 * retain the output or re-enter this peer. Returning zero rejects the
 * frame without consuming a sequence number. The returned read-only span
 * is valid until the next peer operation (send it before processing ACKs). */
typedef size_t (*mscpd_nisca_frame_builder)(
    void *context, uint32_t sequence, struct mscpd_mut_span output
);
enum mscpd_nisca_status mscpd_nisca_peer_build_transmit(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_frame_builder build,
    void *context,
    struct mscpd_span *frame,
    uint32_t *sequence
);
enum mscpd_nisca_status mscpd_nisca_peer_cache_transmit(
    struct mscpd_nisca_peer *peer,
    struct mscpd_span encoded_frame,
    uint64_t now_ms,
    uint32_t *sequence
);
enum mscpd_nisca_status mscpd_nisca_peer_next_transmit_sequence(
    const struct mscpd_nisca_peer *peer,
    uint32_t *sequence
);
/* Called synchronously from SEND_ACK on local output pressure. The next
 * attempt uses the current receive watermark. False exhausts the retry budget. */
bool mscpd_nisca_peer_defer_ack(struct mscpd_nisca_peer *peer);
bool mscpd_nisca_peer_ack_pending(const struct mscpd_nisca_peer *peer);
enum mscpd_nisca_status mscpd_nisca_peer_tick(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
);
enum mscpd_nisca_channel_state mscpd_nisca_peer_channel_state(
    const struct mscpd_nisca_peer *peer
);
/* Change only the L2 locator after the active layer verifies the CC linkage. */
bool mscpd_nisca_peer_rebind_remote_ethernet(
    struct mscpd_nisca_peer *peer,
    const uint8_t address[6]
);
uint16_t mscpd_nisca_peer_remote_channel_sequence(const struct mscpd_nisca_peer *peer);
uint32_t mscpd_nisca_peer_receive_acknowledgement(const struct mscpd_nisca_peer *peer);
uint32_t mscpd_nisca_peer_receive_last_accepted(const struct mscpd_nisca_peer *peer);
size_t mscpd_nisca_peer_tx_cached(const struct mscpd_nisca_peer *peer);
size_t mscpd_nisca_peer_rx_cached(const struct mscpd_nisca_peer *peer);
size_t mscpd_nisca_peer_transmit_window(const struct mscpd_nisca_peer *peer);
size_t mscpd_nisca_peer_maximum_transmit_window(
    const struct mscpd_nisca_peer *peer
);
void mscpd_nisca_peer_get_counters(
    const struct mscpd_nisca_peer *peer,
    struct mscpd_nisca_counters *result
);
const char *mscpd_nisca_action_name(enum mscpd_nisca_action_type type);
const char *mscpd_nisca_drop_reason_name(enum mscpd_nisca_drop_reason reason);

#endif
