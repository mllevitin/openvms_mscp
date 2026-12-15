/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/nisca/transport.h"

#include "mscpd/net/packet.h"

#include <stdlib.h>
#include <string.h>

#define TR_FLAG_DATA UINT8_C(0x01)
#define TR_FLAG_SEQUENCE UINT8_C(0x02)
#define TR_FLAG_ACK UINT8_C(0x08)
#define TR_FLAG_RSVP UINT8_C(0x10)
#define TR_EXTENSION_LAST_ACCEPTED UINT16_C(0x0001)
#define DEFAULT_PIPE_QUOTA 8U

struct tx_entry {
    bool used;
    uint32_t sequence;
    uint64_t deadline_ms;
    uint32_t interval_ms;
    uint8_t retransmits;
    size_t length;
    uint8_t bytes[MSCPD_NISCA_FRAME_HARD_MAX];
};

struct rx_entry {
    bool used;
    uint32_t sequence;
    size_t length;
    uint8_t bytes[MSCPD_NISCA_FRAME_HARD_MAX];
};

struct mscpd_nisca_peer {
    struct mscpd_nisca_config config;
    enum mscpd_nisca_channel_state channel_state;
    uint32_t channel_generation;
    uint32_t vc_generation;
    uint16_t remote_channel_sequence;
    uint64_t last_now_ms;
    uint64_t state_deadline_ms;
    uint64_t listen_deadline_ms;
    bool ack_pending;
    uint8_t ack_retries;
    uint64_t ack_deadline_ms;
    uint32_t next_transmit_sequence;
    uint32_t expected_receive_sequence;
    uint32_t receive_last_accepted;
    bool remote_last_accepted_known;
    uint32_t remote_last_accepted;
    struct tx_entry tx[MSCPD_NISCA_CACHE_HARD_MAX];
    struct rx_entry rx[MSCPD_NISCA_CACHE_HARD_MAX];
    size_t tx_count;
    size_t rx_count;
    uint8_t maximum_transmit_window;
    uint8_t transmit_window;
    struct mscpd_nisca_counters counters;
};

static bool all_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0U; index < size; ++index) {
        if (bytes[index] != 0U) {
            return false;
        }
    }
    return true;
}

static bool address_unicast(const uint8_t address[6])
{
    return !all_zero(address, 6U) && (address[0] & UINT8_C(1)) == 0U;
}

bool mscpd_nisca_config_valid(const struct mscpd_nisca_config *config)
{
    if (config == NULL || config->group == 0U || config->group > UINT16_C(0xfeff)
        || !address_unicast(config->local_ethernet)
        || !address_unicast(config->remote_ethernet)
        || all_zero(config->local_system_id, 6U)
        || all_zero(config->remote_system_id, 6U)
        || memcmp(config->local_ethernet, config->remote_ethernet, 6U) == 0
        || memcmp(config->local_system_id, config->remote_system_id, 6U) == 0
        || config->local_channel_sequence == 0U
        || config->transmit_cache == 0U
        || config->transmit_cache > MSCPD_NISCA_CACHE_HARD_MAX
        || config->receive_cache == 0U
        || config->receive_cache > MSCPD_NISCA_CACHE_HARD_MAX
        || config->maximum_retransmits == 0U
        || config->maximum_retransmits > 30U
        || config->hello_delay_ms == 0U
        || config->handshake_timeout_ms == 0U
        || config->listen_timeout_ms == 0U
        || config->delayed_ack_ms == 0U
        || config->delayed_ack_ms > 1000U
        || config->retransmit_initial_ms == 0U
        || config->retransmit_maximum_ms < config->retransmit_initial_ms
        || config->retransmit_maximum_ms > 3000U
        || config->maximum_frame_bytes < 1510U
        || config->maximum_frame_bytes > MSCPD_NISCA_FRAME_HARD_MAX) {
        return false;
    }
    if (config->authorization_required && all_zero(config->authorization, 8U)) {
        return false;
    }
    return true;
}

static bool advance_time(struct mscpd_nisca_peer *peer, uint64_t now_ms)
{
    if (now_ms < peer->last_now_ms) {
        return false;
    }
    peer->last_now_ms = now_ms;
    return true;
}

static uint64_t deadline_after(uint64_t now_ms, uint32_t interval_ms)
{
    if (UINT64_MAX - now_ms < interval_ms) {
        return UINT64_MAX;
    }
    return now_ms + interval_ms;
}

static bool sequence_newer(uint32_t left, uint32_t right)
{
    uint32_t difference = left - right;
    return difference != 0U && difference < UINT32_C(0x80000000);
}

static bool sequence_at_or_before(uint32_t value, uint32_t boundary)
{
    return value == boundary || sequence_newer(boundary, value);
}

