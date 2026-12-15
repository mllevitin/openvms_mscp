/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/net/packet.h"
#include "mscpd/nisca/transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <linux/if_packet.h>
#endif

#ifndef MSCPD_FIXTURE_DIR
#define MSCPD_FIXTURE_DIR "tests/fixtures"
#endif

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #condition); \
    } \
} while (false)

struct action_log {
    unsigned int counts[MSCPD_NISCA_ACTION_CHANNEL_CLOSED + 1U];
    enum mscpd_nisca_action_type last_type;
    enum mscpd_nisca_drop_reason last_reason;
    uint8_t last_cc_type;
    uint32_t sequences[128];
    size_t sequence_count;
};

static void record_action(void *context, const struct mscpd_nisca_action *action)
{
    struct action_log *log = context;

    if ((unsigned int)action->type < sizeof(log->counts) / sizeof(log->counts[0])) {
        ++log->counts[action->type];
    }
    log->last_type = action->type;
    log->last_reason = action->reason;
    log->last_cc_type = action->cc_type;
    if (log->sequence_count < sizeof(log->sequences) / sizeof(log->sequences[0])) {
        log->sequences[log->sequence_count++] = action->sequence;
    }
}

static struct mscpd_nisca_config test_config(void)
{
    struct mscpd_nisca_config config;

    memset(&config, 0, sizeof(config));
    config.group = 42U;
    memcpy(config.local_ethernet, "\x02\x00\x00\x00\x00\x10", 6U);
    memcpy(config.remote_ethernet, "\x02\x00\x00\x00\x00\x20", 6U);
    memcpy(config.local_system_id, "\x02\x00\x00\x00\x00\x12", 6U);
    memcpy(config.remote_system_id, "\x02\x00\x00\x00\x00\x22", 6U);
    config.authorization_required = true;
    memcpy(config.authorization, "TESTAUTH", 8U);
    config.local_channel_sequence = 7U;
    config.initial_transmit_sequence = 100U;
    config.initial_receive_sequence = 200U;
    config.transmit_cache = 4U;
    config.receive_cache = 4U;
    config.maximum_retransmits = 2U;
    config.hello_delay_ms = 10U;
    config.handshake_timeout_ms = 5000U;
    config.listen_timeout_ms = 8000U;
    config.delayed_ack_ms = 100U;
    config.retransmit_initial_ms = 2000U;
    config.retransmit_maximum_ms = 3000U;
    config.maximum_frame_bytes = 2048U;
    return config;
}

static struct mscpd_nisca_cc15 cc_value(uint8_t type, uint16_t channel)
{
    struct mscpd_nisca_cc15 cc;

    memset(&cc, 0, sizeof(cc));
    cc.type = type;
    cc.flags = 0x90U;
    cc.minor = 5U;
    cc.major = 1U;
    cc.eco = 0U;
    cc.channel_sequence = channel;
    cc.pipe_quota = 4U;
    cc.receive_cache = 4U;
    memcpy(cc.authorization, "TESTAUTH", 8U);
    return cc;
}

