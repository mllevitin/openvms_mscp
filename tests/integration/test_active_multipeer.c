/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Offline reactor integration with a captured transport and disposable file images. */
int mscpd_active_main_entry(int argc, char **argv);
#define main mscpd_active_main_entry
#include "../../src/net/active_main.c"
#undef main

#include <stdio.h>

#ifndef ENOMEDIUM
#define ENOMEDIUM ENXIO /* Linux-only errno; the value is only carried here. */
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

#define CAPTURED_MAX 128U

static struct {
    uint8_t bytes[ACTIVE_FRAME_BYTES];
    size_t size;
} captured[CAPTURED_MAX];
static size_t captured_count;
static enum mscpd_packet_status injected_send_status;
static size_t injected_sends;
static size_t allowed_remote_count;
static size_t rebound_remote_count;
static uint8_t allowed_remotes[MSCPD_PACKET_MAX_REMOTE_ADDRESSES]
    [MSCPD_PACKET_ADDRESS_SIZE];

enum mscpd_packet_status __wrap_mscpd_packet_send(
    struct mscpd_packet *packet,
    const uint8_t *frame,
    size_t length
);
enum mscpd_packet_status __wrap_mscpd_packet_send(
    struct mscpd_packet *packet,
    const uint8_t *frame,
    size_t length
)
{
    (void)packet;
    if (frame == NULL || length > ACTIVE_FRAME_BYTES
        || captured_count >= CAPTURED_MAX) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (injected_send_status != MSCPD_PACKET_OK) {
        ++injected_sends;
        return injected_send_status;
    }
    memcpy(captured[captured_count].bytes, frame, length);
    captured[captured_count].size = length;
    ++captured_count;
    return MSCPD_PACKET_OK;
}

enum mscpd_packet_status __wrap_mscpd_packet_allow_remote(
    struct mscpd_packet *packet,
    const uint8_t address[MSCPD_PACKET_ADDRESS_SIZE]
);
enum mscpd_packet_status __wrap_mscpd_packet_allow_remote(
    struct mscpd_packet *packet,
    const uint8_t address[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    (void)packet;
    if (address == NULL || (address[0] & UINT8_C(1)) != 0U) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    for (size_t index = 0U; index < allowed_remote_count; ++index) {
        if (memcmp(allowed_remotes[index], address,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            return MSCPD_PACKET_OK;
        }
    }
    if (allowed_remote_count >= MSCPD_PACKET_MAX_REMOTE_ADDRESSES) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memcpy(allowed_remotes[allowed_remote_count], address,
        MSCPD_PACKET_ADDRESS_SIZE);
    ++allowed_remote_count;
    return MSCPD_PACKET_OK;
}

enum mscpd_packet_status __wrap_mscpd_packet_rebind_remote(
    struct mscpd_packet *packet,
    const uint8_t previous[MSCPD_PACKET_ADDRESS_SIZE],
    const uint8_t replacement[MSCPD_PACKET_ADDRESS_SIZE]
);
enum mscpd_packet_status __wrap_mscpd_packet_rebind_remote(
    struct mscpd_packet *packet,
    const uint8_t previous[MSCPD_PACKET_ADDRESS_SIZE],
    const uint8_t replacement[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    size_t previous_index = MSCPD_PACKET_MAX_REMOTE_ADDRESSES;

    (void)packet;
    if (previous == NULL || replacement == NULL
        || (replacement[0] & UINT8_C(1)) != 0U) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    for (size_t index = 0U; index < allowed_remote_count; ++index) {
        if (memcmp(allowed_remotes[index], previous,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            previous_index = index;
        }
        if (memcmp(allowed_remotes[index], replacement,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            return index == previous_index
                ? MSCPD_PACKET_OK : MSCPD_PACKET_BAD_CONFIG;
        }
    }
    if (previous_index == MSCPD_PACKET_MAX_REMOTE_ADDRESSES) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memcpy(allowed_remotes[previous_index], replacement,
        MSCPD_PACKET_ADDRESS_SIZE);
    ++rebound_remote_count;
    return MSCPD_PACKET_OK;
}

static struct mscpd_nisca_cc15 remote_cc(
    const struct active_runtime *runtime,
    uint8_t type,
    uint16_t channel
)
{
    struct mscpd_nisca_cc15 value;

    memset(&value, 0, sizeof(value));
    value.type = type;
    value.flags = 0x90U;
    value.minor = 5U;
    value.major = 1U;
    value.channel_sequence = channel;
    memcpy(value.authorization, runtime->authorization,
        sizeof(value.authorization));
    return value;
}

static void open_nisca_with_quota(struct active_peer *active_peer, uint64_t base, uint8_t quota)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_nisca_cc15 hello = remote_cc(runtime, MSCPD_CC_HELLO, 0U);
    struct mscpd_nisca_cc15 verf = remote_cc(runtime, MSCPD_CC_VERF,
        (uint16_t)(100U + active_peer->index));
    uint64_t tick = base + active_peer->transport_config.hello_delay_ms;

    hello.pipe_quota = verf.pipe_quota = quota;
    runtime->now_ms = base;
    CHECK(mscpd_nisca_peer_on_cc(active_peer->peer, &hello, base,
        process_action, active_peer) == MSCPD_NISCA_OK);
    runtime->now_ms = tick;
    CHECK(mscpd_nisca_peer_tick(active_peer->peer, tick,
        process_action, active_peer) == MSCPD_NISCA_OK);
    runtime->now_ms = tick + 1U;
    CHECK(mscpd_nisca_peer_on_cc(active_peer->peer, &verf, tick + 1U,
        process_action, active_peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(active_peer->peer)
        == MSCPD_NISCA_CHANNEL_OPEN);
    CHECK(active_peer->channel_opened);
    CHECK(active_peer->mscp_host_attached == runtime->options.mscp_enabled);
}

static void open_nisca(struct active_peer *active_peer, uint64_t base)
{
    open_nisca_with_quota(active_peer, base, 0U);
}

static void acknowledge_with(
    struct active_peer *active_peer, mscpd_nisca_action_fn action
)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_nisca_tr15 acknowledgement;
    uint32_t next_sequence;

    if (mscpd_nisca_peer_tx_cached(active_peer->peer) == 0U) {
        return;
    }
    CHECK(mscpd_nisca_peer_next_transmit_sequence(active_peer->peer,
        &next_sequence) == MSCPD_NISCA_OK);
    memset(&acknowledgement, 0, sizeof(acknowledgement));
    acknowledgement.flags = 0x48U;
    acknowledgement.remote_channel_sequence =
        active_peer->transport_config.local_channel_sequence;
    acknowledgement.ack_compat = (uint16_t)(next_sequence - 1U);
    acknowledgement.ack_sequence = next_sequence - 1U;
    acknowledgement.flags_extension = 1U;
    ++runtime->now_ms;
    CHECK(mscpd_nisca_peer_on_tr(active_peer->peer, &acknowledgement,
        runtime->now_ms, action, active_peer) == MSCPD_NISCA_OK);
}

static void acknowledge_transmitted(struct active_peer *active_peer)
{
    acknowledge_with(active_peer, process_action);
}

static void acknowledge_all_transmitted(struct active_peer *peer)
{
    /* Acknowledging one window may immediately send the next window. */
    for (size_t i = 0U; i < ACTIVE_IO_SLOTS + MSCPD_TMSCP_TARGET_MAX_COMMANDS
            && mscpd_nisca_peer_tx_cached(peer->peer) != 0U; ++i) {
        acknowledge_transmitted(peer);
    }
    CHECK(mscpd_nisca_peer_tx_cached(peer->peer) == 0U);
}

static void receive_ppd(struct active_peer *active_peer, uint16_t type)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_ppd_start value;
    struct mscpd_wire_error error;
    uint8_t ppc[1U + MSCPD_PPD_START_SIZE];
    size_t size;

    memset(&value, 0, sizeof(value));
    ppc[0] = MSCPD_PPC_SNT_DG;
    if (type == MSCPD_PPD_ACK) {
        CHECK(mscpd_ppd_encode_ack(
            (struct mscpd_mut_span){ppc + 1U, MSCPD_PPD_START_SIZE}, &error)
            == MSCPD_WIRE_OK);
        size = 5U;
    } else {
        value.type = type;
        memcpy(value.system_id,
            active_peer->remote_scs_system_id, 6U);
        value.protocol = 1U;
        value.max_datagram = ACTIVE_PPD_MAX_DATAGRAM;
        value.max_message = ACTIVE_PPD_MAX_MESSAGE;
        memcpy(value.software_type, "VMS ", 4U);
        memcpy(value.software_version, "V8.4", 4U);
        memcpy(value.hardware_type, "TEST", 4U);
        CHECK(mscpd_ppd_encode_start(&value,
            (struct mscpd_mut_span){ppc + 1U, MSCPD_PPD_START_SIZE}, &error)
            == MSCPD_WIRE_OK);
        size = sizeof(ppc);
    }
    process_ppc(active_peer, (struct mscpd_span){ppc, size});
    CHECK(!runtime->failed);
}

static size_t encode_connect_request(
    uint8_t output[MSCPD_SCS_CONNECT_SIZE],
    const uint8_t destination[16],
    uint32_t source_connection,
    uint16_t credit,
    uint16_t minimum_credit,
    const char connection_data[4]
)
{
    static const uint8_t source_process[16] = {
        'V', 'M', 'S', '$', 'D', 'I', 'S', 'K', '_', 'C', 'L', '_', 'D', 'R', 'V', 'R'
    };
    struct mscpd_scs_connect request;
    struct mscpd_wire_error error;

    memset(&request, 0, sizeof(request));
    request.common.length = 66U;
    request.common.ppd_type = 4U;
    request.common.type = MSCPD_SCS_CON_REQ;
    request.common.credit = credit;
    request.common.source_connection = source_connection;
    request.minimum_credit = minimum_credit;
    request.status = MSCPD_SCS_STNORMAL;
    memcpy(request.destination_process, destination, 16U);
    memcpy(request.source_process, source_process, 16U);
    memcpy(request.connection_data, connection_data, 4U);
    CHECK(mscpd_scs_encode_connect(&request,
        (struct mscpd_mut_span){output, MSCPD_SCS_CONNECT_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_SCS_CONNECT_SIZE;
}

static size_t encode_control(
    uint8_t output[MSCPD_SCS_CONTROL_MAX_SIZE],
    uint16_t type,
    uint16_t minimum_credit,
    uint16_t status,
    uint32_t destination,
    uint32_t source
)
{
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;

    memset(&control, 0, sizeof(control));
    if (type == MSCPD_SCS_CON_RSP) {
        control.common.length = 22U;
    } else {
        control.common.length = type == MSCPD_SCS_ACCP_RSP || type == MSCPD_SCS_DISC_REQ ? 18U : 14U;
    }
    control.common.ppd_type = 4U;
    control.common.type = type;
    control.common.destination_connection = destination;
    control.common.source_connection = source;
    control.minimum_credit = minimum_credit;
    control.status = status;
    CHECK(mscpd_scs_encode_control(&control,
        (struct mscpd_mut_span){output, MSCPD_SCS_CONTROL_MAX_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return (size_t)control.common.length + 2U;
}

static size_t encode_application(
    uint8_t *output,
    size_t capacity,
    uint32_t destination,
    uint32_t source,
    const uint8_t *body,
    size_t body_size
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;

    memset(&message, 0, sizeof(message));
    message.length = (uint16_t)(14U + body_size);
    message.ppd_type = 4U;
    message.type = MSCPD_SCS_APPL_MSG;
    message.credit = 1U;
    message.destination_connection = destination;
    message.source_connection = source;
    CHECK(mscpd_scs_encode_message(&message,
        (struct mscpd_span){body, body_size},
        (struct mscpd_mut_span){output, capacity}, &error) == MSCPD_WIRE_OK);
    return MSCPD_SCS_HEADER_SIZE + body_size;
}

static void receive_scs(
    struct active_peer *active_peer,
    const uint8_t *bytes,
    size_t size
)
{
    uint8_t ppc[1U + MSCPD_SCS_WIRE_HARD_MAX];

    CHECK(size <= MSCPD_SCS_WIRE_HARD_MAX);
    ppc[0] = MSCPD_PPC_SNT_SEQ;
    memcpy(ppc + 1U, bytes, size);
    process_ppc(active_peer, (struct mscpd_span){ppc, size + 1U});
    CHECK(!active_peer->runtime->failed);
}

static bool decode_captured_scs(
    size_t captured_index,
    struct mscpd_scs_message *message
)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    struct mscpd_span frame;

    if (captured_index >= captured_count) {
        return false;
    }
    frame.data = captured[captured_index].bytes;
    frame.size = captured[captured_index].size;
    return mscpd_nisca_decode_envelope(frame, &envelope, &error)
            == MSCPD_WIRE_OK
        && envelope.body_kind == MSCPD_NISCA_BODY_TR
        && mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK
        && tr.ppc.size > 1U && tr.ppc.data[0] == MSCPD_PPC_SNT_SEQ
        && mscpd_scs_decode_message(
            (struct mscpd_span){tr.ppc.data + 1U, tr.ppc.size - 1U},
            message, &error) == MSCPD_WIRE_OK;
}

static bool latest_accept(
    size_t first,
    struct mscpd_scs_connect *accept
)
{
    struct mscpd_wire_error error;
    size_t index = captured_count;

    while (index > first) {
        struct mscpd_scs_message message;

        --index;
        if (decode_captured_scs(index, &message)
            && message.type == MSCPD_SCS_ACCP_REQ
            && mscpd_scs_decode_connect(
                (struct mscpd_span){captured[index].bytes + 56U,
                    captured[index].size - 56U}, accept, &error)
                == MSCPD_WIRE_OK) {
            return true;
        }
    }
    return false;
}

static void open_disk_connection(
    struct active_peer *active_peer,
    const struct mscpd_scs_session_config *config,
    uint32_t remote_connection
)
{
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    uint8_t response[MSCPD_SCS_CONTROL_MAX_SIZE];
    struct mscpd_scs_connect accept;
    size_t first = captured_count;
    size_t size;

    size = encode_connect_request(bytes, config->disk.process,
        remote_connection, 10U, 2U, "V5.0");
    receive_scs(active_peer, bytes, size);
    CHECK(latest_accept(first, &accept));
    CHECK(accept.common.credit == config->disk.initial_credit);
    size = encode_control(response, MSCPD_SCS_ACCP_RSP,
        accept.minimum_credit, MSCPD_SCS_STNORMAL,
        accept.common.source_connection, accept.common.destination_connection);
    receive_scs(active_peer, response, size);
    CHECK(active_peer->current_mscp_connection_valid);
}

static void open_tape_connection(
    struct active_peer *active_peer,
    const struct mscpd_scs_session_config *config,
    uint32_t remote_connection
)
{
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    uint8_t response[MSCPD_SCS_CONTROL_MAX_SIZE];
    struct mscpd_scs_connect accept;
    size_t first = captured_count;
    size_t size;

    size = encode_connect_request(bytes, config->tape.process,
        remote_connection, 10U, 2U, "V5.2");
    receive_scs(active_peer, bytes, size);
    CHECK(latest_accept(first, &accept));
    size = encode_control(response, MSCPD_SCS_ACCP_RSP,
        accept.minimum_credit, MSCPD_SCS_STNORMAL,
        accept.common.source_connection, accept.common.destination_connection);
    receive_scs(active_peer, response, size);
    CHECK(active_peer->current_tmscp_connection_valid);
}

static size_t mscp_command(
    uint8_t bytes[36],
    uint32_t reference,
    uint16_t unit,
    uint8_t opcode
)
{
    struct mscpd_mut_span output = {bytes, 36U};

    memset(bytes, 0, 36U);
    CHECK(mscpd_wire_write_le32(output, 0U, reference) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le16(output, 4U, unit) == MSCPD_WIRE_OK);
    bytes[8] = opcode;
    return 36U;
}

static struct mscpd_mscp_message send_mscp_command_with_flags(
    struct active_peer *active_peer,
    uint32_t reference,
    uint16_t unit,
    uint8_t opcode, uint16_t flags
)
{
    uint8_t command[36];
    uint8_t application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_message scs;
    struct mscpd_mscp_message mscp;
    struct mscpd_wire_error error;
    size_t size;

    memset(&mscp, 0, sizeof(mscp));
    CHECK(mscpd_scs_session_connection_info(active_peer->scs,
        active_peer->current_mscp_connection, &info));
    size = mscp_command(command, reference, unit, opcode);
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){command, size}, 14U, flags) == MSCPD_WIRE_OK);
    size = encode_application(application, sizeof(application),
        info.local_connection, info.remote_connection, command, size);
    receive_scs(active_peer, application, size);
    CHECK(decode_captured_scs(captured_count - 1U, &scs));
    CHECK(scs.type == MSCPD_SCS_APPL_MSG);
    CHECK(mscpd_mscp_decode(scs.body, &mscp, &error) == MSCPD_WIRE_OK);
    return mscp;
}

static struct mscpd_mscp_message send_mscp_command(struct active_peer *peer,
    uint32_t reference, uint16_t unit, uint8_t opcode)
{
    return send_mscp_command_with_flags(peer, reference, unit, opcode, 0U);
}

static size_t make_route_frame(
    const struct active_runtime *runtime,
    size_t peer_index,
    uint8_t output[ACTIVE_FRAME_BYTES]
)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;

    memset(&envelope, 0, sizeof(envelope));
    memcpy(envelope.destination_mac, runtime->options.local_ethernet, 6U);
    memcpy(envelope.source_mac,
        runtime->peers[peer_index].transport_config.remote_ethernet, 6U);
    envelope.pdu_length = MSCPD_NISCA_DX_SIZE + MSCPD_NISCA_CC15_SIZE;
    envelope.dx.destination_low = id_low(runtime->options.local_system_id);
    envelope.dx.destination_high = id_high(runtime->options.local_system_id);
    envelope.dx.group = runtime->options.group;
    envelope.dx.source_low = id_low(
        runtime->peers[peer_index].transport_config.remote_system_id);
    envelope.dx.source_high = id_high(
        runtime->peers[peer_index].transport_config.remote_system_id);
    cc = remote_cc(runtime, MSCPD_CC_HELLO, 0U);
    CHECK(mscpd_nisca_encode_prefix(&envelope, MSCPD_NISCA_CC15_SIZE,
        (struct mscpd_mut_span){output, ACTIVE_FRAME_BYTES}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_nisca_encode_cc15(&cc,
        (struct mscpd_mut_span){output + MSCPD_NISCA_PREFIX_SIZE,
            ACTIVE_FRAME_BYTES - MSCPD_NISCA_PREFIX_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_NISCA_PREFIX_SIZE + MSCPD_NISCA_CC15_SIZE;
}

static size_t make_discovery_frame(
    const struct active_runtime *runtime,
    const uint8_t remote_mac[6],
    const uint8_t remote_dx[6],
    const uint8_t lan_address[6],
    uint8_t cc_type,
    uint8_t output[ACTIVE_FRAME_BYTES]
)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;

    memset(&envelope, 0, sizeof(envelope));
    memcpy(envelope.destination_mac, runtime->options.local_ethernet, 6U);
    memcpy(envelope.source_mac, remote_mac, 6U);
    envelope.pdu_length = MSCPD_NISCA_DX_SIZE + MSCPD_NISCA_CC15_SIZE;
    envelope.dx.destination_low = id_low(runtime->options.local_system_id);
    envelope.dx.destination_high = id_high(runtime->options.local_system_id);
    envelope.dx.group = runtime->options.group;
    envelope.dx.source_low = id_low(remote_dx);
    envelope.dx.source_high = id_high(remote_dx);
    cc = remote_cc(runtime, cc_type, 0U);
    memcpy(cc.lan_address, lan_address, sizeof(cc.lan_address));
    CHECK(mscpd_nisca_encode_prefix(&envelope, MSCPD_NISCA_CC15_SIZE,
        (struct mscpd_mut_span){output, ACTIVE_FRAME_BYTES}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_nisca_encode_cc15(&cc,
        (struct mscpd_mut_span){output + MSCPD_NISCA_PREFIX_SIZE,
            ACTIVE_FRAME_BYTES - MSCPD_NISCA_PREFIX_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_NISCA_PREFIX_SIZE + MSCPD_NISCA_CC15_SIZE;
}

static void test_dynamic_peer_discovery(void)
{
    static const uint8_t remote_mac[3][6] = {
        {0x02U, 0U, 0U, 0U, 0U, 2U},
        {0x02U, 0U, 0U, 0U, 0U, 3U},
        {0x02U, 0U, 0U, 0U, 0U, 4U}
    };
    static const uint8_t remote_dx[3][6] = {
        {0x12U, 0U, 0U, 0U, 0U, 0U},
        {0x13U, 0U, 0U, 0U, 0U, 0U},
        {0x14U, 0U, 0U, 0U, 0U, 0U}
    };
    static const uint8_t migrated_mac[6] = {0x02U, 0U, 0U, 0U, 0U, 0x22U};
    static const uint8_t unlinked_mac[6] = {0x02U, 0U, 0U, 0U, 0U, 0x23U};
    struct active_runtime runtime;
    struct active_peer *peer;
    struct mscpd_ppd_start identity;
    struct mscpd_nisca_cc15 hello;
    struct mscpd_nisca_cc15 verf;
    struct mscpd_scs_action scs_action;
    uint64_t migration_base;
    uint64_t restart_count;
    uint64_t discovery_restart_count;
    uint64_t discovery_deadline;
    uint8_t frame[ACTIVE_FRAME_BYTES];
    size_t frame_size;

    memset(&runtime, 0, sizeof(runtime));
    runtime.options.group = 42U;
    runtime.options.node_name = "HSC001";
    runtime.options.interface_name = "offline";
    runtime.options.discover_peers = true;
    runtime.options.mscp_enabled = true;
    runtime.peer_limit = 2U;
    runtime.now_ms = 100U;
    runtime.packet = (struct mscpd_packet *)(uintptr_t)1U;
    memcpy(runtime.authorization, "TESTAUTH", 8U);
    memcpy(runtime.options.local_ethernet, "\x02\x00\x00\x00\x00\x01", 6U);
    memcpy(runtime.options.local_system_id, "\x11\x00\x00\x00\x00\x00", 6U);
    memcpy(runtime.options.local_scs_system_id, "\x21\x00\x00\x00\x00\x00", 6U);
    allowed_remote_count = 0U;
    rebound_remote_count = 0U;
    memset(allowed_remotes, 0, sizeof(allowed_remotes));

    frame_size = make_discovery_frame(&runtime, remote_mac[0], remote_dx[0],
        remote_mac[0], MSCPD_CC_HELLO, frame);
    peer = route_frame(&runtime, (struct mscpd_span){frame, frame_size});
    CHECK(peer == &runtime.peers[0]);
    CHECK(runtime.peer_count == 1U && allowed_remote_count == 1U);
    CHECK(peer != NULL && peer->used && !peer->scs_identity_known);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(allowed_remote_count == 1U);

    frame_size = make_discovery_frame(&runtime, unlinked_mac, remote_dx[0],
        unlinked_mac, MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(memcmp(peer->transport_config.remote_ethernet, remote_mac[0], 6U) == 0);
    CHECK(rebound_remote_count == 0U);

    frame_size = make_discovery_frame(&runtime, migrated_mac, remote_dx[0],
        remote_mac[0], MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(memcmp(peer->transport_config.remote_ethernet, migrated_mac, 6U) == 0);
    CHECK(memcmp(allowed_remotes[0], migrated_mac, 6U) == 0);
    CHECK(allowed_remote_count == 1U && rebound_remote_count == 1U);
    CHECK(mscpd_nisca_peer_receive_frame(peer->peer,
        (struct mscpd_span){frame, frame_size}, false, runtime.now_ms,
        NULL, NULL) == MSCPD_NISCA_OK);

    frame_size = make_discovery_frame(&runtime, unlinked_mac, remote_dx[0],
        migrated_mac, MSCPD_CC_VERF, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(memcmp(peer->transport_config.remote_ethernet, unlinked_mac, 6U) == 0);
    CHECK(rebound_remote_count == 2U);
    frame_size = make_discovery_frame(&runtime, migrated_mac, remote_dx[0],
        unlinked_mac, MSCPD_CC_START, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(memcmp(peer->transport_config.remote_ethernet, migrated_mac, 6U) == 0);
    CHECK(rebound_remote_count == 3U);

    frame_size = make_discovery_frame(&runtime, remote_mac[1], remote_dx[1],
        remote_mac[1], MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size})
        == &runtime.peers[1]);
    CHECK(runtime.peer_count == 2U && allowed_remote_count == 2U);
    frame_size = make_discovery_frame(&runtime, remote_mac[1], remote_dx[0],
        migrated_mac, MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(memcmp(peer->transport_config.remote_ethernet, migrated_mac, 6U) == 0);
    CHECK(rebound_remote_count == 3U);

    frame_size = make_discovery_frame(&runtime, remote_mac[2], remote_dx[2],
        remote_mac[2], MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == NULL);
    CHECK(runtime.peer_count == 2U && allowed_remote_count == 2U);

    memset(&identity, 0, sizeof(identity));
    memcpy(identity.system_id, "\x31\x00\x00\x00\x00\x00", 6U);
    identity.protocol = 1U;
    identity.max_datagram = ACTIVE_PPD_MAX_DATAGRAM;
    identity.max_message = ACTIVE_PPD_MAX_MESSAGE;
    CHECK(ppd_identity_accept(&runtime.peers[0], &identity));
    CHECK(runtime.peers[0].scs_identity_known);
    CHECK(ppd_identity_accept(&runtime.peers[0], &identity));
    CHECK(!ppd_identity_accept(&runtime.peers[1], &identity));

    runtime.options.mscp_enabled = false;
    runtime.options.scs_probe = true;
    migration_base = runtime.now_ms + 100U;
    hello = remote_cc(&runtime, MSCPD_CC_HELLO, 0U);
    verf = remote_cc(&runtime, MSCPD_CC_VERF, 100U);
    runtime.now_ms = migration_base;
    CHECK(mscpd_nisca_peer_on_cc(peer->peer, &hello, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    runtime.now_ms += peer->transport_config.hello_delay_ms;
    CHECK(mscpd_nisca_peer_tick(peer->peer, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    ++runtime.now_ms;
    CHECK(mscpd_nisca_peer_on_cc(peer->peer, &verf, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    CHECK(peer->channel_opened);
    receive_ppd(peer, MSCPD_PPD_START);
    receive_ppd(peer, MSCPD_PPD_STACK);
    receive_ppd(peer, MSCPD_PPD_ACK);
    CHECK(peer->ppd_opened);

    restart_count = peer->link_address_restarts;
    frame_size = make_discovery_frame(&runtime, unlinked_mac, remote_dx[0],
        migrated_mac, MSCPD_CC_HELLO, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size}) == peer);
    CHECK(peer->link_address_restarts == restart_count + 1U);
    CHECK(mscpd_nisca_peer_channel_state(peer->peer)
        == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(!peer->channel_opened && !peer->ppd_opened);
    CHECK(mscpd_nisca_peer_receive_frame(peer->peer,
        (struct mscpd_span){frame, frame_size}, false, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_channel_state(peer->peer)
        == MSCPD_NISCA_CHANNEL_HELLO_DELAY);
    runtime.now_ms += peer->transport_config.hello_delay_ms;
    CHECK(mscpd_nisca_peer_tick(peer->peer, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    ++runtime.now_ms;
    CHECK(mscpd_nisca_peer_on_cc(peer->peer, &verf, runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    receive_ppd(peer, MSCPD_PPD_START);
    receive_ppd(peer, MSCPD_PPD_STACK);
    receive_ppd(peer, MSCPD_PPD_ACK);
    CHECK(peer->channel_opened && peer->ppd_opened);

    acknowledge_all_transmitted(peer);
    memset(&scs_action, 0, sizeof(scs_action));
    scs_action.type = MSCPD_SCS_ACTION_DIRECTORY_PRESENT;
    scs_action.service = MSCPD_SCS_SERVICE_MSCP_DISK;
    process_scs_action(peer, &scs_action);
    scs_action.service = MSCPD_SCS_SERVICE_TMSCP_TAPE;
    process_scs_action(peer, &scs_action);
    CHECK(peer->service_discovery_pending
        == (uint8_t)(service_discovery_bit(MSCPD_SCS_SERVICE_MSCP_DISK)
            | service_discovery_bit(MSCPD_SCS_SERVICE_TMSCP_TAPE)));
    discovery_deadline = peer->service_discovery_deadline_ms;
    CHECK(discovery_deadline == runtime.now_ms
        + ACTIVE_SERVICE_DISCOVERY_WATCHDOG_MS);

    scs_action.type = MSCPD_SCS_ACTION_CONNECTED;
    scs_action.service = MSCPD_SCS_SERVICE_MSCP_DISK;
    scs_action.handle.slot = 1U;
    scs_action.handle.generation = 1U;
    process_scs_action(peer, &scs_action);
    CHECK(peer->service_discovery_pending
        == service_discovery_bit(MSCPD_SCS_SERVICE_TMSCP_TAPE));
    discovery_restart_count = peer->service_discovery_restarts;
    runtime.now_ms = discovery_deadline;
    CHECK(tick_service_discovery(peer));
    CHECK(peer->service_discovery_restarts == discovery_restart_count + 1U);
    CHECK(peer->service_discovery_recovery_used);
    CHECK(mscpd_nisca_peer_channel_state(peer->peer)
        == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(!peer->channel_opened && !peer->ppd_opened);

    scs_action.type = MSCPD_SCS_ACTION_DIRECTORY_PRESENT;
    scs_action.service = MSCPD_SCS_SERVICE_TMSCP_TAPE;
    process_scs_action(peer, &scs_action);
    CHECK(peer->service_discovery_recovery_used);
    CHECK(peer->service_discovery_pending == 0U);
    CHECK(peer->service_discovery_deadline_ms == 0U);
    CHECK(peer->service_discovery_restarts
        == discovery_restart_count + 1U);
    CHECK(ppd_identity_accept(peer, &identity));
    CHECK(peer->service_discovery_recovery_used);

    identity.software_incarnation = 1U;
    CHECK(ppd_identity_accept(peer, &identity));
    CHECK(!peer->service_discovery_recovery_used);
    CHECK(peer->remote_ppd_incarnation == 1U);

    for (size_t index = 0U; index < runtime.peer_count; ++index) {
        mscpd_transfer_engine_destroy(runtime.peers[index].transfer);
        runtime.peers[index].transfer = NULL;
    }
    destroy_peer_protocols(&runtime);
}

static void initialise_runtime_with_credits(struct active_runtime *runtime, uint16_t credits,
    bool writable, bool console_enabled, uint32_t last_lbn, bool hsc50)
{
    static const uint8_t remote_mac[2][6] = {
        {0x02U, 0U, 0U, 0U, 0U, 2U},
        {0x02U, 0U, 0U, 0U, 0U, 3U}
    };
    static const uint8_t remote_dx[2][6] = {
        {0x12U, 0U, 0U, 0U, 0U, 0U},
        {0x13U, 0U, 0U, 0U, 0U, 0U}
    };
    static const uint8_t remote_scs[2][6] = {
        {0x22U, 0U, 0U, 0U, 0U, 0U},
        {0x23U, 0U, 0U, 0U, 0U, 0U}
    };
    struct mscpd_scs_session_config scs_config;
    struct mscpd_mscp_target_config target_config;
    struct mscpd_transfer_config transfer_config;
    size_t index;

    memset(runtime, 0, sizeof(*runtime));
    runtime->peer_count = 2U;
    runtime->peer_limit = 2U;
    runtime->options.remote_count = 2U;
    runtime->options.group = 42U;
    runtime->options.node_name = "HSC001";
    runtime->options.interface_name = "offline";
    runtime->options.mscp_enabled = true;
    runtime->options.mscp_writable = writable;
    memcpy(runtime->authorization, "TESTAUTH", 8U);
    memcpy(runtime->options.local_ethernet, "\x02\x00\x00\x00\x00\x01", 6U);
    memcpy(runtime->options.local_system_id, "\x11\x00\x00\x00\x00\x00", 6U);
    memcpy(runtime->options.local_scs_system_id, "\x21\x00\x00\x00\x00\x00", 6U);
    runtime->options.loaded_config.mscp_credits = credits;
    runtime->options.console_enabled = console_enabled;
    scs_config = active_scs_config(&runtime->options);
    target_config = hsc50
        ? mscpd_mscp_target_config_hsc50(runtime->options.local_scs_system_id, 223U)
        : mscpd_mscp_target_config_init(runtime->options.local_scs_system_id, 223U);
    target_config.maximum_hosts = 2U;
    target_config.credits_per_host = disk_connection_credits(&runtime->options);
    runtime->options.hsc50 = hsc50;
    CHECK(mscpd_mscp_target_config_add_unit(&target_config, 1U, last_lbn, writable));
    CHECK(mscpd_mscp_target_config_add_unit(&target_config, 7U, 4095U, false));
    CHECK(mscpd_mscp_target_create(&target_config, &runtime->mscp)
        == MSCPD_MSCP_TARGET_OK);
    for (index = 0U; index < runtime->peer_count; ++index) {
        struct active_peer *active_peer = &runtime->peers[index];

        memcpy(runtime->options.remote_ethernet[index], remote_mac[index], 6U);
        memcpy(runtime->options.remote_system_id[index], remote_dx[index], 6U);
        memcpy(runtime->options.remote_scs_system_id[index], remote_scs[index], 6U);
        active_peer->runtime = runtime;
        active_peer->index = index;
        active_peer->used = true;
        memcpy(active_peer->remote_scs_system_id, remote_scs[index], 6U);
        active_peer->scs_identity_known = true;
        CHECK(initialise_transport(active_peer, remote_mac[index],
            remote_dx[index]));
        CHECK(mscpd_scs_session_create(&scs_config, &active_peer->scs)
            == MSCPD_SCS_SESSION_OK);
        transfer_config = active_transfer_config(&runtime->options);
        CHECK(mscpd_transfer_engine_create(&transfer_config,
            &active_peer->transfer) == MSCPD_TRANSFER_OK);
    }
}

static void initialise_runtime(struct active_runtime *runtime)
{
    initialise_runtime_with_credits(runtime, 0U, true, false, 4095U, false);
}

/* Exercise the NISCA receive and ACK paths without delivering the synthetic
 * one-byte payload to an application. All transport events still run. */
static void ack_action(void *context, const struct mscpd_nisca_action *action)
{
    if (action->type != MSCPD_NISCA_ACTION_DELIVER_PPC) {
        process_action(context, action);
    }
}

static void request_immediate_ack(struct active_peer *peer, uint32_t sequence)
{
    const uint8_t data = 1U;
    struct mscpd_nisca_tr15 tr = {
        .flags = ACTIVE_TR_SEQUENCE_EXT | ACTIVE_TR_RSVP,
        .remote_channel_sequence = peer->transport_config.local_channel_sequence,
        .message_sequence = sequence,
        .ppc = {&data, 1U}
    };
    CHECK(mscpd_nisca_peer_on_tr(peer->peer, &tr, peer->runtime->now_ms,
        ack_action, peer) == MSCPD_NISCA_OK);
}

static void tick_ack(struct active_peer *peer, uint64_t now)
{
    peer->runtime->now_ms = now;
    CHECK(mscpd_nisca_peer_tick(peer->peer, now, ack_action, peer) == MSCPD_NISCA_OK);
}

/* These sends use real transfer handles but no backing MSCP commands.
 * Acknowledge the transport directly and inspect the final packets here. */
static void test_mixed_send_window(uint8_t quota)
{
    struct active_runtime runtime;
    struct active_peer *peer = &runtime.peers[0];
    static uint8_t data[MSCPD_STORAGE_MAX_TRANSFER];
    struct mscpd_transfer_handle tasks[4];
    struct mscpd_transfer_buffer_handle buffers[4];
    const uint32_t lengths[4] = {sizeof(data), sizeof(data), 512U, 512U};
    uint32_t sent[4] = {0U};
    size_t frames = 0U;

    initialise_runtime(&runtime);
    runtime.options.tmscp_enabled = true;
    runtime.options.console_enabled = true;
    open_nisca_with_quota(peer, 100U, quota);
    acknowledge_all_transmitted(peer);
    for (uint32_t i = 0U; i < 4U; ++i) {
        uint32_t id = i + 1U;
        CHECK(mscpd_transfer_buffer_register(peer->transfer, id, data, lengths[i],
            MSCPD_TRANSFER_BUFFER_READ, &buffers[i]) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_start_send_with_message(peer->transfer, id, id, id,
            buffers[i], 0U, 1U, 0U, lengths[i], (struct mscpd_span){0},
            runtime.now_ms, &tasks[i]) == MSCPD_TRANSFER_OK);
    }
    runtime.reads[0] = (struct active_read){.used = true, .peer = peer,
        .transfer_started = true, .transfer = tasks[0]};
    runtime.reads[ACTIVE_IO_SLOTS - 1U] = (struct active_read){.used = true,
        .peer = peer, .transfer_started = true, .transfer = tasks[1]};
    runtime.tape_ios[0] = (struct active_tape_io){.used = true, .peer = peer,
        .transfer_started = true, .transfer = tasks[2]};
    peer->dup.transfer_started = true;
    peer->dup.transfer = tasks[3];

    for (size_t round = 0U; round < 12U; ++round) {
        size_t window = mscpd_nisca_peer_transmit_window(peer->peer);
        captured_count = 0U;
        CHECK(pump_all_transfers(peer));
        CHECK(captured_count == (window > 1U ? window - 1U : window));
        for (size_t j = 0U; j < captured_count; ++j) {
            struct mscpd_nisca_envelope envelope;
            struct mscpd_nisca_tr15 tr;
            struct mscpd_scs_block_descriptor block;
            struct mscpd_wire_error error;

            if (mscpd_nisca_decode_envelope((struct mscpd_span){captured[j].bytes,
                    captured[j].size}, &envelope, &error) != MSCPD_WIRE_OK
                || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK
                || tr.ppc.size <= 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
                || mscpd_scs_decode_block_descriptor((struct mscpd_span){
                    tr.ppc.data + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE},
                    &block, &error) != MSCPD_WIRE_OK
                || block.response_id == 0U || block.response_id > 4U) {
                CHECK(false);
                continue;
            }
            size_t slot = block.response_id - 1U;
            CHECK(block.send_offset == sent[slot] && block.receive_offset == sent[slot]);
            CHECK(block.transfer_length == lengths[slot] - sent[slot]);
            sent[slot] += (uint32_t)(tr.ppc.size - 1U - MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE);
            CHECK(sent[slot] <= lengths[slot]);
            if (++frames == 4U) {
                CHECK(sent[0] != 0U && sent[1] != 0U);
                CHECK(sent[2] == 512U && sent[3] == 512U);
            }
        }
        if (round == 1U && quota > 1U) {
            /* Retransmit the first segment, shrink the window and check that
             * the next new opportunity still goes to a different transfer. */
            CHECK(window == 2U && captured_count == 1U);
            tick_ack(peer, runtime.now_ms + peer->transport_config.retransmit_initial_ms);
            CHECK(mscpd_nisca_peer_transmit_window(peer->peer) == 1U);
            CHECK(captured_count == 2U);
            if (captured_count == 2U) {
                struct mscpd_nisca_tr15 packets[2] = {0};
                for (size_t j = 0U; j < 2U; ++j) {
                    struct mscpd_nisca_envelope envelope;
                    struct mscpd_wire_error error;
                    CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){
                        captured[j].bytes, captured[j].size}, &envelope, &error)
                            == MSCPD_WIRE_OK
                        && mscpd_nisca_decode_tr15(envelope.body, &packets[j], &error)
                            == MSCPD_WIRE_OK);
                }
                CHECK(packets[0].message_sequence == packets[1].message_sequence);
                CHECK(packets[0].ppc.size > 0U && packets[0].ppc.size == packets[1].ppc.size
                    && memcmp(packets[0].ppc.data, packets[1].ppc.data,
                        packets[0].ppc.size) == 0);
            }
            CHECK(pump_all_transfers(peer) && captured_count == 2U);
        }
        acknowledge_with(peer, NULL);
        if (round == 6U) {
            CHECK(sent[0] > 0U && sent[1] > 0U);
            CHECK(mscpd_transfer_cancel(peer->transfer, tasks[0], NULL) == MSCPD_TRANSFER_OK);
            runtime.reads[0].used = false;
        }
    }
    CHECK(runtime.tape_ios[0].packet_waiting && peer->dup.packet_waiting);
    CHECK(sent[0] < lengths[0] && sent[1] > sent[0] && sent[1] < lengths[1]);
    for (size_t i = 1U; i < 4U; ++i) {
        CHECK(mscpd_transfer_cancel(peer->transfer, tasks[i], NULL) == MSCPD_TRANSFER_OK);
    }
    for (size_t i = 0U; i < 4U; ++i) {
        CHECK(mscpd_transfer_buffer_unregister(peer->transfer, buffers[i]) == MSCPD_TRANSFER_OK);
    }
    CHECK(mscpd_nisca_peer_close(peer->peer, process_action, peer) == MSCPD_NISCA_OK);
    CHECK(!runtime.failed && !peer->channel_opened);
    destroy_transfer_runtime(&runtime);
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_peer_protocols(&runtime);
}

static void test_cached_tape_record(void)
{
    struct active_runtime runtime;
    struct active_peer *peer = &runtime.peers[0];
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_nisca_tr15 original = {0}, retry = {0};
    struct mscpd_nisca_envelope envelope;
    struct mscpd_scs_block_lp block;
    struct mscpd_wire_error error;
    uint8_t record[37];
    uint8_t end[32] = {0};
    uint8_t message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    size_t size = encode_application(message, sizeof(message), 1U, 2U, end, sizeof(end));

    initialise_runtime(&runtime);
    runtime.options.tmscp_enabled = true;
    open_nisca(peer, 100U);
    acknowledge_all_transmitted(peer);
    captured_count = 0U;
    memset(record, 0x37, sizeof(record));
    CHECK(mscpd_transfer_buffer_register(peer->transfer, 1U, record, sizeof(record),
        MSCPD_TRANSFER_BUFFER_READ, &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_send_with_message(peer->transfer, 1U, 2U, 3U,
        buffer, 0U, 4U, 0U, sizeof(record), (struct mscpd_span){message, size},
        runtime.now_ms, &transfer) == MSCPD_TRANSFER_OK);
    runtime.tape_ios[0] = (struct active_tape_io){.used = true, .peer = peer,
        .transfer_started = true, .transfer = transfer};
    CHECK(pump_all_transfers(peer) && captured_count == 1U);
    CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[0].bytes, captured[0].size},
        &envelope, &error) == MSCPD_WIRE_OK
        && mscpd_nisca_decode_tr15(envelope.body, &original, &error) == MSCPD_WIRE_OK);
    CHECK(original.ppc.size > 1U && original.ppc.data[0] == MSCPD_PPC_SNT_DATWM_LP
        && mscpd_scs_decode_block_lp((struct mscpd_span){original.ppc.data + 1U,
            original.ppc.size - 1U}, &block, &error) == MSCPD_WIRE_OK
        && block.data.size == sizeof(record) && memcmp(block.data.data, record, sizeof(record)) == 0);

    /* The transport must still own the original bytes after the application
     * has cancelled the transfer and reused both the data and END buffers. */
    CHECK(mscpd_transfer_cancel(peer->transfer, transfer, NULL) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_unregister(peer->transfer, buffer) == MSCPD_TRANSFER_OK);
    runtime.tape_ios[0].used = false;
    memset(record, 0xb6, sizeof(record));
    memset(message, 0xa5, sizeof(message));
    tick_ack(peer, runtime.now_ms + peer->transport_config.retransmit_initial_ms);
    CHECK(!runtime.failed && captured_count == 2U);
    CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[1].bytes, captured[1].size},
        &envelope, &error) == MSCPD_WIRE_OK
        && mscpd_nisca_decode_tr15(envelope.body, &retry, &error) == MSCPD_WIRE_OK);
    CHECK(retry.message_sequence == original.message_sequence
        && retry.ppc.size != 0U && retry.ppc.size == original.ppc.size
        && memcmp(retry.ppc.data, original.ppc.data, retry.ppc.size) == 0);
    acknowledge_transmitted(peer);
    struct mscpd_nisca_tr15 duplicate = {
        .flags = ACTIVE_TR_ACK_EXT, .flags_extension = 1U,
        .remote_channel_sequence = peer->transport_config.local_channel_sequence,
        .ack_compat = (uint16_t)original.message_sequence,
        .ack_sequence = original.message_sequence
    };
    CHECK(mscpd_nisca_peer_on_tr(peer->peer, &duplicate, ++runtime.now_ms,
        process_action, peer) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_tx_cached(peer->peer) == 0U && !runtime.failed);
    CHECK(captured_count == 2U);
    destroy_transfer_runtime(&runtime);
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_peer_protocols(&runtime);
}

static void test_discovery_during_foreign_io(void)
{
    struct active_runtime runtime;
    struct active_peer *a = &runtime.peers[0], *b = &runtime.peers[1];

    initialise_runtime(&runtime);
    open_nisca(a, 100U);
    open_nisca(b, 200U);
    acknowledge_all_transmitted(a);
    acknowledge_all_transmitted(b);
    service_discovery_present(a, MSCPD_SCS_SERVICE_MSCP_DISK);
    runtime.now_ms = a->service_discovery_deadline_ms;

    /* Do not interrupt a transfer or a console request on this channel. */
    runtime.reads[0] = (struct active_read){.used = true, .peer = a};
    CHECK(tick_service_discovery(a));
    CHECK(a->service_discovery_restarts == 0U);
    runtime.reads[0].peer = b;
    runtime.tape_ios[0] = (struct active_tape_io){.used = true, .peer = a};
    CHECK(tick_service_discovery(a));
    CHECK(a->service_discovery_restarts == 0U);
    runtime.tape_ios[0].peer = b;
    a->dup.connected = true;
    a->dup.server.active = true;
    a->dup.server.console.refresh_id = 7U;
    CHECK(tick_service_discovery(a));
    CHECK(a->service_discovery_restarts == 0U);
    a->dup.server.console.refresh_id = 0U;
    a->dup.server.active = false;
    a->dup.connected = false;

    /* The other peer never goes idle. Only the stalled path restarts. */
    CHECK(runtime_busy(&runtime));
    CHECK(tick_service_discovery(a));
    CHECK(a->service_discovery_restarts == 1U && !runtime.failed);
    CHECK(b->channel_opened && b->service_discovery_restarts == 0U);
    CHECK(runtime_busy(&runtime));
    CHECK(runtime.reads[0].used && runtime.tape_ios[0].used);
    CHECK(tick_service_discovery(a));
    CHECK(a->service_discovery_restarts == 1U);
    runtime.reads[0].used = false;
    runtime.tape_ios[0].used = false;

    /* B connects after its deadline but before any restart. */
    service_discovery_present(b, MSCPD_SCS_SERVICE_MSCP_DISK);
    runtime.now_ms = b->service_discovery_deadline_ms + 1U;
    b->current_mscp_connection_valid = true;
    CHECK(tick_service_discovery(b));
    CHECK(b->service_discovery_deadline_ms == 0U && !b->service_discovery_recovery_used);
    CHECK(b->channel_opened && b->service_discovery_restarts == 0U);
    destroy_transfer_runtime(&runtime);
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_peer_protocols(&runtime);
}

static void test_ack_backpressure(void)
{
    struct active_runtime runtime;
    struct active_peer *a = &runtime.peers[0], *b = &runtime.peers[1];
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    uint32_t initial = 0U, next = 0U;

    initialise_runtime(&runtime);
    captured_count = 0U;
    open_nisca(a, 100U);
    open_nisca(b, runtime.now_ms + 1U);
    const uint32_t delay = a->transport_config.delayed_ack_ms;
    uint64_t deadline = runtime.now_ms + delay;
    CHECK(mscpd_nisca_peer_next_transmit_sequence(a->peer, &initial) == MSCPD_NISCA_OK);
    captured_count = 0U;
    injected_sends = 0U;
    injected_send_status = MSCPD_PACKET_AGAIN;
    request_immediate_ack(a, 1U);
    CHECK(!runtime.failed && injected_sends == 1U && captured_count == 0U);
    CHECK(peer_busy(a) && !peer_busy(b));
    /* While A is waiting, B can send. Further RSVP packets on A should
     * advance the watermark without causing a retry storm or timer drift. */
    injected_send_status = MSCPD_PACKET_OK;
    request_immediate_ack(b, 1U);
    CHECK(captured_count == 1U);
    tick_ack(a, deadline - 1U);
    request_immediate_ack(a, 2U);
    CHECK(captured_count == 1U);
    injected_send_status = MSCPD_PACKET_AGAIN;
    tick_ack(a, deadline);
    CHECK(injected_sends == 2U && !runtime.failed);
    injected_send_status = MSCPD_PACKET_OK;
    tick_ack(a, deadline + delay);
    tick_ack(a, deadline + 2U * delay);
    CHECK(captured_count == 2U && !runtime.failed);
    CHECK(!peer_busy(a));
    if (captured_count == 2U) {
        CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[1].bytes, captured[1].size},
            &envelope, &error) == MSCPD_WIRE_OK);
        CHECK(mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK);
        CHECK(tr.flags == ACTIVE_TR_ACK_EXT && tr.ack_sequence == 2U && tr.last_accepted == 2U);
        CHECK(tr.ppc.size == 0U && tr.remote_channel_sequence == mscpd_nisca_peer_remote_channel_sequence(a->peer));
    }
    CHECK(mscpd_nisca_peer_tx_cached(a->peer) == 0U);
    CHECK(mscpd_nisca_peer_next_transmit_sequence(a->peer, &next) == MSCPD_NISCA_OK && next == initial);

    /* Block the delayed ACK and a retransmission on the same tick. */
    const uint8_t payload[] = {MSCPD_PPC_SNT_SEQ, 0x12U, 0x34U};
    uint32_t cached = 0U;
    CHECK(send_transfer_ppc(a, (struct mscpd_span){payload, sizeof(payload)}, true, &cached));
    CHECK(cached == initial);
    deadline = runtime.now_ms + a->transport_config.retransmit_initial_ms;
    tick_ack(a, deadline - delay);
    struct mscpd_nisca_tr15 incoming = {
        .flags = ACTIVE_TR_SEQUENCE_EXT, .ack_sequence = cached - 1U,
        .remote_channel_sequence = a->transport_config.local_channel_sequence,
        .message_sequence = 3U, .ppc = {payload, sizeof(payload)}
    };
    CHECK(mscpd_nisca_peer_on_tr(a->peer, &incoming, runtime.now_ms, ack_action, a) == MSCPD_NISCA_OK);
    captured_count = injected_sends = 0U;
    injected_send_status = MSCPD_PACKET_AGAIN;
    tick_ack(a, deadline);
    CHECK(!runtime.failed && injected_sends == 2U && captured_count == 0U);
    CHECK(mscpd_nisca_peer_tx_cached(a->peer) == 1U);
    injected_send_status = MSCPD_PACKET_OK;
    tick_ack(a, deadline + delay);
    tick_ack(a, deadline + a->transport_config.retransmit_maximum_ms);
    CHECK(!runtime.failed && captured_count == 2U);
    if (captured_count == 2U) {
        CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[1].bytes, captured[1].size},
            &envelope, &error) == MSCPD_WIRE_OK);
        CHECK(mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK);
        CHECK(tr.message_sequence == cached && tr.ack_sequence == 3U);
        CHECK(tr.ppc.size == sizeof(payload) && memcmp(tr.ppc.data, payload, sizeof(payload)) == 0);
    }
    CHECK(mscpd_nisca_peer_next_transmit_sequence(a->peer, &next) == MSCPD_NISCA_OK && next == initial + 1U);
    acknowledge_all_transmitted(a);

    /* A closed channel cannot send its old ACK after reopening. */
    injected_send_status = MSCPD_PACKET_AGAIN;
    request_immediate_ack(a, 4U);
    injected_send_status = MSCPD_PACKET_OK;
    CHECK(mscpd_nisca_peer_close(a->peer, process_action, a) == MSCPD_NISCA_OK);
    open_nisca(a, runtime.now_ms + 1U);
    captured_count = 0U;
    tick_ack(a, runtime.now_ms + delay);
    CHECK(!runtime.failed && captured_count == 0U);

    /* Sustained local pressure exhausts only the affected channel. */
    injected_send_status = MSCPD_PACKET_AGAIN;
    injected_sends = 0U;
    request_immediate_ack(a, 1U);
    for (unsigned int i = 0; i < a->transport_config.maximum_retransmits; ++i) {
        tick_ack(a, runtime.now_ms + delay);
        CHECK(service_peer_channel_close(a));
    }
    CHECK(injected_sends == 1U + a->transport_config.maximum_retransmits);
    CHECK(!runtime.failed && !a->channel_opened && b->channel_opened);
    injected_send_status = MSCPD_PACKET_OK;
    request_immediate_ack(b, 2U);
    CHECK(captured_count == 1U && !runtime.failed);
    injected_send_status = MSCPD_PACKET_SYSTEM_ERROR;
    request_immediate_ack(b, 3U);
    CHECK(runtime.failed);
    injected_send_status = MSCPD_PACKET_OK;
    captured_count = 0U;
    destroy_transfer_runtime(&runtime);
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_peer_protocols(&runtime);
}

static void read_at_full_credit(struct active_runtime *runtime, uint16_t credits)
{
    struct mscpd_scs_connection_info connections[2];
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[0].worker), POLLIN, 0
    };
    uint8_t command[36];
    uint8_t application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};

    for (size_t h = 0U; h < 2U; ++h) {
        struct active_peer *peer = &runtime->peers[h];

        CHECK(mscpd_scs_session_connection_info(peer->scs,
            peer->current_mscp_connection, &connections[h]));
        CHECK(connections[h].peer_credit_available == credits);
        acknowledge_all_transmitted(peer);
    }
    for (uint32_t i = 0U; i < credits; ++i) {
        for (size_t h = 0U; h < 2U; ++h) {
            struct mscpd_scs_connection_info *info = &connections[h];
            size_t size;

            mscp_command(command, i + 10U, UINT16_C(0x4007), 0x21U);
            CHECK(mscpd_wire_write_le32(body, 12U, MSCPD_STORAGE_BLOCK_SIZE) == MSCPD_WIRE_OK);
            CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
            CHECK(mscpd_wire_write_le32(body, 24U, info->local_connection) == MSCPD_WIRE_OK);
            size = encode_application(application, sizeof(application), info->local_connection,
                info->remote_connection, command, sizeof(command));
            receive_scs(&runtime->peers[h], application, size);
        }
    }
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 2U * credits);
    for (size_t h = 0U; h < 2U; ++h) {
        struct active_peer *peer = &runtime->peers[h];
        CHECK(mscpd_scs_session_connection_info(peer->scs,
            peer->current_mscp_connection, &connections[h]));
        CHECK(connections[h].peer_credit_available == 0U);
    }
    size_t remaining = mscpd_mscp_target_outstanding(runtime->mscp);
    while (remaining > 0U) {
        int ready = poll(&worker, 1U, 1000);

        CHECK(ready == 1);
        if (ready != 1 || runtime->failed) {
            return;
        }
        captured_count = 0U;
        process_storage_completions(runtime, &runtime->units[0]);
        for (size_t h = 0U; h < 2U; ++h) {
            acknowledge_all_transmitted(&runtime->peers[h]);
        }
        CHECK(mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime)
            == MSCPD_MSCP_TARGET_OK);
        size_t outstanding = mscpd_mscp_target_outstanding(runtime->mscp);
        CHECK(outstanding < remaining);
        if (outstanding >= remaining) {
            return;
        }
        remaining = outstanding;
    }
    for (size_t h = 0U; h < 2U; ++h) {
        struct active_peer *peer = &runtime->peers[h];
        CHECK(mscpd_scs_session_connection_info(peer->scs,
            peer->current_mscp_connection, &connections[h]));
        CHECK(connections[h].peer_credit_available == credits);
        CHECK(connections[h].delivered_unreleased == 0U);
    }
    CHECK(!runtime->failed);
}

static void send_without_reply_credit(struct active_peer *peer,
    const struct mscpd_scs_connection_info *info, const uint8_t body[36])
{
    uint8_t message[MSCPD_SCS_WIRE_HARD_MAX];
    size_t size = encode_application(message, sizeof(message), info->local_connection,
        info->remote_connection, body, 36U);
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){message, size}, 6U, 0U) == MSCPD_WIRE_OK);
    receive_scs(peer, message, size);
}

static void grant_reply_credit(struct active_peer *peer,
    const struct mscpd_scs_connection_info *info, uint16_t credit)
{
    uint8_t message[MSCPD_SCS_CONTROL_MAX_SIZE];
    size_t size = encode_control(message, MSCPD_SCS_CR_REQ, 0U, 0U,
        info->local_connection, info->remote_connection);
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){message, size}, 6U, credit)
        == MSCPD_WIRE_OK);
    receive_scs(peer, message, size);
}