static void emit(
    const struct mscpd_nisca_peer *peer,
    mscpd_nisca_action_fn function,
    void *context,
    enum mscpd_nisca_action_type type,
    enum mscpd_nisca_drop_reason reason,
    uint8_t cc_type,
    uint32_t sequence,
    struct mscpd_span bytes
)
{
    struct mscpd_nisca_action value;

    if (function == NULL) {
        return;
    }
    memset(&value, 0, sizeof(value));
    value.type = type;
    value.reason = reason;
    value.cc_type = cc_type;
    value.sequence = sequence;
    value.channel_generation = peer->channel_generation;
    value.vc_generation = peer->vc_generation;
    value.bytes = bytes;
    function(context, &value);
}

static enum mscpd_nisca_status drop(
    struct mscpd_nisca_peer *peer,
    enum mscpd_nisca_drop_reason reason,
    mscpd_nisca_action_fn action,
    void *context
)
{
    emit(peer, action, context, MSCPD_NISCA_ACTION_DROP, reason, 0U, 0U,
        (struct mscpd_span){NULL, 0U});
    return MSCPD_NISCA_INVALID;
}

static void clear_transport(struct mscpd_nisca_peer *peer)
{
    memset(peer->tx, 0, sizeof(peer->tx));
    memset(peer->rx, 0, sizeof(peer->rx));
    peer->tx_count = 0U;
    peer->rx_count = 0U;
    peer->next_transmit_sequence = peer->config.initial_transmit_sequence;
    peer->expected_receive_sequence = peer->config.initial_receive_sequence;
    peer->receive_last_accepted = 0U;
    peer->remote_last_accepted_known = false;
    peer->remote_last_accepted = 0U;
    peer->ack_pending = false;
    peer->ack_deadline_ms = 0U;
    peer->ack_retries = 0U;
    peer->transmit_window = 1U;
    if (peer->maximum_transmit_window == 0U) {
        peer->maximum_transmit_window = 1U;
    }
    if (peer->counters.transmit_window_high_water == 0U) {
        peer->counters.transmit_window_high_water = 1U;
    }
}

static void configure_transmit_window(
    struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_cc15 *cc
)
{
    uint16_t remote_buffers = cc->pipe_quota != 0U
        ? cc->pipe_quota : DEFAULT_PIPE_QUOTA;
    uint16_t remote_cache = cc->receive_cache != 0U
        ? cc->receive_cache : remote_buffers;
    uint16_t maximum = peer->config.transmit_cache;

    if (remote_buffers < maximum) {
        maximum = remote_buffers;
    }
    if (remote_cache < maximum) {
        maximum = remote_cache;
    }
    if (maximum == 0U) {
        maximum = 1U;
    }
    peer->maximum_transmit_window = (uint8_t)maximum;
    if (peer->transmit_window == 0U) {
        peer->transmit_window = 1U;
    } else if (peer->transmit_window > peer->maximum_transmit_window) {
        peer->transmit_window = peer->maximum_transmit_window;
    }
}

static void record_transmit_success(struct mscpd_nisca_peer *peer)
{
    if (peer->transmit_window < peer->maximum_transmit_window) {
        ++peer->transmit_window;
        ++peer->counters.transmit_window_increases;
        if (peer->transmit_window
            > peer->counters.transmit_window_high_water) {
            peer->counters.transmit_window_high_water = peer->transmit_window;
        }
    }
}

static void reduce_transmit_window(struct mscpd_nisca_peer *peer)
{
    if (peer->transmit_window > 1U) {
        peer->transmit_window = 1U;
        ++peer->counters.transmit_window_reductions;
    }
}

static void close_channel(
    struct mscpd_nisca_peer *peer,
    enum mscpd_nisca_drop_reason reason,
    bool timeout,
    mscpd_nisca_action_fn action,
    void *context
)
{
    bool was_open = peer->channel_state != MSCPD_NISCA_CHANNEL_CLOSED;

    if (!was_open) {
        return;
    }
    peer->channel_state = MSCPD_NISCA_CHANNEL_CLOSED;
    peer->state_deadline_ms = 0U;
    peer->listen_deadline_ms = 0U;
    clear_transport(peer);
    ++peer->counters.channel_closes;
    if (timeout) {
        ++peer->counters.timeout_closes;
    }
    emit(peer, action, context, MSCPD_NISCA_ACTION_CHANNEL_CLOSED, reason, 0U, 0U,
        (struct mscpd_span){NULL, 0U});
}