static struct mscpd_nisca_peer *open_initiator(
    const struct mscpd_nisca_config *config,
    uint64_t base,
    struct action_log *log
)
{
    struct mscpd_nisca_peer *peer = NULL;
    struct mscpd_nisca_cc15 hello = cc_value(MSCPD_CC_HELLO, 19U);
    struct mscpd_nisca_cc15 verification = cc_value(MSCPD_CC_VERF, 19U);

    CHECK(mscpd_nisca_peer_create(config, &peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_on_cc(peer, &hello, base, record_action, log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_HELLO_DELAY);
    CHECK(mscpd_nisca_peer_tick(peer, base + config->hello_delay_ms,
        record_action, log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_START_SENT);
    CHECK(log->last_type == MSCPD_NISCA_ACTION_SEND_CC);
    CHECK(log->last_cc_type == MSCPD_CC_START);
    CHECK(mscpd_nisca_peer_on_cc(peer, &verification,
        base + config->hello_delay_ms + 1U, record_action, log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    CHECK(mscpd_nisca_peer_transmit_window(peer) == 1U);
    CHECK(mscpd_nisca_peer_maximum_transmit_window(peer) == 4U);
    return peer;
}

static void test_configuration_and_packet_modes(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_packet_config packet_config;
    struct mscpd_packet *packet = NULL;
    struct mscpd_packet_counters counters;
    uint8_t multicast[6];
    static const uint8_t remote_a[6] = {0x02U, 0U, 0U, 0U, 0U, 2U};
    static const uint8_t remote_b[6] = {0x02U, 0U, 0U, 0U, 0U, 3U};
    uint8_t byte = 0U;

    CHECK(mscpd_nisca_config_valid(&config));
    config.receive_cache = 32U;
    CHECK(!mscpd_nisca_config_valid(&config));
    config = test_config();
    config.group = 0U;
    CHECK(!mscpd_nisca_config_valid(&config));
    mscpd_nisca_group_address(42U, multicast);
    CHECK(memcmp(multicast, "\xab\x00\x04\x01\x2a\x01", 6U) == 0);
#ifdef __linux__
    CHECK(mscpd_packet_type_is_outgoing((unsigned short)PACKET_OUTGOING));
    CHECK(!mscpd_packet_type_is_outgoing((unsigned short)PACKET_HOST));
#endif

    memset(&packet_config, 0, sizeof(packet_config));
    packet_config.mode = MSCPD_PACKET_OFFLINE;
    CHECK(mscpd_packet_open(&packet_config, &packet) == MSCPD_PACKET_OK);
    CHECK(mscpd_packet_fd(packet) == -1);
    CHECK(!mscpd_packet_local_address(packet, multicast));
    CHECK(mscpd_packet_send(packet, &byte, 1U) == MSCPD_PACKET_DISABLED);
    memset(&counters, 0, sizeof(counters));
    mscpd_packet_get_counters(packet, &counters);
    CHECK(counters.send_blocked == 1U && counters.sent == 0U);
    mscpd_packet_close(packet);
    packet = NULL;

    memset(&packet_config, 0, sizeof(packet_config));
    packet_config.mode = MSCPD_PACKET_ACTIVE;
    packet_config.interface_name = "definitely-not-opened";
    packet_config.receive_buffer_bytes = UINT32_C(65536);
    memcpy(packet_config.multicast_address, multicast, 6U);
    CHECK(mscpd_packet_open(&packet_config, &packet) == MSCPD_PACKET_BAD_CONFIG);
    CHECK(packet == NULL);

    memcpy(packet_config.allowed_remote_addresses[0], remote_a, 6U);
    memcpy(packet_config.allowed_remote_addresses[1], remote_b, 6U);
    packet_config.allowed_remote_count = 2U;
    packet_config.interface_name = "no-such-if";
    packet_config.active_identity_complete = true;
    packet_config.active_confirmed = true;
    CHECK(mscpd_packet_config_valid(&packet_config));
    memcpy(packet_config.allowed_remote_addresses[1], remote_a, 6U);
    CHECK(!mscpd_packet_config_valid(&packet_config));
    memcpy(packet_config.allowed_remote_addresses[1], remote_b, 6U);
    packet_config.allowed_remote_count = MSCPD_PACKET_MAX_REMOTE_ADDRESSES + 1U;
    CHECK(!mscpd_packet_config_valid(&packet_config));
    packet_config.allowed_remote_count = 0U;
    CHECK(!mscpd_packet_config_valid(&packet_config));
    packet_config.dynamic_remote_registration = true;
    CHECK(mscpd_packet_config_valid(&packet_config));
}

static void test_channel_handshakes_and_timeouts(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer = NULL;
    struct action_log log;
    struct mscpd_nisca_cc15 start = cc_value(MSCPD_CC_START, 23U);
    struct mscpd_nisca_cc15 ack = cc_value(MSCPD_CC_VACK, 23U);
    struct mscpd_nisca_cc15 bad = cc_value(MSCPD_CC_START, 23U);
    struct mscpd_nisca_counters counters;
    struct mscpd_nisca_cc15 size_probe = cc_value(MSCPD_CC_VERF, 23U);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    bad.authorization[0] ^= 1U;
    CHECK(mscpd_nisca_peer_on_cc(peer, &bad, 1U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_AUTHORIZATION);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(mscpd_nisca_peer_on_cc(peer, &start, 2U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_START_RECEIVED);
    CHECK(log.last_cc_type == MSCPD_CC_VERF);
    CHECK(mscpd_nisca_peer_on_cc(peer, &ack, 3U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    CHECK(log.counts[MSCPD_NISCA_ACTION_CHANNEL_OPENED] == 1U);
    size_probe.size_probe_pad_length = 1380U;
    CHECK(mscpd_nisca_peer_on_cc(peer, &size_probe, 4U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.last_cc_type == MSCPD_CC_VACK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    memset(&counters, 0, sizeof(counters));
    mscpd_nisca_peer_get_counters(peer, &counters);
    CHECK(counters.size_probes_received == 1U);
    CHECK(mscpd_nisca_peer_tick(peer, 8004U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_TIMEOUT);
    memset(&counters, 0, sizeof(counters));
    mscpd_nisca_peer_get_counters(peer, &counters);
    CHECK(counters.channel_opens == 1U && counters.timeout_closes == 1U);
    mscpd_nisca_peer_destroy(peer);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    {
        struct mscpd_nisca_cc15 hello = cc_value(MSCPD_CC_HELLO, 19U);

        CHECK(mscpd_nisca_peer_on_cc(peer, &hello, 20U, record_action, &log)
            == MSCPD_NISCA_OK);
    }
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_HELLO_DELAY);
    CHECK(mscpd_nisca_peer_on_cc(peer, &start, 21U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_START_RECEIVED);
    CHECK(log.counts[MSCPD_NISCA_ACTION_CHANNEL_CLOSED] == 0U);
    CHECK(log.last_type == MSCPD_NISCA_ACTION_SEND_CC);
    CHECK(log.last_cc_type == MSCPD_CC_VERF);
    CHECK(mscpd_nisca_peer_on_cc(peer, &ack, 22U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    CHECK(mscpd_nisca_peer_close(peer, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(log.last_type == MSCPD_NISCA_ACTION_CHANNEL_CLOSED);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_UPPER_LAYER);
    CHECK(mscpd_nisca_peer_close(peer, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_CHANNEL_CLOSED] == 1U);
    mscpd_nisca_peer_destroy(peer);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    {
        struct mscpd_nisca_cc15 hello = cc_value(MSCPD_CC_HELLO, 1U);
        CHECK(mscpd_nisca_peer_on_cc(peer, &hello, 100U, record_action, &log)
            == MSCPD_NISCA_OK);
    }
    CHECK(mscpd_nisca_peer_tick(peer, 110U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tick(peer, 5110U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    mscpd_nisca_peer_destroy(peer);
}

static void test_clock_monotonicity_and_saturation(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct mscpd_nisca_cc15 hello = cc_value(MSCPD_CC_HELLO, 19U);
    struct action_log log;

    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, 100U, &log);
    CHECK(mscpd_nisca_peer_tick(peer, 110U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    CHECK(mscpd_nisca_peer_tick(peer, 111U, record_action, &log)
        == MSCPD_NISCA_OK);
    mscpd_nisca_peer_destroy(peer);

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_on_cc(peer, &hello, UINT64_MAX - 5U,
        record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tick(peer, UINT64_MAX - 1U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer)
        == MSCPD_NISCA_CHANNEL_HELLO_DELAY);
    CHECK(mscpd_nisca_peer_tick(peer, UINT64_MAX, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer)
        == MSCPD_NISCA_CHANNEL_START_SENT);
    CHECK(mscpd_nisca_peer_tick(peer, UINT64_MAX, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer)
        == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_TIMEOUT);
    mscpd_nisca_peer_destroy(peer);
}

static struct mscpd_nisca_tr15 data_tr(
    uint32_t sequence,
    uint16_t local_channel,
    const uint8_t *bytes,
    size_t length
)
{
    struct mscpd_nisca_tr15 tr;

    memset(&tr, 0, sizeof(tr));
    tr.flags = 0x43U;
    tr.remote_channel_sequence = local_channel;
    tr.ack_compat = 0U;
    tr.sequence_compat = (uint16_t)sequence;
    tr.ack_sequence = 0U;
    tr.message_sequence = sequence;
    tr.last_accepted = sequence + 31U;
    tr.flags_extension = 1U;
    tr.ppc.data = bytes;
    tr.ppc.size = length;
    return tr;
}

static void test_reorder_duplicate_wrap_and_ack(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct action_log log;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_nisca_counters counters;
    const uint8_t first[] = {2U, 0U, 0U};
    const uint8_t second[] = {2U, 1U, 0U};
    uint64_t base = 1000U;

    config.initial_receive_sequence = UINT32_MAX;
    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, base, &log);
    memset(&log, 0, sizeof(log));
    tr = data_tr(0U, config.local_channel_sequence, second, sizeof(second));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 20U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_rx_cached(peer) == 1U);
    CHECK(log.counts[MSCPD_NISCA_ACTION_DELIVER_PPC] == 0U);
    tr = data_tr(UINT32_MAX, config.local_channel_sequence, first, sizeof(first));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 21U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_rx_cached(peer) == 0U);
    CHECK(log.counts[MSCPD_NISCA_ACTION_DELIVER_PPC] == 2U);
    CHECK(mscpd_nisca_peer_receive_acknowledgement(peer) == 0U);
    CHECK(mscpd_nisca_peer_receive_last_accepted(peer) == UINT32_MAX);
    tr = data_tr(0U, config.local_channel_sequence, second, sizeof(second));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 22U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.counts[MSCPD_NISCA_ACTION_DELIVER_PPC] == 2U);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_DUPLICATE);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 1U);
    CHECK(mscpd_nisca_peer_tick(peer, base + 121U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 1U);
    memset(&counters, 0, sizeof(counters));
    mscpd_nisca_peer_get_counters(peer, &counters);
    CHECK(counters.ppc_delivered == 2U);
    CHECK(counters.duplicates == 1U);
    CHECK(counters.reordered == 1U && counters.reorder_high_water == 1U);
    mscpd_nisca_peer_destroy(peer);
}

static void test_delayed_ack_epoch_window_and_bye(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct action_log log;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_nisca_cc15 bye = cc_value(MSCPD_CC_BYE, 19U);
    const uint8_t ppc[] = {2U, 0U, 0U};
    uint64_t base = 3000U;

    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, base, &log);
    memset(&log, 0, sizeof(log));
    tr = data_tr(config.initial_receive_sequence,
        config.local_channel_sequence, ppc, sizeof(ppc));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 20U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 0U);
    CHECK(mscpd_nisca_peer_tick(peer, base + 119U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 0U);
    CHECK(mscpd_nisca_peer_tick(peer, base + 120U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 1U);

    tr = data_tr(config.initial_receive_sequence + 1U,
        (uint16_t)(config.local_channel_sequence + 1U), ppc, sizeof(ppc));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 121U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_EPOCH);
    tr = data_tr(config.initial_receive_sequence + 1U + config.receive_cache,
        config.local_channel_sequence, ppc, sizeof(ppc));
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 122U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_TOO_FAR);
    CHECK(mscpd_nisca_peer_rx_cached(peer) == 0U);

    CHECK(mscpd_nisca_peer_on_cc(peer, &bye, base + 123U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    mscpd_nisca_peer_destroy(peer);
}

static void test_unsequenced_ppd_delivery(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct action_log log;
    struct mscpd_nisca_tr15 tr;
    const uint8_t ppd[] = {0U, 2U, 0U, 0U, 0U};
    uint64_t base = 4000U;

    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, base, &log);
    CHECK(mscpd_nisca_peer_remote_channel_sequence(peer) == 19U);
    memset(&log, 0, sizeof(log));
    memset(&tr, 0, sizeof(tr));
    tr.flags = 0x41U;
    tr.remote_channel_sequence = config.local_channel_sequence;
    tr.sequence_compat = 1U;
    tr.message_sequence = 1U;
    tr.flags_extension = 1U;
    tr.ppc.data = ppd;
    tr.ppc.size = sizeof(ppd);
    CHECK(mscpd_nisca_peer_on_tr(peer, &tr, base + 20U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_DELIVER_PPC] == 1U);
    CHECK(log.counts[MSCPD_NISCA_ACTION_SEND_ACK] == 0U);
    mscpd_nisca_peer_destroy(peer);
}

static size_t build_test_frame(void *context, uint32_t sequence, struct mscpd_mut_span output)
{
    size_t *length = context;
    output.data[0] = (uint8_t)sequence;
    return *length;
}

static void test_transmit_builder(void)
{
    struct mscpd_nisca_config config = test_config();
    struct action_log log = {0};
    struct mscpd_nisca_peer *peer = open_initiator(&config, 5000U, &log);
    struct mscpd_span frame;
    uint32_t sequence;
    size_t length = 0U;

    CHECK(mscpd_nisca_peer_build_transmit(peer, 5020U, build_test_frame, &length,
        &frame, &sequence) == MSCPD_NISCA_INVALID);
    length = config.maximum_frame_bytes + 1U;
    CHECK(mscpd_nisca_peer_build_transmit(peer, 5020U, build_test_frame, &length,
        &frame, &sequence) == MSCPD_NISCA_INVALID);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 0U);
    length = 1U;
    for (size_t i = 0U; i < config.transmit_cache; ++i) {
        CHECK(mscpd_nisca_peer_build_transmit(peer, 5020U, build_test_frame, &length,
            &frame, &sequence) == MSCPD_NISCA_OK);
        CHECK(sequence == config.initial_transmit_sequence + i);
        CHECK(frame.size == 1U && frame.data[0] == (uint8_t)sequence);
    }
    CHECK(mscpd_nisca_peer_build_transmit(peer, 5020U, build_test_frame, &length,
        &frame, &sequence) == MSCPD_NISCA_CAPACITY);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == config.transmit_cache);
    CHECK(mscpd_nisca_peer_close(peer, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 0U);
    mscpd_nisca_peer_destroy(peer);
}

static void test_transmit_cache_retransmit_and_ack_wrap(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct action_log log;
    struct mscpd_nisca_counters counters;
    const uint8_t frame[] = {0xabU, 0U, 4U, 1U, 42U, 1U};
    uint32_t sequence;
    struct mscpd_nisca_tr15 acknowledgement;
    uint64_t base = 5000U;

    config.initial_transmit_sequence = UINT32_MAX;
    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, base, &log);
    CHECK(mscpd_nisca_peer_next_transmit_sequence(peer, &sequence)
        == MSCPD_NISCA_OK);
    CHECK(sequence == UINT32_MAX);
    CHECK(mscpd_nisca_peer_cache_transmit(peer,
        (struct mscpd_span){frame, sizeof(frame)}, base + 20U, &sequence)
        == MSCPD_NISCA_OK);
    CHECK(sequence == UINT32_MAX);
    CHECK(mscpd_nisca_peer_cache_transmit(peer,
        (struct mscpd_span){frame, sizeof(frame)}, base + 21U, &sequence)
        == MSCPD_NISCA_OK);
    CHECK(sequence == 0U && mscpd_nisca_peer_tx_cached(peer) == 2U);

    memset(&acknowledgement, 0, sizeof(acknowledgement));
    acknowledgement.flags = 0x48U;
    acknowledgement.remote_channel_sequence = config.local_channel_sequence;
    acknowledgement.ack_compat = UINT16_MAX;
    acknowledgement.ack_sequence = UINT32_MAX;
    acknowledgement.flags_extension = 1U;
    CHECK(mscpd_nisca_peer_on_tr(peer, &acknowledgement,
        base + 22U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 1U);
    CHECK(mscpd_nisca_peer_transmit_window(peer) == 2U);

    CHECK(mscpd_nisca_peer_cache_transmit(peer,
        (struct mscpd_span){frame, sizeof(frame)}, base + 23U, &sequence)
        == MSCPD_NISCA_OK);
    CHECK(sequence == 1U && mscpd_nisca_peer_tx_cached(peer) == 2U);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_tick(peer, base + 2023U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_RETRANSMIT] == 2U);
    CHECK(mscpd_nisca_peer_transmit_window(peer) == 1U);

    CHECK(log.counts[MSCPD_NISCA_ACTION_TRANSMIT_ACKED] == 0U);
    acknowledgement.ack_compat = 0U;
    acknowledgement.ack_sequence = 0U;
    CHECK(mscpd_nisca_peer_on_tr(peer, &acknowledgement,
        base + 2024U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 1U);
    CHECK(log.counts[MSCPD_NISCA_ACTION_TRANSMIT_ACKED] == 1U);
    acknowledgement.ack_compat = 1U;
    acknowledgement.ack_sequence = 1U;
    CHECK(mscpd_nisca_peer_on_tr(peer, &acknowledgement,
        base + 2025U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 0U);
    CHECK(log.counts[MSCPD_NISCA_ACTION_TRANSMIT_ACKED] == 2U);
    memset(&counters, 0, sizeof(counters));
    mscpd_nisca_peer_get_counters(peer, &counters);
    CHECK(counters.transmit_window_reductions == 1U);
    CHECK(counters.transmit_window_high_water >= 2U);
    mscpd_nisca_peer_destroy(peer);
}

static void test_retry_limit_closes_channel(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer;
    struct action_log log;
    const uint8_t frame[] = {1U, 2U, 3U};
    uint32_t sequence;
    uint64_t base = 10000U;

    config.listen_timeout_ms = 20000U;
    memset(&log, 0, sizeof(log));
    peer = open_initiator(&config, base, &log);
    CHECK(mscpd_nisca_peer_cache_transmit(peer,
        (struct mscpd_span){frame, sizeof(frame)}, base + 20U, &sequence)
        == MSCPD_NISCA_OK);
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_tick(peer, base + 2020U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tick(peer, base + 5020U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(log.counts[MSCPD_NISCA_ACTION_RETRANSMIT] == 2U);
    CHECK(mscpd_nisca_peer_tick(peer, base + 8020U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(log.counts[MSCPD_NISCA_ACTION_CHANNEL_CLOSED] == 1U);
    CHECK(mscpd_nisca_peer_tx_cached(peer) == 0U);
    mscpd_nisca_peer_destroy(peer);
}

static bool read_hex_fixture(const char *path, uint8_t *output, size_t capacity, size_t *length)
{
    FILE *file = fopen(path, "rb");
    bool valid;
    int high = -1;
    int character;

    if (file == NULL) {
        return false;
    }
    *length = 0U;
    while ((character = fgetc(file)) != EOF) {
        int value;

        if (character == ' ' || character == '\n' || character == '\r'
            || character == '\t') {
            continue;
        }
        if (character >= '0' && character <= '9') {
            value = character - '0';
        } else if (character >= 'a' && character <= 'f') {
            value = character - 'a' + 10;
        } else if (character >= 'A' && character <= 'F') {
            value = character - 'A' + 10;
        } else {
            (void)fclose(file);
            return false;
        }
        if (high < 0) {
            high = value;
        } else {
            if (*length >= capacity) {
                (void)fclose(file);
                return false;
            }
            output[(*length)++] = (uint8_t)((unsigned int)high << 4U
                | (unsigned int)value);
            high = -1;
        }
    }
    valid = high < 0 && ferror(file) == 0;
    if (fclose(file) != 0) {
        valid = false;
    }
    if (!valid) {
        return false;
    }
    return true;
}

static void test_synthetic_hello_admission(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer = NULL;
    struct action_log log;
    uint8_t frame[2048];
    size_t length = 0U;
    char path[1024];

    CHECK(snprintf(path, sizeof(path), "%s/%s", MSCPD_FIXTURE_DIR,
        "synthetic-nisca-hello.hex") > 0);
    CHECK(read_hex_fixture(path, frame, sizeof(frame), &length));
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_receive_frame(peer,
        (struct mscpd_span){frame, length}, false, 1U, record_action, &log)
        == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_HELLO_DELAY);
    CHECK(mscpd_nisca_peer_receive_frame(peer,
        (struct mscpd_span){frame, length}, true, 2U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_OUTGOING);
    frame[22] = 43U;
    CHECK(mscpd_nisca_peer_receive_frame(peer,
        (struct mscpd_span){frame, length}, false, 3U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_GROUP);
    mscpd_nisca_peer_destroy(peer);
}

static void test_remote_ethernet_rebind(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer = NULL;
    struct action_log log = {0};
    uint8_t frame[2048];
    size_t length = 0U;
    char path[1024];
    static const uint8_t replacement[6] = {0x02U, 0U, 0U, 0U, 0U, 0x21U};
    static const uint8_t multicast[6] = {0xabU, 0U, 4U, 1U, 42U, 1U};

    CHECK(snprintf(path, sizeof(path), "%s/%s", MSCPD_FIXTURE_DIR,
        "synthetic-nisca-hello.hex") > 0);
    CHECK(read_hex_fixture(path, frame, sizeof(frame), &length));
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    CHECK(!mscpd_nisca_peer_rebind_remote_ethernet(NULL, replacement));
    CHECK(!mscpd_nisca_peer_rebind_remote_ethernet(peer, multicast));
    CHECK(!mscpd_nisca_peer_rebind_remote_ethernet(peer,
        config.local_ethernet));
    CHECK(mscpd_nisca_peer_rebind_remote_ethernet(peer, replacement));
    CHECK(mscpd_nisca_peer_receive_frame(peer,
        (struct mscpd_span){frame, length}, false, 1U, record_action, &log)
        == MSCPD_NISCA_INVALID);
    CHECK(log.last_reason == MSCPD_NISCA_DROP_SOURCE);
    memcpy(frame + 6U, replacement, sizeof(replacement));
    CHECK(mscpd_nisca_peer_receive_frame(peer,
        (struct mscpd_span){frame, length}, false, 2U, record_action, &log)
        == MSCPD_NISCA_OK);
    mscpd_nisca_peer_destroy(peer);
}

static void test_cc16_common_prefix_peer(void)
{
    struct mscpd_nisca_config config = test_config();
    struct mscpd_nisca_peer *peer = NULL;
    struct action_log log = {0};
    struct mscpd_nisca_cc15 cc = cc_value(MSCPD_CC_HELLO, 19U);

    cc.minor = 6U;
    CHECK(mscpd_nisca_peer_create(&config, &peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_on_cc(peer, &cc, 1U, record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tick(peer, 1U + config.hello_delay_ms,
        record_action, &log) == MSCPD_NISCA_OK);
    cc.type = MSCPD_CC_VERF;
    CHECK(mscpd_nisca_peer_on_cc(peer, &cc, 2U + config.hello_delay_ms,
        record_action, &log) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer) == MSCPD_NISCA_CHANNEL_OPEN);
    mscpd_nisca_peer_destroy(peer);
}

int main(void)
{
    test_configuration_and_packet_modes();
    test_channel_handshakes_and_timeouts();
    test_clock_monotonicity_and_saturation();
    test_reorder_duplicate_wrap_and_ack();
    test_delayed_ack_epoch_window_and_bye();
    test_unsequenced_ppd_delivery();
    test_transmit_builder();
    test_transmit_cache_retransmit_and_ack_wrap();
    test_retry_limit_closes_channel();
    test_synthetic_hello_admission();
    test_remote_ethernet_rebind();
    test_cc16_common_prefix_peer();
    (void)printf("NISCA transport checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