static void test_delayed_reply_credits(struct active_peer *peer)
{
    struct mscpd_scs_connection_info info;
    uint8_t body[36];
    const uint16_t count = 64U;

    acknowledge_all_transmitted(peer);
    captured_count = 0U;
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
    uint16_t initial = info.send_credit;
    CHECK(initial > 0U && initial < count);
    for (uint32_t i = 0U; i < count; ++i) {
        mscp_command(body, 200U + i, UINT16_C(0x4007), 0x03U);
        send_without_reply_credit(peer, &info, body);
        if (peer->runtime->failed) {
            return;
        }
    }
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
    CHECK(info.send_credit == 0U && info.delivered_unreleased == count - initial);
    acknowledge_all_transmitted(peer);
    CHECK(runtime_busy(peer->runtime) && peer->waiting_outputs == (size_t)(count - initial));
    grant_reply_credit(peer, &info, count);
    acknowledge_all_transmitted(peer);
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
    CHECK(info.delivered_unreleased == 0U && info.send_credit == initial);
    size_t replies = 0U;
    for (size_t i = 0U; i < captured_count; ++i) {
        struct mscpd_scs_message scs;
        struct mscpd_mscp_message end;
        struct mscpd_wire_error error;
        if (decode_captured_scs(i, &scs) && scs.type == MSCPD_SCS_APPL_MSG) {
            CHECK(mscpd_mscp_decode(scs.body, &end, &error) == MSCPD_WIRE_OK);
            CHECK(end.is_end && end.header.command_reference == 200U + replies);
            CHECK(scs.credit == 1U);
            ++replies;
        }
    }
    CHECK(replies == count);
}

static void test_waiting_read_reply(
    struct active_peer *peer, bool abort_read, struct active_peer *stalled
)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_scs_connection_info info;
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[0].worker), POLLIN, 0
    };
    uint8_t command[36];
    struct mscpd_mut_span body = {command, sizeof(command)};
    const uint16_t replies = abort_read ? 2U : 1U;
    captured_count = 0U;
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
    for (uint32_t i = 0U; i < info.send_credit; ++i) {
        mscp_command(command, 300U + i, UINT16_C(0x4007), 0x03U);
        send_without_reply_credit(peer, &info, command);
    }
    acknowledge_all_transmitted(peer);
    mscp_command(command, 400U, UINT16_C(0x4007), 0x21U);
    CHECK(mscpd_wire_write_le32(body, 12U, MSCPD_STORAGE_BLOCK_SIZE) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 24U, info.local_connection) == MSCPD_WIRE_OK);
    send_without_reply_credit(peer, &info, command);
    CHECK(poll(&worker, 1U, 1000) == 1);
    if (stalled != NULL) {
        /* A real file read has completed but the reactor has not collected it. */
        service_discovery_present(stalled, MSCPD_SCS_SERVICE_TMSCP_TAPE);
        runtime->now_ms = stalled->service_discovery_deadline_ms;
        CHECK(peer_busy(peer) && !peer_busy(stalled));
        CHECK(tick_service_discovery(stalled));
        CHECK(stalled->service_discovery_restarts == 1U && !stalled->channel_opened);
        CHECK(peer->channel_opened && !runtime->failed);
    }
    process_storage_completions(runtime, &runtime->units[0]);
    CHECK(!runtime->failed && peer->waiting_outputs == 1U);
    CHECK(peer_busy(peer));
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 1U);
    if (abort_read) {
        mscp_command(command, 401U, UINT16_C(0x4007), 0x01U);
        CHECK(mscpd_wire_write_le32(body, 12U, 400U) == MSCPD_WIRE_OK);
        send_without_reply_credit(peer, &info, command);
        CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
        CHECK(peer->waiting_outputs == 2U);
    }
    grant_reply_credit(peer, &info, replies);
    acknowledge_all_transmitted(peer);
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
    CHECK(info.delivered_unreleased == 0U && info.send_credit == 0U);
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
    CHECK(!runtime->failed && peer->waiting_outputs == 0U);
}

/* Leave a WRITE waiting for its payload. The caller can exercise a second
 * disk before returning this PPC data segment to the first disk. */
static bool hold_unit1_write(
    struct active_peer *peer, const struct mscpd_scs_connection_info *info,
    uint32_t reference, uint32_t lbn, uint8_t *segment
)
{
    uint8_t command[36];
    uint8_t application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    size_t first = captured_count;
    size_t size;

    mscp_command(command, reference, UINT16_C(0x4001), 0x22U);
    CHECK(mscpd_wire_write_le32(body, 28U, lbn) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 12U, MSCPD_STORAGE_BLOCK_SIZE) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 24U, info->local_connection) == MSCPD_WIRE_OK);
    size = encode_application(application, sizeof(application), info->local_connection,
        info->remote_connection, command, sizeof(command));
    receive_scs(peer, application, size);
    for (size_t i = first; i < captured_count; ++i) {
        if (mscpd_nisca_decode_envelope((struct mscpd_span){captured[i].bytes, captured[i].size},
                &envelope, &error) == MSCPD_WIRE_OK && envelope.body_kind == MSCPD_NISCA_BODY_TR
            && mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK
            && tr.ppc.size == 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
            && tr.ppc.data[0] == MSCPD_PPC_REQ_DAT0) {
            segment[0] = MSCPD_PPC_RET_DAT_LP;
            memcpy(segment + 1U, tr.ppc.data + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE);
            memset(segment + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, 0xa5, MSCPD_STORAGE_BLOCK_SIZE);
            return true;
        }
    }
    return false;
}

enum group_test { SINGLE, DISCOVERY, READ_LIFETIME, LARGE_DISK, LARGE_HSC50, MIXED_DISK, GROUP_OK, BUSY_DISK, SYNC_ERROR, WRITE_ERROR, DETACH_DURING_SYNC,
    DISCONNECT_DURING_SYNC, CONSOLE_BESIDE_DISK, COMPARE_READ, COMPARE_READ_ONLY, CONSOLE_BESIDE_COMPARE, COMPARE_ERROR_LOG };

struct group_io {
    enum group_test mode;
    unsigned writes;
    unsigned syncs;
    bool wrong_order;
    int reached[2];
    int proceed[2];
};

static ssize_t group_pwrite(void *context, int fd, const void *data, size_t length, off_t offset)
{
    struct group_io *io = context;
    if (offset != (off_t)io->writes * MSCPD_STORAGE_BLOCK_SIZE) {
        io->wrong_order = true;
    }
    ++io->writes;
    if (io->mode == WRITE_ERROR && io->writes == 6U) {
        errno = ENOSPC;
        return -1;
    }
    return pwrite(fd, data, length, offset);
}

static int group_sync(void *context, int fd)
{
    struct group_io *io = context;
    uint8_t byte = 1U;
    ++io->syncs;
    if (io->syncs == 1U) {
        struct pollfd resume = {io->proceed[0], POLLIN, 0};
        if (write(io->reached[1], &byte, 1U) != 1 || poll(&resume, 1U, 5000) != 1
            || read(io->proceed[0], &byte, 1U) != 1) {
            errno = EIO;
            return -1;
        }
    }
    if (io->mode == SYNC_ERROR) {
        errno = EIO;
        return -1;
    }
    return fdatasync(fd);
}