static void open_channel(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *context
)
{
    clear_transport(peer);
    peer->channel_state = MSCPD_NISCA_CHANNEL_OPEN;
    ++peer->channel_generation;
    ++peer->vc_generation;
    peer->listen_deadline_ms = deadline_after(now_ms, peer->config.listen_timeout_ms);
    ++peer->counters.channel_opens;
    emit(peer, action, context, MSCPD_NISCA_ACTION_CHANNEL_OPENED,
        MSCPD_NISCA_DROP_NONE, 0U, 0U, (struct mscpd_span){NULL, 0U});
}

enum mscpd_nisca_status mscpd_nisca_peer_create(
    const struct mscpd_nisca_config *config,
    struct mscpd_nisca_peer **result
)
{
    struct mscpd_nisca_peer *peer;

    if (result == NULL || !mscpd_nisca_config_valid(config)) {
        return MSCPD_NISCA_INVALID;
    }
    *result = NULL;
    peer = calloc(1U, sizeof(*peer));
    if (peer == NULL) {
        return MSCPD_NISCA_CAPACITY;
    }
    peer->config = *config;
    peer->channel_state = MSCPD_NISCA_CHANNEL_CLOSED;
    clear_transport(peer);
    *result = peer;
    return MSCPD_NISCA_OK;
}

void mscpd_nisca_peer_destroy(struct mscpd_nisca_peer *peer)
{
    if (peer != NULL) {
        memset(peer, 0, sizeof(*peer));
        free(peer);
    }
}

enum mscpd_nisca_status mscpd_nisca_peer_close(
    struct mscpd_nisca_peer *peer,
    mscpd_nisca_action_fn action,
    void *action_context
)
{
    if (peer == NULL) {
        return MSCPD_NISCA_INVALID;
    }
    close_channel(peer, MSCPD_NISCA_DROP_UPPER_LAYER, false, action,
        action_context);
    return MSCPD_NISCA_OK;
}

static bool authorization_valid(
    const struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_cc15 *cc
)
{
    if (!peer->config.authorization_required) {
        return true;
    }
    return (cc->flags & MSCPD_NISCA_CC_FLAG_AUTHORIZE) != 0U
        && memcmp(cc->authorization, peer->config.authorization,
            sizeof(peer->config.authorization)) == 0;
}

enum mscpd_nisca_status mscpd_nisca_peer_on_cc(
    struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_cc15 *cc,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
)
{
    if (peer == NULL || cc == NULL || !advance_time(peer, now_ms)) {
        return MSCPD_NISCA_INVALID;
    }
    ++peer->counters.cc_received;
    if (cc->major != 1U || (cc->minor != 5U && cc->minor != 6U) || cc->eco != 0U) {
        ++peer->counters.frames_invalid;
        return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
    }
    if ((cc->type == MSCPD_CC_START || cc->type == MSCPD_CC_VERF)
        && !authorization_valid(peer, cc)) {
        ++peer->counters.authorization_failures;
        return drop(peer, MSCPD_NISCA_DROP_AUTHORIZATION, action, action_context);
    }
    if (cc->type == MSCPD_CC_HELLO) {
        if (peer->channel_state == MSCPD_NISCA_CHANNEL_OPEN) {
            peer->listen_deadline_ms = deadline_after(now_ms, peer->config.listen_timeout_ms);
        } else if (peer->channel_state == MSCPD_NISCA_CHANNEL_CLOSED) {
            peer->channel_state = MSCPD_NISCA_CHANNEL_HELLO_DELAY;
            peer->state_deadline_ms = deadline_after(now_ms, peer->config.hello_delay_ms);
        }
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_BYE || cc->type == MSCPD_CC_DONE) {
        close_channel(peer, MSCPD_NISCA_DROP_STATE, false, action, action_context);
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_START) {
        /*
         * A peer retaining the previous incarnation may answer the first
         * HELLO with START while we are in HELLO_DELAY. No channel or
         * upper-layer state exists yet, so accepting the peer as initiator
         * does not close an epoch. An established or pending epoch is still
         * invalidated before accepting a new START.
         */
        if (peer->channel_state != MSCPD_NISCA_CHANNEL_CLOSED
            && peer->channel_state != MSCPD_NISCA_CHANNEL_HELLO_DELAY) {
            close_channel(peer, MSCPD_NISCA_DROP_EPOCH, false, action, action_context);
        }
        clear_transport(peer);
        configure_transmit_window(peer, cc);
        peer->remote_channel_sequence = cc->channel_sequence;
        peer->channel_state = MSCPD_NISCA_CHANNEL_START_RECEIVED;
        peer->state_deadline_ms = deadline_after(now_ms, peer->config.handshake_timeout_ms);
        emit(peer, action, action_context, MSCPD_NISCA_ACTION_SEND_CC,
            MSCPD_NISCA_DROP_NONE, MSCPD_CC_VERF, 0U,
            (struct mscpd_span){NULL, 0U});
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_VERF
        && peer->channel_state == MSCPD_NISCA_CHANNEL_START_SENT) {
        configure_transmit_window(peer, cc);
        peer->remote_channel_sequence = cc->channel_sequence;
        emit(peer, action, action_context, MSCPD_NISCA_ACTION_SEND_CC,
            MSCPD_NISCA_DROP_NONE, MSCPD_CC_VACK, 0U,
            (struct mscpd_span){NULL, 0U});
        open_channel(peer, now_ms, action, action_context);
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_VERF
        && peer->channel_state == MSCPD_NISCA_CHANNEL_OPEN) {
        configure_transmit_window(peer, cc);
        peer->listen_deadline_ms = deadline_after(now_ms,
            peer->config.listen_timeout_ms);
        if (cc->size_probe_pad_length != 0U) {
            ++peer->counters.size_probes_received;
        }
        emit(peer, action, action_context, MSCPD_NISCA_ACTION_SEND_CC,
            MSCPD_NISCA_DROP_NONE, MSCPD_CC_VACK, 0U,
            (struct mscpd_span){NULL, 0U});
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_VACK
        && peer->channel_state == MSCPD_NISCA_CHANNEL_START_RECEIVED) {
        open_channel(peer, now_ms, action, action_context);
        return MSCPD_NISCA_OK;
    }
    if (cc->type == MSCPD_CC_SOLICIT_SRV) {
        return MSCPD_NISCA_OK;
    }
    return drop(peer, MSCPD_NISCA_DROP_STATE, action, action_context);
}