static void exercise_group(struct active_runtime *runtime, struct group_io *io,
    int image, const struct mscpd_scs_connection_info *connections[2])
{
    enum { count = 16 };
    uint8_t segments[count][1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t block[MSCPD_STORAGE_BLOCK_SIZE];
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0
    };

    for (unsigned i = 0; i < count; ++i) {
        struct active_peer *peer = &runtime->peers[i % 2U];
        if (!hold_unit1_write(peer, connections[i % 2U], 100U + i, i, segments[i])) {
            CHECK(false);
            return;
        }
        memset(segments[i] + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, (int)i + 1, sizeof(block));
        acknowledge_all_transmitted(peer);
    }
    captured_count = 0U;
    for (unsigned left = count; left != 0U; --left) {
        unsigned i = io->mode == BUSY_DISK ? count - left : left - 1U;
        process_ppc(&runtime->peers[i % 2U], (struct mscpd_span){segments[i], sizeof(segments[i])});
        CHECK(!runtime->failed);
        if (i != 0U) {
            CHECK(poll(&worker, 1U, 0) == 0);
        }
    }
    if (io->mode != WRITE_ERROR) {
        uint8_t byte = 1U;
        struct pollfd reached = {io->reached[0], POLLIN, 0};
        CHECK(poll(&reached, 1U, 1000) == 1);
        CHECK(poll(&worker, 1U, 0) == 0);
        CHECK(captured_count == 0U);
        if (io->mode == DETACH_DURING_SYNC) {
            CHECK(detach_mscp_host(&runtime->peers[0]));
            ++runtime->peers[0].vc_generation;
            CHECK(attach_mscp_host(&runtime->peers[0]));
        } else if (io->mode == DISCONNECT_DURING_SYNC) {
            /* The host closes while its writes are in the worker. Its END
             * replies must be dropped, not sent on the closing connection. */
            uint8_t control[MSCPD_SCS_CONTROL_MAX_SIZE];
            size_t size = encode_control(control, MSCPD_SCS_DISC_REQ, 0U, 0U,
                connections[0]->local_connection, connections[0]->remote_connection);
            receive_scs(&runtime->peers[0], control, size);
            acknowledge_all_transmitted(&runtime->peers[0]);
            captured_count = 0U;
        }
        CHECK(write(io->proceed[1], &byte, 1U) == 1);
    }
    CHECK(poll(&worker, 1U, 1000) == 1);
    process_storage_completions(runtime, &runtime->units[1]);
    if (io->mode == BUSY_DISK) {
        CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == count - 1U);
        CHECK(mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(poll(&worker, 1U, 1000) == 1);
        process_storage_completions(runtime, &runtime->units[1]);
    }
    CHECK(!runtime->failed && mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
    CHECK(!io->wrong_order);
    CHECK(io->writes == (io->mode == WRITE_ERROR ? 6U : count));
    unsigned expected_syncs = io->mode == BUSY_DISK ? 2U : 1U;
    CHECK(io->syncs == (io->mode == WRITE_ERROR ? 0U : expected_syncs));
    bool success = io->mode != WRITE_ERROR && io->mode != SYNC_ERROR;
    bool one_host = io->mode == DETACH_DURING_SYNC || io->mode == DISCONNECT_DURING_SYNC;
    unsigned next = one_host ? 1U : 0U;
    for (size_t i = 0; i < captured_count; ++i) {
        struct mscpd_scs_message scs;
        struct mscpd_mscp_message end;
        struct mscpd_wire_error error;
        if (!decode_captured_scs(i, &scs) || scs.type != MSCPD_SCS_APPL_MSG) {
            continue;
        }
        CHECK(mscpd_mscp_decode(scs.body, &end, &error) == MSCPD_WIRE_OK);
        CHECK(end.is_end && end.header.command_reference == 100U + next);
        CHECK(scs.destination_connection == connections[next % 2U]->remote_connection);
        CHECK(end.header.modifier_status == (success ? 0U : 11U));
        CHECK(end.transfer.byte_count == (success ? sizeof(block) : 0U));
        next += one_host ? 2U : 1U;
    }
    CHECK(next == (one_host ? count + 1U : count));
    for (unsigned i = 0; i < count; ++i) {
        CHECK(pread(image, block, sizeof(block), (off_t)i * (off_t)sizeof(block)) == (ssize_t)sizeof(block));
        uint8_t expected = io->mode == WRITE_ERROR && i >= 5U ? 0U : (uint8_t)(i + 1U);
        uint8_t expected_block[MSCPD_STORAGE_BLOCK_SIZE];
        memset(expected_block, expected, sizeof(expected_block));
        CHECK(memcmp(block, expected_block, sizeof(block)) == 0);
    }
    CHECK(mscpd_mscp_target_host_online(runtime->mscp, runtime->peers[1].mscp_host) == success);
    if (io->mode == DISCONNECT_DURING_SYNC) {
        uint8_t control[MSCPD_SCS_CONTROL_MAX_SIZE];
        struct mscpd_scs_connection_info closing;
        struct mscpd_mscp_message end;
        size_t size;

        /* The handshake finishes after the worker is done, and the other
         * host's disk service carries on. */
        CHECK(mscpd_scs_session_connection_info(runtime->peers[0].scs,
            runtime->peers[0].current_mscp_connection, &closing)
            && closing.state == MSCPD_SCS_CONNECTION_DISCONNECT_MATCH);
        size = encode_control(control, MSCPD_SCS_DISC_RSP, 0U, 0U,
            connections[0]->local_connection, connections[0]->remote_connection);
        receive_scs(&runtime->peers[0], control, size);
        CHECK(!mscpd_scs_session_connection_info(runtime->peers[0].scs,
            runtime->peers[0].current_mscp_connection, &closing));
        CHECK(!runtime->failed && runtime->peers[0].mscp_host_attached);
        acknowledge_all_transmitted(&runtime->peers[1]);
        end = send_mscp_command(&runtime->peers[1], 200U, UINT16_C(0x4001), 0x03U);
        CHECK(end.is_end && end.header.modifier_status == 0U);
    }
}

/* Each connection has eight credits. The burst fills both grants on one disk. */
enum { MIXED_DEPTH = 16, MIXED_BYTES = 4096, MIXED_EXTENTS = 6, MIXED_ROUNDS = 4 };
static const unsigned mixed_extent[MIXED_DEPTH] = {0, 0, 1, 2, 3, 4, 5, 2, 0, 5, 1, 3, 1, 4, 0, 2};

struct mixed_counts {
    size_t dirty_bytes;
    unsigned groups[MIXED_DEPTH + 1];
};

static ssize_t mixed_pwrite(void *context, int fd, const void *data, size_t size, off_t offset)
{
    struct mixed_counts *counts = context;
    ssize_t written = pwrite(fd, data, size, offset);
    if (written > 0) {
        counts->dirty_bytes += (size_t)written;
    }
    return written;
}

static int mixed_sync(void *context, int fd)
{
    struct mixed_counts *counts = context;
    int result = fdatasync(fd);
    if (result == 0) {
        size_t group = counts->dirty_bytes / MIXED_BYTES;
        if (group > MIXED_DEPTH || counts->dirty_bytes % MIXED_BYTES != 0U) {
            group = 0U;
        }
        ++counts->groups[group];
        counts->dirty_bytes = 0U;
    }
    return result;
}

struct mixed_command {
    struct active_peer *peer;
    const struct mscpd_scs_connection_info *connection;
    uint32_t lbn;
    uint32_t reference;
    unsigned version;
    unsigned bytes;
    size_t transferred;
    bool write;
    bool ended;
};

static void mixed_data(uint8_t *data, size_t size, size_t offset, unsigned version)
{
    for (size_t i = 0; i < size; ++i) {
        size_t position = offset + i;
        data[i] = version == 0U ? 0U : (uint8_t)(version + position + (position >> 8));
    }
}

static void submit_mixed_command(const struct mixed_command *cmd, unsigned slot)
{
    uint8_t command[36], application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};
    /* The two clients deliberately reuse the same command references. */
    mscp_command(command, cmd->reference, UINT16_C(0x4001), cmd->write ? 0x22U : 0x21U);
    CHECK(mscpd_wire_write_le32(body, 12U, cmd->bytes) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 20U, slot + 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 24U, cmd->connection->local_connection) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 28U, cmd->lbn)
        == MSCPD_WIRE_OK);
    size_t size = encode_application(application, sizeof(application),
        cmd->connection->local_connection, cmd->connection->remote_connection, command, sizeof(command));
    receive_scs(cmd->peer, application, size);
}

static bool return_mixed_write(struct mixed_command *cmd, struct mscpd_scs_block_descriptor descriptor)
{
    struct mscpd_wire_error error;
    enum { chunk = 1024 };
    uint8_t packet[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + chunk];
    if (!cmd->write || cmd->transferred != 0U || descriptor.transfer_length != cmd->bytes
        || descriptor.send_offset != 0U || descriptor.receive_offset != 0U) {
        return false;
    }
    for (unsigned offset = 0U; offset < cmd->bytes; offset += chunk) {
        unsigned size = cmd->bytes - offset;
        if (size > chunk) {
            size = chunk;
        }
        descriptor.send_offset = offset;
        descriptor.receive_offset = offset;
        descriptor.transfer_length = cmd->bytes - offset;
        packet[0] = offset + size == cmd->bytes ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        if (mscpd_scs_encode_block_descriptor(&descriptor, (struct mscpd_mut_span){
                packet + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE}, &error) != MSCPD_WIRE_OK) {
            return false;
        }
        mixed_data(packet + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, size, offset, cmd->version);
        process_ppc(cmd->peer, (struct mscpd_span){packet, 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + size});
        cmd->transferred += size;
    }
    return !cmd->peer->runtime->failed;
}

static bool mixed_frame(struct mixed_command cmds[MIXED_DEPTH], size_t frame)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    if (mscpd_nisca_decode_envelope((struct mscpd_span){captured[frame].bytes, captured[frame].size},
            &envelope, &error) != MSCPD_WIRE_OK || envelope.body_kind != MSCPD_NISCA_BODY_TR
        || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK) {
        return false;
    }
    if (tr.ppc.size == 0U) {
        return true;
    }
    struct mscpd_span payload = {tr.ppc.data + 1U, tr.ppc.size - 1U};
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_scs_message reply;
    struct mscpd_span data = {0};
    uint8_t opcode = tr.ppc.data[0];
    struct mixed_command *cmd = NULL;

    if (opcode == MSCPD_PPC_SNT_SEQ) {
        if (mscpd_scs_decode_message(payload, &reply, &error) != MSCPD_WIRE_OK
            || reply.type != MSCPD_SCS_APPL_MSG) {
            return false;
        }
    } else {
        if (opcode == MSCPD_PPC_SNT_DATWM_LP) {
            struct mscpd_scs_block_lp final;
            if (mscpd_scs_decode_block_lp(payload, &final, &error) != MSCPD_WIRE_OK) {
                return false;
            }
            reply = final.message;
            descriptor = final.descriptor;
            data = final.data;
        } else if (opcode == MSCPD_PPC_REQ_DAT0 || opcode == MSCPD_PPC_SNT_DATWM) {
            if (mscpd_scs_decode_block_descriptor(payload, &descriptor, &error) != MSCPD_WIRE_OK) {
                return false;
            }
            data = (struct mscpd_span){payload.data + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE,
                payload.size - MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE};
        } else {
            return false;
        }
        uint32_t name = opcode == MSCPD_PPC_REQ_DAT0 ? descriptor.send_name : descriptor.receive_name;
        if (name == 0U || name > MIXED_DEPTH) {
            return false;
        }
        cmd = &cmds[name - 1U];
        if (cmd->connection == NULL || cmd->ended || descriptor.local_connection != cmd->connection->local_connection
            || memcmp(envelope.destination_mac, cmd->peer->transport_config.remote_ethernet, 6U) != 0) {
            return false;
        }
        if (opcode == MSCPD_PPC_REQ_DAT0) {
            return data.size == 0U && return_mixed_write(cmd, descriptor);
        }
        uint8_t expected[MSCPD_TRANSFER_SEGMENT_HARD_MAX];
        if (data.size > sizeof(expected)) {
            return false;
        }

        if (cmd->write || descriptor.receive_offset != cmd->transferred
            || data.size > cmd->bytes - cmd->transferred) {
            return false;
        }
        mixed_data(expected, data.size, cmd->transferred, cmd->version);
        if (memcmp(data.data, expected, data.size) != 0) {
            return false;
        }
        cmd->transferred += data.size;
        if (opcode == MSCPD_PPC_SNT_DATWM) {
            return true;
        }
    }

    struct mscpd_mscp_message end;
    if (mscpd_mscp_decode(reply.body, &end, &error) != MSCPD_WIRE_OK || !end.is_end
        || end.header.modifier_status != 0U || end.header.unit != UINT16_C(0x4001)) {
        return false;
    }
    for (unsigned i = 0; i < MIXED_DEPTH; ++i) {
        struct mixed_command *owner = &cmds[i];
        if (owner->connection == NULL || end.header.command_reference != owner->reference
            || reply.destination_connection != owner->connection->remote_connection) {
            continue;
        }
        if (reply.type != MSCPD_SCS_APPL_MSG || reply.source_connection != owner->connection->local_connection
            || (cmd != NULL && cmd != owner) || owner->ended || owner->transferred != owner->bytes
            || end.transfer.byte_count != owner->bytes
            || owner->write != (opcode == MSCPD_PPC_SNT_SEQ)
            || end.header.opcode != (owner->write ? 0x22U : 0x21U)
            || memcmp(envelope.destination_mac, owner->peer->transport_config.remote_ethernet, 6U) != 0) {
            return false;
        }
        owner->ended = true;
        return true;
    }
    return false;
}

static bool finish_mixed_burst(struct active_runtime *runtime, struct mixed_command cmds[MIXED_DEPTH],
    unsigned first, unsigned count, unsigned max_bytes)
{
    struct pollfd worker = {mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0};
    for (unsigned pass = 0; pass < count * (8U + max_bytes / 512U) && !runtime->failed; ++pass) {
        for (size_t frame = 0U; frame < captured_count; ++frame) {
            if (!mixed_frame(cmds, frame)) {
                return false;
            }
        }
        captured_count = 0U;
        for (size_t h = 0; h < 2U; ++h) {
            if (mscpd_nisca_peer_tx_cached(runtime->peers[h].peer) != 0U) {
                acknowledge_transmitted(&runtime->peers[h]);
            }
        }
        if (mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime) != MSCPD_MSCP_TARGET_OK) {
            return false;
        }
        if (captured_count != 0U) {
            continue;
        }
        if (mscpd_mscp_target_outstanding(runtime->mscp) == 0U) {
            for (unsigned i = first; i < first + count; ++i) {
                if (!cmds[i].ended) {
                    return false;
                }
            }
            return !runtime->failed;
        }
        if (poll(&worker, 1U, 1000) != 1) {
            return false;
        }
        process_storage_completions(runtime, &runtime->units[1]);
    }
    return false;
}

static bool mixed_burst(struct active_runtime *runtime, struct mixed_command cmds[MIXED_DEPTH],
    unsigned first, unsigned count)
{
    captured_count = 0U;
    unsigned max_bytes = 0;
    for (unsigned i = first; i < first + count; ++i) {
        if (cmds[i].bytes > max_bytes) {
            max_bytes = cmds[i].bytes;
        }
        submit_mixed_command(&cmds[i], i);
    }
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == count);
    return finish_mixed_burst(runtime, cmds, first, count, max_bytes);
}

static void exercise_mixed_disk(struct active_runtime *runtime, struct mixed_counts *counts,
    int image, const struct mscpd_scs_connection_info *connections[2])
{
    /* Every READ ends a candidate write group. The eight consecutive
     * writes include an overwrite and several disjoint destinations. */
    static const struct {
        char order[MIXED_DEPTH + 1];
        unsigned longest_write_run;
    } patterns[] = {
        {"WRRRRWRRRRWRRRWR", 1}, {"WRWRRWWRRWWRWRWR", 2},
        {"WWWWWWWWRRRRRRRR", 8}, {"WRWWWWWRWWWRWWRW", 5}
    };
    unsigned versions[MIXED_EXTENTS] = {0};
    unsigned version = 0;
    for (size_t p = 0; p < sizeof(patterns) / sizeof(patterns[0]); ++p) {
        unsigned writes = 0;
        *counts = (struct mixed_counts){0};
        struct timespec start, stop;
        CHECK(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
        for (unsigned round = 0; round < MIXED_ROUNDS; ++round) {
            struct mixed_command cmds[MIXED_DEPTH] = {0};
            for (unsigned i = 0; i < MIXED_DEPTH; ++i) {
                unsigned host = (i + round) % 2U;
                cmds[i].peer = &runtime->peers[host];
                cmds[i].connection = connections[host];
                cmds[i].write = patterns[p].order[i] == 'W';
                if (cmds[i].write) {
                    versions[mixed_extent[i]] = ++version;
                    ++writes;
                }
                cmds[i].reference = i / 2U + 1U;
                cmds[i].lbn = mixed_extent[i] * (MIXED_BYTES / MSCPD_STORAGE_BLOCK_SIZE);
                cmds[i].bytes = MIXED_BYTES;
                cmds[i].version = versions[mixed_extent[i]];
            }
            if (!mixed_burst(runtime, cmds, 0U, MIXED_DEPTH)) {
                (void)fprintf(stderr, "Mixed disk trace failed: %s round %u\n", patterns[p].order, round);
                CHECK(false);
                return;
            }
            for (unsigned h = 0; h < 2U; ++h) {
                struct mscpd_scs_connection_info info;
                CHECK(mscpd_scs_session_connection_info(runtime->peers[h].scs,
                    runtime->peers[h].current_mscp_connection, &info));
                CHECK(info.peer_credit_available == MSCPD_MSCP_CREDITS_DEFAULT && info.delivered_unreleased == 0U);
            }
        }
        CHECK(clock_gettime(CLOCK_MONOTONIC, &stop) == 0);
        uint64_t elapsed = (uint64_t)(stop.tv_sec - start.tv_sec) * UINT64_C(1000000000)
            + (uint64_t)stop.tv_nsec - (uint64_t)start.tv_nsec;
        for (unsigned i = 0; i < MIXED_EXTENTS; ++i) {
            uint8_t actual[MIXED_BYTES], expected[MIXED_BYTES];
            mixed_data(expected, sizeof(expected), 0U, versions[i]);
            CHECK(pread(image, actual, sizeof(actual), (off_t)i * MIXED_BYTES) == (ssize_t)sizeof(actual));
            CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
        }
        CHECK(counts->groups[0] == 0U && counts->dirty_bytes == 0U);
        unsigned accounted = 0;
        printf("mixed_disk pattern=%s reads=%u writes=%u elapsed_ns=%" PRIu64 " groups=",
            patterns[p].order, MIXED_ROUNDS * MIXED_DEPTH - writes, writes, elapsed);
        for (unsigned n = 1; n <= MIXED_DEPTH; ++n) {
            if (counts->groups[n] != 0U) {
                printf(" %u:%u", n, counts->groups[n]);
                CHECK(n <= patterns[p].longest_write_run);
                accounted += n * counts->groups[n];
            }
        }
        puts("");
        CHECK(accounted == writes);
        if (patterns[p].longest_write_run == 8U) {
            /* After the overwrite completes, multiple disjoint payloads
             * have arrived before the next worker completion is drained. */
            CHECK(counts->groups[1] < writes);
        }
    }
}

static size_t disk_payload_bytes(const struct active_runtime *runtime)
{
    size_t bytes = 0U;

    for (size_t i = 0U; i < ACTIVE_IO_SLOTS; ++i) {
        if (runtime->reads[i].buffer != NULL) {
            bytes += runtime->reads[i].length;
        }
    }
    return bytes;
}

static bool await_disk_completion(struct active_runtime *runtime)
{
    struct pollfd worker = {mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0};
    if (poll(&worker, 1U, 1000) != 1 || (worker.revents & POLLIN) == 0) {
        return false;
    }
    process_storage_completions(runtime, &runtime->units[1]);
    return !runtime->failed;
}

static bool exercise_delayed_read_ack(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *connections[2])
{
    struct mixed_command cmds[MIXED_DEPTH] = {0};
    captured_count = 0U;
    for (unsigned i = 0; i < 4U; ++i) {
        unsigned h = i == 1U || i == 2U ? 1U : 0U;
        cmds[i].peer = &runtime->peers[h];
        cmds[i].connection = connections[h];
        cmds[i].reference = 20U + i;
        cmds[i].lbn = 1U;
        cmds[i].bytes = MSCPD_STORAGE_BLOCK_SIZE;
        cmds[i].write = i == 2U;
        cmds[i].version = i < 2U ? 0U : 1U;
        submit_mixed_command(&cmds[i], i);
    }
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 4U);
    CHECK(disk_payload_bytes(runtime) == 2U * MSCPD_STORAGE_BLOCK_SIZE);
    for (unsigned pass = 0; pass < 2U && !(cmds[0].ended && cmds[1].ended); ++pass) {
        if (!await_disk_completion(runtime)) {
            return false;
        }
        for (size_t frame = 0; frame < captured_count; ++frame) {
            if (!mixed_frame(cmds, frame)) {
                return false;
            }
        }
        captured_count = 0U;
    }
    CHECK(cmds[0].ended && cmds[1].ended && cmds[2].transferred == 0U && !cmds[3].ended);
    acknowledge_all_transmitted(&runtime->peers[1]);
    CHECK(mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime) == MSCPD_MSCP_TARGET_OK);
    CHECK(captured_count == 0U && disk_payload_bytes(runtime) == MSCPD_STORAGE_BLOCK_SIZE);
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 3U);
    acknowledge_all_transmitted(&runtime->peers[0]);
    CHECK(mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime) == MSCPD_MSCP_TARGET_OK);
    /* The write replaces the block. The last read must return the new bytes. */
    return finish_mixed_burst(runtime, cmds, 2U, 2U, MSCPD_STORAGE_BLOCK_SIZE);
}

static bool exercise_read_cancel(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *connections[2], bool disconnect)
{
    struct mixed_command cmds[MIXED_DEPTH] = {0};
    struct active_peer *first = &runtime->peers[0];
    struct active_peer *second = &runtime->peers[1];
    for (unsigned i = 0; i < 3U; ++i) {
        unsigned h = i == 2U ? 1U : 0U;
        cmds[i].peer = &runtime->peers[h];
        cmds[i].connection = connections[h];
        cmds[i].reference = i == 0U ? 10U : 11U;
        cmds[i].bytes = MSCPD_STORAGE_BLOCK_SIZE;
    }
    captured_count = 0U;
    submit_mixed_command(&cmds[0], 0U);
    if (!await_disk_completion(runtime)) {
        return false;
    }
    for (size_t i = 0U; i < captured_count; ++i) {
        if (!mixed_frame(cmds, i)) {
            return false;
        }
    }
    CHECK(cmds[0].ended && mscpd_transfer_active(first->transfer) == 1U);

    /* Hold the ACK for the first read. The two storage reads deliberately
     * use the same command reference on different connections. */
    captured_count = 0U;
    submit_mixed_command(&cmds[1], 1U);
    submit_mixed_command(&cmds[2], 2U);
    CHECK(disk_payload_bytes(runtime) == 3U * MSCPD_STORAGE_BLOCK_SIZE);
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 3U);
    if (disconnect) {
        struct mscpd_nisca_action closed = {.type = MSCPD_NISCA_ACTION_CHANNEL_CLOSED,
            .vc_generation = first->vc_generation};
        struct mscpd_mscp_host_handle old_host = first->mscp_host;
        process_action(first, &closed);
        CHECK(!mscp_host_equal(old_host, first->mscp_host));
        CHECK(!mscpd_mscp_target_host_online(runtime->mscp, first->mscp_host));
    } else {
        uint8_t command[36], application[MSCPD_SCS_WIRE_HARD_MAX];
        mscp_command(command, 12U, UINT16_C(0x4001), 0x01U);
        CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){command, sizeof(command)},
            12U, cmds[1].reference) == MSCPD_WIRE_OK);
        size_t size = encode_application(application, sizeof(application), connections[0]->local_connection,
            connections[0]->remote_connection, command, sizeof(command));
        receive_scs(first, application, size);
    }
    unsigned aborted_reads = 0U, abort_replies = 0U;
    for (unsigned pass = 0U; pass < 8U; ++pass) {
        for (size_t i = 0; i < captured_count; ++i) {
            struct mscpd_scs_message scs;
            if (decode_captured_scs(i, &scs) && scs.type == MSCPD_SCS_APPL_MSG) {
                struct mscpd_mscp_message end;
                struct mscpd_wire_error error;
                if (disconnect || scs.destination_connection != connections[0]->remote_connection
                    || scs.source_connection != connections[0]->local_connection
                    || mscpd_mscp_decode(scs.body, &end, &error) != MSCPD_WIRE_OK
                    || !end.is_end || end.header.unit != UINT16_C(0x4001)) {
                    return false;
                }
                if (end.header.opcode == 0x21U && end.header.command_reference == 11U
                    && end.header.modifier_status == 2U && end.transfer.byte_count == 0U) {
                    ++aborted_reads;
                } else if (end.header.opcode == 0x01U && end.header.command_reference == 12U
                    && end.header.modifier_status == 0U) {
                    ++abort_replies;
                } else {
                    return false;
                }
            } else if (!mixed_frame(cmds, i)) {
                return false;
            }
        }
        captured_count = 0U;
        if (!disconnect) {
            acknowledge_all_transmitted(first);
        }
        acknowledge_all_transmitted(second);
        if (captured_count != 0U) {
            continue;
        }
        if (disk_payload_bytes(runtime) == 0U) {
            break;
        }
        if (!await_disk_completion(runtime)) {
            return false;
        }
    }
    CHECK(cmds[2].ended && !cmds[1].ended);
    CHECK(aborted_reads == (disconnect ? 0U : 1U) && abort_replies == aborted_reads);
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U && disk_payload_bytes(runtime) == 0U);
    CHECK(mscpd_transfer_active(first->transfer) == 0U && mscpd_transfer_active(second->transfer) == 0U);
    for (unsigned h = disconnect ? 1U : 0U; h < 2U; ++h) {
        struct mscpd_scs_connection_info info;
        struct active_peer *peer = &runtime->peers[h];
        CHECK(mscpd_mscp_target_host_online(runtime->mscp, peer->mscp_host));
        CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info));
        CHECK(info.delivered_unreleased == 0U && info.peer_credit_available == MSCPD_MSCP_CREDITS_DEFAULT);
    }
    return !runtime->failed;
}

/* Locate the buffer the controller asked this host to return. */
static bool requested_buffer(size_t first, struct mscpd_scs_block_descriptor *descriptor)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;

    for (size_t i = first; i < captured_count; ++i) {
        if (mscpd_nisca_decode_envelope((struct mscpd_span){captured[i].bytes, captured[i].size},
                &envelope, &error) == MSCPD_WIRE_OK && envelope.body_kind == MSCPD_NISCA_BODY_TR
            && mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK
            && tr.ppc.size == 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
            && tr.ppc.data[0] == MSCPD_PPC_REQ_DAT0) {
            return mscpd_scs_decode_block_descriptor((struct mscpd_span){
                tr.ppc.data + 1U, tr.ppc.size - 1U}, descriptor, &error) == MSCPD_WIRE_OK;
        }
    }
    return false;
}

static void return_compare_block(struct active_peer *peer, struct mscpd_scs_block_descriptor descriptor,
    uint8_t fill, bool split)
{
    uint8_t segment[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + MSCPD_STORAGE_BLOCK_SIZE];
    struct mscpd_wire_error error;
    const uint32_t chunk = split ? MSCPD_STORAGE_BLOCK_SIZE / 2U : MSCPD_STORAGE_BLOCK_SIZE;

    CHECK(descriptor.transfer_length == MSCPD_STORAGE_BLOCK_SIZE);
    memset(segment + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, fill, chunk);
    for (uint32_t offset = 0U; offset < MSCPD_STORAGE_BLOCK_SIZE; offset += chunk) {
        descriptor.transfer_length = MSCPD_STORAGE_BLOCK_SIZE - offset;
        segment[0] = descriptor.transfer_length == chunk ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        CHECK(mscpd_scs_encode_block_descriptor(&descriptor, (struct mscpd_mut_span){
            segment + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE}, &error) == MSCPD_WIRE_OK);
        process_ppc(peer, (struct mscpd_span){segment, 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + chunk});
        descriptor.send_offset += chunk;
        descriptor.receive_offset += chunk;
    }
}

/* The status of the last END sent on a connection, or -1. */
static int last_end_status(uint32_t remote_connection, uint8_t end_opcode)
{
    int status = -1;

    for (size_t i = 0; i < captured_count; ++i) {
        struct mscpd_scs_message scs;

        if (decode_captured_scs(i, &scs) && scs.type == MSCPD_SCS_APPL_MSG
            && scs.destination_connection == remote_connection
            && scs.body.size > 11U && scs.body.data[8] == end_opcode) {
            status = scs.body.data[10] | (scs.body.data[11] << 8);
        }
    }
    return status;
}

static struct active_read *unit_read(struct active_runtime *runtime, unsigned unit)
{
    for (size_t index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        if (runtime->reads[index].used && runtime->reads[index].unit == &runtime->units[unit]) {
            return &runtime->reads[index];
        }
    }
    return NULL;
}

/* Simulate a host with a nonzero buffer offset. Distinguish adjacent chunks
 * even when the low bytes of their offsets are identical. */
static uint8_t large_byte(uint32_t offset)
{
    return (uint8_t)(offset ^ (offset >> 8U) ^ (offset >> 16U) ^ 0xa5U);
}

static bool return_large_chunk(struct active_peer *peer, struct mscpd_scs_block_descriptor d)
{
    uint8_t packet[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + 1024U];
    struct mscpd_wire_error error;

    while (d.transfer_length != 0U) {
        uint32_t bytes = d.transfer_length > 1024U ? 1024U : d.transfer_length;
        packet[0] = d.transfer_length == bytes ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        if (mscpd_scs_encode_block_descriptor(&d, (struct mscpd_mut_span){
            packet + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE}, &error) != MSCPD_WIRE_OK) {
            return false;
        }
        for (uint32_t i = 0U; i < bytes; ++i) {
            packet[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + i] = large_byte(d.send_offset - 37U + i);
        }
        process_ppc(peer, (struct mscpd_span){packet, 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + bytes});
        d.send_offset += bytes;
        d.receive_offset += bytes;
        d.transfer_length -= bytes;
    }
    return !peer->runtime->failed;
}

static bool large_disk_command(struct active_peer *peer, const struct mscpd_scs_connection_info *disk,
    uint16_t wire_unit, uint32_t reference, uint8_t opcode, uint32_t lbn, uint32_t length, bool verify)
{
    struct active_runtime *runtime = peer->runtime;
    struct pollfd worker = {mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0};
    uint8_t command[36], application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};
    struct mscpd_wire_error error;
    uint32_t sent = 0U, fetched = 0U, written = 0U;
    unsigned ends = 0U;
    const uint8_t *allocation = NULL;

    mscp_command(command, reference, wire_unit, opcode);
    command[11] = verify ? 0x40U : 0U;
    CHECK(mscpd_wire_write_le32(body, 12U, length) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 16U, 37U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 24U, disk->local_connection) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 28U, lbn) == MSCPD_WIRE_OK);
    captured_count = 0U;
    receive_scs(peer, application, encode_application(application, sizeof(application),
        disk->local_connection, disk->remote_connection, command, sizeof(command)));
    for (unsigned pass = 0; pass < 40000U && !runtime->failed; ++pass) {
        struct active_read *io = unit_read(runtime, 1U);
        if (io != NULL) {
            if (allocation == NULL) {
                allocation = io->buffer;
            }
            if (io->buffer != allocation || io->length > io->capacity
                || io->capacity != MSCPD_STORAGE_MAX_TRANSFER) {
                return false;
            }
        }
        for (size_t i = 0U; i < captured_count; ++i) {
            struct mscpd_nisca_envelope envelope;
            struct mscpd_nisca_tr15 tr;
            struct mscpd_scs_message reply;
            if (mscpd_nisca_decode_envelope((struct mscpd_span){captured[i].bytes, captured[i].size},
                    &envelope, &error) != MSCPD_WIRE_OK || envelope.body_kind != MSCPD_NISCA_BODY_TR
                || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK) {
                return false;
            }
            if (tr.ppc.size == 0U) {
                continue;
            }
            uint8_t op = tr.ppc.data[0];
            struct mscpd_span payload = {tr.ppc.data + 1U, tr.ppc.size - 1U};
            if (op == MSCPD_PPC_SNT_SEQ) {
                if (mscpd_scs_decode_message(payload, &reply, &error) != MSCPD_WIRE_OK) {
                    return false;
                }
            } else {
                struct mscpd_scs_block_descriptor d;
                struct mscpd_span data;
                if (op == MSCPD_PPC_SNT_DATWM_LP) {
                    struct mscpd_scs_block_lp final;
                    if (mscpd_scs_decode_block_lp(payload, &final, &error) != MSCPD_WIRE_OK) {
                        return false;
                    }
                    d = final.descriptor;
                    reply = final.message;
                    data = final.data;
                } else {
                    if (mscpd_scs_decode_block_descriptor(payload, &d, &error) != MSCPD_WIRE_OK) {
                        return false;
                    }
                    if (op == MSCPD_PPC_REQ_DAT0) {
                        bool writing = opcode == 0x22U && (!verify || written == fetched);
                        uint32_t pos = writing ? written : fetched;
                        uint32_t bytes = length - pos;
                        if (bytes > MSCPD_STORAGE_MAX_TRANSFER) {
                            bytes = MSCPD_STORAGE_MAX_TRANSFER;
                        }
                        if (d.send_offset != 37U + pos || d.transfer_length != bytes
                            || bytes == 0U || !return_large_chunk(peer, d)) {
                            return false;
                        }
                        if (writing) {
                            written += bytes;
                        } else {
                            fetched += bytes;
                        }
                        continue;
                    }
                    data = (struct mscpd_span){payload.data + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE,
                        payload.size - MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE};
                }
                if (d.receive_offset != 37U + sent || data.size > length - sent) {
                    return false;
                }
                for (size_t j = 0U; j < data.size; ++j) {
                    if (data.data[j] != large_byte(sent++)) {
                        return false;
                    }
                }
                if (op != MSCPD_PPC_SNT_DATWM_LP) {
                    continue;
                }
            }
            struct mscpd_mscp_message end;
            if (mscpd_mscp_decode(reply.body, &end, &error) != MSCPD_WIRE_OK || !end.is_end
                || end.header.unit != wire_unit || end.header.command_reference != reference || end.header.opcode != opcode
                || end.header.modifier_status != 0U || end.transfer.byte_count != length
                || sent != (opcode == 0x21U ? length : 0U)
                || written != (opcode == 0x22U ? length : 0U)
                || fetched != (opcode == 0x20U || verify ? length : 0U)) {
                return false;
            }
            ++ends;
        }
        captured_count = 0U;
        acknowledge_transmitted(peer);
        if (captured_count != 0U) {
            continue;
        }
        if (mscpd_mscp_target_outstanding(runtime->mscp) == 0U) {
            return ends == 1U && !runtime->failed && unit_read(runtime, 1U) == NULL;
        }
        if (poll(&worker, 1U, 1000) != 1) {
            return false;
        }
        process_storage_completions(runtime, &runtime->units[1]);
    }
    return false;
}

static void submit_unit1_block(struct active_peer *peer,
    const struct mscpd_scs_connection_info *disk, uint32_t reference, uint8_t opcode, bool compare)
{
    uint8_t command[36];
    uint8_t application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};

    captured_count = 0U;
    mscp_command(command, reference, UINT16_C(0x4001), opcode);
    command[11] = compare ? 0x40U : 0U;
    CHECK(mscpd_wire_write_le32(body, 12U, MSCPD_STORAGE_BLOCK_SIZE) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(body, 24U, disk->local_connection) == MSCPD_WIRE_OK);
    receive_scs(peer, application, encode_application(application, sizeof(application),
        disk->local_connection, disk->remote_connection, command, sizeof(command)));
}

/* A READ with the compare modifier (MSCP 4.15): the data goes to the host
 * without its END, the host buffer is fetched back and compared with the
 * unit, and only then is the END sent. The simulated host returns a buffer
 * that differs for the first bad_fetches read-backs. Returns the END status. */
static int compare_read_case(struct active_runtime *runtime, struct active_peer *peer,
    const struct mscpd_scs_connection_info *disk, uint32_t reference, unsigned bad_fetches)
{
    struct mscpd_scs_block_descriptor descriptor;
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0
    };

    submit_unit1_block(peer, disk, reference, 0x21U, true);
    for (unsigned attempt = 0U; attempt < 2U && !runtime->failed; ++attempt) {
        struct active_read *read;
        size_t first;

        /* Draining the failed compare may already have delivered the retry
         * read. Acknowledge that transfer here, after recording its state. */
        read = unit_read(runtime, 1U);
        if (read == NULL || !read->transfer_started) {
            CHECK(poll(&worker, 1U, 1000) == 1);
            process_storage_completions(runtime, &runtime->units[1]);
            read = unit_read(runtime, 1U);
        }
        CHECK(read != NULL && read->transfer_started && read->packet_waiting);
        if (read == NULL) {
            return -1;
        }
        CHECK(last_end_status(disk->remote_connection, 0xa1U) == -1);
        first = captured_count;
        process_transfer_ack(peer, read->waiting_sequence);
        /* Then the host buffer is requested back. */
        if (!read->fetching || !requested_buffer(first, &descriptor)) {
            return -1;
        }
        acknowledge_all_transmitted(peer);
        if (!runtime->options.mscp_writable) {
            struct active_peer *other = &runtime->peers[0];
            uint64_t ignored = other->application_packets_ignored;
            return_compare_block(other, descriptor, 0U, false);
            CHECK(other->application_packets_ignored == ignored + 1U);
            struct mscpd_scs_block_descriptor stale = descriptor;
            ++stale.response_id;
            ignored = peer->application_packets_ignored;
            return_compare_block(peer, stale, 0U, false);
            CHECK(peer->application_packets_ignored == ignored + 1U);
            CHECK(!other->channel_close_requested && !peer->channel_close_requested && read->fetching);
        }
        return_compare_block(peer, descriptor, attempt < bad_fetches ? 0x00U : 0x3cU, attempt == 0U);
        if (runtime->failed || peer->channel_close_requested || read->fetching) {
            return -1;
        }
        /* The unit is read again and compared with the fetched copy. */
        CHECK(poll(&worker, 1U, 1000) == 1);
        process_storage_completions(runtime, &runtime->units[1]);
        if (last_end_status(disk->remote_connection, 0xa1U) != -1) {
            acknowledge_all_transmitted(peer);
            break;
        }
    }
    CHECK(!runtime->failed && unit_read(runtime, 1U) == NULL);
    CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
    return last_end_status(disk->remote_connection, 0xa1U);
}

/* Exercise both host fetches through PPC. Different payloads on the retry
 * distinguish a fresh write from a second check of the original bytes. */
static bool compare_write_case(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *disk, int image, unsigned mismatches)
{
    struct active_peer *peer = &runtime->peers[1];
    struct pollfd worker = {mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0};
    struct mscpd_scs_block_descriptor original, verification;
    uint8_t expected[MSCPD_STORAGE_BLOCK_SIZE], actual[sizeof(expected)];

    size_t next = 0U;
    submit_unit1_block(peer, disk, 600U + mismatches, 0x22U, true);
    for (unsigned attempt = 0U; attempt < 2U; ++attempt) {
        uint8_t value = (uint8_t)(0x51U + attempt);
        if (!requested_buffer(next, &original)) {
            return false;
        }
        acknowledge_all_transmitted(peer);
        next = captured_count;
        return_compare_block(peer, original, value, false);
        if (poll(&worker, 1U, 1000) != 1) {
            return false;
        }
        process_storage_completions(runtime, &runtime->units[1]);
        if (last_end_status(disk->remote_connection, 0xa2U) != -1
            || !requested_buffer(next, &verification)) {
            return false;
        }
        CHECK(original.response_id != verification.response_id);
        CHECK(original.local_connection == verification.local_connection
            && original.send_name == verification.send_name
            && original.send_offset == verification.send_offset
            && original.transfer_length == verification.transfer_length);
        memset(expected, value, sizeof(expected));
        CHECK(pread(image, actual, sizeof(actual), 0) == (ssize_t)sizeof(actual));
        CHECK(memcmp(expected, actual, sizeof(actual)) == 0);
        acknowledge_all_transmitted(peer);
        next = captured_count;
        return_compare_block(peer, verification, attempt < mismatches ? 0x98U : value, true);
        CHECK(last_end_status(disk->remote_connection, 0xa2U) == -1);
        if (poll(&worker, 1U, 1000) != 1) {
            return false;
        }
        process_storage_completions(runtime, &runtime->units[1]);
        acknowledge_all_transmitted(peer);
        if (attempt < mismatches && attempt == 0U) {
            CHECK(last_end_status(disk->remote_connection, 0xa2U) == -1);
            continue;
        }
        CHECK(pread(image, actual, sizeof(actual), 0) == (ssize_t)sizeof(actual));
        CHECK(memcmp(expected, actual, sizeof(actual)) == 0);
        return last_end_status(disk->remote_connection, 0xa2U) == (attempt < mismatches ? 7 : 0)
            && mscpd_mscp_target_outstanding(runtime->mscp) == 0U && !runtime->failed
            && mscpd_mscp_target_host_unit_online(runtime->mscp, peer->mscp_host, UINT16_C(0x4001))
            && mscpd_mscp_target_host_unit_online(runtime->mscp, runtime->peers[0].mscp_host, UINT16_C(0x4001));
    }
    return false;
}

/* Read the entire captured exchange, including datagrams on the observer's
 * connection. Expected fields are literal wire values from MSCP 5.9. */
static void check_error_log_frames(struct active_runtime *runtime, uint32_t reference,
    uint8_t opcode, unsigned failures_expected, uint16_t first_sequence,
    const bool subscribers[2], bool received_before[2])
{
    unsigned count[2] = {0U, 0U};
    unsigned ends = 0U;
    struct mscpd_scs_connection_info info[2];
    for (size_t h = 0U; h < 2U; ++h) {
        struct active_peer *peer = &runtime->peers[h];
        CHECK(mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info[h]));
    }
    for (size_t i = 0U; i < captured_count; ++i) {
        struct mscpd_nisca_envelope envelope = {0};
        struct mscpd_nisca_tr15 tr;
        struct mscpd_scs_message scs = {0};
        struct mscpd_wire_error error;
        CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[i].bytes, captured[i].size},
            &envelope, &error) == MSCPD_WIRE_OK);
        if (envelope.body_kind != MSCPD_NISCA_BODY_TR
            || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK
            || tr.ppc.size <= 1U) {
            continue;
        }
        if (tr.ppc.data[0] == MSCPD_PPC_SNT_DG) {
            size_t h = memcmp(envelope.destination_mac, runtime->peers[0].transport_config.remote_ethernet, 6U) == 0 ? 0U : 1U;
            CHECK(memcmp(envelope.destination_mac, runtime->peers[h].transport_config.remote_ethernet, 6U) == 0);
            CHECK(tr.flags == ACTIVE_TR_DATA_EXT);
            CHECK(mscpd_scs_decode_message((struct mscpd_span){tr.ppc.data + 1U, tr.ppc.size - 1U},
                &scs, &error) == MSCPD_WIRE_OK);
            CHECK(scs.type == 11U && scs.ppd_type == 3U && scs.credit == 0U);
            CHECK(scs.destination_connection == info[h].remote_connection
                && scs.source_connection == info[h].local_connection);
            CHECK(scs.body.size == 44U);
            if (scs.body.size != 44U) {
                continue;
            }
            uint32_t ref, serial, lbn;
            uint16_t unit, sequence, event;
            CHECK(mscpd_wire_read_le32(scs.body, 0U, &ref) == MSCPD_WIRE_OK && ref == (h ? reference : 0U));
            CHECK(mscpd_wire_read_le16(scs.body, 4U, &unit) == MSCPD_WIRE_OK && unit == UINT16_C(0x4001));
            CHECK(mscpd_wire_read_le16(scs.body, 6U, &sequence) == MSCPD_WIRE_OK
                && sequence == (uint16_t)(first_sequence + count[h]));
            CHECK(mscpd_wire_read_le16(scs.body, 10U, &event) == MSCPD_WIRE_OK && event == 7U);
            CHECK(scs.body.data[8] == 2U && scs.body.data[9]
                == ((count[h] == 0U ? 0x40U : 0U) | (received_before[h] ? 0U : 1U)));
            CHECK(scs.body.data[20] == 1U && scs.body.data[21] == 5U && scs.body.data[32] == 1U);
            CHECK(scs.body.data[34] == 0U && scs.body.data[35] == count[h] + 1U);
            CHECK(mscpd_wire_read_le32(scs.body, 36U, &serial) == MSCPD_WIRE_OK && serial == 0x1350U);
            CHECK(mscpd_wire_read_le32(scs.body, 40U, &lbn) == MSCPD_WIRE_OK && lbn == 0U);
            received_before[h] = true;
            ++count[h];
        } else if (decode_captured_scs(i, &scs) && scs.type == MSCPD_SCS_APPL_MSG
            && scs.body.size >= 12U && scs.body.data[8] == (opcode | 0x80U)) {
            struct mscpd_mscp_message end;
            CHECK(mscpd_mscp_decode(scs.body, &end, &error) == MSCPD_WIRE_OK);
            bool logged = subscribers[1] && failures_expected != 0U;
            CHECK(end.header.command_reference == reference && scs.destination_connection == info[1].remote_connection);
            CHECK(end.header.flags == (logged ? 0x20U : 0U));
            CHECK(end.header.sequence_number == (logged ? (uint16_t)(first_sequence + failures_expected - 1U) : 0U));
            ++ends;
        }
    }
    CHECK(ends == 1U);
    for (size_t h = 0U; h < 2U; ++h) {
        CHECK(count[h] == (subscribers[h] ? failures_expected : 0U));
    }
}

static void exercise_error_logs(struct active_runtime *runtime, int image,
    const struct mscpd_scs_connection_info *disk)
{
    bool received[2] = {false, false};
    uint16_t sequence = 0U;
    const struct {
        bool subscribers[2];
        unsigned mismatches;
        uint8_t opcode;
    } cases[] = {
        {{false, false}, 2U, 0x21U}, {{true, true}, 2U, 0x21U},
        {{false, true}, 1U, 0x21U}, {{true, true}, 0U, 0x22U},
        {{true, false}, 1U, 0x22U}, {{true, true}, 2U, 0x22U}
    };
    for (size_t c = 0U; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        const bool *subscribers = cases[c].subscribers;
        unsigned mismatches = cases[c].mismatches;
        for (size_t h = 0U; h < 2U; ++h) {
            struct active_peer *peer = &runtime->peers[h];
            uint16_t flags = subscribers[h] ? (h ? 0x10U : 0x20U) : 0U;
            struct mscpd_mscp_message end = send_mscp_command_with_flags(peer, 801U, 0U, 0x04U, flags);
            CHECK(end.stcon.controller_flags == (flags | MSCPD_MSCP_CF_MLTHS));
            end = send_mscp_command(peer, 802U, 0x4001U, 0x09U);
            CHECK(end.header.modifier_status == 0U);
            acknowledge_all_transmitted(peer);
        }
        if (c == 1U) {
            struct active_peer *observer = &runtime->peers[0];
            struct mscpd_scs_connection_info info;
            uint8_t body[36];
            CHECK(mscpd_scs_session_connection_info(observer->scs, observer->current_mscp_connection, &info));
            for (uint16_t i = 0U; i < info.send_credit; ++i) {
                mscp_command(body, 900U + i, 0x4001U, 0x03U);
                send_without_reply_credit(observer, &info, body);
                acknowledge_all_transmitted(observer);
            }
            CHECK(mscpd_scs_session_connection_info(observer->scs, observer->current_mscp_connection, &info)
                && info.send_credit == 0U);
        }
        if (cases[c].opcode == 0x22U) {
            CHECK(compare_write_case(runtime, disk, image, mismatches));
            check_error_log_frames(runtime, 600U + mismatches, 0x22U, mismatches, sequence, subscribers, received);
        } else {
            CHECK(compare_read_case(runtime, &runtime->peers[1], disk, 804U, mismatches)
                == (mismatches == 2U ? 7 : 0));
            check_error_log_frames(runtime, 804U, 0x21U, mismatches, sequence, subscribers, received);
        }
        if (subscribers[0] || subscribers[1]) {
            sequence = (uint16_t)(sequence + mismatches);
        }
    }
}

/* Cancel a queued verification fetch or drain an already issued one. */
static bool abort_write_compare(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *disk, bool fill_cache)
{
    struct active_peer *peer = &runtime->peers[1];
    struct pollfd worker = {mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0};
    struct mscpd_scs_block_descriptor descriptor;
    uint8_t abort[36];

    submit_unit1_block(peer, disk, 620U, 0x22U, true);
    if (!requested_buffer(0U, &descriptor)) {
        return false;
    }
    acknowledge_all_transmitted(peer);
    return_compare_block(peer, descriptor, 0x72U, false);
    for (unsigned i = 0U; fill_cache && i < peer->transport_config.transmit_cache
            && disk_output_ready(peer, MSCPD_MSCP_ACTION_COMPARE_TRANSFER); ++i) {
        (void)send_mscp_command(peer, 700U + i, UINT16_C(0x4007), 0x03U);
    }
    if (poll(&worker, 1U, 1000) != 1) {
        return false;
    }
    captured_count = 0U;
    process_storage_completions(runtime, &runtime->units[1]);
    CHECK(peer->waiting_outputs == (fill_cache ? 1U : 0U));
    bool issued = requested_buffer(0U, &descriptor);
    if (issued == fill_cache) {
        return false;
    }
    mscp_command(abort, 621U, UINT16_C(0x4001), 0x01U);
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){abort, sizeof(abort)}, 12U, 620U) == MSCPD_WIRE_OK);
    captured_count = 0U;
    send_without_reply_credit(peer, disk, abort);
    if (issued) {
        CHECK(last_end_status(disk->remote_connection, 0xa2U) == -1);
        return_compare_block(peer, descriptor, 0x72U, true);
    }
    acknowledge_all_transmitted(peer);
    return !runtime->failed && peer->waiting_outputs == 0U && !requested_buffer(0U, &descriptor)
        && last_end_status(disk->remote_connection, 0xa2U) == 2
        && last_end_status(disk->remote_connection, 0x81U) == 0
        && unit_read(runtime, 1U) == NULL && mscpd_mscp_target_outstanding(runtime->mscp) == 0U;
}

/* A standalone comparison starts with REQ_DAT and never sends disk data
 * to the host. A match after a mismatch also checks that no write occurred. */
static void exercise_host_compare(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *disk)
{
    struct active_peer *peer = &runtime->peers[1];
    uint64_t completed = peer->mscp_reads_completed;
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0
    };
    for (unsigned i = 0U; i < 2U; ++i) {
        struct mscpd_scs_block_descriptor descriptor;
        submit_unit1_block(peer, disk, 510U + i, 0x20U, false);
        if (!requested_buffer(0U, &descriptor)) {
            CHECK(false);
            return;
        }
        acknowledge_all_transmitted(peer);
        CHECK(last_end_status(disk->remote_connection, 0xa0U) == -1);
        return_compare_block(peer, descriptor, i == 0U ? 0x91U : 0x3cU, true);
        CHECK(poll(&worker, 1U, 1000) == 1);
        process_storage_completions(runtime, &runtime->units[1]);
        CHECK(last_end_status(disk->remote_connection, 0xa0U) == (i == 0U ? 7 : 0));
        CHECK(peer->mscp_reads_completed == completed);
        CHECK(!runtime->failed && !peer->channel_close_requested);
        CHECK(unit_read(runtime, 1U) == NULL && mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
        acknowledge_all_transmitted(peer);
    }
}