static bool system_id_matches(
    uint32_t low,
    uint16_t high,
    const uint8_t expected[6]
)
{
    uint8_t bytes[6];

    bytes[0] = (uint8_t)low;
    bytes[1] = (uint8_t)(low >> 8U);
    bytes[2] = (uint8_t)(low >> 16U);
    bytes[3] = (uint8_t)(low >> 24U);
    bytes[4] = (uint8_t)high;
    bytes[5] = (uint8_t)(high >> 8U);
    return memcmp(bytes, expected, sizeof(bytes)) == 0;
}

static bool frame_destination_valid(
    const struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_envelope *envelope,
    bool *multicast
)
{
    uint8_t group_address[6];

    mscpd_nisca_group_address(peer->config.group, group_address);
    if (memcmp(envelope->destination_mac, group_address, sizeof(group_address)) == 0
        && system_id_matches(envelope->dx.destination_low,
            envelope->dx.destination_high, group_address)) {
        *multicast = true;
        return true;
    }
    *multicast = false;
    return memcmp(envelope->destination_mac, peer->config.local_ethernet, 6U) == 0
        && system_id_matches(envelope->dx.destination_low,
            envelope->dx.destination_high, peer->config.local_system_id);
}

enum mscpd_nisca_status mscpd_nisca_peer_receive_frame(
    struct mscpd_nisca_peer *peer,
    struct mscpd_span frame,
    bool own_outgoing,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_wire_error error;
    bool multicast;

    if (peer == NULL || (frame.data == NULL && frame.size != 0U)
        || frame.size > peer->config.maximum_frame_bytes
        || !advance_time(peer, now_ms)) {
        return MSCPD_NISCA_INVALID;
    }
    ++peer->counters.frames_received;
    if (own_outgoing) {
        ++peer->counters.frames_outgoing;
        return drop(peer, MSCPD_NISCA_DROP_OUTGOING, action, action_context);
    }
    if (mscpd_nisca_decode_envelope(frame, &envelope, &error) != MSCPD_WIRE_OK) {
        ++peer->counters.frames_invalid;
        return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
    }
    if (envelope.dx.group != peer->config.group) {
        ++peer->counters.frames_wrong_group;
        return drop(peer, MSCPD_NISCA_DROP_GROUP, action, action_context);
    }
    if (memcmp(envelope.source_mac, peer->config.remote_ethernet, 6U) != 0
        || !system_id_matches(envelope.dx.source_low, envelope.dx.source_high,
            peer->config.remote_system_id)) {
        ++peer->counters.frames_wrong_source;
        return drop(peer, MSCPD_NISCA_DROP_SOURCE, action, action_context);
    }
    if (!frame_destination_valid(peer, &envelope, &multicast)) {
        ++peer->counters.frames_wrong_destination;
        return drop(peer, MSCPD_NISCA_DROP_DESTINATION, action, action_context);
    }
    if (envelope.body_kind == MSCPD_NISCA_BODY_CC) {
        struct mscpd_nisca_cc15 cc;

        if (mscpd_nisca_decode_cc15(envelope.body, &cc, &error) != MSCPD_WIRE_OK) {
            ++peer->counters.frames_invalid;
            return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
        }
        if (multicast && cc.type != MSCPD_CC_HELLO && cc.type != MSCPD_CC_BYE
            && cc.type != MSCPD_CC_SOLICIT_SRV) {
            ++peer->counters.frames_invalid;
            return drop(peer, MSCPD_NISCA_DROP_MULTICAST_TYPE, action, action_context);
        }
        return mscpd_nisca_peer_on_cc(peer, &cc, now_ms, action, action_context);
    }
    if (multicast) {
        ++peer->counters.frames_invalid;
        return drop(peer, MSCPD_NISCA_DROP_MULTICAST_TYPE, action, action_context);
    }
    {
        struct mscpd_nisca_tr15 tr;

        if (mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK) {
            ++peer->counters.frames_invalid;
            return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
        }
        return mscpd_nisca_peer_on_tr(peer, &tr, now_ms, action, action_context);
    }
}