static void exercise_compare_read(struct active_runtime *runtime,
    const struct mscpd_scs_connection_info *disk)
{
    struct active_peer *peer = &runtime->peers[1];
    struct mscpd_mscp_message end;
    const int first_status = compare_read_case(runtime, peer, disk, 500U, 0U);

    CHECK(first_status == 0);
    if (first_status != 0) {
        return;
    }
    CHECK(compare_read_case(runtime, peer, disk, 501U, 1U) == 0);
    /* Different on the retry as well: Compare Error, and the unit stays usable. */
    CHECK(compare_read_case(runtime, peer, disk, 502U, 2U) == 7);
    end = send_mscp_command(peer, 503U, UINT16_C(0x4001), 0x03U);
    CHECK(end.is_end && end.header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_host_unit_online(runtime->mscp, peer->mscp_host, UINT16_C(0x4001)));

    if (!runtime->options.mscp_writable) {
        struct pollfd worker = {
            mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0
        };
        uint8_t expected[MSCPD_STORAGE_BLOCK_SIZE];
        memset(expected, 0x3c, sizeof(expected));
        submit_unit1_block(peer, disk, 504U, 0x22U, false);
        CHECK(last_end_status(disk->remote_connection, 0xa2U) == 6);
        CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
        acknowledge_all_transmitted(peer);
        submit_unit1_block(peer, disk, 505U, 0x21U, false);
        CHECK(poll(&worker, 1U, 1000) == 1);
        process_storage_completions(runtime, &runtime->units[1]);
        struct active_read *read = unit_read(runtime, 1U);
        CHECK(read != NULL && read->packet_waiting && read->length == sizeof(expected));
        if (read != NULL && read->packet_waiting && read->length == sizeof(expected)) {
            CHECK(memcmp(read->buffer, expected, sizeof(expected)) == 0);
            process_transfer_ack(peer, read->waiting_sequence);
        }
        CHECK(!runtime->failed && !peer->channel_close_requested);
        CHECK(mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
    }
}

static void send_dup_command(struct active_peer *peer,
    const struct mscpd_scs_connection_info *info, uint32_t reference,
    uint8_t opcode, uint32_t count, size_t size)
{
    uint8_t command[36];
    uint8_t application[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span body = {command, sizeof(command)};

    memset(command, 0, sizeof(command));
    CHECK(mscpd_wire_write_le32(body, 0U, reference) == MSCPD_WIRE_OK);
    command[8] = opcode;
    if (opcode == 3U) {
        memcpy(command + 12U, "PSEUDO", 6U);
    } else {
        CHECK(mscpd_wire_write_le32(body, 12U, count) == MSCPD_WIRE_OK);
        CHECK(mscpd_wire_write_le32(body, 20U, 1U) == MSCPD_WIRE_OK);
        CHECK(mscpd_wire_write_le32(body, 24U, info->local_connection) == MSCPD_WIRE_OK);
    }
    receive_scs(peer, application, encode_application(application, sizeof(application),
        info->local_connection, info->remote_connection, command, size));
}

/* Count the END messages sent on one connection with this opcode. */
static unsigned ends_on(uint32_t remote_connection, uint8_t end_opcode)
{
    unsigned count = 0U;

    for (size_t i = 0; i < captured_count; ++i) {
        struct mscpd_scs_message scs;

        if (decode_captured_scs(i, &scs) && scs.type == MSCPD_SCS_APPL_MSG
            && scs.destination_connection == remote_connection
            && scs.body.size > 11U && scs.body.data[8] == end_opcode
            && scs.body.data[10] == 0U && scs.body.data[11] == 0U) {
            ++count;
        }
    }
    return count;
}

static bool open_test_console(struct active_peer *peer, const struct mscpd_scs_session_config *config,
    struct mscpd_scs_connection_info *console)
{
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    uint8_t response[MSCPD_SCS_CONTROL_MAX_SIZE];
    struct mscpd_scs_connect accept;
    size_t size;

    captured_count = 0U;
    size = encode_connect_request(bytes, config->dup.process, UINT32_C(0xf7000006),
        10U, 1U, "    ");
    receive_scs(peer, bytes, size);
    if (!latest_accept(0U, &accept)) {
        return false;
    }
    size = encode_control(response, MSCPD_SCS_ACCP_RSP, accept.minimum_credit,
        MSCPD_SCS_STNORMAL, accept.common.source_connection,
        accept.common.destination_connection);
    receive_scs(peer, response, size);
    if (!peer->dup.connected || !mscpd_scs_session_connection_info(peer->scs,
            peer->dup.connection, console)) {
        return false;
    }
    CHECK(peer->dup.connection.slot != peer->current_mscp_connection.slot
        && peer->dup.connection.generation == peer->current_mscp_connection.generation);
    send_dup_command(peer, console, 1U, 3U, 0U, 36U);
    CHECK(ends_on(console->remote_connection, 0x83U) == 1U);
    acknowledge_all_transmitted(peer);
    return true;
}

static bool start_console_input(struct active_peer *peer, const struct mscpd_scs_connection_info *console,
    struct mscpd_scs_block_descriptor *descriptor)
{
    captured_count = 0U;
    send_dup_command(peer, console, 2U, 4U, 1U, 28U);
    bool started = peer->dup.transfer_started && peer->dup.receiving
        && requested_buffer(0U, descriptor) && descriptor->transfer_length == 1U;
    acknowledge_all_transmitted(peer);
    return started;
}

static void return_console_input(struct active_peer *peer, const struct mscpd_scs_block_descriptor *descriptor)
{
    uint8_t segment[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + 1U];
    struct mscpd_wire_error error;

    segment[0] = MSCPD_PPC_RET_DAT_LP;
    CHECK(mscpd_scs_encode_block_descriptor(descriptor, (struct mscpd_mut_span){
        segment + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE}, &error) == MSCPD_WIRE_OK);
    segment[sizeof(segment) - 1U] = 0x03U;
    process_ppc(peer, (struct mscpd_span){segment, sizeof(segment)});
}

/* One host has a console transfer open while it fills the disk window,
 * on two SCS connections with the same generation. The console transfer's
 * ID is set to the one the first disk WRITE uses. Everything completes,
 * and each END goes to the connection that owns it. */
static void exercise_console_beside_disk(struct active_runtime *runtime,
    const struct mscpd_scs_session_config *config,
    const struct mscpd_scs_connection_info *disk, int image)
{
    enum { writes = MSCPD_MSCP_TARGET_MAX_COMMANDS };
    struct active_peer *peer = &runtime->peers[1];
    static uint8_t segments[writes][1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
        + MSCPD_STORAGE_BLOCK_SIZE];
    struct mscpd_scs_block_descriptor console_buffer;
    uint8_t block[MSCPD_STORAGE_BLOCK_SIZE];
    struct mscpd_scs_connection_info console;
    struct pollfd worker = {
        mscpd_storage_worker_notification_fd(runtime->units[1].worker), POLLIN, 0
    };

    bool opened = open_test_console(peer, config, &console);
    CHECK(opened);
    if (!opened) {
        return;
    }

    for (unsigned i = 0; i < writes; ++i) {
        captured_count = 0U;
        CHECK(hold_unit1_write(peer, disk, 300U + i, i, segments[i]));
        CHECK(!runtime->failed);
        acknowledge_all_transmitted(peer);
        if (i == 0U) {
            const struct active_read *read = NULL;

            for (size_t index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
                if (runtime->reads[index].used && runtime->reads[index].peer == peer) {
                    read = &runtime->reads[index];
                }
            }
            CHECK(read != NULL);
            if (read == NULL) {
                return;
            }
            /* The next console transfer would number itself like this WRITE. */
            peer->dup.transfers = (((read->request.generation & UINT32_C(0x00ffffff)) << 4U)
                | read->request.slot) - 1U;
            bool started = start_console_input(peer, &console, &console_buffer);
            CHECK(started);
            if (!started) {
                return;
            }
        }
    }
    CHECK(!runtime->failed && mscpd_mscp_target_outstanding(runtime->mscp) == writes);

    captured_count = 0U;
    return_console_input(peer, &console_buffer);
    CHECK(!runtime->failed && !peer->dup.transfer_started);
    for (unsigned i = 0; i < writes; ++i) {
        process_ppc(peer, (struct mscpd_span){segments[i], sizeof(segments[i])});
        CHECK(!runtime->failed);
    }
    /* The disk is busy with one group at a time; the reactor pumps the rest. */
    while (mscpd_mscp_target_outstanding(runtime->mscp) != 0U && !runtime->failed
        && poll(&worker, 1U, 1000) == 1) {
        process_storage_completions(runtime, &runtime->units[1]);
        acknowledge_all_transmitted(peer);
        CHECK(mscpd_mscp_target_pump(runtime->mscp, process_mscp_action, runtime)
            == MSCPD_MSCP_TARGET_OK);
    }
    CHECK(!runtime->failed && mscpd_mscp_target_outstanding(runtime->mscp) == 0U);
    CHECK(ends_on(console.remote_connection, 0x84U) == 1U);
    CHECK(ends_on(disk->remote_connection, 0xa2U) == writes);
    CHECK(ends_on(console.remote_connection, 0xa2U) == 0U);
    for (unsigned i = 0; i < writes; ++i) {
        uint8_t expected[MSCPD_STORAGE_BLOCK_SIZE];

        memset(expected, 0xa5, sizeof(expected));
        CHECK(pread(image, block, sizeof(block), (off_t)i * (off_t)sizeof(block))
            == (ssize_t)sizeof(block));
        CHECK(memcmp(block, expected, sizeof(block)) == 0);
    }
}

static void exercise_console_beside_compare(struct active_runtime *runtime,
    const struct mscpd_scs_session_config *config, const struct mscpd_scs_connection_info *disk)
{
    struct active_peer *peer = &runtime->peers[1];
    struct mscpd_scs_connection_info console;
    struct mscpd_scs_block_descriptor console_buffer;
    bool started = open_test_console(peer, config, &console)
        && start_console_input(peer, &console, &console_buffer);

    CHECK(started);
    if (started) {
        exercise_compare_read(runtime, disk);
        CHECK(peer->dup.receiving && peer->dup.transfer_started);
        captured_count = 0U;
        return_console_input(peer, &console_buffer);
        CHECK(!peer->dup.transfer_started && !runtime->failed && !peer->channel_close_requested);
        CHECK(ends_on(console.remote_connection, 0x84U) == 1U);
    }
}

static void test_active_multipeer(enum group_test mode)
{
    struct active_runtime runtime;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_scs_connection_info info0;
    struct mscpd_scs_connection_info info1;
    struct mscpd_mscp_message end;
    struct mscpd_mscp_host_handle old_host;
    struct mscpd_nisca_action closed;
    struct active_read *old_io;
    struct active_read *new_io;
    struct active_read *unit7_io = NULL;
    uint8_t pattern[MSCPD_STORAGE_BLOCK_SIZE];
    uint8_t read_command[36];
    uint8_t read_application[MSCPD_SCS_WIRE_HARD_MAX];
    uint8_t frame[ACTIVE_FRAME_BYTES];
    uint8_t malformed[MSCPD_ETHERNET_HEADER_SIZE];
    size_t frame_size;
    uint8_t returned[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + MSCPD_STORAGE_BLOCK_SIZE];
    char unit1_path[] = "/tmp/mscpd-active-unit1-XXXXXX";
    int unit1_fd;
    char unit7_path[] = "/tmp/mscpd-active-unit7-XXXXXX";
    int unit7_fd = mkstemp(unit7_path);
    int saved_error = 0;

    captured_count = 0U;
    struct group_io io = {.mode = mode};
    struct mscpd_storage_io_ops ops = *mscpd_storage_posix_io();
    struct mixed_counts mixed = {0};
    bool writable = mode != COMPARE_READ_ONLY && mode != CONSOLE_BESIDE_COMPARE;
    bool compare = mode == COMPARE_READ || mode == COMPARE_ERROR_LOG || !writable;
    bool console = mode == CONSOLE_BESIDE_DISK || mode == CONSOLE_BESIDE_COMPARE;
    const uint32_t disk_blocks = 285156250U; /* 146 GB, sparse file. */
    bool hsc50 = mode == LARGE_HSC50;
    bool large = mode == LARGE_DISK || hsc50;
    uint16_t wire_unit = hsc50 ? 1U : UINT16_C(0x4001);
    bool gated = mode != SINGLE && mode != DISCOVERY && mode != READ_LIFETIME && !large
        && mode != MIXED_DISK && !compare && !console;
    if (mode == MIXED_DISK) {
        ops.pwrite_fn = mixed_pwrite;
        ops.fdatasync_fn = mixed_sync;
    }
    if (gated) {
        CHECK(pipe(io.reached) == 0);
        CHECK(pipe(io.proceed) == 0);
        ops.pwrite_fn = group_pwrite;
        ops.fdatasync_fn = group_sync;
    }
    uint16_t credits = mode == SINGLE || compare || console ? 128U : MSCPD_MSCP_CREDITS_DEFAULT;
    initialise_runtime_with_credits(&runtime, credits, writable, console,
        hsc50 ? disk_blocks - 1U :
            large ? MSCPD_MSCP_MAX_DATA_BYTES / MSCPD_STORAGE_BLOCK_SIZE : 4095U, hsc50);
    memset(pattern, 0x7c, sizeof(pattern));
    CHECK(unit7_fd >= 0);
    if (unit7_fd < 0) {
        runtime.shutting_down = true;
        destroy_mscp_runtime(&runtime);
        destroy_transfer_runtime(&runtime);
        destroy_peer_protocols(&runtime);
        return;
    }
    CHECK(write(unit7_fd, pattern, sizeof(pattern)) == (ssize_t)sizeof(pattern));
    CHECK(ftruncate(unit7_fd, 4096U * MSCPD_STORAGE_BLOCK_SIZE) == 0);
    CHECK(close(unit7_fd) == 0);
    runtime.units[0].unit_number = 7U;
    CHECK(mscpd_storage_open(unit7_path, MSCPD_STORAGE_READ_ONLY,
        MSCPD_STORAGE_BLOCK_SIZE, &runtime.units[0].storage).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_info(runtime.units[0].storage,
        &runtime.units[0].info).status == MSCPD_STORAGE_OK);
    runtime.unit_count = 1U;
    CHECK(mscpd_storage_worker_start(runtime.units[0].storage,
        MSCPD_STORAGE_WORKER_MAX_JOBS, &runtime.units[0].worker,
        &saved_error) == MSCPD_STORAGE_WORKER_OK);
    unit1_fd = mkstemp(unit1_path);
    CHECK(unit1_fd >= 0);
    if (unit1_fd < 0) {
        goto cleanup;
    }
    CHECK(ftruncate(unit1_fd, hsc50 ? (off_t)disk_blocks * MSCPD_STORAGE_BLOCK_SIZE
        : large ? MSCPD_MSCP_MAX_DATA_BYTES + MSCPD_STORAGE_BLOCK_SIZE
        : mode == MIXED_DISK ? MIXED_EXTENTS * MIXED_BYTES
        : 16U * MSCPD_STORAGE_BLOCK_SIZE) == 0);
    if (compare) {
        memset(pattern, 0x3c, sizeof(pattern));
        CHECK(pwrite(unit1_fd, pattern, sizeof(pattern), 0) == (ssize_t)sizeof(pattern));
    }
    runtime.units[1].unit_number = 1U;
    runtime.units[1].writable = writable;
    CHECK(mscpd_storage_open_with_io(unit1_path, writable ? MSCPD_STORAGE_READ_WRITE : MSCPD_STORAGE_READ_ONLY,
        MSCPD_STORAGE_BLOCK_SIZE, &ops, mode == MIXED_DISK ? (void *)&mixed : (void *)&io,
        &runtime.units[1].storage).status == MSCPD_STORAGE_OK);
    runtime.unit_count = 2U;
    CHECK(mscpd_storage_worker_start(runtime.units[1].storage,
        MSCPD_STORAGE_WORKER_MAX_JOBS, &runtime.units[1].worker,
        &saved_error) == MSCPD_STORAGE_WORKER_OK);
    frame_size = make_route_frame(&runtime, 0U, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size})
        == &runtime.peers[0]);
    frame_size = make_route_frame(&runtime, 1U, frame);
    CHECK(route_frame(&runtime, (struct mscpd_span){frame, frame_size})
        == &runtime.peers[1]);
    memset(malformed, 0, sizeof(malformed));
    memcpy(malformed + 6U,
        runtime.peers[1].transport_config.remote_ethernet, 6U);
    CHECK(route_frame(&runtime,
        (struct mscpd_span){malformed, sizeof(malformed)}) == &runtime.peers[1]);
    memset(malformed + 6U, 0x7e, 6U);
    CHECK(route_frame(&runtime,
        (struct mscpd_span){malformed, sizeof(malformed)}) == NULL);

    open_nisca(&runtime.peers[0], 100U);
    open_nisca(&runtime.peers[1], runtime.now_ms + 1U);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_ACK);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_ACK);
    CHECK(runtime.peers[0].ppd_opened && runtime.peers[1].ppd_opened);
    CHECK(runtime.peers[0].vc_generation != 0U
        && runtime.peers[1].vc_generation != 0U);

    scs_config = active_scs_config(&runtime.options);
    CHECK(scs_config.disk.initial_credit == credits);
    open_disk_connection(&runtime.peers[0], &scs_config, UINT32_C(0xf3000006));
    open_disk_connection(&runtime.peers[1], &scs_config, UINT32_C(0xf4000006));
    CHECK(runtime.peers[0].current_mscp_connection.slot
        == runtime.peers[1].current_mscp_connection.slot);
    CHECK(runtime.peers[0].current_mscp_connection.generation
        == runtime.peers[1].current_mscp_connection.generation);
    CHECK(mscpd_scs_session_connection_info(runtime.peers[0].scs,
        runtime.peers[0].current_mscp_connection, &info0));
    CHECK(mscpd_scs_session_connection_info(runtime.peers[1].scs,
        runtime.peers[1].current_mscp_connection, &info1));
    CHECK(info0.send_credit == info1.send_credit);

    uint16_t expected_flags = MSCPD_MSCP_CF_MLTHS | (hsc50 ? 0x8000U : 0U);
    end = send_mscp_command(&runtime.peers[0], 1U, 0U, 0x04U);
    CHECK(end.stcon.controller_flags == expected_flags);
    end = send_mscp_command(&runtime.peers[1], 2U, 0U, 0x04U);
    CHECK(end.stcon.controller_flags == expected_flags);
    end = send_mscp_command(&runtime.peers[0], 3U, wire_unit, 0x09U);
    CHECK(end.header.modifier_status == 0U);
    end = send_mscp_command(&runtime.peers[1], 4U, wire_unit, 0x09U);
    CHECK(end.header.modifier_status == 0U);
    if (hsc50) {
        CHECK(end.unit_characteristics.unit_size == disk_blocks);
    }
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[0].mscp_host));
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[1].mscp_host));

    acknowledge_all_transmitted(&runtime.peers[0]);
    acknowledge_all_transmitted(&runtime.peers[1]);

    if (mode == DISCOVERY) {
        end = send_mscp_command(&runtime.peers[0], 5U, UINT16_C(0x4007), 0x09U);
        CHECK(end.header.modifier_status == 0U);
        test_waiting_read_reply(&runtime.peers[0], false, &runtime.peers[1]);
        CHECK(runtime.peers[0].mscp_reads_completed == 1U);
        goto cleanup;
    }
    if (large) {
        struct mscpd_dup_status status = {0};
        dup_status(&runtime, &status);
        CHECK(status.disk_count == 2U && status.disks[1].unit == 1U && status.disks[1].online);
        CHECK(!status.disks[0].online);
        const uint32_t tail = MSCPD_STORAGE_MAX_TRANSFER + (hsc50 ? 512U : 513U);
        /* Cross the 28-bit boundary, then exercise the very last sector. */
        const uint32_t start = hsc50 ? UINT32_C(0x10000000) - 16384U : 1U;
        const uint32_t last = hsc50 ? disk_blocks - tail / MSCPD_STORAGE_BLOCK_SIZE : 1U;
        CHECK(MSCPD_MSCP_MAX_DATA_BYTES == 16777216U && MSCPD_STORAGE_MAX_TRANSFER == 1048576U);
        CHECK(large_disk_command(&runtime.peers[0], &info0, wire_unit, 5U, 0x22U, start, MSCPD_MSCP_MAX_DATA_BYTES, false));
        /* Check the backing file independently of the read path. */
        for (uint32_t i = 0U; i < MSCPD_MSCP_MAX_DATA_BYTES; i += MSCPD_STORAGE_MAX_TRANSFER) {
            uint8_t byte;
            CHECK(pread(unit1_fd, &byte, 1U, (off_t)i + (off_t)start * MSCPD_STORAGE_BLOCK_SIZE) == 1
                && byte == large_byte(i));
        }
        CHECK(large_disk_command(&runtime.peers[1], &info1, wire_unit, 6U, 0x21U, start, MSCPD_MSCP_MAX_DATA_BYTES, false));
        CHECK(large_disk_command(&runtime.peers[0], &info0, wire_unit, 7U, 0x20U, start, MSCPD_MSCP_MAX_DATA_BYTES, false));
        CHECK(large_disk_command(&runtime.peers[0], &info0, wire_unit, 8U, 0x22U, last, tail, true));
        CHECK(large_disk_command(&runtime.peers[1], &info1, wire_unit, 9U, 0x21U, last, tail, true));
        if (hsc50) {
            struct stat st = {0};
            uint8_t byte;
            CHECK(fstat(unit1_fd, &st) == 0 && st.st_size == INT64_C(146000000000));
            CHECK(st.st_blocks < 65536);
            CHECK(pread(unit1_fd, &byte, 1U, st.st_size - 1) == 1 && byte == large_byte(tail - 1U));
            CHECK(pread(unit1_fd, &byte, 1U, 0) == 1 && byte == 0U);
            printf("HSC50 sparse disk: logical=%jd allocated=%jd bytes\n",
                (intmax_t)st.st_size, (intmax_t)st.st_blocks * 512);
        }
        CHECK(runtime.peers[0].mscp_writes == 2U && runtime.peers[0].mscp_writes_completed == 2U);
        CHECK(runtime.peers[1].mscp_reads == 2U && runtime.peers[1].mscp_reads_completed == 2U);
        goto cleanup;
    }
    if (mode == COMPARE_ERROR_LOG) {
        exercise_error_logs(&runtime, unit1_fd, &info1);
        goto cleanup;
    }
    if (mode == CONSOLE_BESIDE_COMPARE) {
        exercise_console_beside_compare(&runtime, &scs_config, &info1);
        goto cleanup;
    }
    if (mode == CONSOLE_BESIDE_DISK) {
        exercise_console_beside_disk(&runtime, &scs_config, &info1, unit1_fd);
        goto cleanup;
    }
    if (compare) {
        exercise_host_compare(&runtime, &info1);
        exercise_compare_read(&runtime, &info1);
        if (mode == COMPARE_READ) {
            CHECK(compare_write_case(&runtime, &info1, unit1_fd, 0U));
            CHECK(compare_write_case(&runtime, &info1, unit1_fd, 1U));
            CHECK(compare_write_case(&runtime, &info1, unit1_fd, 2U));
            CHECK(abort_write_compare(&runtime, &info1, true));
            CHECK(abort_write_compare(&runtime, &info1, false));
        }
        goto cleanup;
    }
    if (mode != SINGLE) {
        const struct mscpd_scs_connection_info *connections[2] = {&info0, &info1};
        if (mode == MIXED_DISK) {
            exercise_mixed_disk(&runtime, &mixed, unit1_fd, connections);
        } else if (mode == READ_LIFETIME) {
            CHECK(exercise_delayed_read_ack(&runtime, connections));
            CHECK(exercise_read_cancel(&runtime, connections, false));
            CHECK(exercise_read_cancel(&runtime, connections, true));
        } else {
            exercise_group(&runtime, &io, unit1_fd, connections);
        }
        goto cleanup;
    }

    end = send_mscp_command(&runtime.peers[0], 5U, UINT16_C(0x4007), 0x09U);
    CHECK(end.header.modifier_status == 0U);
    bool held = hold_unit1_write(&runtime.peers[1], &info1, 9U, 0U, returned);
    CHECK(held);
    if (!held) {
        goto cleanup;
    }
    mscp_command(read_command, 6U, UINT16_C(0x4007), 0x21U);
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){read_command,
        sizeof(read_command)}, 12U, sizeof(pattern)) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){read_command,
        sizeof(read_command)}, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){read_command,
        sizeof(read_command)}, 24U, info0.local_connection) == MSCPD_WIRE_OK);
    frame_size = encode_application(read_application, sizeof(read_application),
        info0.local_connection, info0.remote_connection,
        read_command, sizeof(read_command));
    receive_scs(&runtime.peers[0], read_application, frame_size);
    {
        struct pollfd descriptor = {
            mscpd_storage_worker_notification_fd(runtime.units[0].worker),
            POLLIN,
            0
        };

        CHECK(poll(&descriptor, 1U, 1000) == 1);
        CHECK((descriptor.revents & POLLIN) != 0);
    }
    process_storage_completions(&runtime, &runtime.units[0]);
    CHECK(!runtime.failed);
    for (size_t index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        if (runtime.reads[index].used && runtime.reads[index].unit != NULL
            && runtime.reads[index].unit->unit_number == 7U) {
            unit7_io = &runtime.reads[index];
            break;
        }
    }
    CHECK(unit7_io != NULL);
    if (unit7_io != NULL) {
        CHECK(unit7_io->transfer_started && unit7_io->buffer_registered);
        CHECK(memcmp(unit7_io->buffer, pattern, sizeof(pattern)) == 0);
        process_transfer_ack(&runtime.peers[0], unit7_io->waiting_sequence);
        CHECK(!runtime.failed);
        CHECK(!unit7_io->used);
    }

    CHECK(mscpd_mscp_target_outstanding(runtime.mscp) == 1U);
    CHECK(runtime.peers[1].mscp_writes_completed == 0U);
    process_ppc(&runtime.peers[1], (struct mscpd_span){returned, sizeof(returned)});
    struct pollfd write_worker = {
        mscpd_storage_worker_notification_fd(runtime.units[1].worker), POLLIN, 0
    };
    CHECK(poll(&write_worker, 1U, 1000) == 1);
    process_storage_completions(&runtime, &runtime.units[1]);
    CHECK(!runtime.failed && runtime.peers[1].mscp_writes_completed == 1U);
    CHECK(mscpd_mscp_target_outstanding(runtime.mscp) == 0U);
    CHECK(pread(unit1_fd, pattern, sizeof(pattern), 0) == (ssize_t)sizeof(pattern));
    CHECK(memcmp(pattern, returned + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, sizeof(pattern)) == 0);
    end = send_mscp_command(&runtime.peers[1], 5U, UINT16_C(0x4007), 0x09U);
    CHECK(end.header.modifier_status == 0U);
    read_at_full_credit(&runtime, scs_config.disk.initial_credit);
    test_delayed_reply_credits(&runtime.peers[0]);
    test_waiting_read_reply(&runtime.peers[0], false, NULL);
    test_waiting_read_reply(&runtime.peers[0], true, NULL);
    if (runtime.failed) {
        goto cleanup;
    }

    old_io = allocate_read(&runtime);
    CHECK(old_io != NULL);
    if (old_io == NULL) {
        goto cleanup;
    }
    memset(old_io, 0, sizeof(*old_io));
    old_io->used = true;
    old_io->peer = &runtime.peers[0];
    old_io->request.slot = 0U;
    old_io->request.generation = 11U;
    new_io = allocate_read(&runtime);
    CHECK(new_io != NULL && new_io != old_io);
    if (new_io == NULL || new_io == old_io) {
        goto cleanup;
    }
    memset(new_io, 0, sizeof(*new_io));
    new_io->used = true;
    new_io->peer = &runtime.peers[1];
    new_io->request.slot = 0U;
    new_io->request.generation = 12U;
    CHECK(read_from_request(&runtime, old_io->request) == old_io);
    CHECK(read_from_request(&runtime, new_io->request) == new_io);
    release_read(&runtime, old_io);
    release_read(&runtime, new_io);

    mscp_command(read_command, 402U, UINT16_C(0x4007), 0x03U);
    send_without_reply_credit(&runtime.peers[0], &info0, read_command);
    CHECK(runtime.peers[0].waiting_outputs == 1U);
    old_host = runtime.peers[0].mscp_host;
    memset(&closed, 0, sizeof(closed));
    closed.type = MSCPD_NISCA_ACTION_CHANNEL_CLOSED;
    closed.vc_generation = runtime.peers[0].vc_generation;
    process_action(&runtime.peers[0], &closed);
    CHECK(!runtime.failed);
    CHECK(!runtime.peers[0].ppd_opened && runtime.peers[0].waiting_outputs == 0U);
    CHECK(runtime.peers[0].mscp_host_attached);
    CHECK(!mscp_host_equal(old_host, runtime.peers[0].mscp_host));
    CHECK(!mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[0].mscp_host));
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[1].mscp_host));
    end = send_mscp_command(&runtime.peers[1], 7U, UINT16_C(0x4001), 0x03U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(runtime.peers[1].mscp_commands == 5U + scs_config.disk.initial_credit);

cleanup:
    runtime.shutting_down = true;
    destroy_mscp_runtime(&runtime);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
    if (unit1_fd >= 0) {
        CHECK(close(unit1_fd) == 0);
        CHECK(unlink(unit1_path) == 0);
    }
    CHECK(unlink(unit7_path) == 0);
    if (gated) {
        CHECK(close(io.reached[0]) == 0 && close(io.reached[1]) == 0);
        CHECK(close(io.proceed[0]) == 0 && close(io.proceed[1]) == 0);
    }
}

static void test_tmscp_only_accepts_scs_sequence(void)
{
    struct active_runtime runtime;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_tmscp_action action;
    struct active_tape_io *io;
    struct mscpd_scs_handle selected;
    bool selected_valid = false;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    size_t size;

    initialise_runtime(&runtime);
    mscpd_scs_session_destroy(runtime.peers[0].scs);
    runtime.peers[0].scs = NULL;
    scs_config = mscpd_scs_target_ro_config(
        runtime.options.local_scs_system_id);
    CHECK(mscpd_scs_session_config_enable_tape(&scs_config));
    CHECK(mscpd_scs_session_create(&scs_config, &runtime.peers[0].scs)
        == MSCPD_SCS_SESSION_OK);
    open_nisca(&runtime.peers[0], 7000U);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_ACK);
    CHECK(runtime.peers[0].ppd_opened);

    runtime.options.mscp_enabled = false;
    runtime.options.tmscp_enabled = true;
    CHECK(data_transfer_enabled(&runtime));
    memset(&action, 0, sizeof(action));
    io = &runtime.tape_ios[0];
    io->used = true;
    io->peer = &runtime.peers[0];
    io->request.slot = 3U;
    io->request.generation = 9U;
    io->scs.slot = 2U;
    io->scs.generation = 7U;
    action.request = io->request;
    runtime.peers[0].current_tmscp_connection_valid = true;
    runtime.peers[0].current_tmscp_connection.slot = 4U;
    runtime.peers[0].current_tmscp_connection.generation = 8U;
    selected = connection_for_tmscp_action(&runtime, &runtime.peers[0],
        &action, &selected_valid);
    CHECK(selected_valid && selected.slot == io->scs.slot
        && selected.generation == io->scs.generation);
    memset(io, 0, sizeof(*io));
    size = encode_connect_request(bytes, scs_config.directory.process,
        UINT32_C(0xfa000006), 10U, 2U, "V5.0");
    receive_scs(&runtime.peers[0], bytes, size);
    CHECK(!runtime.peers[0].channel_close_requested);
    CHECK(mscpd_nisca_peer_channel_state(runtime.peers[0].peer)
        == MSCPD_NISCA_CHANNEL_OPEN);

    runtime.options.mscp_enabled = true;
    runtime.options.tmscp_enabled = false;
    CHECK(data_transfer_enabled(&runtime));
    runtime.options.mscp_enabled = false;
    CHECK(!data_transfer_enabled(&runtime));
    runtime.options.mscp_enabled = true;
    runtime.shutting_down = true;
    destroy_mscp_runtime(&runtime);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

static void check_transfer_capacity(bool disk, bool tape, bool console, unsigned slots)
{
    struct active_options options = {0};
    struct mscpd_transfer_config config;
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffers[MSCPD_TRANSFER_HARD_MAX];
    struct mscpd_transfer_handle transfers[MSCPD_TRANSFER_HARD_MAX];
    struct mscpd_transfer_completion completion;
    struct mscpd_transfer_packet packet;
    struct mscpd_transfer_buffer_handle extra;
    uint8_t *data;

    options.mscp_enabled = disk;
    options.tmscp_enabled = tape;
    options.console_enabled = console;
    config = active_transfer_config(&options);
    CHECK(config.maximum_transfers == slots && config.maximum_buffers == slots);
    if (config.maximum_transfers != slots || config.maximum_buffers != slots) {
        return;
    }
    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    if (engine == NULL) {
        return;
    }
    data = calloc(slots, config.maximum_transfer_bytes);
    CHECK(data != NULL);
    if (data != NULL) {
        for (uint32_t i = 0U; i < slots; ++i) {
            uint32_t connection = disk && i < MSCPD_MSCP_TARGET_MAX_COMMANDS ? 1U : 2U;
            if (console && i == slots - 1U) {
                connection = 3U;
            }
            CHECK(mscpd_transfer_buffer_register(engine, connection,
                data + (size_t)i * config.maximum_transfer_bytes, config.maximum_transfer_bytes,
                MSCPD_TRANSFER_BUFFER_WRITE, &buffers[i]) == MSCPD_TRANSFER_OK);
            CHECK(mscpd_transfer_start_receive(engine, connection, connection, i + 1U,
                buffers[i], 0U, 1U, 0U, config.maximum_transfer_bytes, MSCPD_PPC_REQ_DAT0,
                0U, &transfers[i], &packet) == MSCPD_TRANSFER_OK);
        }
        CHECK(mscpd_transfer_active(engine) == slots);
        CHECK(mscpd_transfer_buffer_register(engine, 1U, data, 1U, MSCPD_TRANSFER_BUFFER_WRITE,
            &extra) == MSCPD_TRANSFER_CAPACITY);
        for (size_t i = 0U; i < slots; ++i) {
            CHECK(mscpd_transfer_cancel(engine, transfers[i], &completion) == MSCPD_TRANSFER_OK);
            CHECK(mscpd_transfer_buffer_unregister(engine, buffers[i]) == MSCPD_TRANSFER_OK);
        }
        free(data);
    }
    mscpd_transfer_engine_destroy(engine);
}

static void test_shared_transfer_capacity(void)
{
    const unsigned disk = MSCPD_MSCP_TARGET_MAX_COMMANDS;
    const unsigned tape = MSCPD_TMSCP_TARGET_MAX_COMMANDS;

    check_transfer_capacity(true, false, false, disk);
    check_transfer_capacity(true, false, true, disk + 1U);
    check_transfer_capacity(false, true, false, tape);
    check_transfer_capacity(false, true, true, tape + 1U);
    check_transfer_capacity(true, true, false, disk + tape);
    check_transfer_capacity(true, true, true, disk + tape + 1U);
}

static void test_mixed_disk_tape_receive_routing(void)
{
    struct active_runtime runtime;
    struct active_peer *active_peer;
    struct active_read *disk_io;
    struct active_tape_io *tape_io;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_scs_connection_info disk_info;
    struct mscpd_scs_connection_info tape_info;
    struct mscpd_transfer_packet disk_request;
    struct mscpd_transfer_packet tape_request;
    struct mscpd_transfer_completion completion;
    uint8_t disk_buffer[4] = {0U};
    uint8_t tape_buffer[4] = {0U};
    uint8_t ppc[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + 2U];

    initialise_runtime(&runtime);
    active_peer = &runtime.peers[0];
    mscpd_scs_session_destroy(active_peer->scs);
    active_peer->scs = NULL;
    scs_config = mscpd_scs_target_ro_config(
        runtime.options.local_scs_system_id);
    CHECK(mscpd_scs_session_config_enable_tape(&scs_config));
    CHECK(mscpd_scs_session_create(&scs_config, &active_peer->scs)
        == MSCPD_SCS_SESSION_OK);
    runtime.options.tmscp_enabled = true;
    runtime.options.tmscp_writable = true;

    open_nisca(active_peer, 92000U);
    receive_ppd(active_peer, MSCPD_PPD_START);
    receive_ppd(active_peer, MSCPD_PPD_STACK);
    receive_ppd(active_peer, MSCPD_PPD_ACK);
    open_disk_connection(active_peer, &scs_config, UINT32_C(0xfb000006));
    open_tape_connection(active_peer, &scs_config, UINT32_C(0xfc000006));
    CHECK(mscpd_scs_session_connection_info(active_peer->scs,
        active_peer->current_mscp_connection, &disk_info));
    CHECK(mscpd_scs_session_connection_info(active_peer->scs,
        active_peer->current_tmscp_connection, &tape_info));
    CHECK(disk_info.local_connection != tape_info.local_connection);

    disk_io = &runtime.reads[0];
    disk_io->used = true;
    disk_io->peer = active_peer;
    disk_io->receiving = true;
    disk_io->scs = active_peer->current_mscp_connection;
    CHECK(mscpd_transfer_buffer_register(active_peer->transfer,
        disk_io->scs.generation, disk_buffer, sizeof(disk_buffer),
        MSCPD_TRANSFER_BUFFER_WRITE, &disk_io->buffer_handle)
        == MSCPD_TRANSFER_OK);
    disk_io->buffer_registered = true;
    CHECK(mscpd_transfer_start_receive(active_peer->transfer,
        disk_io->scs.generation, disk_info.local_connection,
        UINT32_C(0xc1000001), disk_io->buffer_handle, 0U,
        UINT32_C(0xd1000001), 0U, sizeof(disk_buffer),
        MSCPD_PPC_REQ_DAT0, runtime.now_ms, &disk_io->transfer,
        &disk_request) == MSCPD_TRANSFER_OK);
    disk_io->transfer_started = true;

    tape_io = &runtime.tape_ios[0];
    tape_io->used = true;
    tape_io->peer = active_peer;
    tape_io->receiving = true;
    tape_io->scs = active_peer->current_tmscp_connection;
    CHECK(mscpd_transfer_buffer_register(active_peer->transfer,
        tape_io->scs.generation, tape_buffer, sizeof(tape_buffer),
        MSCPD_TRANSFER_BUFFER_WRITE, &tape_io->buffer_handle)
        == MSCPD_TRANSFER_OK);
    tape_io->buffer_registered = true;
    CHECK(mscpd_transfer_start_receive(active_peer->transfer,
        tape_io->scs.generation, tape_info.local_connection,
        UINT32_C(0xc2000001), tape_io->buffer_handle, 0U,
        UINT32_C(0xd2000001), 0U, sizeof(tape_buffer),
        MSCPD_PPC_REQ_DAT0, runtime.now_ms, &tape_io->transfer,
        &tape_request) == MSCPD_TRANSFER_OK);
    tape_io->transfer_started = true;
    CHECK(mscpd_transfer_active(active_peer->transfer) == 2U);

    ppc[0] = MSCPD_PPC_RET_DAT;
    memcpy(ppc + 1U, disk_request.bytes + 1U,
        MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE);
    ppc[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE] = 0x11U;
    ppc[2U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE] = 0x22U;
    process_ppc(active_peer, (struct mscpd_span){ppc, sizeof(ppc)});
    CHECK(!runtime.failed && !active_peer->channel_close_requested);
    CHECK(disk_buffer[0] == 0x11U && disk_buffer[1] == 0x22U);
    CHECK(tape_buffer[0] == 0U && tape_buffer[1] == 0U);

    memcpy(ppc + 1U, tape_request.bytes + 1U,
        MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE);
    ppc[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE] = 0x33U;
    ppc[2U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE] = 0x44U;
    process_ppc(active_peer, (struct mscpd_span){ppc, sizeof(ppc)});
    CHECK(!runtime.failed && !active_peer->channel_close_requested);
    CHECK(tape_buffer[0] == 0x33U && tape_buffer[1] == 0x44U);
    CHECK(mscpd_transfer_active(active_peer->transfer) == 2U);

    CHECK(mscpd_transfer_cancel(active_peer->transfer, disk_io->transfer,
        &completion) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_cancel(active_peer->transfer, tape_io->transfer,
        &completion) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_unregister(active_peer->transfer,
        disk_io->buffer_handle) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_unregister(active_peer->transfer,
        tape_io->buffer_handle) == MSCPD_TRANSFER_OK);
    memset(disk_io, 0, sizeof(*disk_io));
    memset(tape_io, 0, sizeof(*tape_io));
    runtime.shutting_down = true;
    destroy_mscp_runtime(&runtime);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

struct captured_tmscp_action {
    unsigned int count;
    struct mscpd_tmscp_action action;
};

static void capture_tmscp_action(
    void *context,
    const struct mscpd_tmscp_action *action
)
{
    struct captured_tmscp_action *captured_action = context;

    ++captured_action->count;
    captured_action->action = *action;
}

static void send_direct_tmscp_command(
    struct mscpd_tmscp_target *target,
    uint64_t host_identity,
    uint8_t opcode,
    struct captured_tmscp_action *captured_action
)
{
    struct mscpd_tmscp_message command;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_TMSCP_TARGET_MESSAGE_MAX];

    memset(&command, 0, sizeof(command));
    command.header.unit = MSCPD_TMSCP_SLUN;
    command.header.opcode = opcode;
    command.has_unit_characteristics = opcode == 0x09U;
    command.wire_size = opcode == 0x09U ? 36U : 12U;
    memset(captured_action, 0, sizeof(*captured_action));
    CHECK(mscpd_tmscp_encode(&command,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(mscpd_tmscp_target_receive(target, host_identity,
        (struct mscpd_span){bytes, command.wire_size},
        capture_tmscp_action, captured_action) == MSCPD_TMSCP_TARGET_OK);
    CHECK(captured_action->count == 1U);
}

static uint16_t captured_tmscp_status(
    const struct captured_tmscp_action *captured_action
)
{
    struct mscpd_tmscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    CHECK(captured_action->action.type == MSCPD_TMSCP_ACTION_SEND_END);
    CHECK(mscpd_tmscp_decode((struct mscpd_span){
        captured_action->action.message,
        captured_action->action.message_size}, &end, &error)
        == MSCPD_WIRE_OK);
    CHECK(end.is_end);
    return end.header.modifier_status;
}

static void test_tmscp_disconnect_releases_or_fails_closed(void)
{
    struct active_runtime runtime;
    struct mscpd_tmscp_target_config config;
    struct captured_tmscp_action captured_action;
    struct mscpd_scs_action disconnected;
    uint64_t first_host;
    uint64_t second_host;

    initialise_runtime(&runtime);
    runtime.options.tmscp_enabled = true;
    config = mscpd_tmscp_target_config_init(
        runtime.options.local_scs_system_id, 223U);
    CHECK(mscpd_tmscp_target_config_add_unit(&config, 0U, true,
        true, false));
    CHECK(mscpd_tmscp_target_create(&config, &runtime.tmscp)
        == MSCPD_TMSCP_TARGET_OK);
    first_host = scs_system_identity(runtime.peers[0].remote_scs_system_id);
    second_host = scs_system_identity(runtime.peers[1].remote_scs_system_id);
    send_direct_tmscp_command(runtime.tmscp, first_host, 0x09U,
        &captured_action);
    CHECK(captured_tmscp_status(&captured_action) == 0U);
    runtime.peers[0].current_tmscp_connection_valid = true;
    memset(&disconnected, 0, sizeof(disconnected));
    disconnected.type = MSCPD_SCS_ACTION_DISCONNECTED;
    disconnected.service = MSCPD_SCS_SERVICE_TMSCP_TAPE;
    process_scs_action(&runtime.peers[0], &disconnected);
    CHECK(!runtime.failed);
    CHECK(!runtime.peers[0].current_tmscp_connection_valid);
    send_direct_tmscp_command(runtime.tmscp, second_host, 0x09U,
        &captured_action);
    CHECK(captured_tmscp_status(&captured_action) == 0U);

    mscpd_tmscp_target_destroy(runtime.tmscp);
    runtime.tmscp = NULL;
    CHECK(mscpd_tmscp_target_create(&config, &runtime.tmscp)
        == MSCPD_TMSCP_TARGET_OK);
    send_direct_tmscp_command(runtime.tmscp, first_host, 0x09U,
        &captured_action);
    send_direct_tmscp_command(runtime.tmscp, first_host, 0x24U,
        &captured_action);
    CHECK(captured_action.action.type == MSCPD_TMSCP_ACTION_OPERATE_TAPE);
    runtime.peers[0].current_tmscp_connection_valid = true;
    CHECK(peer_busy(&runtime.peers[0]));
    CHECK(!peer_busy(&runtime.peers[1]));
    process_scs_action(&runtime.peers[0], &disconnected);
    CHECK(runtime.failed);
    CHECK(!runtime.peers[0].current_tmscp_connection_valid);

    mscpd_tmscp_target_destroy(runtime.tmscp);
    runtime.tmscp = NULL;
    runtime.shutting_down = true;
    destroy_mscp_runtime(&runtime);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

static void test_scs_timeout_isolates_peer(void)
{
    struct active_runtime runtime;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_mscp_message end;
    struct mscpd_mscp_host_handle old_host;
    struct mscpd_nisca_tr15 tr;
    uint8_t pending[MSCPD_SCS_CONNECT_SIZE];
    uint8_t malformed_ppc[1U + MSCPD_SCS_HEADER_SIZE] = {
        MSCPD_PPC_SNT_SEQ, 0U
    };
    size_t pending_size;

    initialise_runtime(&runtime);
    open_nisca(&runtime.peers[0], 100U);
    open_nisca(&runtime.peers[1], runtime.now_ms + 1U);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_ACK);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[1], MSCPD_PPD_ACK);
    scs_config = mscpd_scs_target_ro_config(runtime.options.local_scs_system_id);
    open_disk_connection(&runtime.peers[0], &scs_config, UINT32_C(0xf5000006));
    open_disk_connection(&runtime.peers[1], &scs_config, UINT32_C(0xf6000006));
    end = send_mscp_command(&runtime.peers[0], 1U, 0U, 0x04U);
    CHECK(end.stcon.controller_flags == MSCPD_MSCP_CF_MLTHS);
    end = send_mscp_command(&runtime.peers[1], 2U, 0U, 0x04U);
    CHECK(end.stcon.controller_flags == MSCPD_MSCP_CF_MLTHS);
    end = send_mscp_command(&runtime.peers[0], 3U, UINT16_C(0x4001), 0x09U);
    CHECK(end.header.modifier_status == 0U);
    end = send_mscp_command(&runtime.peers[1], 4U, UINT16_C(0x4001), 0x09U);
    CHECK(end.header.modifier_status == 0U);

    old_host = runtime.peers[0].mscp_host;
    pending_size = encode_connect_request(pending, scs_config.directory.process,
        UINT32_C(0xf7000006), 1U, 0U, "V5.0");
    receive_scs(&runtime.peers[0], pending, pending_size);
    runtime.now_ms += scs_config.handshake_timeout_ms;
    CHECK(tick_peer_scs(&runtime.peers[0]));
    CHECK(!runtime.failed);
    CHECK(!runtime.peers[0].channel_close_requested);
    CHECK(mscpd_nisca_peer_channel_state(runtime.peers[0].peer)
        == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(mscpd_nisca_peer_tx_cached(runtime.peers[0].peer) == 0U);
    CHECK(!runtime.peers[0].ppd_opened);
    CHECK(runtime.peers[0].mscp_host_attached);
    CHECK(!mscp_host_equal(old_host, runtime.peers[0].mscp_host));
    CHECK(!mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[0].mscp_host));
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[1].mscp_host));
    CHECK(mscpd_nisca_peer_channel_state(runtime.peers[1].peer)
        == MSCPD_NISCA_CHANNEL_OPEN);
    end = send_mscp_command(&runtime.peers[1], 5U, UINT16_C(0x4001), 0x03U);
    CHECK(end.header.modifier_status == 0U);

    open_nisca(&runtime.peers[0], runtime.now_ms + 1U);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_START);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_STACK);
    receive_ppd(&runtime.peers[0], MSCPD_PPD_ACK);
    open_disk_connection(&runtime.peers[0], &scs_config, UINT32_C(0xf8000006));
    end = send_mscp_command(&runtime.peers[0], 6U, 0U, 0x04U);
    CHECK(end.stcon.controller_flags == MSCPD_MSCP_CF_MLTHS);
    end = send_mscp_command(&runtime.peers[0], 7U, UINT16_C(0x4001), 0x09U);
    CHECK(end.header.modifier_status == 0U);
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[0].mscp_host));
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[1].mscp_host));

    memset(&tr, 0, sizeof(tr));
    tr.flags = 0x03U; /* DATA|SEQUENCE. */
    tr.remote_channel_sequence =
        runtime.peers[0].transport_config.local_channel_sequence;
    tr.message_sequence = 2U;
    tr.ppc.data = malformed_ppc;
    tr.ppc.size = sizeof(malformed_ppc);
    runtime.now_ms += 1U;
    CHECK(mscpd_nisca_peer_on_tr(runtime.peers[0].peer, &tr, runtime.now_ms,
        process_action, &runtime.peers[0]) == MSCPD_NISCA_OK);
    CHECK(mscpd_nisca_peer_rx_cached(runtime.peers[0].peer) == 1U);
    tr.message_sequence = 1U;
    runtime.now_ms += 1U;
    CHECK(mscpd_nisca_peer_on_tr(runtime.peers[0].peer, &tr, runtime.now_ms,
        process_action, &runtime.peers[0]) == MSCPD_NISCA_OK);
    CHECK(!runtime.failed);
    CHECK(runtime.peers[0].channel_close_requested);
    CHECK(mscpd_nisca_peer_rx_cached(runtime.peers[0].peer) == 0U);
    CHECK(service_peer_channel_close(&runtime.peers[0]));
    CHECK(mscpd_nisca_peer_channel_state(runtime.peers[0].peer)
        == MSCPD_NISCA_CHANNEL_CLOSED);
    CHECK(mscpd_nisca_peer_tx_cached(runtime.peers[0].peer) == 0U);
    CHECK(mscpd_mscp_target_host_online(runtime.mscp,
        runtime.peers[1].mscp_host));
    end = send_mscp_command(&runtime.peers[1], 8U, UINT16_C(0x4001), 0x03U);
    CHECK(end.header.modifier_status == 0U);

    runtime.shutting_down = true;
    destroy_mscp_runtime(&runtime);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

static void test_cluster_password_file(void)
{
    static const uint8_t expected_password[] = "ABC123";
    static const uint8_t file_contents[] = "abc123\n";
    char path[] = "/tmp/mscpd-password-XXXXXX";
    uint8_t expected[MSCPD_NISCA_AUTHORIZATION_SIZE];
    uint8_t actual[MSCPD_NISCA_AUTHORIZATION_SIZE];
    int descriptor = mkstemp(path);

    CHECK(descriptor >= 0);
    if (descriptor < 0) {
        return;
    }
    CHECK(fchmod(descriptor, S_IRUSR | S_IWUSR) == 0);
    CHECK(write(descriptor, file_contents, sizeof(file_contents) - 1U)
        == (ssize_t)(sizeof(file_contents) - 1U));
    CHECK(close(descriptor) == 0);
    CHECK(mscpd_nisca_authorization_from_password(expected_password,
        sizeof(expected_password) - 1U, expected)
        == MSCPD_NISCA_AUTHORIZATION_OK);
    CHECK(read_cluster_password(path, actual));
    CHECK(memcmp(actual, expected, sizeof(actual)) == 0);
    CHECK(chmod(path, S_IRUSR | S_IWUSR | S_IROTH) == 0);
    CHECK(!read_cluster_password(path, actual));
    CHECK(unlink(path) == 0);
}

static void test_local_identity_resolution(void)
{
    static const uint8_t phase_iv_mac[6] = {
        0xaaU, 0x00U, 0x04U, 0x00U, 0x51U, 0x10U
    };
    static const uint8_t hardware_mac[6] = {
        0x02U, 0x00U, 0x00U, 0x00U, 0x73U, 0x24U
    };
    static const uint8_t zero_suffix_mac[6] = {
        0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
    };
    struct active_options options;

    memset(&options, 0, sizeof(options));
    CHECK(resolve_local_identity(&options, phase_iv_mac));
    CHECK(memcmp(options.local_ethernet, phase_iv_mac, 6U) == 0);
    CHECK(memcmp(options.local_scs_system_id,
        "\x51\x10\x00\x00\x00\x00", 6U) == 0);
    CHECK(memcmp(options.local_system_id,
        "\xaa\x00\x04\x00\x51\x10", 6U) == 0);

    memset(&options, 0, sizeof(options));
    options.local_scs_system_id_explicit = true;
    memcpy(options.local_scs_system_id,
        "\x61\x20\x11\x22\x33\x44", 6U);
    CHECK(resolve_local_identity(&options, phase_iv_mac));
    CHECK(memcmp(options.local_ethernet, phase_iv_mac, 6U) == 0);
    CHECK(memcmp(options.local_scs_system_id,
        "\x61\x20\x11\x22\x33\x44", 6U) == 0);
    CHECK(memcmp(options.local_system_id,
        "\xaa\x00\x04\x00\x61\x20", 6U) == 0);

    memset(&options, 0, sizeof(options));
    CHECK(resolve_local_identity(&options, hardware_mac));
    CHECK(memcmp(options.local_scs_system_id,
        "\x73\x24\x00\x00\x00\x00", 6U) == 0);
    CHECK(memcmp(options.local_system_id,
        "\xaa\x00\x04\x00\x73\x24", 6U) == 0);

    memset(&options, 0, sizeof(options));
    CHECK(!resolve_local_identity(&options, zero_suffix_mac));
}