static void process_ack(
    struct mscpd_nisca_peer *peer,
    uint32_t acknowledgement,
    mscpd_nisca_action_fn action,
    void *context
)
{
    size_t index;
    uint32_t last_sent = peer->next_transmit_sequence - 1U;

    if (peer->tx_count != 0U && sequence_newer(acknowledgement, last_sent)) {
        emit(peer, action, context, MSCPD_NISCA_ACTION_DROP,
            MSCPD_NISCA_DROP_ACK_RANGE, 0U, acknowledgement,
            (struct mscpd_span){NULL, 0U});
        return;
    }
    for (index = 0U; index < peer->config.transmit_cache; ++index) {
        if (peer->tx[index].used
            && sequence_at_or_before(peer->tx[index].sequence, acknowledgement)) {
            uint32_t sequence = peer->tx[index].sequence;

            peer->tx[index].used = false;
            --peer->tx_count;
            ++peer->counters.tx_acked;
            record_transmit_success(peer);
            emit(peer, action, context, MSCPD_NISCA_ACTION_TRANSMIT_ACKED,
                MSCPD_NISCA_DROP_NONE, 0U, sequence,
                (struct mscpd_span){NULL, 0U});
        }
    }
}

static struct rx_entry *find_rx(struct mscpd_nisca_peer *peer, uint32_t sequence)
{
    size_t index;

    for (index = 0U; index < peer->config.receive_cache; ++index) {
        if (peer->rx[index].used && peer->rx[index].sequence == sequence) {
            return &peer->rx[index];
        }
    }
    return NULL;
}

static void deliver(
    struct mscpd_nisca_peer *peer,
    uint32_t sequence,
    struct mscpd_span bytes,
    mscpd_nisca_action_fn action,
    void *context
)
{
    ++peer->counters.ppc_delivered;
    emit(peer, action, context, MSCPD_NISCA_ACTION_DELIVER_PPC,
        MSCPD_NISCA_DROP_NONE, 0U, sequence, bytes);
}

static void drain_reorder(
    struct mscpd_nisca_peer *peer,
    mscpd_nisca_action_fn action,
    void *context
)
{
    struct rx_entry *entry;

    while ((entry = find_rx(peer, peer->expected_receive_sequence)) != NULL) {
        struct mscpd_span bytes = {entry->bytes, entry->length};

        deliver(peer, entry->sequence, bytes, action, context);
        entry->used = false;
        --peer->rx_count;
        ++peer->expected_receive_sequence;
    }
}

static bool store_reorder(
    struct mscpd_nisca_peer *peer,
    uint32_t sequence,
    struct mscpd_span ppc
)
{
    size_t index;

    if (peer->rx_count >= peer->config.receive_cache
        || ppc.size > peer->config.maximum_frame_bytes) {
        return false;
    }
    for (index = 0U; index < peer->config.receive_cache; ++index) {
        if (!peer->rx[index].used) {
            peer->rx[index].used = true;
            peer->rx[index].sequence = sequence;
            peer->rx[index].length = ppc.size;
            memcpy(peer->rx[index].bytes, ppc.data, ppc.size);
            ++peer->rx_count;
            ++peer->counters.reordered;
            if (peer->rx_count > peer->counters.reorder_high_water) {
                peer->counters.reorder_high_water = peer->rx_count;
            }
            return true;
        }
    }
    return false;
}

bool mscpd_nisca_peer_ack_pending(const struct mscpd_nisca_peer *peer)
{
    return peer != NULL && peer->ack_pending;
}

bool mscpd_nisca_peer_defer_ack(struct mscpd_nisca_peer *peer)
{
    if (peer == NULL || peer->channel_state != MSCPD_NISCA_CHANNEL_OPEN
        || peer->ack_retries >= peer->config.maximum_retransmits) {
        return false;
    }
    ++peer->ack_retries;
    peer->ack_pending = true;
    peer->ack_deadline_ms = deadline_after(peer->last_now_ms, peer->config.delayed_ack_ms);
    return true;
}