static void test_service_options(void)
{
    char *valid[] = {
        "mscpd-nisca-active",
        "--interface", "eth0",
        "--group", "42",
        "--scs-system-id=61:20:00:00:00:00",
        "--accept-cluster-peers", "8",
        "--node-name", "HSC001",
        "--cluster-password-file", "/etc/mscpd/cluster-password",
        "--run-forever",
        "--mscp-read-only", "--read-only-image", "/var/lib/mscpd/disk.img",
        "--allocation-class", "1",
        "--controller-profile", "cmdnas-hsc",
        "--active-confirmed", "--preflight-config",
        "--preflight-wait-ms", "1000"
    };
    char *mixed_dynamic_static[] = {
        "mscpd-nisca-active",
        "--interface", "eth0", "--group", "42",
        "--scs-system-id=61:20:00:00:00:00",
        "--accept-cluster-peers", "8",
        "--remote-mac", "02:00:00:00:00:02",
        "--remote-system", "02:00:00:00:00:12",
        "--remote-scs-system", "02:00:00:00:00:22",
        "--node-name", "HSC001",
        "--cluster-password-file", "/etc/mscpd/cluster-password",
        "--run-forever",
        "--mscp-read-only", "--read-only-image", "/var/lib/mscpd/disk.img",
        "--allocation-class", "1",
        "--controller-profile", "cmdnas-hsc", "--active-confirmed"
    };
    char *timed_and_service[] = {
        "mscpd-nisca-active",
        "--interface", "eth0",
        "--group", "42",
        "--remote-mac", "02:00:00:00:00:02",
        "--remote-system", "02:00:00:00:00:12",
        "--scs-system-id=61:20:00:00:00:00",
        "--remote-scs-system", "02:00:00:00:00:22",
        "--node-name", "HSC001",
        "--cluster-password-file", "/etc/mscpd/cluster-password",
        "--duration-ms", "1000", "--run-forever",
        "--mscp-read-only", "--read-only-image", "/var/lib/mscpd/disk.img",
        "--allocation-class", "1",
        "--controller-profile", "cmdnas-hsc",
        "--active-confirmed"
    };
    char *multiunit[] = {
        "mscpd-nisca-active",
        "--interface", "eth0", "--group", "42",
        "--accept-cluster-peers", "8",
        "--node-name", "HSC001",
        "--cluster-password-file", "/etc/mscpd/cluster-password",
        "--run-forever", "--mscp-read-write",
        "--read-only-block-unit", "7:/dev/disk/by-id/example",
        "--read-only-optical-unit", "9:/dev/cdrom",
        "--writable-unit", "1:/var/lib/mscpd/one.img",
        "--allocation-class", "1",
        "--controller-profile", "cmdnas-hsc", "--active-confirmed",
        "--validate-config-only"
    };
    char *duplicate_unit[] = {
        "mscpd-nisca-active",
        "--interface", "eth0", "--group", "42",
        "--accept-cluster-peers", "8", "--node-name", "HSC001",
        "--cluster-password-file", "/etc/mscpd/cluster-password",
        "--run-forever", "--mscp-read-only",
        "--read-only-unit", "1:/var/lib/mscpd/one.img",
        "--read-only-block-unit", "1:/dev/disk/by-id/example",
        "--allocation-class", "1",
        "--controller-profile", "cmdnas-hsc", "--active-confirmed"
    };
    struct active_options options;

    memset(&options, 0, sizeof(options));
    CHECK(add_unit_option(&options, 3U, "/dev/cdrom", false,
        MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE));
    CHECK(!add_unit_option(&options, 4U, "/dev/cdrom", true,
        MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE));
    memset(&options, 0, sizeof(options));
    CHECK(parse_unit_option(&options, "255:/var/lib/mscpd/max.img", false,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(!parse_unit_option(&options, "256:/var/lib/mscpd/too-high.img",
        false, MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(!parse_unit_option(&options, "0:/var/lib/mscpd/zero.img", false,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(parse_options((int)(sizeof(valid) / sizeof(valid[0])), valid,
        &options));
    CHECK(options.run_forever);
    CHECK(options.discover_peers && options.maximum_peers == 8U);
    CHECK(options.remote_count == 0U);
    CHECK(options.duration_ms == 0U);
    CHECK(options.mscp_enabled && !options.mscp_writable);
    CHECK(options.unit_count == 1U && options.units[0].unit_number == 1U);
    CHECK(options.preflight_config && !options.validate_config_only);
    CHECK(options.preflight_wait_ms == 1000U);
    CHECK(options.node_votes == 0U && options.expected_votes == 1U);
    char *storage_votes[sizeof(valid) / sizeof(valid[0]) + 2U];
    const int count = (int)(sizeof(valid) / sizeof(valid[0]));
    memcpy(storage_votes, valid, sizeof(valid));
    storage_votes[count] = "--node-votes";
    storage_votes[count + 1] = "1";
    CHECK(!parse_options(count + 2, storage_votes, &options));
#if defined(__x86_64__) && (defined(__linux__) || defined(__NetBSD__))
    char *join_votes[] = {"mscpd-nisca-active", "--interface", "eth0", "--group", "42",
        "--accept-cluster-peers", "8", "--node-name", "MEM001",
        "--cluster-password-file", "/etc/mscpd/cluster-password", "--node-profile", "unix-x86-64",
        "--cluster-join", "--active-confirmed", "--run-forever",
        "--node-votes", "127", "--expected-votes", "127", "--node-votes", "1"};
    const int join_count = (int)(sizeof(join_votes) / sizeof(join_votes[0]));
    CHECK(parse_options(join_count - 2, join_votes, &options));
    CHECK(options.node_votes == 127U && options.expected_votes == 127U);
    CHECK(!parse_options(join_count, join_votes, &options));
    join_votes[join_count - 2] = "--expected-votes";
    CHECK(!parse_options(join_count, join_votes, &options));
    join_votes[join_count - 3] = "0";
    CHECK(!parse_options(join_count - 2, join_votes, &options));
    join_votes[join_count - 3] = "128";
    CHECK(!parse_options(join_count - 2, join_votes, &options));
    join_votes[join_count - 3] = "1";
    join_votes[join_count - 5] = "128";
    CHECK(!parse_options(join_count - 2, join_votes, &options));
    join_votes[join_count - 5] = "0";
    CHECK(parse_options(join_count - 2, join_votes, &options));
#endif
    CHECK(!parse_options(
        (int)(sizeof(timed_and_service) / sizeof(timed_and_service[0])),
        timed_and_service, &options));
    CHECK(!parse_options(
        (int)(sizeof(mixed_dynamic_static) / sizeof(mixed_dynamic_static[0])),
        mixed_dynamic_static, &options));
    CHECK(parse_options((int)(sizeof(multiunit) / sizeof(multiunit[0])),
        multiunit, &options));
    CHECK(options.mscp_writable && options.unit_count == 3U);
    CHECK(options.units[0].unit_number == 7U && !options.units[0].writable);
    CHECK(options.units[0].backend_type
        == MSCPD_STORAGE_BACKEND_BLOCK_DEVICE);
    CHECK(options.units[1].unit_number == 9U && !options.units[1].writable);
    CHECK(options.units[1].backend_type
        == MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE);
    CHECK(options.units[2].unit_number == 1U && options.units[2].writable);
    CHECK(options.units[2].backend_type
        == MSCPD_STORAGE_BACKEND_FILE_IMAGE);
    CHECK(!parse_options(
        (int)(sizeof(duplicate_unit) / sizeof(duplicate_unit[0])),
        duplicate_unit, &options));
    {
        const struct mscpd_storage_result absent = {
            MSCPD_STORAGE_IO, 0U, ENOENT
        };
        const struct mscpd_storage_result denied = {
            MSCPD_STORAGE_IO, 0U, EACCES
        };
        const struct mscpd_storage_result changed = {
            MSCPD_STORAGE_BACKEND_CHANGED, 0U, ENODEV
        };
        const struct mscpd_storage_result medium = {
            MSCPD_STORAGE_MEDIA_CHANGED, 0U, ENOMEDIUM
        };

        CHECK(preflight_storage_retryable(&absent));
        CHECK(!preflight_storage_retryable(&denied));
        CHECK(storage_result_requires_restart(&changed));
        CHECK(!storage_result_requires_restart(&medium));
        CHECK(!storage_result_requires_restart(&denied));
    }
}

static void test_runtime_file_preflight(void)
{
    static const uint8_t file_contents[] = "abc123\n";
    char password_path[] = "/tmp/mscpd-preflight-password-XXXXXX";
    char image_path[] = "/tmp/mscpd-preflight-image-XXXXXX";
    char second_image_path[] = "/tmp/mscpd-preflight-second-XXXXXX";
    struct active_options options;
    int password_fd = mkstemp(password_path);
    int image_fd = mkstemp(image_path);
    int second_image_fd = mkstemp(second_image_path);

    CHECK(password_fd >= 0);
    CHECK(image_fd >= 0);
    CHECK(second_image_fd >= 0);
    if (password_fd < 0 || image_fd < 0 || second_image_fd < 0) {
        if (password_fd >= 0) {
            CHECK(close(password_fd) == 0);
            CHECK(unlink(password_path) == 0);
        }
        if (image_fd >= 0) {
            CHECK(close(image_fd) == 0);
            CHECK(unlink(image_path) == 0);
        }
        if (second_image_fd >= 0) {
            CHECK(close(second_image_fd) == 0);
            CHECK(unlink(second_image_path) == 0);
        }
        return;
    }
    CHECK(fchmod(password_fd, S_IRUSR | S_IWUSR) == 0);
    CHECK(write(password_fd, file_contents, sizeof(file_contents) - 1U)
        == (ssize_t)(sizeof(file_contents) - 1U));
    CHECK(close(password_fd) == 0);
    CHECK(ftruncate(image_fd, 4096) == 0);
    CHECK(close(image_fd) == 0);
    CHECK(ftruncate(second_image_fd, 4096) == 0);
    CHECK(close(second_image_fd) == 0);

    memset(&options, 0, sizeof(options));
    options.cluster_password_path = password_path;
    CHECK(add_unit_option(&options, 1U, image_path, true,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(add_unit_option(&options, 7U, second_image_path, false,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(preflight_runtime_backends(&options));
    options.units[1].path = image_path;
    CHECK(!preflight_runtime_backends(&options));
    options.units[1].path = second_image_path;
    CHECK(chmod(password_path, S_IRUSR | S_IWUSR | S_IROTH) == 0);
    CHECK(!preflight_runtime_backends(&options));
    CHECK(unlink(password_path) == 0);
    CHECK(unlink(image_path) == 0);
    CHECK(unlink(second_image_path) == 0);
}

static void test_drive_profiles(void)
{
    static const char yaml[] =
        "version: 1\n"
        "network: {interface: en0, group: 42, accept_cluster_peers: 2}\n"
        "authorization: {password_file: /etc/mscpd/password}\n"
        "controller: {profile: hsc50, node_name: HSC001, allocation_class: 17}\n"
        "devices:\n"
        "  - {service: mscp, unit: 4, access: read-only, drive_profile: ra81, backend: {type: file-image, path: /a}}\n"
        "  - {service: mscp, unit: 3, access: read-only, drive_profile: ra82, backend: {type: file-image, path: /b}}\n"
        "  - {service: mscp, unit: 2, access: read-write, drive_profile: ra90, backend: {type: file-image, path: /c}}\n"
        "  - {service: mscp, unit: 1, access: read-write, drive_profile: ra92, backend: {type: block-device, path: /d}}\n";
    static const uint32_t blocks[] = {891072U, 1216665U, 2376153U, 2940951U};
    static const uint32_t ids[] = {0x25641051U, 0x25641052U, 0x2564105aU, 0x2564105cU};
    static const uint8_t models[] = {5U, 11U, 19U, 29U};
    static const uint8_t sectors[] = {51U, 57U, 69U, 73U};
    static const uint8_t tracks[] = {14U, 15U, 13U, 13U};
    const uint8_t id[6] = {1U};
    struct mscpd_config config;
    struct mscpd_config_error error;
    struct mscpd_mscp_target_config hsc = mscpd_mscp_target_config_hsc50(id, 17U);
    struct mscpd_mscp_target_config emula = mscpd_mscp_target_config_init(id, 17U);

    CHECK(mscpd_config_load_text(yaml, sizeof(yaml) - 1U, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(config.device_count == 4U);
    for (size_t i = 0U; i < 4U; ++i) {
        const struct active_unit_option option = {
            .unit_number = config.devices[i].unit,
            .drive_profile = config.devices[i].drive_profile
        };
        const struct mscpd_drive_profile *drive = resolve_drive_profile(&option, blocks[i]);
        uint16_t number = option.unit_number;
        const struct mscpd_mscp_unit_config *disk = &hsc.units[0];

        CHECK(drive != NULL);
        CHECK(resolve_drive_profile(&option, blocks[i] - 1U) == NULL);
        CHECK(resolve_drive_profile(&option, blocks[i] + 1U) == NULL);
        CHECK(!mscpd_mscp_target_config_add_profiled_unit(&emula, number,
            blocks[i] - 1U, false, false, drive));
        CHECK(!mscpd_mscp_target_config_add_profiled_unit(&hsc, number,
            blocks[i] - 1U, false, true, drive));
        CHECK(!mscpd_mscp_target_config_add_profiled_unit(&hsc, number,
            blocks[i], false, false, drive));
        CHECK(mscpd_mscp_target_config_add_profiled_unit(&hsc, number,
            blocks[i] - 1U, i >= 2U, false, drive));
        /* Descending unit numbers insert each new disk at index zero. */
        CHECK(disk->unit_number == number && disk->maximum_lbn == blocks[i] - 1U);
        CHECK(disk->media_identifier == ids[i] && disk->track == sectors[i]);
        CHECK(disk->group == 1U && disk->cylinder == tracks[i]);
        CHECK(disk->volume_serial == (0x110000U | number));
        CHECK(disk->unit_identifier == (UINT64_C(0x0200000000110000)
            | (uint64_t)models[i] << 48U | number));
        CHECK(disk->writable == (i >= 2U));
    }
    CHECK(mscpd_mscp_target_config_valid(&hsc));
}

static void test_multiunit_runtime_initialization(void)
{
    char first_path[] = "/tmp/mscpd-runtime-unit1-XXXXXX";
    char second_path[] = "/tmp/mscpd-runtime-unit7-XXXXXX";
    struct active_runtime runtime;
    int first_fd = mkstemp(first_path);
    int second_fd = mkstemp(second_path);

    CHECK(first_fd >= 0 && second_fd >= 0);
    if (first_fd < 0 || second_fd < 0) {
        if (first_fd >= 0) {
            CHECK(close(first_fd) == 0);
            CHECK(unlink(first_path) == 0);
        }
        if (second_fd >= 0) {
            CHECK(close(second_fd) == 0);
            CHECK(unlink(second_path) == 0);
        }
        return;
    }
    CHECK(ftruncate(first_fd, 4096) == 0);
    CHECK(ftruncate(second_fd, 8192) == 0);
    CHECK(close(first_fd) == 0);
    CHECK(close(second_fd) == 0);
    memset(&runtime, 0, sizeof(runtime));
    runtime.peer_limit = 1U;
    runtime.options.allocation_class = 17U;
    runtime.options.mscp_enabled = true;
    runtime.options.mscp_writable = true;
    memcpy(runtime.options.local_scs_system_id,
        "\x21\x00\x00\x00\x00\x00", 6U);
    CHECK(add_unit_option(&runtime.options, 7U, second_path, false,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(add_unit_option(&runtime.options, 1U, first_path, true,
        MSCPD_STORAGE_BACKEND_FILE_IMAGE));
    CHECK(initialise_mscp_runtime(&runtime));
    CHECK(runtime.unit_count == 2U);
    CHECK(runtime.units[0].worker != NULL
        && runtime.units[1].worker != NULL
        && runtime.units[0].worker != runtime.units[1].worker
        && mscpd_storage_worker_notification_fd(runtime.units[0].worker)
            != mscpd_storage_worker_notification_fd(runtime.units[1].worker)
        && runtime.mscp != NULL);
    CHECK(active_unit_from_wire(&runtime, UINT16_C(0x4007))
        == &runtime.units[0]);
    CHECK(active_unit_from_wire(&runtime, UINT16_C(0x4001))
        == &runtime.units[1]);
    CHECK(runtime.units[0].info.block_count == 16U);
    CHECK(runtime.units[1].info.block_count == 8U);
    CHECK(!runtime.units[0].writable && runtime.units[1].writable);
    destroy_mscp_runtime(&runtime);
    CHECK(runtime.unit_count == 0U && runtime.units[0].worker == NULL
        && runtime.units[1].worker == NULL);
    runtime.options.hsc50 = true;
    CHECK(initialise_mscp_runtime(&runtime));
    CHECK(active_unit_from_wire(&runtime, 7U) == &runtime.units[0]);
    CHECK(active_unit_from_wire(&runtime, 1U) == &runtime.units[1]);
    CHECK(active_unit_from_wire(&runtime, 0x4001U) == NULL);
    destroy_mscp_runtime(&runtime);
    CHECK(unlink(first_path) == 0);
    CHECK(unlink(second_path) == 0);
}

static void check_candidate_csp_reply(struct active_peer *peer, uint32_t local, uint32_t remote)
{
    uint8_t call[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0};
    uint8_t application[sizeof(call) + 16U];
    const uint16_t ack = peer->cm_stream.sent;
    call[0] = 2;
    (void)mscpd_wire_write_le16((struct mscpd_mut_span){call, sizeof(call)}, 2U, ack);
    call[4] = 0x47; call[5] = 0x2a; call[8] = MSCPD_CLUSTER_CSP;
    call[26] = 10U; call[28] = 0x88U; call[29] = 4U;
    size_t size = encode_application(application, sizeof(application), local, remote, call, sizeof(call));
    captured_count = 0U;
    receive_scs(peer, application, size);
    unsigned int replies = 0;
    for (size_t i = 0; i < captured_count; ++i) {
        struct mscpd_scs_message message;
        if (decode_captured_scs(i, &message) && message.type == MSCPD_SCS_APPL_MSG) {
            struct mscpd_cluster_csp csp = {0};
            CHECK(message.source_connection == local && message.destination_connection == remote);
            CHECK(mscpd_cluster_decode_csp(message.body, &csp) == MSCPD_WIRE_OK);
            CHECK(csp.header.response && csp.header.response_id == 0x2a47U && csp.result == MSCPD_CSP_NO_SERVER);
            CHECK(csp.header.sequence == mscpd_cm_next(ack) && csp.header.acknowledged == 2U);
            ++replies;
        }
    }
    CHECK(replies == 1U && !peer->runtime->failed && !peer->outbound_closed);
}

enum cluster_probe_test { PROBE_ACCEPT, PROBE_RECEIVE_STATUS, PROBE_INCOMPLETE_STATUS, PROBE_PREPARE, PROBE_TIE_FIRST, PROBE_TIE_SECOND, PROBE_MIXED_FORMATION };

static void check_unanswered_join(struct active_runtime *runtime)
{
    struct active_peer *earlier = &runtime->peers[1], *later = &runtime->peers[0];
    CHECK(runtime->admission_coordinator == earlier);
    uint64_t deadline = runtime->admission_retry_at_ms;
    CHECK(deadline >= runtime->now_ms + 2000U && deadline < runtime->now_ms + 20000U);
    runtime->now_ms = deadline - 1U;
    CHECK(request_admission(runtime) && earlier->cm_stream.sent == 2U);
    ++runtime->now_ms;
    CHECK(request_admission(runtime) && earlier->cm_stream.sent == 3U);
    CHECK(request_admission(runtime) && earlier->cm_stream.sent == 3U);
    later->cm_offer.eco++;
    runtime->now_ms = runtime->admission_retry_at_ms;
    CHECK(request_admission(runtime) && later->cm_stream.sent == 2U);
    CHECK(runtime->admission_coordinator == later);

    /* A delayed coordination LOCK arrives from the first nominee. */
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    bytes[4] = 9U;
    bytes[8] = 1U;
    bytes[9] = 3U;
    bytes[12] = 1U;
    bytes[16] = 0x20U;
    bytes[17] = 2U;
    bytes[20] = 1U;
    struct mscpd_cluster_header lock;
    CHECK(mscpd_cluster_decode_header(input, &lock) == MSCPD_WIRE_OK);
    runtime->ppd_incarnation = 1U;
    earlier->remote_ppd_incarnation = 2U;
    later->remote_ppd_incarnation = 3U;
    CHECK(stage_admission_request(earlier, input, &lock));
    CHECK(runtime->admission_coordinator == earlier && !runtime->admission_retry_at_ms);
    CHECK(runtime->admission->phase == MSCPD_JOIN_COLLECTING && runtime->admission->transaction == 1U);
    /* A competing, newer transaction gets a negative response while busy. */
    bytes[12] = 2U;
    uint16_t sent = later->cm_stream.sent;
    CHECK(stage_admission_request(later, input, &lock) && later->cm_stream.sent == mscpd_cm_next(sent));
    CHECK(runtime->admission_coordinator == earlier && runtime->admission->transaction == 1U);
    CHECK(runtime->admission_highest == 2U);
    const struct mscpd_cm_stream *stream = &later->cm_stream;
    if (stream->count) {
        size_t last = (stream->head + stream->count - 1U) % stream->capacity;
        CHECK(stream->saved[last][8] == 0x81U && stream->saved[last][9] == 3U
            && stream->saved[last][18] == 0U);
    } else {
        CHECK(false);
    }
    sent = earlier->cm_stream.sent;
    runtime->now_ms += 20000U;
    CHECK(request_admission(runtime) && earlier->cm_stream.sent == sent && !runtime->admission_retry_at_ms);
    /* Cancellation can arrive before DESC or after a candidate accepted
     * phase one. In either case ordinary JOIN must remain usable. */
    runtime->options.cluster_probe = CLUSTER_JOIN;
    for (unsigned attempt = 0U; attempt < 2U; ++attempt) {
        struct active_peer *owner = runtime->admission_coordinator;
        uint32_t tx = runtime->admission->transaction;
        struct mscpd_mut_span out = {bytes, sizeof(bytes)};
        CHECK(mscpd_wire_write_le32(out, 12U, tx) == MSCPD_WIRE_OK);
        bytes[4] = 0U;
        bytes[9] = 4U;
        bytes[16] = 0x50U;
        struct mscpd_cluster_header unlock;
        CHECK(mscpd_cluster_decode_header(input, &unlock) == MSCPD_WIRE_OK);
        uint32_t high = runtime->admission_highest;
        CHECK(stage_admission_request(owner, input, &unlock));
        CHECK(runtime->admission->phase == MSCPD_JOIN_IDLE && !runtime->admission_released && !runtime->proposal_seen);
        CHECK(runtime->admission_highest == high && !runtime->failed && owner->cluster_link.connected);
        CHECK(runtime->admission_retry_at_ms >= runtime->now_ms + 500U
            && runtime->admission_retry_at_ms < runtime->now_ms + 5000U);
        acknowledge_all_transmitted(later);
        CHECK(drain_cm_stream(later));
        runtime->now_ms = runtime->admission_retry_at_ms;
        CHECK(request_admission(runtime) && runtime->admission_coordinator == later);
        bytes[4] = 15U;
        bytes[9] = 3U;
        bytes[16] = 0x20U;
        CHECK(mscpd_wire_write_le32(out, 12U, high + 1U) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_header(input, &lock) == MSCPD_WIRE_OK);
        CHECK(stage_admission_request(later, input, &lock) && runtime->admission->phase == MSCPD_JOIN_COLLECTING);
        if (!attempt) {
            runtime->admission->phase = MSCPD_JOIN_PREPARED;
            runtime->proposal_seen = true;
        }
    }

}

/* A CM burst can have SCS credits left when NISCA is out of slots. */
static void check_cm_window(struct active_peer *peer)
{
    struct mscpd_cm_stream *stream = &peer->cm_stream;
    uint16_t sequence = stream->sent;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    const uint32_t count = 6U;
    captured_count = 0U;
    for (uint32_t step = 1U; step <= count; ++step) {
        CHECK(mscpd_cm_dostep(stream, 17U, step,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK);
        CHECK(send_cm_message(peer, bytes));
    }
    struct mscpd_scs_connection_info info;
    CHECK(mscpd_scs_session_connection_info(peer->scs, peer->outbound_connection, &info) && info.send_credit);
    CHECK(stream->replay_remaining && !cm_window_available(peer));
    CHECK(!mscpd_cm_can_resume(stream, stream->sent));
    size_t pending = stream->replay_remaining;
    CHECK(drain_cm_stream(peer) && stream->replay_remaining == pending);
    for (unsigned int i = 0; i < count && stream->replay_remaining; ++i) {
        acknowledge_all_transmitted(peer);
        CHECK(drain_cm_stream(peer));
    }
    CHECK(!stream->replay_remaining && mscpd_cm_can_resume(stream, stream->sent));
    uint32_t received = 0U;
    for (size_t i = 0; i < captured_count; ++i) {
        struct mscpd_scs_message message;
        if (!decode_captured_scs(i, &message) || message.type != MSCPD_SCS_APPL_MSG) continue;
        struct mscpd_cluster_step step;
        sequence = mscpd_cm_next(sequence);
        ++received;
        CHECK(mscpd_cluster_decode_step(message.body, &step) == MSCPD_WIRE_OK
            && step.header.sequence == sequence && step.transaction == 17U && step.step == received);
    }
    CHECK(received == count && sequence == stream->sent && !peer->runtime->failed);
}

static void test_cluster_connect(enum cluster_probe_test scenario)
{
    bool wait_status = scenario != PROBE_ACCEPT;
    bool tie = scenario == PROBE_TIE_FIRST || scenario == PROBE_TIE_SECOND;
    bool prepare = tie || scenario == PROBE_PREPARE || scenario == PROBE_MIXED_FORMATION;
    struct mscpd_join join = {0};
    enum cluster_probe_mode mode = prepare ? CLUSTER_PREPARE : (wait_status ? CLUSTER_STATUS : CLUSTER_CONNECT);
    struct active_runtime runtime;
    struct active_options options;
    struct mscpd_scs_session_config config;
    char *args[] = {
        "mscpd-nisca-active", "--interface", "eth0", "--group", "42",
        "--remote-mac", "02:00:00:00:00:02", "--remote-system", "12:00:00:00:00:00",
        "--remote-scs-system", "22:00:00:00:00:00", "--node-name", "UNIX",
        "--cluster-password-file", "/example/key", "--duration-ms", "1000",
        "--active-confirmed", "--node-profile", "unix-x86-64", "--cluster-connect",
        "--lookup-process", "VMS$VAXcluster"
    };
    int count = (int)(sizeof(args) / sizeof(args[0]));
    if (wait_status) {
        args[count - 3] = prepare ? "--cluster-prepare" : "--cluster-status";
    }
#if defined(__x86_64__) && (defined(__linux__) || defined(__NetBSD__))
    CHECK(parse_options(count - 2, args, &options) && options.cluster_probe != CLUSTER_NONE && options.unix_node);
    CHECK(options.cluster_probe == mode);
#endif
    CHECK(!parse_options(count, args, &options));
#if defined(__x86_64__) && (defined(__linux__) || defined(__NetBSD__))
    if (scenario == PROBE_PREPARE) {
        char *extra[sizeof(args) / sizeof(args[0]) + 1U];
        memcpy(extra, args, sizeof(args));
        extra[count - 2] = "--cluster-wait-ex";
        extra[count - 1] = "example";
        CHECK(!parse_options(count, extra, &options)); /* Requires committed recovery. */
        extra[count - 3] = "--cluster-join";
        extra[count] = "--release-on-input";
        CHECK(parse_options(count + 1, extra, &options) && options.release_on_input
            && strcmp(options.lock_name, "example") == 0);
        extra[count - 1] = "";
        CHECK(!parse_options(count + 1, extra, &options));
        extra[count - 1] = "0123456789abcdef0123456789abcdef";
        CHECK(!parse_options(count, extra, &options));
        extra[count - 2] = "--release-on-input";
        CHECK(!parse_options(count - 1, extra, &options));
    }
#endif
    args[count - 5] = "--controller-profile";
    args[count - 4] = "cmdnas-hsc";
    CHECK(!parse_options(count - 2, args, &options));

    initialise_runtime(&runtime);
    runtime.options.scs_probe = true;
    runtime.options.cluster_probe = mode;
    runtime.admission_reference_time = UINT64_C(0x10000009);
    runtime.admission = &join;
    runtime.options.unix_node = true;
    runtime.options.mscp_enabled = false;
    config = active_scs_config(&runtime.options);
    CHECK(config.allow_outbound && !config.disk_enabled);
    for (size_t i = 0U; i < runtime.peer_count; ++i) {
        struct active_peer *peer = &runtime.peers[i];
        struct mscpd_scs_connect request = {0};
        struct mscpd_scs_message message;
        struct mscpd_cluster_connect offer = {0};
        struct mscpd_wire_error error;
        uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
        uint32_t local, remote = (uint32_t)i + 100U;
        size_t size;
        bool found = false;
        if (tie) {
            uint8_t id = (i == 0U) == (scenario == PROBE_TIE_FIRST) ? 0x7f : 0x80;
            peer->remote_scs_system_id[0] = id;
            runtime.options.remote_scs_system_id[i][0] = id;
        }
        mscpd_scs_session_destroy(peer->scs);
        CHECK(mscpd_scs_session_create(&config, &peer->scs) == MSCPD_SCS_SESSION_OK);
        captured_count = 0U;
        open_nisca_with_quota(peer, runtime.now_ms + 10U, scenario == PROBE_PREPARE ? 4U : 0U);
        receive_ppd(peer, MSCPD_PPD_START);
        receive_ppd(peer, MSCPD_PPD_STACK);
        receive_ppd(peer, MSCPD_PPD_ACK);
        for (size_t j = 0U; j < captured_count; ++j) {
            if (decode_captured_scs(j, &message) && message.type == MSCPD_SCS_CON_REQ) {
                struct mscpd_span wire = {captured[j].bytes + 56U, captured[j].size - 56U};
                found = mscpd_scs_decode_connect(wire, &request, &error) == MSCPD_WIRE_OK;
                break;
            }
        }
        CHECK(found);
        if (!found) {
            continue;
        }
        CHECK(request.common.credit == 10U && request.minimum_credit == 0U);
        CHECK(memcmp(request.source_process, "VMS$VAXcluster  ", 16U) == 0);
        CHECK(memcmp(request.destination_process, request.source_process, 16U) == 0);
        CHECK(mscpd_cluster_decode_connect((struct mscpd_span){request.connection_data, 16U}, &offer)
            == MSCPD_WIRE_OK);
        CHECK(offer.kind == 1U && offer.version == 27U && offer.members == 0U && offer.votes == 0U);
        local = request.common.source_connection;
        size = encode_control(bytes, MSCPD_SCS_CON_RSP, 0U, MSCPD_SCS_STNORMAL, local, 0U);
        receive_scs(peer, bytes, size);
        offer.version = tie || i == 0U ? 27U : 30U;
        offer.members = 2U;
        CHECK(mscpd_cluster_encode_connect(&offer, (struct mscpd_mut_span){request.connection_data, 16U})
            == MSCPD_WIRE_OK);
        request.common.type = MSCPD_SCS_ACCP_REQ;
        request.common.source_connection = remote;
        request.common.destination_connection = local;
        request.status = 0U;
        CHECK(mscpd_scs_encode_connect(&request, (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
            == MSCPD_WIRE_OK);
        receive_scs(peer, bytes, sizeof(bytes));
        CHECK(peer->cluster_link.connected && !peer->outbound_closed);
        CHECK(peer->outbound_verified == !wait_status);
        if (scenario == PROBE_INCOMPLETE_STATUS && i == 0U) {
            size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, local, remote);
            CHECK(mscpd_scs_session_receive(peer->scs, peer->vc_generation,
                (struct mscpd_span){bytes, size}, runtime.now_ms, process_scs_action, peer) == MSCPD_SCS_SESSION_OK);
            CHECK(runtime.failed && !peer->outbound_closed);
            runtime.failed = false; /* The second fixture peer tests an out-of-order STATUS. */
            continue;
        }
        if (wait_status) {
            /* The fixture injects SCS directly, so supply the transport ACK
             * that normally arrives with the remote STATUS. */
            acknowledge_all_transmitted(peer);
            CHECK(drain_cm_stream(peer));
            uint8_t status[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0};
            uint8_t application[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 16U];
            status[0] = scenario == PROBE_INCOMPLETE_STATUS ? 2U : 1U;
            status[8] = 1U;
            status[9] = 1U;
            status[12] = 1U;
            status[18] = 2U;
            status[28] = scenario == PROBE_MIXED_FORMATION ? (uint8_t)(i + 1U) : 1U;
            size = encode_application(application, sizeof(application), local, remote, status, sizeof(status));
            if (scenario == PROBE_MIXED_FORMATION && i == 1U) {
                CHECK(mscpd_scs_session_receive(peer->scs, peer->vc_generation,
                    (struct mscpd_span){application, size}, runtime.now_ms, process_scs_action, peer)
                    == MSCPD_SCS_SESSION_OK);
            } else {
                receive_scs(peer, application, size);
            }
            if (prepare) {
                acknowledge_all_transmitted(peer);
                CHECK(drain_cm_stream(peer));
                CHECK(peer->cm_has_status && peer->cm_stream.received == 1U);
                CHECK(!peer->outbound_verified && !peer->outbound_closed);
                if (tie) {
                    struct active_peer *winner = &runtime.peers[scenario == PROBE_TIE_FIRST ? 0U : 1U];
                    CHECK(runtime.admission_coordinator == (i == 0U ? NULL : winner));
                    if (i == 1U) {
                        CHECK(runtime.peers[0].cm_stream.sent == (winner == &runtime.peers[0] ? 2U : 1U));
                        CHECK(runtime.peers[1].cm_stream.sent == (winner == &runtime.peers[1] ? 2U : 1U));
                    }
                    CHECK(!runtime.failed);
                    continue;
                }
                bool selected = scenario == PROBE_PREPARE && i == 1U;
                CHECK(runtime.admission_coordinator == (selected ? peer : NULL));
                CHECK(peer->cm_stream.sent == (selected ? 2U : 1U));
                CHECK(runtime.failed == (scenario == PROBE_MIXED_FORMATION && i == 1U));
                if (scenario == PROBE_PREPARE) {
                    if (selected) {
                        /* The new peer's last STATUS predates the committed JOIN. */
                        struct mscpd_cluster_member *member = &join.members[1];
                        join.phase = MSCPD_JOIN_REBUILD;
                        member->csid = UINT32_C(0x00010001);
                        memcpy(member->identity.system_id, peer->remote_scs_system_id, 6U);
                        member->identity.incarnation = peer->remote_ppd_incarnation;
                        peer->cm_status.member = false;
                    }
                    check_candidate_csp_reply(peer, local, remote);
                }
                continue;
            }
            CHECK(peer->outbound_verified == (scenario != PROBE_INCOMPLETE_STATUS) && !peer->outbound_closed);
        }
        size = encode_control(bytes, MSCPD_SCS_DISC_RSP, 0U, 0U, local, remote);
        receive_scs(peer, bytes, size);
        CHECK(!peer->outbound_closed);
        size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, local, remote);
        CHECK(mscpd_scs_session_receive(peer->scs, peer->vc_generation,
            (struct mscpd_span){bytes, size}, runtime.now_ms, process_scs_action, peer) == MSCPD_SCS_SESSION_OK);
        CHECK(runtime.failed == (scenario == PROBE_INCOMPLETE_STATUS));
        CHECK(peer->outbound_closed == (scenario != PROBE_INCOMPLETE_STATUS) && !peer->cluster_link.connected);
    }
    if (scenario == PROBE_TIE_SECOND) {
        check_unanswered_join(&runtime);
    }
    if (scenario == PROBE_PREPARE) {
        struct active_peer *peer = runtime.admission_coordinator;
        struct mscpd_cluster_header unlock = {.facility = 1U, .function = 4U};
        uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0};
        struct mscpd_span input = {bytes, sizeof(bytes)};
        bytes[12] = 7U;
        bytes[16] = 0x50U;
        bytes[17] = 2U;
        join.phase = MSCPD_JOIN_PREPARED;
        join.transaction = 7U;
        CHECK(peer != NULL);
        if (peer != NULL) {
            CHECK(!stage_admission_request(peer, input, &unlock));
            runtime.proposal_seen = true;
            CHECK(!stage_admission_request(&runtime.peers[0], input, &unlock));
            ++bytes[12];
            CHECK(!stage_admission_request(peer, input, &unlock));
            --bytes[12];
            bytes[16] = 0x60U;
            CHECK(!stage_admission_request(peer, input, &unlock));
            bytes[16] = 0x50U;
            CHECK(stage_admission_request(peer, input, &unlock) && runtime.admission_released);
            CHECK(!stage_admission_request(peer, input, &unlock));
            /* Both diagnostics can close normally after an UNLOCK. Only the
             * prepare probe has then reached its requested outcome. */
            acknowledge_all_transmitted(peer);
            peer->outbound_closed = true;
            CHECK(peer_acceptance_satisfied(&runtime, peer));
            runtime.options.cluster_probe = CLUSTER_JOIN;
            CHECK(!peer_acceptance_satisfied(&runtime, peer));
            /* Exercise the final DOSTEP of a separate, committed view. */
            runtime.admission_released = false;
            join.phase = MSCPD_JOIN_REBUILD;
            join.barrier = MSCPD_JOIN_WAIT_DOSTEP;
            join.released_step = 11U;
            CHECK(!peer_acceptance_satisfied(&runtime, peer));
            struct mscpd_cluster_header step = {.facility = 1U, .function = 12U};
            bytes[8] = 1U;
            bytes[9] = 12U;
            bytes[16] = 12U;
            bytes[17] = 0U;
            CHECK(recovery_message(peer, input, &step));
            CHECK(runtime.admission_released && peer_acceptance_satisfied(&runtime, peer));
            peer->outbound_closed = false;
            CHECK(!peer_acceptance_satisfied(&runtime, peer));
            check_cm_window(peer);
        }
    }
    captured_count = 0U;
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

static void test_remaster_participants(void)
{
    struct mscpd_join join = {.rebuild_sequence = 7U, .directory_sequence = 8U, .partial_sequence = 11U};
    struct active_runtime runtime = {.admission = &join, .lock_phase = LOCK_HELD};
    struct active_peer *old = &runtime.peers[0], *directory = &runtime.peers[1];
    CHECK(mscpd_dlm_attach_copy(&runtime.search_owner, &runtime.process_copy, 49U));
    old->runtime = directory->runtime = &runtime;
    runtime.peer_count = 2;
    old->remote_ppd_incarnation = join.members[2].identity.incarnation = 7U;
    directory->remote_ppd_incarnation = join.members[4].identity.incarnation = 19U;
    uint32_t old_csid = join.members[2].csid = 0x10002U;
    uint32_t directory_csid = join.members[4].csid = 0x20004U;
    struct active_remaster *move = &runtime.remaster;
    move->old_master = old_csid;
    move->phase = RM_REBUILDING;
    const uint8_t name[] = {0x80U, 0U, 'T'};
    struct mscpd_dlm_remaster done = {.header = {.function = MSCPD_DLM_RM_RBLD_DONE}, .rebuild_sequence = 7U,
        .partial_sequence = 10U, .name = {name, sizeof(name)}, .access_mode = 3U};
    CHECK(mscpd_dlm_root_hash(0U, 3U, done.name, &done.hash) == MSCPD_WIRE_OK);
    CHECK(remaster_owner(directory, &done) && !move->received); /* old partial generation */
    done.partial_sequence = 11U;
    done.expected_done = 2U;
    CHECK(!remaster_owner(directory, &done) && !move->received); /* only the old master supplies the count */
    done.expected_done = 0U;
    move->member[4].csid = directory_csid; /* this member also made a lookup during SHUTDOWN */
    CHECK(remaster_owner(directory, &done) && move->received == 1U && !move->expected);
    CHECK(!remaster_owner(directory, &done) && move->received == 1U);
    /* The old master may report before other participants. Do not complete
     * until the advertised number of independent DONEs has arrived. */
    done.expected_done = 3U;
    CHECK(remaster_owner(old, &done) && move->expected == 3U && move->received == 2U);
    move->phase = RM_RESUMING;
    move->member[2].response_id = 81U;
    move->member[4].response_id = 87U;
    move->pending = 2U;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)};
    struct mscpd_span in = {bytes, sizeof(bytes)};
    CHECK(mscpd_dlm_encode_remaster_reply(2U, 1U, 87U, 7U, 11U, MSCPD_RM_ACK, out) == MSCPD_WIRE_OK);
    CHECK(!remaster_acknowledged(old, in) && move->pending == 2U);
    CHECK(remaster_acknowledged(directory, in) && move->pending == 1U);
    CHECK(!remaster_acknowledged(directory, in) && move->pending == 1U);
    CHECK(mscpd_dlm_encode_remaster_reply(3U, 2U, 81U, 7U, 12U, MSCPD_RM_ACK, out) == MSCPD_WIRE_OK);
    CHECK(!remaster_acknowledged(old, in) && move->pending == 1U);
    CHECK(mscpd_dlm_encode_remaster_reply(4U, 2U, 81U, 7U, 11U, MSCPD_RM_ACK, out) == MSCPD_WIRE_OK);
    CHECK(remaster_acknowledged(old, in) && move->phase == RM_IDLE);
    CHECK(mscpd_dlm_find_copy(&runtime.search_owner, 49U) == &runtime.process_copy
        && !runtime.process_copy.remastering);
}

static void test_grant_after_conversion_cancel(void)
{
    struct mscpd_dlm_search_owner owner = {0};
    struct mscpd_dlm_process_copy copy = {0};
    CHECK(mscpd_dlm_attach_copy(&owner, &copy, 23U));
    copy.master_csid = 0x30004U;
    copy.grant.master_lock = 19U;
    copy.grant.granted_mode = MSCPD_LOCK_PR;
    copy.grant.value_sequence = UINT32_MAX;
    copy.state = MSCPD_LOCK_GRANTED;
    copy.conversion_canceled = true;
    struct mscpd_dlm_grant grant = {.process_lock = 23U, .master_lock = 19U,
        .granted_mode = MSCPD_LOCK_EX, .value_sequence = 1U, .value_invalid = true, .value = {0x37U}};
    CHECK(mscpd_dlm_process_granted(&owner, copy.master_csid, &grant) == MSCPD_DLM_GRANT_STALE);
    CHECK(copy.grant.value_sequence == 1U && copy.grant.value_invalid && copy.grant.value[0] == 0x37U);
    CHECK(copy.state == MSCPD_LOCK_GRANTED && copy.grant.granted_mode == MSCPD_LOCK_PR);
    grant.value_sequence = UINT32_MAX;
    grant.value[0] = 0xbbU;
    CHECK(mscpd_dlm_process_granted(&owner, copy.master_csid, &grant) == MSCPD_DLM_GRANT_STALE);
    CHECK(copy.grant.value_sequence == 1U && copy.grant.value[0] == 0x37U);
    CHECK(mscpd_dlm_detach_copy(&copy));
}

static void test_remote_process_lock(void)
{
    struct mscpd_join join = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U, .directory_sequence = 8U};
    struct active_runtime runtime = {.admission = &join, .lock_phase = LOCK_REQUESTED, .lock_response_id = 37U};
    struct active_peer *master = &runtime.peers[0], *other = &runtime.peers[1];
    master->runtime = other->runtime = &runtime;
    runtime.options.release_on_input = true;
    CHECK(mscpd_dlm_attach_copy(&runtime.search_owner, &runtime.process_copy, 49U));
    join.members[2].csid = 0x10002U;
    join.members[3].csid = 0x10003U;
    master->remote_ppd_incarnation = join.members[2].identity.incarnation = 7U;
    other->remote_ppd_incarnation = join.members[3].identity.incarnation = 9U;
    runtime.process_copy.master_csid = join.members[2].csid;
    runtime.process_copy.request.requested_mode = 5U;
    runtime.process_copy.request.requested_end = UINT32_MAX;
    runtime.lock_master = master;
    master->cluster_link.connected = other->cluster_link.connected = true;
    uint8_t b[MSCPD_DLM_P27_SIZE] = {
        [4] = 37, [8] = 0x82, 1, [14] = 8, [20] = 21, [24] = 49, [34] = 0xfb
    };
    const struct mscpd_span in = {b, sizeof(b)};
    struct mscpd_cluster_header h;
    CHECK(mscpd_cluster_decode_header(in, &h) == MSCPD_WIRE_OK);
    CHECK(!process_lock_message(other, in, &h));
    ++h.response_id;
    CHECK(!process_lock_message(master, in, &h));
    --h.response_id;
    ++b[14];
    CHECK(!process_lock_message(master, in, &h));
    --b[14];
    ++b[24];
    CHECK(!process_lock_message(master, in, &h));
    --b[24];
    CHECK(runtime.lock_phase == LOCK_REQUESTED && runtime.process_copy.grant.master_lock == 0U);
    CHECK(process_lock_message(master, in, &h) && runtime.lock_phase == LOCK_WAITING);
    CHECK(!process_lock_message(master, in, &h));
    b[4] = 0U; b[8] = 2U; b[9] = 2U;
    b[30] = b[31] = 5U; memset(b + 116, 0xff, 4);
    b[36] = 0xbb;
    CHECK(mscpd_cluster_decode_header(in, &h) == MSCPD_WIRE_OK);
    ++b[20];
    CHECK(!process_lock_message(master, in, &h));
    --b[20];
    ++b[12];
    CHECK(!process_lock_message(master, in, &h));
    --b[12];
    CHECK(!process_lock_message(other, in, &h));
    struct mscpd_dlm_process_copy second = {0};
    CHECK(mscpd_dlm_attach_copy(&runtime.search_owner, &second, 52U));
    second.master_csid = join.members[3].csid;
    second.grant.master_lock = runtime.process_copy.grant.master_lock;
    second.request = runtime.process_copy.request;
    second.state = MSCPD_LOCK_WAITING;
    b[24] = 52U;
    CHECK(!process_lock_message(master, in, &h));
    CHECK(process_lock_message(other, in, &h) && second.state == MSCPD_LOCK_GRANTED);
    CHECK(runtime.lock_phase == LOCK_WAITING && runtime.process_copy.state == MSCPD_LOCK_WAITING);
    CHECK(mscpd_dlm_detach_copy(&second));
    CHECK(process_lock_message(other, in, &h) && !second.owner);
    b[24] = 49U;
    CHECK(process_lock_message(master, in, &h) && runtime.lock_phase == LOCK_HELD);
    CHECK(runtime.process_copy.grant.value[0] == 0xbb && !process_lock_message(master, in, &h));
    runtime.lock_phase = LOCK_REQUESTED;
    b[4] = 37U; b[8] = 0x82; b[9] = 1U; b[34] = 0xfa; b[30] = 2U;
    CHECK(mscpd_cluster_decode_header(in, &h) == MSCPD_WIRE_OK);
    CHECK(process_lock_message(master, in, &h));
    CHECK(runtime.lock_phase == LOCK_HELD && runtime.process_copy.grant.value_invalid);
    CHECK(runtime.process_copy.grant.granted_mode == 5U && runtime.process_copy.grant.granted_end == UINT32_MAX);

    /* A directory may decline or redirect a request, including after the
     * resource changed master. Neither outcome grants this process a lock. */
    runtime.lock_phase = LOCK_REQUESTED;
    b[34] = MSCPD_ROUTE_DO_LOCAL;
    CHECK(!process_lock_message(master, in, &h)); /* No matching directory CSID. */
    b[34] = MSCPD_ROUTE_RETRY;
    ++b[14];
    CHECK(!process_lock_message(master, in, &h));
    --b[14];
    CHECK(process_lock_message(master, in, &h) && runtime.lock_phase == LOCK_UNAVAILABLE);
    CHECK(runtime.admission_released && !runtime.search_owner.copies);
    CHECK(mscpd_dlm_attach_copy(&runtime.search_owner, &runtime.process_copy, 50U));
    runtime.lock_phase = LOCK_REQUESTED;
    runtime.admission_released = false;
    b[34] = MSCPD_ROUTE_RESEND;
    b[28] = 61U; /* Unknown CSID in this committed view. */
    CHECK(process_lock_message(master, in, &h) && runtime.lock_phase == LOCK_UNAVAILABLE);

}

static void test_advertised_identity(void)
{
    struct active_runtime runtime;
    struct mscpd_wire_error error;
    struct mscpd_nisca_envelope envelope = {0};
    struct mscpd_nisca_cc15 cc = {0};
    struct mscpd_nisca_tr15 tr = {0};
    struct mscpd_ppc_view ppc = {0};
    struct mscpd_ppd_start start = {0};
    uint8_t frame[ACTIVE_FRAME_BYTES];
    size_t size;
    initialise_runtime(&runtime);
    for (size_t n = 0; n < runtime.peer_count; ++n) {
        open_nisca(&runtime.peers[n], 10U);
    }
    memcpy(runtime.options.unix_release, "10.1", 4U);
    for (unsigned int mode = 0; mode < 3; ++mode) {
        const bool custom = mode == 1U;
        const bool member = mode == 2U;
        static const uint8_t hw[12] = {
            0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U,
            0x17U, 0x18U, 0x19U, 0x1aU, 0x1bU, 0x1cU
        };
        runtime.options.unix_node = member;
        if (custom) {
            static const char yaml[] =
                "version: 1\nnetwork: {interface: en0, group: 1, accept_cluster_peers: 2}\n"
                "authorization: {password_file: /etc/mscpd/password}\n"
                "controller: {profile: cmdnas-hsc, node_name: HSC001, allocation_class: 1, "
                "console: true, hardware_type: HS70, software_version: V394, "
                "hardware_version: '1c1B1a191817161514131211'}\n"
                "devices: [{service: mscp, unit: 1, access: read-only, "
                "backend: {type: file-image, path: /var/lib/mscpd/unit1.img}}]\n";
            struct mscpd_config_error config_error;

            CHECK(mscpd_config_load_text(yaml, sizeof(yaml) - 1U, &runtime.options.loaded_config,
                &config_error) == MSCPD_CONFIG_OK);
            CHECK(strcmp(runtime.options.loaded_config.controller_profile, "cmdnas-hsc") == 0);
        }
        /* The Unix member must ignore even a previously loaded HSC identity. */
        for (size_t n = 0; n < runtime.peer_count; ++n) {
            struct active_peer *peer = &runtime.peers[n];
            CHECK(build_cc_frame(peer, MSCPD_CC_HELLO, true, frame, &size));
            CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){frame, size}, &envelope, &error) == MSCPD_WIRE_OK);
            CHECK(mscpd_nisca_decode_cc15(envelope.body, &cc, &error) == MSCPD_WIRE_OK);
            CHECK(cc.node_hardware_type == (member ? 4U : 16U));
            captured_count = 0;
            CHECK(send_ppd(peer, n == 0 ? MSCPD_PPD_START : MSCPD_PPD_STACK));
            CHECK(captured_count == 1U);
            if (captured_count != 1U) {
                continue;
            }
            CHECK(mscpd_nisca_decode_envelope((struct mscpd_span){captured[0].bytes, captured[0].size},
                &envelope, &error) == MSCPD_WIRE_OK);
            CHECK(mscpd_nisca_decode_tr15(envelope.body, &tr, &error) == MSCPD_WIRE_OK);
            CHECK(mscpd_ppc_decode(tr.ppc, &ppc, &error) == MSCPD_WIRE_OK);
            CHECK(mscpd_ppd_decode_start(ppc.payload, &start, &error) == MSCPD_WIRE_OK);
            CHECK(start.software_incarnation != 0U && start.software_incarnation == runtime.ppd_incarnation);
            CHECK(memcmp(start.hardware_type, member ? "X64 " : custom ? "HS70" : "HS50", 4) == 0);
            CHECK(memcmp(start.software_type, member ? ACTIVE_UNIX_SOFTWARE : "HSC ", 4) == 0);
            CHECK(memcmp(start.software_version, member ? "10.1" : custom ? "V394" : "V1.0", 4) == 0);
            CHECK(memcmp(start.hardware_version, custom ? hw : (const uint8_t *)"            ", 12U) == 0);
            if (custom) {
                dup_connected(peer, (struct mscpd_scs_handle){0});
                CHECK(strcmp(peer->dup.server.program.model, "HS70") == 0);
                CHECK(strcmp(peer->dup.server.program.version, "V394") == 0);
            }
        }
    }
    captured_count = 0;
    mscpd_mscp_target_destroy(runtime.mscp);
    destroy_transfer_runtime(&runtime);
    destroy_peer_protocols(&runtime);
}

static void test_coordinated_join(void)
{
    struct active_runtime runtime = {0};
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U,
        .local = {{2U}, 12U}, .next_csid = 3U, .next_node = 3U, .quorum = 2U,
        .transaction = 7U, .vector_received = {8U}};
    struct mscpd_join_addition addition = {0};
    view.members[1] = (struct mscpd_cluster_member){.identity = {{1U}, 11U}, .csid = 0x10001U};
    view.members[2] = (struct mscpd_cluster_member){.identity = view.local, .csid = 0x10002U};
    view.proposal.member_map[0] = 6U;
    runtime.admission = &view;
    runtime.addition = &addition;
    runtime.options.node_votes = 1U;
    runtime.options.local_scs_system_id[0] = 2U;
    runtime.options.cluster_probe = CLUSTER_JOIN;
    runtime.admission_highest = 7U;
    runtime.idle_transition = (struct mscpd_cm_transition){7U, MSCPD_CM_IDLE_PHASE, 2U};
    runtime.peer_count = 2U;
    struct active_peer *member = &runtime.peers[0], *candidate = &runtime.peers[1];
    /* Queue CM messages without a transport window. */
    for (size_t i = 0; i < runtime.peer_count; ++i) {
        struct active_peer *p = &runtime.peers[i];
        p->runtime = &runtime;
        p->remote_scs_system_id[0] = (uint8_t)(1U + 2U * i);
        p->remote_ppd_incarnation = 11U + 2U * i;
        p->remote_ppd_incarnation_known = p->cluster_link.connected = p->cm_has_status = true;
        p->cm_offer = initial_offer();
        p->cm_status.node_votes = 1U;
    }
    runtime.directory_store = mscpd_directory_store_create(&view, runtime.directory_weights, 16U);
    CHECK(runtime.directory_store && observe_member_quorum(&runtime) && runtime.quorate);
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    struct mscpd_cluster_header header;
    CHECK(mscpd_cm_first_enter(&candidate->cm_stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_header(input, &header) == MSCPD_WIRE_OK);
    CHECK(stage_admission_request(candidate, input, &header));
    CHECK(stage_admission_request(candidate, input, &header));
    struct active_join_coordinator *coord = &runtime.coordinator;
    CHECK(coord->candidate == candidate && member->cm_stream.count == 1U);
    CHECK(mscpd_cm_transition_reply(&member->cm_stream, &runtime.idle_transition,
        &header, true, out) == MSCPD_WIRE_INVALID);
    memset(bytes, 0, sizeof(bytes));
    bytes[4] = 1U; bytes[8] = 0x81U; bytes[9] = MSCPD_CM_RESLOCK; bytes[18] = 1U;
    CHECK(coordinator_reply(member, input, bytes[9]));
    CHECK(coord->locks.transaction == 8U && coord->locks.pending_response == 2U);
    bytes[9] = 3U;
    CHECK(coordinator_reply(member, input, bytes[9]) && !coord->locks.granted);
    bytes[4] = 2U;
    CHECK(coordinator_reply(member, input, bytes[9]) && coord->locks.granted == 1U);
    CHECK(cancel_local_join(&runtime) && coord->locks.pending_response == 3U);
    bytes[4] = 3U;
    ++candidate->remote_ppd_incarnation;
    CHECK(coordinator_reply(candidate, input, bytes[9]) && coord->candidate == candidate);
    --candidate->remote_ppd_incarnation;
    CHECK(coordinator_reply(candidate, input, bytes[9]) && !coord->candidate);
    CHECK(member->cm_stream.count == 3U && member->cm_stream.saved[2][9] == 4U);
    CHECK(candidate->cm_stream.count == 2U && candidate->cm_stream.saved[1][9] == 4U);
    CHECK(coordinator_reply(candidate, input, bytes[9]) && candidate->cm_stream.count == 2U);
    CHECK(view.transaction == 7U && view.next_csid == 3U && !view.members[3].csid);

    runtime.incumbent_rebuild = true;
    view.released_step = 0U;
    view.rebuild_type = 3U;
    CHECK(mscpd_cluster_encode_ready(6U, 1U, 1U, 0U, 21U, out) == MSCPD_WIRE_OK);
    CHECK(coordinate_ready(member, input) && view.released_step == 0U);
    CHECK(member->cm_stream.count == 4U && !member->cm_stream.saved[3][18]);
    for (uint32_t i = 1U; i <= 12U; ++i) {
        CHECK(mscpd_cluster_encode_ready(7U, i, 1U, 0U, i, out) == MSCPD_WIRE_OK);
        CHECK(coordinate_ready(member, input) && view.released_step == i);
        CHECK(member->cm_stream.count == 4U + i * 2U);
        if (member->cm_stream.count == 4U + i * 2U) {
            CHECK(member->cm_stream.saved[2U + i * 2U][18] == 1U);
            CHECK(member->cm_stream.saved[3U + i * 2U][9] == 12U);
        }
    }
    CHECK(mscpd_join_recovered(&view) && !runtime.incumbent_rebuild && !runtime.failed);
    mscpd_cm_stream_clear(&member->cm_stream);
    mscpd_cm_stream_clear(&candidate->cm_stream);
    mscpd_directory_store_destroy(runtime.directory_store);
}

static void test_incoming_enter(void)
{
    struct active_runtime runtime = {0};
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U,
        .membership_sequence = UINT32_C(0x1ffff), .quorum = 2U};
    struct mscpd_join_addition addition = {0};
    runtime.admission = &view;
    runtime.addition = &addition;
    runtime.peer_count = 2U;
    runtime.options.node_votes = 1U;
    struct active_peer *member = &runtime.peers[0], *candidate = &runtime.peers[1];
    member->runtime = candidate->runtime = &runtime;
    member->remote_ppd_incarnation = 9U;
    member->remote_scs_system_id[0] = 7U;
    member->cm_has_status = candidate->cm_has_status = true;
    member->cluster_link.connected = candidate->cluster_link.connected = true;
    member->cm_offer = initial_offer();
    member->cm_status.node_votes = 1U;
    view.members[1].csid = UINT32_C(0x10001);
    view.members[1].identity.incarnation = 9U;
    view.members[1].identity.system_id[0] = 7U;
    view.proposal.formation_time = UINT64_C(0x0908070605040302);
    view.proposal.founder[5] = 93U;
    CHECK(observe_member_quorum(&runtime) && runtime.quorate);
    CHECK(runtime.quorum_loss_generation == view.membership_sequence);
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    CHECK(mscpd_cm_first_enter(&candidate->cm_stream, out) == MSCPD_WIRE_OK);
    struct mscpd_cluster_header header;
    CHECK(mscpd_cluster_decode_header(input, &header) == MSCPD_WIRE_OK);
    /* Equal protocol levels, higher system ID at the incumbent. */
    CHECK(defer_enter(candidate));
    CHECK(stage_admission_request(candidate, input, &header));
    CHECK(!candidate->cm_stream.sent && !runtime.failed);
    runtime.options.local_scs_system_id[0] = 8U;
    CHECK(!defer_enter(candidate));
    runtime.reservation_until_ms = 9U;
    CHECK(defer_enter(candidate));
    runtime.now_ms = 9U;
    CHECK(!defer_enter(candidate));
    member->cm_offer.version++;
    CHECK(defer_enter(candidate));
    member->cm_offer.version--;
    member->cluster_link.connected = false;
    CHECK(observe_member_quorum(&runtime) && !runtime.quorate);
    CHECK(defer_enter(candidate));
    view.membership_sequence++;
    CHECK(observe_member_quorum(&runtime) && runtime.quorum_loss_generation == UINT32_C(0x1ffff));
    CHECK(check_join_generation(&runtime, UINT32_C(0x7fff)));
    CHECK(check_join_generation(&runtime, UINT32_C(0xffff)));
    CHECK(check_join_generation(&runtime, UINT32_C(0xfffe)));
    runtime.shutting_down = true;
    /* A different formation or founder does not supersede this generation. */
    CHECK(mscpd_wire_write_le16(out, 20U, 1U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(out, 36U, UINT32_C(0x20000)) == MSCPD_WIRE_OK);
    CHECK(stage_admission_request(candidate, input, &header));
    CHECK(mscpd_wire_write_le64(out, 28U, view.proposal.formation_time) == MSCPD_WIRE_OK);
    CHECK(stage_admission_request(candidate, input, &header));
    memcpy(bytes + 22U, view.proposal.founder, 6U);
    bytes[20] = 0U;
    CHECK(stage_admission_request(candidate, input, &header));
    bytes[20] = 1U;
    CHECK(!stage_admission_request(candidate, input, &header));
    CHECK(runtime.fatal_cm_restart && runtime.failed);
    runtime.fatal_cm_restart = runtime.failed = false;
    member->cluster_link.connected = true;
    CHECK(observe_member_quorum(&runtime) && runtime.quorate);
    CHECK(stage_admission_request(candidate, input, &header));
    member->cluster_link.connected = false;
    CHECK(observe_member_quorum(&runtime) && runtime.quorum_loss_generation == view.membership_sequence);
    CHECK(stage_admission_request(candidate, input, &header));
    CHECK(!runtime.fatal_cm_restart && !runtime.failed);

    /* A phase-one proposal from the reserved coordinator carries the same
     * membership generation. The coordinator session stays open below quorum. */
    member->cluster_link.connected = true;
    CHECK(observe_member_quorum(&runtime) && runtime.quorate);
    view.quorum = 3U;
    CHECK(observe_member_quorum(&runtime) && !runtime.quorate);
    addition.coordinator = view.members[1].csid;
    struct mscpd_cluster_join proposal = {.transaction = 7U, .flags = MSCPD_CM_PROPOSE_GENERATION_VALID,
        .generation = view.membership_sequence + 1U};
    CHECK(mscpd_cluster_encode_join(&proposal, 1U, 0U, 12U, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_header(input, &header) == MSCPD_WIRE_OK);
    CHECK(!stage_admission_request(member, input, &header));
    CHECK(runtime.fatal_cm_restart && runtime.failed);
}

static void test_join_coordinator_order(void)
{
    struct active_peer first = {0}, second = {0};
    first.cm_offer.version = 27U;
    second.cm_offer.version = 30U;
    first.cm_offer.eco = 255U;
    CHECK(preferred_join_coordinator(&first, NULL));
    CHECK(preferred_join_coordinator(&second, &first));
    CHECK(!preferred_join_coordinator(&first, &second));
    second.cm_offer.version = first.cm_offer.version;
    CHECK(preferred_join_coordinator(&first, &second));
    CHECK(!preferred_join_coordinator(&second, &first));
    second.cm_offer.eco = first.cm_offer.eco;
    CHECK(!preferred_join_coordinator(&first, &second));
    first.remote_scs_system_id[0] = 0xffU;
    second.remote_scs_system_id[0] = 0x80U;
    CHECK(preferred_join_coordinator(&first, &second));
    first.remote_scs_system_id[0] = 0x00U;
    second.remote_scs_system_id[0] = 0x7fU;
    CHECK(preferred_join_coordinator(&second, &first));
    /* Unequal suffixes cannot outweigh the first different byte. */
    for (size_t i = 0; i < sizeof(first.remote_scs_system_id); ++i) {
        memset(first.remote_scs_system_id, 0x7f, sizeof(first.remote_scs_system_id));
        memset(second.remote_scs_system_id, 0x7f, sizeof(second.remote_scs_system_id));
        first.remote_scs_system_id[i] = 0x80;
        if (i + 1U < sizeof(second.remote_scs_system_id)) {
            second.remote_scs_system_id[i + 1U] = 0x80;
        }
        CHECK(preferred_join_coordinator(&second, &first));
        CHECK(!preferred_join_coordinator(&first, &second));
    }
}

static void test_local_master_replacement(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    CHECK(runtime != NULL);
    if (!runtime) return;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 4U,
        .directory_sequence = 5U, .rebuild_sequence = 3U, .partial_sequence = 12U,
        .local = {{1U}, 13U}, .rebuild_type = 3U};
    view.members[1].csid = 0x10001U;
    view.members[1].identity = view.local;
    runtime->admission = &view;
    runtime->options.lock_name = "replacement";
    runtime->options.lock_directory_weight = 1U;
    runtime->incumbent_rebuild = true;
    runtime->removing_members = true;
    runtime->replacing_master = true;
    runtime->lock_phase = LOCK_WAITING;
    runtime->directory_weights[1] = 1U;
    struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
    *copy = (struct mscpd_dlm_process_copy){
        .state = MSCPD_LOCK_WAITING, .master_csid = 0x10002U,
        .grant = {.process_lock = 27U, .master_lock = 99U},
        .request = {.process_lock = 27U, .requested_mode = MSCPD_LOCK_EX,
            .flags = 0x11U, .requested_end = UINT32_MAX}
    };
    CHECK(rebuild_root_directory(runtime));
    CHECK(!restore_local_root(runtime, NULL));
    view.released_step = 5U;
    CHECK(restore_local_root(runtime, NULL));
    CHECK(copy->grant.process_lock == 27U && copy->grant.master_lock == 27U);
    CHECK(copy->master_csid == view.members[1].csid && runtime->lock_phase == LOCK_MASTER_WAITING);
    CHECK(!restore_local_root(runtime, NULL));
    mscpd_master_finish_remaster(&runtime->master, false);
    CHECK(drain_master(runtime) && runtime->lock_phase == LOCK_MASTER_WAITING);
    view.released_step = 8U;
    CHECK(drain_master(runtime) && runtime->lock_phase == LOCK_MASTER_HELD);
    CHECK(copy->state == MSCPD_LOCK_GRANTED && copy->grant.granted_mode == MSCPD_LOCK_EX);
    CHECK(copy->grant.value_invalid && copy->grant.value_sequence == 1U);
    CHECK(copy->grant.directory_sequence == 5U && copy->grant.rebuild_sequence == 3U);
    CHECK(mscpd_master_release(&runtime->master, NULL));
    mscpd_master_destroy(&runtime->master);
    mscpd_directory_store_destroy(runtime->directory_store);
    free(runtime);
}

static void test_remote_master_replacement(bool local)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    CHECK(runtime != NULL);
    if (!runtime) return;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 4U,
        .transaction = 17U, .directory_sequence = 3U, .rebuild_sequence = 1U,
        .local = {{1U}, 13U}, .rebuild_type = 3U};
    view.members[1].csid = 0x10001U;
    view.members[1].identity = view.local;
    runtime->admission = &view;
    runtime->options.cluster_probe = CLUSTER_JOIN;
    runtime->options.lock_name = "test root";
    runtime->incumbent_rebuild = true;
    runtime->lock_phase = LOCK_WAITING;
    runtime->peer_count = 2U;
    for (size_t i = 0; i < runtime->peer_count; ++i) {
        struct active_peer *p = &runtime->peers[i];
        p->runtime = runtime;
        p->remote_scs_system_id[0] = (uint8_t)(i + 2U);
        p->remote_ppd_incarnation = p->cluster_link.open_incarnation = 19U + i;
        p->reconnect_deadline_ms = 1000U;
        view.members[i + 2U].csid = 0x10002U + (uint32_t)i;
        view.members[i + 2U].identity.system_id[0] = p->remote_scs_system_id[0];
        view.members[i + 2U].identity.incarnation = p->remote_ppd_incarnation;
    }
    struct active_peer *directory = &runtime->peers[0], *coord = &runtime->peers[1];
    runtime->admission_coordinator = coord;
    runtime->directory_weights[2] = 1U;
    runtime->replacing_master = runtime->removing_members = true;
    CHECK(rebuild_root_directory(runtime));
    CHECK(runtime->lock_directory_csid == view.members[2].csid);
    struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
    *copy = (struct mscpd_dlm_process_copy){
        .state = MSCPD_LOCK_WAITING, .master_csid = 0x10004U, .request_sequence = 37U,
        .grant = {.process_lock = 27U, .master_lock = 99U},
        .request = {.process_lock = 27U, .requested_mode = MSCPD_LOCK_EX, .access_mode = 3U,
            .name = probe_lock_name(runtime), .flags = 0x11U, .requested_end = UINT32_MAX}
    };
    struct mscpd_dlm_rebuild_lock lock;
    CHECK(describe_process_copy(copy, &lock) && lock.state == MSCPD_REBUILT_WAITING);
    CHECK(lock.request_sequence == 37U);
    view.released_step = 5U;
    CHECK(!restore_local_root(runtime, directory)); /* zero weight waits for late recovery */
    view.released_step = 6U;
    CHECK(!restore_local_root(runtime, NULL));
    CHECK(!restore_local_root(runtime, coord));
    runtime->lock_master = directory;
    runtime->replacement_response_id = 67U;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    struct mscpd_directory_route route = {.kind = MSCPD_ROUTE_RETRY};
    CHECK(mscpd_dlm_encode_root_reply(1U, 0U, 67U, 1U, 3U, &route, output) == MSCPD_WIRE_OK);
    CHECK(!replacement_reply(coord, input));
    CHECK(replacement_reply(directory, input) && runtime->replacement_retry_at_ms == 1000U);
    CHECK(!coord->cm_stream.count && !runtime->replacement_response_id);
    CHECK(!replacement_reply(directory, input));
    runtime->replacement_retry_at_ms = 0U;
    runtime->replacement_response_id = 69U;
    if (local) {
        route.kind = MSCPD_ROUTE_DO_LOCAL;
        CHECK(mscpd_dlm_encode_root_reply(2U, 0U, 69U, 1U, 3U, &route, output) == MSCPD_WIRE_OK);
        CHECK(replacement_reply(directory, input));
        CHECK(runtime->replacing_master && runtime->lock_master == directory);
        CHECK(runtime->lock_phase == LOCK_MASTER_WAITING && copy->master_csid == view.members[1].csid);
        CHECK(copy->grant.master_lock == 27U);
    } else {
        struct mscpd_dlm_master remote = {0};
        CHECK(mscpd_master_start(&remote, 1U, 3U));
        CHECK(mscpd_master_restore_remote(&remote, view.members[1].csid, &lock, 2U, 0U, 69U, 3U, output));
        bytes[14] ^= 1U;
        CHECK(!replacement_reply(directory, input));
        bytes[14] ^= 1U;
        bytes[24] ^= 1U;
        CHECK(!replacement_reply(directory, input));
        bytes[24] ^= 1U;
        bytes[4] ^= 1U;
        CHECK(!replacement_reply(directory, input));
        bytes[4] ^= 1U;
        CHECK(!coord->cm_stream.count && copy->master_csid == 0x10004U && copy->grant.master_lock == 99U);
        CHECK(replacement_reply(directory, input));
        CHECK(!runtime->replacing_master && runtime->lock_phase == LOCK_WAITING);
        CHECK(copy->master_csid == view.members[2].csid && copy->grant.master_lock != 99U);
        CHECK(copy->grant.rebuild_sequence == 1U && copy->grant.directory_sequence == 3U);
        mscpd_master_destroy(&remote);
    }
    CHECK(!runtime->replacement_response_id && !replacement_reply(directory, input));
    CHECK(copy->grant.process_lock == 27U && copy->request_sequence == 37U && copy->state == MSCPD_LOCK_WAITING);
    CHECK(coord->cm_stream.count == 1U && view.barrier == MSCPD_JOIN_WAIT_READY_REPLY);
    mscpd_cm_stream_clear(&coord->cm_stream);
    mscpd_directory_store_destroy(runtime->directory_store);
    mscpd_master_destroy(&runtime->master);
    free(runtime);
}

static void test_master_directory_registration(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    CHECK(runtime != NULL);
    if (!runtime) return;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 4U,
        .transaction = 17U, .directory_sequence = 3U, .rebuild_sequence = 1U,
        .local = {{1U}, 13U}, .rebuild_type = 3U};
    view.members[1].csid = 0x10001U;
    view.members[1].identity = view.local;
    runtime->admission = &view;
    runtime->options.cluster_probe = CLUSTER_JOIN;
    runtime->options.lock_name = "test root";
    runtime->incumbent_rebuild = true;
    runtime->lock_phase = LOCK_MASTER_HELD;
    CHECK(mscpd_master_start(&runtime->master, 1U, 2U));
    runtime->peer_count = 2U;
    for (size_t i = 0; i < runtime->peer_count; ++i) {
        struct active_peer *p = &runtime->peers[i];
        p->runtime = runtime;
        p->remote_scs_system_id[0] = (uint8_t)(i + 2U);
        p->remote_ppd_incarnation = p->cluster_link.open_incarnation = 19U + i;
        p->reconnect_deadline_ms = 1000U;
        view.members[i + 2U].csid = 0x10002U + (uint32_t)i;
        view.members[i + 2U].identity.system_id[0] = p->remote_scs_system_id[0];
        view.members[i + 2U].identity.incarnation = p->remote_ppd_incarnation;
    }
    runtime->directory_weights[1] = 1U;
    CHECK(rebuild_root_directory(runtime));
    CHECK(runtime->master.directory == 3U && !runtime->directory_registration_id && !runtime->lock_master);
    struct active_peer *owner = &runtime->peers[0], *coord = &runtime->peers[1];
    runtime->admission_coordinator = coord;
    runtime->directory_weights[1] = 0U;
    runtime->directory_weights[2] = 1U;
    /* Queue transport sends so the test can inspect the actual CM messages.
     * The directory and coordinator may be different participants. */
    owner->cluster_link.connected = true;
    CHECK(destination_member(runtime, view.members[2].csid) == owner);
    owner->cluster_link.connected = false;
    CHECK(register_master_root(runtime, owner));
    runtime->lock_directory_csid = view.members[2].csid;
    runtime->lock_master = owner;
    uint32_t first = runtime->directory_registration_id;
    CHECK(first && owner->cm_stream.count == 1U && !coord->cm_stream.count);
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    CHECK(mscpd_dlm_encode_enter_dir_reply(1U, 0U, first, 1U, 3U, MSCPD_DIR_RETRY, output) == MSCPD_WIRE_OK);
    CHECK(!finish_root_registration(coord, input));
    CHECK(finish_root_registration(owner, input));
    CHECK(runtime->directory_registration_id != first && !coord->cm_stream.count);
    CHECK(!finish_root_registration(owner, input));
    CHECK(mscpd_dlm_encode_enter_dir_reply(2U, 0U, runtime->directory_registration_id,
        1U, 2U, MSCPD_DIR_DO_LOCAL, output) == MSCPD_WIRE_OK);
    CHECK(finish_root_registration(owner, input) && owner->cm_stream.count == 3U && !coord->cm_stream.count);
    CHECK(mscpd_dlm_encode_enter_dir_reply(3U, 0U, runtime->directory_registration_id,
        1U, 3U, MSCPD_DIR_DO_LOCAL, output) == MSCPD_WIRE_OK);
    CHECK(finish_root_registration(owner, input) && !runtime->directory_registration_id);
    CHECK(coord->cm_stream.count == 1U && view.barrier == MSCPD_JOIN_WAIT_READY_REPLY && view.released_step == 4U);
    CHECK(!finish_root_registration(owner, input) && coord->cm_stream.count == 1U);
    mscpd_cm_stream_clear(&owner->cm_stream);
    mscpd_cm_stream_clear(&coord->cm_stream);
    mscpd_directory_store_destroy(runtime->directory_store);
    mscpd_master_destroy(&runtime->master);
    free(runtime);
}

static void test_candidate_disconnect_keeps_member(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    CHECK(runtime != NULL);
    if (!runtime) return;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U, .quorum = 1U};
    runtime->admission = &view;
    runtime->options.cluster_probe = CLUSTER_JOIN;
    runtime->options.node_votes = 1U;
    runtime->lock_phase = LOCK_HELD;
    runtime->peer_count = 1U;
    struct active_peer *peer = &runtime->peers[0];
    peer->runtime = runtime;
    peer->cm_has_status = true;
    peer->cm_stream.received = 7U;
    peer->ppd_opened = true;
    peer->remote_scs_system_id[0] = 2U;
    peer->remote_ppd_incarnation = 42U;
    peer->cluster_link = (struct mscpd_cluster_initial){
        .local_system = {1U}, .remote_system = {2U},
        .local_max_message = ACTIVE_PPD_MAX_MESSAGE, .remote_max_message = ACTIVE_PPD_MAX_MESSAGE,
        .local = initial_offer(), .connected = true, .open_incarnation = 42U
    };
    peer->outbound_connection = (struct mscpd_scs_handle){3U, 1U};
    struct mscpd_scs_action close = {.type = MSCPD_SCS_ACTION_DISCONNECTED,
        .service = MSCPD_SCS_SERVICE_CLUSTER, .status = MSCPD_SCS_SESSION_OK,
        .handle = peer->outbound_connection};
    process_scs_action(peer, &close);
    CHECK(!runtime->failed && runtime->quorate && runtime->lock_phase == LOCK_HELD);
    CHECK(peer->outbound_closed && !peer->cluster_link.connected && !peer->cluster_link.open_incarnation);
    CHECK(!peer->reconnect_deadline_ms && !peer->cm_has_status && peer->cm_stream.received == 0U);

    uint8_t bytes[16], reply[16];
    static const uint8_t process[16] = "VMS$VAXcluster  ";
    struct mscpd_cluster_connect offer = initial_offer();
    CHECK(mscpd_cluster_encode_connect(&offer, (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK);
    CHECK(accept_member_connect(peer, process, bytes, reply) == 0U && peer->incoming_pending);

    /* A committed identity with a different incarnation is not a new
     * candidate. It cannot consume the old member's retained stream. */
    view.members[2].csid = 0x10002U;
    view.members[2].identity.system_id[0] = 2U;
    view.members[2].identity.incarnation = 41U;
    peer->cluster_link.connected = true;
    peer->cluster_link.open_incarnation = 42U;
    peer->cm_stream.received = 9U;
    process_scs_action(peer, &close);
    CHECK(runtime->failed && peer->cm_stream.received == 9U);

    runtime->failed = false;
    view.members[2].identity.incarnation = 42U;
    peer->cm_has_status = true;
    runtime->options.reconnect_seconds = 3U;
    peer->cluster_link.connected = true;
    process_scs_action(peer, &close);
    CHECK(!runtime->failed && peer->reconnect_deadline_ms == 3000U && peer->cm_stream.received == 9U);
    CHECK(!mscpd_cluster_restart_required(0x000aU, true));
    CHECK(!mscpd_cluster_restart_required(0x800aU, false));
    CHECK(!mscpd_cluster_restart_required(0x8004U, true));
    CHECK(!mscpd_cluster_restart_required(0x0106U, false));
    CHECK(mscpd_cluster_restart_required(0x8106U, false));
    CHECK(mscpd_cluster_restart_required(0x8104U, true));
    peer->cluster_link.connected = true;
    close.disconnect_reason = 0x800aU;
    process_scs_action(peer, &close);
    CHECK(runtime->failed && runtime->fatal_cm_restart);
    free(runtime);
}

static void test_departing_member_with_closed_peer(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    CHECK(runtime != NULL);
    if (!runtime) return;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U};
    runtime->admission = &view;
    runtime->admission_released = true;
    runtime->lock_phase = LOCK_DONE;
    struct active_peer *peer = &runtime->peers[0];
    peer->runtime = runtime;
    peer->reconnect_deadline_ms = 3000U;
    finish_departing_peer(peer);
    CHECK(!peer->outbound_closed && peer->reconnect_deadline_ms == 3000U);

    peer->remote_disconnect = true;
    runtime->lock_phase = LOCK_DEQUEUING;
    finish_departing_peer(peer);
    CHECK(!peer->outbound_closed);
    runtime->lock_phase = LOCK_DONE;
    uint8_t saved[2][MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {{0U}};
    struct mscpd_cm_stream *stream = &peer->cm_stream;
    stream->capacity = 2U;
    stream->head = 1U;
    stream->count = 2U;
    stream->saved = saved;
    CHECK(mscpd_cm_ack(stream, (struct mscpd_mut_span){saved[1], sizeof(saved[1])}) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_first_enter(stream, (struct mscpd_mut_span){saved[0], sizeof(saved[0])}) == MSCPD_WIRE_OK);
    finish_departing_peer(peer);
    CHECK(!peer->outbound_closed);
    CHECK(mscpd_cm_ack(stream, (struct mscpd_mut_span){saved[0], sizeof(saved[0])}) == MSCPD_WIRE_OK);
    stream->replay_remaining = 1U;
    finish_departing_peer(peer);
    CHECK(!peer->outbound_closed);
    stream->replay_remaining = 0U;
    runtime->reconfig.phase = MSCPD_RECONFIG_LOCKED;
    CHECK(tick_member(peer));
    CHECK(!peer->outbound_closed && peer->reconnect_deadline_ms == 3000U);
    runtime->reconfig.phase = MSCPD_RECONFIG_TOPOLOGY;
    CHECK(tick_member(peer));
    CHECK(!peer->outbound_closed && peer->reconnect_deadline_ms == 3000U);
    runtime->reconfig.phase = MSCPD_RECONFIG_PREPARED;
    CHECK(tick_member(peer));
    CHECK(!peer->outbound_closed && peer->reconnect_deadline_ms == 3000U);
    runtime->reconfig.phase = MSCPD_RECONFIG_IDLE;
    finish_departing_peer(peer);
    CHECK(peer->outbound_closed && peer->reconnect_deadline_ms == 0U);
    CHECK(initial_offer().ack_limit == 8U);
    free(runtime);
}

static void test_incoming_member_reconnect(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U};
    CHECK(runtime != NULL);
    if (runtime == NULL) {
        return;
    }
    struct active_peer *p = &runtime->peers[0];
    runtime->options.cluster_probe = CLUSTER_JOIN;
    runtime->options.local_scs_system_id[0] = 2U;
    runtime->options.local_scs_system_id[1] = 1U;
    runtime->options.reconnect_seconds = 3U;
    runtime->peer_count = 1U;
    runtime->now_ms = 1000U;
    runtime->admission = &view;
    view.quorum = 1U;
    view.members[1].csid = UINT32_C(0x00010001);
    view.members[1].identity.incarnation = 27U;
    view.members[1].identity.system_id[0] = 1U;
    p->runtime = runtime;
    p->ppd_opened = true;
    p->cm_has_status = true;
    p->cm_status.node_votes = 1U;
    p->cm_status.max_vc_timeout_seconds = 7U;
    p->remote_scs_system_id[0] = 1U;
    p->cluster_link.open_incarnation = p->remote_ppd_incarnation = 27U;
    p->cm_offer = (struct mscpd_cluster_connect){.version = 30U, .eco = 0U};
    p->cm_stream.received = 32U;
    wait_for_member(p);
    CHECK(p->reconnect_deadline_ms == 8000U && can_send_to_member(p));
    CHECK(destination_member(runtime, view.members[1].csid) == p);
    struct mscpd_cluster_connect offer = {.version = 30U, .kind = MSCPD_CM_RECONNECT,
        .cluster_flags = MSCPD_CM_CLUSTER_MEMBER, .connection_flags = MSCPD_CM_PEER_MEMBER};
    uint8_t bytes[16], reply[16];
    static const uint8_t process[16] = "VMS$VAXcluster  ";
    CHECK(mscpd_cluster_encode_connect(&offer, (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK);
    p->cluster_link.outbound_pending = true;
    runtime->options.local_scs_system_id[0] = 0U;
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U && !p->incoming_pending);
    runtime->options.local_scs_system_id[0] = 2U;
    CHECK(accept_member_connect(p, process, bytes, reply) == 0U && p->incoming_pending);
    struct mscpd_cluster_connect local;
    CHECK(mscpd_cluster_decode_connect((struct mscpd_span){reply, sizeof(reply)}, &local) == MSCPD_WIRE_OK);
    CHECK(local.members == 2U && local.quorum == 1U && local.votes == 1U && local.last_received == 32U);
    CHECK(local.kind == MSCPD_CM_RECONNECT && local.connection_flags == MSCPD_CM_PEER_MEMBER);
    uint16_t votes, members;
    runtime->options.node_votes = 2U;
    CHECK(!p->cluster_link.connected);
    CHECK(member_votes(runtime, true, &votes, &members) && votes == 2U && members == 2U);
    CHECK(member_votes(runtime, false, &votes, &members) && votes == 3U && members == 2U);
    p->cluster_link.connected = true;
    CHECK(member_votes(runtime, true, &votes, &members) && votes == 3U && members == 2U);
    p->cluster_link.connected = false;
    runtime->options.node_votes = 0U;
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U);
    p->incoming_pending = false;
    ++p->remote_ppd_incarnation;
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U && !p->incoming_pending);
    CHECK(!can_send_to_member(p));
    --p->remote_ppd_incarnation;
    bytes[12] = 1U;
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U && !p->incoming_pending);
    bytes[12] = 0U;
    bytes[11] |= MSCPD_CM_LONG_BREAK;
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U && !p->incoming_pending);
    bytes[11] = MSCPD_CM_PEER_MEMBER;
    runtime->now_ms = p->reconnect_deadline_ms;
    CHECK(!can_send_to_member(p));
    CHECK(accept_member_connect(p, process, bytes, reply) != 0U);
    free(runtime);
}

static void test_quorum_watcher_disconnect(void)
{
    struct active_runtime *runtime = calloc(1U, sizeof(*runtime));
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U};
    CHECK(runtime != NULL);
    if (runtime == NULL) {
        return;
    }
    runtime->options.cluster_probe = CLUSTER_JOIN;
    runtime->options.quorum_disk = "quorum-test";
    runtime->admission = &view;
    runtime->admission_released = true;
    runtime->disk_io.active = true;
    runtime->disk_io.watcher = true;
    runtime->peer_count = 1U;
    struct active_peer *peer = &runtime->peers[0];
    peer->runtime = runtime;
    peer->cm_has_status = true;
    peer->cluster_link.connected = true;
    /* disconnect_members has requested SCS disconnect. The confirmation
     * that clears cluster_link.connected is still outstanding. */
    peer->outbound_verified = true;
    CHECK(tick_quorum_disk(runtime));
    CHECK(!runtime->disk_io.active && !runtime->disk_io.watcher);
    CHECK(!runtime->disk_io.running && peer->cm_stream.count == 0U);
    free(runtime);
}

int main(void)
{
    test_ack_backpressure();
    test_discovery_during_foreign_io();
    test_mixed_send_window(1U);
    test_mixed_send_window(8U);
    test_cached_tape_record();
    test_quorum_watcher_disconnect();
    test_cluster_password_file();
    test_local_identity_resolution();
    test_service_options();
    test_runtime_file_preflight();
    test_drive_profiles();
    test_multiunit_runtime_initialization();
    test_advertised_identity();
    test_join_coordinator_order();
    test_incoming_enter();
    test_coordinated_join();
    test_incoming_member_reconnect();
    test_candidate_disconnect_keeps_member();
    test_departing_member_with_closed_peer();
    test_local_master_replacement();
    test_remote_master_replacement(true);
    test_remote_master_replacement(false);
    test_master_directory_registration();
    test_grant_after_conversion_cancel();
    test_remote_process_lock();
    test_remaster_participants();
    test_cluster_connect(PROBE_ACCEPT);
    test_cluster_connect(PROBE_RECEIVE_STATUS);
    test_cluster_connect(PROBE_INCOMPLETE_STATUS);
    test_cluster_connect(PROBE_PREPARE);
    test_cluster_connect(PROBE_TIE_FIRST);
    test_cluster_connect(PROBE_TIE_SECOND);
    test_cluster_connect(PROBE_MIXED_FORMATION);
    test_dynamic_peer_discovery();
    test_tmscp_only_accepts_scs_sequence();
    test_shared_transfer_capacity();
    test_mixed_disk_tape_receive_routing();
    test_tmscp_disconnect_releases_or_fails_closed();
    test_active_multipeer(SINGLE);
    test_active_multipeer(DISCOVERY);
    test_active_multipeer(READ_LIFETIME);
    test_active_multipeer(LARGE_DISK);
    test_active_multipeer(LARGE_HSC50);
    test_active_multipeer(MIXED_DISK);
    test_active_multipeer(GROUP_OK);
    test_active_multipeer(BUSY_DISK);
    test_active_multipeer(WRITE_ERROR);
    test_active_multipeer(SYNC_ERROR);
    test_active_multipeer(DETACH_DURING_SYNC);
    test_active_multipeer(DISCONNECT_DURING_SYNC);
    test_active_multipeer(CONSOLE_BESIDE_DISK);
    test_active_multipeer(CONSOLE_BESIDE_COMPARE);
    test_active_multipeer(COMPARE_ERROR_LOG);
    test_active_multipeer(COMPARE_READ);
    test_active_multipeer(COMPARE_READ_ONLY);
    test_scs_timeout_isolates_peer();
    (void)printf("active multipeer checks=%u failures=%u sent=%zu\n",
        checks, failures, captured_count);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