static void request_ack(
    struct mscpd_nisca_peer *peer,
    bool immediate,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *context
)
{
    uint32_t acknowledgement = peer->expected_receive_sequence - 1U;

    /* A blocked ACK already covers subsequent packets. Even RSVP must
     * leave its retry deadline intact until the timer fires. */
    if (peer->ack_pending && peer->ack_retries != 0U) {
        return;
    }
    if (immediate) {
        peer->ack_pending = false;
        ++peer->counters.acknowledgements;
        emit(peer, action, context, MSCPD_NISCA_ACTION_SEND_ACK,
            MSCPD_NISCA_DROP_NONE, 0U, acknowledgement,
            (struct mscpd_span){NULL, 0U});
        if (!peer->ack_pending) {
            peer->ack_retries = 0U;
        }
    } else if (!peer->ack_pending) {
        peer->ack_pending = true;
        peer->ack_deadline_ms = deadline_after(now_ms, peer->config.delayed_ack_ms);
    }
}

enum mscpd_nisca_status mscpd_nisca_peer_on_tr(
    struct mscpd_nisca_peer *peer,
    const struct mscpd_nisca_tr15 *tr,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
)
{
    uint32_t distance;

    if (peer == NULL || tr == NULL || (tr->ppc.data == NULL && tr->ppc.size != 0U)
        || !advance_time(peer, now_ms)) {
        return MSCPD_NISCA_INVALID;
    }
    ++peer->counters.tr_received;
    if (peer->channel_state != MSCPD_NISCA_CHANNEL_OPEN) {
        return drop(peer, MSCPD_NISCA_DROP_STATE, action, action_context);
    }
    if (tr->remote_channel_sequence != peer->config.local_channel_sequence) {
        return drop(peer, MSCPD_NISCA_DROP_EPOCH, action, action_context);
    }
    peer->listen_deadline_ms = deadline_after(now_ms, peer->config.listen_timeout_ms);
    if ((tr->flags & TR_FLAG_ACK) != 0U) {
        process_ack(peer, tr->ack_sequence, action, action_context);
    }
    if ((tr->flags_extension & TR_EXTENSION_LAST_ACCEPTED) != 0U) {
        if (!peer->remote_last_accepted_known
            || sequence_newer(tr->last_accepted, peer->remote_last_accepted)
            || tr->last_accepted == peer->remote_last_accepted) {
            peer->remote_last_accepted = tr->last_accepted;
            peer->remote_last_accepted_known = true;
        }
    }
    if ((tr->flags & TR_FLAG_SEQUENCE) == 0U) {
        if ((tr->flags & TR_FLAG_DATA) != 0U) {
            if (tr->ppc.size == 0U || tr->ppc.size > peer->config.maximum_frame_bytes) {
                return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
            }
            deliver(peer, 0U, tr->ppc, action, action_context);
        }
        return MSCPD_NISCA_OK;
    }
    if ((tr->flags & TR_FLAG_DATA) == 0U || tr->ppc.size == 0U
        || tr->ppc.size > peer->config.maximum_frame_bytes) {
        return drop(peer, MSCPD_NISCA_DROP_DECODE, action, action_context);
    }
    distance = tr->message_sequence - peer->expected_receive_sequence;
    if (distance == 0U) {
        peer->receive_last_accepted = tr->message_sequence;
        deliver(peer, tr->message_sequence, tr->ppc, action, action_context);
        ++peer->expected_receive_sequence;
        drain_reorder(peer, action, action_context);
        request_ack(peer, (tr->flags & TR_FLAG_RSVP) != 0U, now_ms,
            action, action_context);
        return MSCPD_NISCA_OK;
    }
    if (distance >= UINT32_C(0x80000000)) {
        ++peer->counters.duplicates;
        request_ack(peer, true, now_ms, action, action_context);
        return drop(peer, MSCPD_NISCA_DROP_DUPLICATE, action, action_context);
    }
    if (distance >= peer->config.receive_cache) {
        return drop(peer, MSCPD_NISCA_DROP_TOO_FAR, action, action_context);
    }
    if (find_rx(peer, tr->message_sequence) != NULL) {
        ++peer->counters.duplicates;
        request_ack(peer, true, now_ms, action, action_context);
        return drop(peer, MSCPD_NISCA_DROP_DUPLICATE, action, action_context);
    }
    if (!store_reorder(peer, tr->message_sequence, tr->ppc)) {
        return drop(peer, MSCPD_NISCA_DROP_REORDER_FULL, action, action_context);
    }
    peer->receive_last_accepted = tr->message_sequence;
    request_ack(peer, (tr->flags & TR_FLAG_RSVP) != 0U, now_ms,
        action, action_context);
    return MSCPD_NISCA_OK;
}

static size_t copy_frame(void *context, uint32_t sequence, struct mscpd_mut_span output)
{
    const struct mscpd_span *source = context;
    (void)sequence;

    if (source->size > output.size) {
        return 0U;
    }
    memcpy(output.data, source->data, source->size);
    return source->size;
}

enum mscpd_nisca_status mscpd_nisca_peer_cache_transmit(
    struct mscpd_nisca_peer *peer,
    struct mscpd_span encoded_frame,
    uint64_t now_ms,
    uint32_t *sequence
)
{
    struct mscpd_span frame;

    if (peer == NULL || encoded_frame.data == NULL || encoded_frame.size == 0U
        || encoded_frame.size > peer->config.maximum_frame_bytes) {
        return MSCPD_NISCA_INVALID;
    }
    return mscpd_nisca_peer_build_transmit(peer, now_ms, copy_frame,
        &encoded_frame, &frame, sequence);
}

enum mscpd_nisca_status mscpd_nisca_peer_build_transmit(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_frame_builder build,
    void *context,
    struct mscpd_span *frame,
    uint32_t *sequence
)
{
    size_t index;

    if (peer == NULL || sequence == NULL || build == NULL || frame == NULL
        || !advance_time(peer, now_ms)) {
        return MSCPD_NISCA_INVALID;
    }
    if (peer->channel_state != MSCPD_NISCA_CHANNEL_OPEN) {
        return MSCPD_NISCA_BAD_STATE;
    }
    if (peer->tx_count >= peer->config.transmit_cache) {
        return MSCPD_NISCA_CAPACITY;
    }
    for (index = 0U; index < peer->config.transmit_cache; ++index) {
        if (!peer->tx[index].used) {
            struct mscpd_mut_span slot = {
                peer->tx[index].bytes, peer->config.maximum_frame_bytes
            };
            size_t length = build(context, peer->next_transmit_sequence, slot);

            if (length == 0U || length > slot.size) {
                return MSCPD_NISCA_INVALID;
            }
            peer->tx[index].used = true;
            peer->tx[index].sequence = peer->next_transmit_sequence;
            peer->tx[index].deadline_ms = deadline_after(now_ms,
                peer->config.retransmit_initial_ms);
            peer->tx[index].interval_ms = peer->config.retransmit_initial_ms;
            peer->tx[index].retransmits = 0U;
            peer->tx[index].length = length;
            *frame = (struct mscpd_span){slot.data, length};
            *sequence = peer->next_transmit_sequence;
            ++peer->next_transmit_sequence;
            ++peer->tx_count;
            ++peer->counters.tx_cached;
            if (peer->tx_count > peer->counters.tx_cache_high_water) {
                peer->counters.tx_cache_high_water = peer->tx_count;
            }
            return MSCPD_NISCA_OK;
        }
    }
    return MSCPD_NISCA_CAPACITY;
}

enum mscpd_nisca_status mscpd_nisca_peer_next_transmit_sequence(
    const struct mscpd_nisca_peer *peer,
    uint32_t *sequence
)
{
    if (peer == NULL || sequence == NULL) {
        return MSCPD_NISCA_INVALID;
    }
    if (peer->channel_state != MSCPD_NISCA_CHANNEL_OPEN) {
        return MSCPD_NISCA_BAD_STATE;
    }
    if (peer->tx_count >= peer->config.transmit_cache) {
        return MSCPD_NISCA_CAPACITY;
    }
    *sequence = peer->next_transmit_sequence;
    return MSCPD_NISCA_OK;
}

static bool retransmit_due(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *context
)
{
    size_t index;

    for (index = 0U; index < peer->config.transmit_cache; ++index) {
        struct tx_entry *entry = &peer->tx[index];

        if (!entry->used || now_ms < entry->deadline_ms) {
            continue;
        }
        if (entry->retransmits >= peer->config.maximum_retransmits) {
            close_channel(peer, MSCPD_NISCA_DROP_TIMEOUT, true, action, context);
            return true;
        }
        emit(peer, action, context, MSCPD_NISCA_ACTION_RETRANSMIT,
            MSCPD_NISCA_DROP_NONE, 0U, entry->sequence,
            (struct mscpd_span){entry->bytes, entry->length});
        reduce_transmit_window(peer);
        ++entry->retransmits;
        ++peer->counters.retransmitted;
        if (entry->interval_ms < peer->config.retransmit_maximum_ms) {
            uint32_t remaining = peer->config.retransmit_maximum_ms - entry->interval_ms;
            uint32_t increase = entry->interval_ms < remaining
                ? entry->interval_ms : remaining;
            entry->interval_ms += increase;
        }
        entry->deadline_ms = deadline_after(now_ms, entry->interval_ms);
    }
    return false;
}

enum mscpd_nisca_status mscpd_nisca_peer_tick(
    struct mscpd_nisca_peer *peer,
    uint64_t now_ms,
    mscpd_nisca_action_fn action,
    void *action_context
)
{
    if (peer == NULL || !advance_time(peer, now_ms)) {
        return MSCPD_NISCA_INVALID;
    }
    if (peer->channel_state == MSCPD_NISCA_CHANNEL_HELLO_DELAY
        && now_ms >= peer->state_deadline_ms) {
        peer->channel_state = MSCPD_NISCA_CHANNEL_START_SENT;
        peer->state_deadline_ms = deadline_after(now_ms, peer->config.handshake_timeout_ms);
        emit(peer, action, action_context, MSCPD_NISCA_ACTION_SEND_CC,
            MSCPD_NISCA_DROP_NONE, MSCPD_CC_START, 0U,
            (struct mscpd_span){NULL, 0U});
    } else if ((peer->channel_state == MSCPD_NISCA_CHANNEL_START_SENT
        || peer->channel_state == MSCPD_NISCA_CHANNEL_START_RECEIVED)
        && now_ms >= peer->state_deadline_ms) {
        close_channel(peer, MSCPD_NISCA_DROP_TIMEOUT, true, action, action_context);
        return MSCPD_NISCA_OK;
    }
    if (peer->channel_state == MSCPD_NISCA_CHANNEL_OPEN) {
        if (now_ms >= peer->listen_deadline_ms) {
            close_channel(peer, MSCPD_NISCA_DROP_TIMEOUT, true, action, action_context);
            return MSCPD_NISCA_OK;
        }
        if (peer->ack_pending && now_ms >= peer->ack_deadline_ms) {
            peer->ack_pending = false;
            request_ack(peer, true, now_ms, action, action_context);
        }
        (void)retransmit_due(peer, now_ms, action, action_context);
    }
    return MSCPD_NISCA_OK;
}

enum mscpd_nisca_channel_state mscpd_nisca_peer_channel_state(
    const struct mscpd_nisca_peer *peer
)
{
    return peer == NULL ? MSCPD_NISCA_CHANNEL_CLOSED : peer->channel_state;
}

bool mscpd_nisca_peer_rebind_remote_ethernet(
    struct mscpd_nisca_peer *peer,
    const uint8_t address[6]
)
{
    if (peer == NULL || !address_unicast(address)
        || memcmp(address, peer->config.local_ethernet, 6U) == 0) {
        return false;
    }
    memcpy(peer->config.remote_ethernet, address, 6U);
    return true;
}

uint16_t mscpd_nisca_peer_remote_channel_sequence(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->remote_channel_sequence;
}

uint32_t mscpd_nisca_peer_receive_acknowledgement(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->expected_receive_sequence - 1U;
}

uint32_t mscpd_nisca_peer_receive_last_accepted(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->receive_last_accepted;
}

size_t mscpd_nisca_peer_tx_cached(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->tx_count;
}

size_t mscpd_nisca_peer_rx_cached(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->rx_count;
}

size_t mscpd_nisca_peer_transmit_window(const struct mscpd_nisca_peer *peer)
{
    return peer == NULL ? 0U : peer->transmit_window;
}

size_t mscpd_nisca_peer_maximum_transmit_window(
    const struct mscpd_nisca_peer *peer
)
{
    return peer == NULL ? 0U : peer->maximum_transmit_window;
}

void mscpd_nisca_peer_get_counters(
    const struct mscpd_nisca_peer *peer,
    struct mscpd_nisca_counters *result
)
{
    if (peer != NULL && result != NULL) {
        *result = peer->counters;
    }
}

const char *mscpd_nisca_action_name(enum mscpd_nisca_action_type type)
{
    static const char *const names[] = {
        "DROP", "SEND_CC", "SEND_ACK", "RETRANSMIT", "TRANSMIT_ACKED",
        "DELIVER_PPC", "CHANNEL_OPENED", "CHANNEL_CLOSED"
    };

    if ((unsigned int)type >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[type];
}

const char *mscpd_nisca_drop_reason_name(enum mscpd_nisca_drop_reason reason)
{
    static const char *const names[] = {
        "NONE", "DECODE", "OUTGOING", "GROUP", "SOURCE", "DESTINATION",
        "MULTICAST_TYPE", "AUTHORIZATION", "STATE", "EPOCH", "DUPLICATE",
        "REORDER_FULL", "TOO_FAR", "ACK_RANGE", "TIMEOUT", "UPPER_LAYER"
    };

    if ((unsigned int)reason >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[reason];
}
