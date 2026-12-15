/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/scs/directory.h"
#include "mscpd/scs/session.h"
#include "mscpd/transfer/engine.h"
#include "mscpd/mscp/target.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define ACTION_MAX 64U

struct action_log {
    unsigned int counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL + 1U];
    struct mscpd_scs_handle last_handle;
    enum mscpd_scs_service last_service;
    uint16_t disconnect_reason;
    uint8_t sent[ACTION_MAX][MSCPD_SCS_WIRE_HARD_MAX];
    size_t sent_size[ACTION_MAX];
    size_t sent_count;
    uint8_t peer_data[16];
    uint8_t application[MSCPD_SCS_MESSAGE_HARD_MAX];
    size_t application_size;
};

static bool bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0U; index < size; ++index) {
        if (bytes[index] != 0U) {
            return false;
        }
    }
    return true;
}

static void record_scs(void *context, const struct mscpd_scs_action *action)
{
    struct action_log *log = context;

    if ((unsigned int)action->type
        < sizeof(log->counts) / sizeof(log->counts[0])) {
        ++log->counts[action->type];
    }
    if (action->type == MSCPD_SCS_ACTION_CONNECTED && action->bytes.size == sizeof(log->peer_data)) {
        memcpy(log->peer_data, action->bytes.data, sizeof(log->peer_data));
    }
    log->last_handle = action->handle;
    log->last_service = action->service;
    if (action->type == MSCPD_SCS_ACTION_DISCONNECTED) log->disconnect_reason = action->disconnect_reason;
    if (action->type == MSCPD_SCS_ACTION_SEND
        && log->sent_count < ACTION_MAX
        && action->bytes.size <= sizeof(log->sent[0])) {
        memcpy(log->sent[log->sent_count], action->bytes.data, action->bytes.size);
        log->sent_size[log->sent_count] = action->bytes.size;
        ++log->sent_count;
    }
    if (action->type == MSCPD_SCS_ACTION_APPLICATION
        && action->bytes.size <= sizeof(log->application)) {
        memcpy(log->application, action->bytes.data, action->bytes.size);
        log->application_size = action->bytes.size;
    }
}

static size_t encode_connect_request(
    uint8_t output[MSCPD_SCS_CONNECT_SIZE],
    const uint8_t destination[16],
    uint32_t source_connection,
    uint16_t credit,
    uint16_t minimum_credit,
    const uint8_t *connection_data,
    size_t connection_data_size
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
    if (connection_data != NULL && connection_data_size <= 16U) {
        memcpy(request.connection_data, connection_data, connection_data_size);
    }
    CHECK(mscpd_scs_encode_connect(&request,
        (struct mscpd_mut_span){output, MSCPD_SCS_CONNECT_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_SCS_CONNECT_SIZE;
}

static size_t encode_control(
    uint8_t output[MSCPD_SCS_CONTROL_MAX_SIZE],
    uint16_t type,
    uint16_t credit,
    uint16_t minimum_credit,
    uint16_t status,
    uint32_t destination,
    uint32_t source
)
{
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;
    uint16_t length;

    if (type == MSCPD_SCS_CON_RSP) {
        length = 22U;
    } else if (type == MSCPD_SCS_ACCP_RSP || type == MSCPD_SCS_REJ_REQ
        || type == MSCPD_SCS_DISC_REQ) {
        length = 18U;
    } else {
        length = 14U;
    }
    memset(&control, 0, sizeof(control));
    control.common.length = length;
    control.common.ppd_type = 4U;
    control.common.type = type;
    control.common.credit = credit;
    control.common.destination_connection = destination;
    control.common.source_connection = source;
    control.minimum_credit = minimum_credit;
    control.status = status;
    CHECK(mscpd_scs_encode_control(&control,
        (struct mscpd_mut_span){output, MSCPD_SCS_CONTROL_MAX_SIZE}, &error)
        == MSCPD_WIRE_OK);
    return (size_t)length + 2U;
}

static size_t encode_application(
    uint8_t *output,
    size_t output_size,
    uint32_t destination,
    uint32_t source,
    uint16_t credit,
    const uint8_t *payload,
    size_t payload_size
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;

    memset(&message, 0, sizeof(message));
    message.length = (uint16_t)(14U + payload_size);
    message.ppd_type = 4U;
    message.type = MSCPD_SCS_APPL_MSG;
    message.credit = credit;
    message.destination_connection = destination;
    message.source_connection = source;
    CHECK(mscpd_scs_encode_message(&message,
        (struct mscpd_span){payload, payload_size},
        (struct mscpd_mut_span){output, output_size}, &error)
        == MSCPD_WIRE_OK);
    return MSCPD_SCS_HEADER_SIZE + payload_size;
}

static struct mscpd_scs_handle open_service(
    struct mscpd_scs_session *session,
    const struct mscpd_scs_session_config *config,
    const uint8_t destination[16],
    const uint8_t *connection_data,
    size_t connection_data_size,
    uint32_t remote_connection,
    uint16_t credit,
    uint16_t minimum_credit,
    uint64_t now_ms,
    struct action_log *log
)
{
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    uint8_t response[MSCPD_SCS_CONTROL_MAX_SIZE];
    struct mscpd_scs_connect accept;
    struct mscpd_scs_control connect_response;
    struct mscpd_wire_error error;
    struct mscpd_scs_handle handle;
    size_t before = log->sent_count;
    size_t size;

    memset(&handle, 0, sizeof(handle));
    size = encode_connect_request(bytes, destination, remote_connection,
        credit, minimum_credit, connection_data, connection_data_size);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, now_ms, record_scs, log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log->sent_count == before + 2U);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log->sent[before], log->sent_size[before]},
        &connect_response, &error) == MSCPD_WIRE_OK);
    CHECK(connect_response.common.type == MSCPD_SCS_CON_RSP);
    CHECK(connect_response.status == MSCPD_SCS_STNORMAL);
    CHECK(mscpd_scs_decode_connect(
        (struct mscpd_span){log->sent[before + 1U], log->sent_size[before + 1U]},
        &accept, &error) == MSCPD_WIRE_OK);
    CHECK(accept.common.type == MSCPD_SCS_ACCP_REQ);
    CHECK(accept.status == 0U);
    handle = log->last_handle;
    size = encode_control(response, MSCPD_SCS_ACCP_RSP, 0U,
        accept.minimum_credit,
        MSCPD_SCS_STNORMAL, accept.common.source_connection,
        accept.common.destination_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){response, size}, now_ms + 1U, record_scs, log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log->counts[MSCPD_SCS_ACTION_CONNECTED] != 0U);
    CHECK(config != NULL);
    return handle;
}

static void test_control_codecs(void)
{
    uint8_t bytes[MSCPD_SCS_CONTROL_MAX_SIZE];
    uint8_t encoded[MSCPD_SCS_CONTROL_MAX_SIZE];
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;
    size_t size;
    size_t length;

    size = encode_control(bytes, MSCPD_SCS_CON_RSP, 0U, 0U,
        MSCPD_SCS_STNOMAT, UINT32_C(0x11223344), 0U);
    CHECK(size == 24U);
    CHECK(mscpd_scs_decode_control((struct mscpd_span){bytes, size},
        &control, &error) == MSCPD_WIRE_OK);
    CHECK(control.common.destination_connection == UINT32_C(0x11223344));
    CHECK(control.status == MSCPD_SCS_STNOMAT && control.response == 0U);
    CHECK(mscpd_scs_encode_control(&control,
        (struct mscpd_mut_span){encoded, sizeof(encoded)}, &error)
        == MSCPD_WIRE_OK);
    CHECK(memcmp(bytes, encoded, size) == 0);
    for (length = 0U; length < size; ++length) {
        CHECK(mscpd_scs_decode_control(
            (struct mscpd_span){bytes, length}, &control, &error)
            != MSCPD_WIRE_OK);
    }
}

static void test_scs_disk_credit_and_stale_connection(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_control credit_request;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    uint8_t payload[3] = {0x11U, 0x22U, 0x33U};
    size_t size;
    unsigned int index;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_config_valid(&config));
    CHECK(config.handshake_timeout_ms == MSCPD_SCS_CONTROL_WATCHDOG_MS);
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.disk.process,
        connect_data, sizeof(connect_data), UINT32_C(0xf3000006), 10U, 2U,
        101U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_OPEN);
    CHECK(info.service == MSCPD_SCS_SERVICE_MSCP_DISK);
    CHECK(info.send_credit == 10U && info.peer_credit_available == 8U);
    CHECK(memcmp(info.remote_process, "VMS$DISK_CL_DRVR", 16U) == 0);
    CHECK(memcmp(info.local_process, config.disk.process, 16U) == 0);

    /*
     * CREDIT_REQ with zero CREDIT is valid: the peer still expects the paired
     * CREDIT_RSP. Such a frame was observed from VAX/VMS 7.3 after a sequence
     * of application messages.
 */
    size = encode_control(bytes, MSCPD_SCS_CR_REQ, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 105U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[log.sent_count - 1U],
            log.sent_size[log.sent_count - 1U]}, &credit_request, &error)
        == MSCPD_WIRE_OK);
    CHECK(credit_request.common.type == MSCPD_SCS_CR_RSP);
    CHECK(credit_request.common.credit == 0U);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.send_credit == 10U && info.peer_credit_available == 8U);

    for (index = 0U; index < 10U; ++index) {
        CHECK(mscpd_scs_session_send_application(session, handle,
            (struct mscpd_span){payload, sizeof(payload)}, 110U + index,
            record_scs, &log) == MSCPD_SCS_SESSION_OK);
    }
    CHECK(mscpd_scs_session_send_application(session, handle,
        (struct mscpd_span){payload, sizeof(payload)}, 120U, record_scs, &log)
        == MSCPD_SCS_SESSION_CREDIT);

    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 2U, payload, sizeof(payload));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 121U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.application_size == sizeof(payload));
    CHECK(memcmp(log.application, payload, sizeof(payload)) == 0);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.send_credit == 2U && info.peer_credit_available == 7U);
    CHECK(info.delivered_unreleased == 1U);

    CHECK(mscpd_scs_session_release_application(session, handle, 122U,
        record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[log.sent_count - 1U],
            log.sent_size[log.sent_count - 1U]}, &credit_request, &error)
        == MSCPD_WIRE_OK);
    CHECK(credit_request.common.type == MSCPD_SCS_CR_REQ);
    CHECK(credit_request.common.credit == 1U);
    CHECK(mscpd_scs_session_release_application(session, handle, 123U,
        record_scs, &log) == MSCPD_SCS_SESSION_CREDIT);
    size = encode_control(bytes, MSCPD_SCS_CR_RSP, 1U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 124U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.credit_confirmation_pending == 0U);

    size = encode_application(bytes, sizeof(bytes), info.local_connection + 1U,
        info.remote_connection, 0U, payload, sizeof(payload));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 125U, record_scs, &log)
        == MSCPD_SCS_SESSION_PROTOCOL);
    CHECK(log.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 1U);
    CHECK(!mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(mscpd_scs_session_send_application(session, handle,
        (struct mscpd_span){payload, sizeof(payload)}, 126U, record_scs, &log)
        == MSCPD_SCS_SESSION_BAD_STATE);
    mscpd_scs_session_destroy(session);
}

/* SCA 6.3: when the peer disconnects first, answer DISCONNECT_RSP, send our
 * own DISCONNECT_REQ, and close only on the peer's DISCONNECT_RSP. */
static void test_scs_peer_disconnect(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    size_t sent_before;
    size_t size;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.disk.process,
        connect_data, sizeof(connect_data), UINT32_C(0xf3000006), 10U, 2U,
        101U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));

    const uint8_t payload[] = {1U};
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, payload, sizeof(payload));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 102U, record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_release_application(session, handle, 102U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);

    sent_before = log.sent_count;
    size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, 0x800aU,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 102U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent_before + 2U);
    CHECK(log.disconnect_reason == 0x800aU);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &control, &error) == MSCPD_WIRE_OK);
    CHECK(control.common.type == MSCPD_SCS_DISC_RSP);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[sent_before + 1U],
            log.sent_size[sent_before + 1U]}, &control, &error)
        == MSCPD_WIRE_OK);
    CHECK(control.common.type == MSCPD_SCS_DISC_REQ);
    CHECK(control.common.destination_connection == info.remote_connection);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_MATCH);
    CHECK(info.credit_confirmation_pending == 1U);
    size = encode_control(bytes, MSCPD_SCS_CR_RSP, 1U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 103U, record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_MATCH && !info.credit_confirmation_pending);
    /* The service hears of the close at once, and only once. */
    CHECK(log.counts[MSCPD_SCS_ACTION_DISCONNECTED] == 1U);

    size = encode_control(bytes, MSCPD_SCS_DISC_RSP, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 103U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(!mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(log.counts[MSCPD_SCS_ACTION_DISCONNECTED] == 1U);
    mscpd_scs_session_destroy(session);
}

/* After this side sends DISCONNECT_REQ, messages the peer sent earlier are
 * still in transit; they are dropped, not treated as protocol errors. */
static void test_scs_messages_during_disconnect(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    const uint8_t payload[4] = {1U, 2U, 3U, 4U};
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    size_t applications;
    size_t size;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    if (session == NULL) {
        return;
    }
    CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.disk.process,
        connect_data, sizeof(connect_data), UINT32_C(0xf3000006), 10U, 2U,
        101U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(mscpd_scs_session_disconnect(session, handle, 0U, 102U,
        record_scs, &log) == MSCPD_SCS_SESSION_OK);
    struct mscpd_scs_control response;
    struct mscpd_wire_error error;
    size_t sent = log.sent_count;
    size = encode_control(bytes, MSCPD_SCS_CR_REQ, 1U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 103U, record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent + 1U);
    CHECK(mscpd_scs_decode_control((struct mscpd_span){log.sent[sent], log.sent_size[sent]},
        &response, &error) == MSCPD_WIRE_OK);
    CHECK(response.common.type == MSCPD_SCS_CR_RSP && response.common.credit == 1U);
    CHECK(response.common.source_connection == info.local_connection
        && response.common.destination_connection == info.remote_connection);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_SENT);
    applications = log.counts[MSCPD_SCS_ACTION_APPLICATION];

    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, payload, sizeof(payload));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 103U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    size = encode_control(bytes, MSCPD_SCS_DISC_RSP, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 104U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, payload, sizeof(payload));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 105U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.counts[MSCPD_SCS_ACTION_APPLICATION] == applications);
    CHECK(log.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 0U);

    size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 106U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(!mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(log.counts[MSCPD_SCS_ACTION_DISCONNECTED] == 1U);
    mscpd_scs_session_destroy(session);
}

/* A peer that stops answering mid-disconnect cannot hold a slot: both new
 * states time out like DISCONNECT_SENT and close the channel. */
static void test_scs_disconnect_timeouts(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    size_t size;
    unsigned int pass;

    for (pass = 0U; pass < 2U; ++pass) {
        memset(&log, 0, sizeof(log));
        session = NULL;
        CHECK(mscpd_scs_session_create(&config, &session)
            == MSCPD_SCS_SESSION_OK);
        if (session == NULL) {
            return;
        }
        CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
            == MSCPD_SCS_SESSION_OK);
        handle = open_service(session, &config, config.disk.process,
            connect_data, sizeof(connect_data), UINT32_C(0xf3000006), 10U, 2U,
            101U, &log);
        CHECK(mscpd_scs_session_connection_info(session, handle, &info));
        if (pass == 0U) {
            /* The peer disconnects and never answers our DISCONNECT_REQ. */
            size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, 0U,
                info.local_connection, info.remote_connection);
            CHECK(mscpd_scs_session_receive(session, 7U,
                (struct mscpd_span){bytes, size}, 102U, record_scs, &log)
                == MSCPD_SCS_SESSION_OK);
            CHECK(mscpd_scs_session_connection_info(session, handle, &info));
            CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_MATCH);
        } else {
            /* We disconnect; the peer answers but never sends its own. */
            CHECK(mscpd_scs_session_disconnect(session, handle, 0U, 102U,
                record_scs, &log) == MSCPD_SCS_SESSION_OK);
            size = encode_control(bytes, MSCPD_SCS_DISC_RSP, 0U, 0U, 0U,
                info.local_connection, info.remote_connection);
            CHECK(mscpd_scs_session_receive(session, 7U,
                (struct mscpd_span){bytes, size}, 103U, record_scs, &log)
                == MSCPD_SCS_SESSION_OK);
            CHECK(mscpd_scs_session_connection_info(session, handle, &info));
            CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_ACK);
        }
        CHECK(mscpd_scs_session_tick(session, 7U,
            102U + config.handshake_timeout_ms - 1U, record_scs, &log)
            == MSCPD_SCS_SESSION_OK);
        CHECK(mscpd_scs_session_tick(session, 7U,
            102U + config.handshake_timeout_ms, record_scs, &log)
            == MSCPD_SCS_SESSION_PROTOCOL);
        CHECK(log.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 1U);
        CHECK(log.counts[MSCPD_SCS_ACTION_DISCONNECTED] == 1U);
        mscpd_scs_session_destroy(session);
    }
}

static void test_scs_tape_listener(void)
{
    const uint8_t system_id[6] = {1U, 2U, 3U, 4U, 5U, 6U};
    const uint8_t connect_data[4] = {'V', '5', '.', '2'};
    struct mscpd_scs_session_config config =
        mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_control response;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    size_t size;

    CHECK(!config.tape_enabled);
    CHECK(config.disk_enabled);
    CHECK(mscpd_scs_session_config_enable_tape(&config));
    CHECK(config.tape_enabled);
    CHECK(config.tape.service == MSCPD_SCS_SERVICE_TMSCP_TAPE);
    CHECK(memcmp(config.tape.process, "MSCP$TAPE       ", 16U) == 0);
    CHECK(config.tape.initial_credit == 30U);
    CHECK(config.tape.minimum_credit == 1U);
    CHECK(config.tape.required_connection_data_size == 4U);
    CHECK(memcmp(config.tape.required_connection_data, "V5.2", 4U) == 0);
    CHECK(config.tape.response_connection_data[0] == 0U);
    CHECK(config.tape.response_connection_data[1] == 0U);
    CHECK(config.tape.response_connection_data[2] == 4U);
    CHECK(config.tape.response_connection_data[3] == 0U);
    CHECK(mscpd_scs_session_config_valid(&config));
    CHECK(mscpd_scs_session_create(&config, &session)
        == MSCPD_SCS_SESSION_OK);
    if (session == NULL) {
        return;
    }
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_channel_open(session, 7U, 0U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.tape.process,
        connect_data, sizeof(connect_data), UINT32_C(0xf2000006), 30U, 1U,
        1U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.service == MSCPD_SCS_SERVICE_TMSCP_TAPE);
    CHECK(info.send_credit == 30U);
    CHECK(info.peer_credit_available == 30U);
    mscpd_scs_session_destroy(session);

    CHECK(mscpd_scs_session_config_disable_disk(&config));
    CHECK(!config.disk_enabled && config.tape_enabled);
    CHECK(mscpd_scs_session_config_valid(&config));
    CHECK(mscpd_scs_session_create(&config, &session)
        == MSCPD_SCS_SESSION_OK);
    if (session != NULL) {
        memset(&log, 0, sizeof(log));
        CHECK(mscpd_scs_session_channel_open(session, 8U, 0U)
            == MSCPD_SCS_SESSION_OK);
        size = encode_connect_request(bytes, config.disk.process,
            UINT32_C(0xf2000007), 8U, 1U, (const uint8_t *)"V5.0", 4U);
        CHECK(mscpd_scs_session_receive(session, 8U,
            (struct mscpd_span){bytes, size}, 1U, record_scs, &log)
            == MSCPD_SCS_SESSION_OK);
        CHECK(log.counts[MSCPD_SCS_ACTION_CONNECTED] == 0U);
        CHECK(log.sent_count == 1U);
        CHECK(mscpd_scs_decode_control(
            (struct mscpd_span){log.sent[0], log.sent_size[0]},
            &response, &error) == MSCPD_WIRE_OK);
        CHECK(response.common.type == MSCPD_SCS_CON_RSP);
        CHECK(response.status == MSCPD_SCS_STNOMAT);
        mscpd_scs_session_destroy(session);
    }
}

static void test_scs_dup_listener(void)
{
    const uint8_t system_id[6] = {1U, 2U, 3U, 4U, 5U, 6U};
    const uint8_t dup_process[16] = {
        'M', 'S', 'C', 'P', '$', 'D', 'U', 'P', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
    };
    struct mscpd_scs_session_config config =
        mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_control response;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    size_t size;

    /* Off by default: a DUP connect finds no listener. */
    CHECK(!config.dup_enabled);
    CHECK(mscpd_scs_session_create(&config, &session)
        == MSCPD_SCS_SESSION_OK);
    if (session != NULL) {
        memset(&log, 0, sizeof(log));
        CHECK(mscpd_scs_session_channel_open(session, 7U, 0U)
            == MSCPD_SCS_SESSION_OK);
        size = encode_connect_request(bytes, dup_process,
            UINT32_C(0xf4000001), 20U, 3U, NULL, 0U);
        CHECK(mscpd_scs_session_receive(session, 7U,
            (struct mscpd_span){bytes, size}, 1U, record_scs, &log)
            == MSCPD_SCS_SESSION_OK);
        CHECK(log.sent_count == 1U);
        CHECK(mscpd_scs_decode_control(
            (struct mscpd_span){log.sent[0], log.sent_size[0]},
            &response, &error) == MSCPD_WIRE_OK);
        CHECK(response.status == MSCPD_SCS_STNOMAT);
        mscpd_scs_session_destroy(session);
        session = NULL;
    }

    /* Enabled: the connection opens with the credits VMS offers. */
    CHECK(mscpd_scs_session_config_enable_dup(&config));
    CHECK(config.dup_enabled && config.disk_enabled);
    CHECK(memcmp(config.dup.process, dup_process, 16U) == 0);
    CHECK(mscpd_scs_session_config_valid(&config));
    CHECK(mscpd_scs_session_create(&config, &session)
        == MSCPD_SCS_SESSION_OK);
    if (session == NULL) {
        return;
    }
    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_channel_open(session, 7U, 0U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, dup_process, NULL, 0U,
        UINT32_C(0xf4000002), 20U, 3U, 1U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.service == MSCPD_SCS_SERVICE_DUP);
    CHECK(info.state == MSCPD_SCS_CONNECTION_OPEN);
    CHECK(info.send_credit == 20U && info.peer_credit_available == 4U);
    mscpd_scs_session_destroy(session);
}

static void test_scs_directory_reject_and_timeout(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t unknown[16] = {
        'N', 'O', '$', 'S', 'U', 'C', 'H', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
    };
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_directory_message request;
    struct mscpd_scs_directory_message response;
    struct mscpd_scs_message message;
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;
    uint8_t directory_payload[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE];
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    size_t size;
    size_t sent_before;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_config_enable_tape(&config));
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 1U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.directory.process,
        NULL, 0U, UINT32_C(0xf3010006), 3U, 0U, 2U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));

    memset(&request, 0, sizeof(request));
    memcpy(request.process, config.disk.process, sizeof(request.process));
    CHECK(mscpd_scs_directory_encode(&request,
        (struct mscpd_mut_span){directory_payload, sizeof(directory_payload)},
        &error) == MSCPD_WIRE_OK);
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, directory_payload, sizeof(directory_payload));
    sent_before = log.sent_count;
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 4U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent_before + 1U);
    CHECK(mscpd_scs_decode_message(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(message.type == MSCPD_SCS_APPL_MSG && message.credit == 1U);
    CHECK(mscpd_scs_directory_decode(message.body, &response, &error)
        == MSCPD_WIRE_OK);
    CHECK(response.status == MSCPD_SCS_DIRECTORY_PRESENT);
    CHECK(memcmp(response.information, config.disk.process, 16U) == 0);
    CHECK(log.counts[MSCPD_SCS_ACTION_DIRECTORY_PRESENT] == 1U);
    CHECK(log.last_service == MSCPD_SCS_SERVICE_MSCP_DISK);

    memcpy(request.process, config.tape.process, sizeof(request.process));
    CHECK(mscpd_scs_directory_encode(&request,
        (struct mscpd_mut_span){directory_payload, sizeof(directory_payload)},
        &error) == MSCPD_WIRE_OK);
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, directory_payload, sizeof(directory_payload));
    sent_before = log.sent_count;
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 5U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent_before + 1U);
    CHECK(mscpd_scs_decode_message(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_directory_decode(message.body, &response, &error)
        == MSCPD_WIRE_OK);
    CHECK(response.status == MSCPD_SCS_DIRECTORY_PRESENT);
    CHECK(memcmp(response.information, config.tape.process, 16U) == 0);
    CHECK(log.counts[MSCPD_SCS_ACTION_DIRECTORY_PRESENT] == 2U);
    CHECK(log.last_service == MSCPD_SCS_SERVICE_TMSCP_TAPE);

    memcpy(request.process, unknown, sizeof(request.process));
    CHECK(mscpd_scs_directory_encode(&request,
        (struct mscpd_mut_span){directory_payload, sizeof(directory_payload)},
        &error) == MSCPD_WIRE_OK);
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, directory_payload, sizeof(directory_payload));
    sent_before = log.sent_count;
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 6U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_message(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &message, &error) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_directory_decode(message.body, &response, &error)
        == MSCPD_WIRE_OK);
    CHECK(response.status == MSCPD_SCS_DIRECTORY_ABSENT);
    CHECK(bytes_are_zero(response.information, sizeof(response.information)));
    CHECK(log.counts[MSCPD_SCS_ACTION_DIRECTORY_PRESENT] == 2U);
    sent_before = log.sent_count;
    CHECK(mscpd_scs_session_disconnect(session, handle, 0U, 6U,
        record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent_before + 1U);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &control, &error) == MSCPD_WIRE_OK);
    CHECK(control.common.type == MSCPD_SCS_DISC_REQ);
    size = encode_control(bytes, MSCPD_SCS_DISC_RSP, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 7U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    /* SCA 6.3: the connection stays until the peer's SYSAP disconnects too. */
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_DISCONNECT_ACK);
    sent_before = log.sent_count;
    size = encode_control(bytes, MSCPD_SCS_DISC_REQ, 0U, 0U, 0U,
        info.local_connection, info.remote_connection);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 8U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == sent_before + 1U);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[sent_before], log.sent_size[sent_before]},
        &control, &error) == MSCPD_WIRE_OK);
    CHECK(control.common.type == MSCPD_SCS_DISC_RSP);
    CHECK(!mscpd_scs_session_connection_info(session, handle, &info));
    mscpd_scs_session_destroy(session);

    memset(&log, 0, sizeof(log));
    config.maximum_connections = 2U;
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 10U)
        == MSCPD_SCS_SESSION_OK);
    size = encode_connect_request(bytes, unknown, UINT32_C(0xf3020006),
        3U, 0U, NULL, 0U);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 11U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(log.sent_count == 1U);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[0], log.sent_size[0]}, &control, &error)
        == MSCPD_WIRE_OK);
    CHECK(control.status == MSCPD_SCS_STNOMAT);

    size = encode_connect_request(bytes, config.disk.process,
        UINT32_C(0xf3030006), 0U, 2U, (const uint8_t *)"V5.0", 4U);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 12U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[log.sent_count - 1U],
            log.sent_size[log.sent_count - 1U]}, &control, &error)
        == MSCPD_WIRE_OK);
    CHECK(control.status == MSCPD_SCS_STINSFCR);

    size = encode_connect_request(bytes, config.disk.process,
        UINT32_C(0xf3040006), 10U, 2U, (const uint8_t *)"V5.0", 4U);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 13U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    size = encode_connect_request(bytes, config.directory.process,
        UINT32_C(0xf3050006), 3U, 0U, NULL, 0U);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 14U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    size = encode_connect_request(bytes, config.disk.process,
        UINT32_C(0xf3060006), 10U, 2U, (const uint8_t *)"V5.0", 4U);
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 15U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_control(
        (struct mscpd_span){log.sent[log.sent_count - 1U],
            log.sent_size[log.sent_count - 1U]}, &control, &error)
        == MSCPD_WIRE_OK);
    CHECK(control.status == MSCPD_SCS_STNORS);
    CHECK(mscpd_scs_session_tick(session, 7U,
        13U + config.handshake_timeout_ms, record_scs, &log)
        == MSCPD_SCS_SESSION_PROTOCOL);
    CHECK(log.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 1U);
    mscpd_scs_session_destroy(session);
}

static void test_scs_clock_monotonicity_and_saturation(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config config =
        mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct action_log log;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    size_t size;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_create(&config, &session)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_tick(session, 7U, 99U, record_scs, &log)
        == MSCPD_SCS_SESSION_INVALID);
    CHECK(mscpd_scs_session_tick(session, 7U, 100U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);

    size = encode_connect_request(bytes, config.disk.process,
        UINT32_C(0xf3000006), 10U, 2U, connect_data, sizeof(connect_data));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, UINT64_MAX - 1U,
        record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_tick(session, 7U, UINT64_MAX - 1U,
        record_scs, &log) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_tick(session, 7U, UINT64_MAX,
        record_scs, &log) == MSCPD_SCS_SESSION_PROTOCOL);
    CHECK(log.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 1U);
    mscpd_scs_session_destroy(session);
}

static void test_scs_reply_application(void)
{
    const uint8_t system_id[6] = {0xaaU, 0U, 4U, 0U, 0x99U, 4U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config config = mscpd_scs_target_ro_config(system_id);
    struct mscpd_scs_session *session = NULL;
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;
    struct action_log log;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    uint8_t prepared[MSCPD_SCS_WIRE_HARD_MAX];
    const uint8_t request[3] = {0x11U, 0x22U, 0x33U};
    const uint8_t reply[4] = {0x44U, 0x55U, 0x66U, 0x77U};
    size_t size;
    size_t prepared_size = 0U;

    memset(&log, 0, sizeof(log));
    CHECK(mscpd_scs_session_create(&config, &session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(session, 7U, 100U)
        == MSCPD_SCS_SESSION_OK);
    handle = open_service(session, &config, config.disk.process,
        connect_data, sizeof(connect_data), UINT32_C(0xf3000006), 2U, 2U,
        101U, &log);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, request, sizeof(request));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 103U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_reply_application(session, handle,
        (struct mscpd_span){reply, sizeof(reply)}, 104U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_message(
        (struct mscpd_span){log.sent[log.sent_count - 1U],
            log.sent_size[log.sent_count - 1U]}, &message, &error)
        == MSCPD_WIRE_OK);
    CHECK(message.type == MSCPD_SCS_APPL_MSG && message.credit == 1U);
    CHECK(message.body.size == sizeof(reply)
        && memcmp(message.body.data, reply, sizeof(reply)) == 0);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.send_credit == 1U && info.peer_credit_available == 8U
        && info.delivered_unreleased == 0U);

    size = encode_application(bytes, sizeof(bytes), info.local_connection,
        info.remote_connection, 0U, request, sizeof(request));
    CHECK(mscpd_scs_session_receive(session, 7U,
        (struct mscpd_span){bytes, size}, 105U, record_scs, &log)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_prepare_reply_application(session, handle,
        (struct mscpd_span){reply, sizeof(reply)}, 106U,
        (struct mscpd_mut_span){prepared, sizeof(prepared)}, &prepared_size)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_decode_message(
        (struct mscpd_span){prepared, prepared_size}, &message, &error)
        == MSCPD_WIRE_OK);
    CHECK(message.type == MSCPD_SCS_APPL_MSG && message.credit == 1U);
    CHECK(message.body.size == sizeof(reply)
        && memcmp(message.body.data, reply, sizeof(reply)) == 0);
    CHECK(mscpd_scs_session_connection_info(session, handle, &info));
    CHECK(info.send_credit == 0U && info.peer_credit_available == 8U
        && info.delivered_unreleased == 0U);
    CHECK(mscpd_scs_session_prepare_reply_application(session, handle,
        (struct mscpd_span){reply, sizeof(reply)}, 107U,
        (struct mscpd_mut_span){prepared, sizeof(prepared)}, &prepared_size)
        == MSCPD_SCS_SESSION_CREDIT);
    mscpd_scs_session_destroy(session);
}

static size_t final_scs_message(uint8_t output[MSCPD_TRANSFER_MESSAGE_HARD_MAX])
{
    const uint8_t payload[12] = {
        0x11U, 0x22U, 0x33U, 0x44U, 0U, 0U, 0U, 0U, 0x81U, 0U, 1U, 0U
    };
    return encode_application(output, MSCPD_TRANSFER_MESSAGE_HARD_MAX,
        UINT32_C(0x20001), UINT32_C(0x30001),
        1U, payload, sizeof(payload));
}

static void fill_pattern(uint8_t *bytes, size_t size, uint8_t seed)
{
    size_t index;

    for (index = 0U; index < size; ++index) {
        bytes[index] = (uint8_t)(seed + (uint8_t)(index * 37U));
    }
}

static size_t encode_data_segment(
    uint8_t *output,
    size_t capacity,
    const struct mscpd_scs_block_descriptor *descriptor,
    const uint8_t *data,
    size_t data_size
)
{
    struct mscpd_wire_error error;

    CHECK(capacity >= MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + data_size);
    CHECK(mscpd_scs_encode_block_descriptor(descriptor,
        (struct mscpd_mut_span){output, capacity}, &error) == MSCPD_WIRE_OK);
    if (data_size != 0U) {
        memcpy(output + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, data, data_size);
    }
    return MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + data_size;
}

struct completion_log {
    size_t count;
    struct mscpd_transfer_completion last;
};

static void record_completion(
    void *context,
    const struct mscpd_transfer_completion *completion
)
{
    struct completion_log *log = context;

    ++log->count;
    log->last = *completion;
}

static void test_packet_initialization(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_packet packets[2][5];
    uint8_t data[MSCPD_TRANSFER_SEGMENT_HARD_MAX + 1U];
    uint8_t message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    size_t message_size = final_scs_message(message);

    fill_pattern(data, sizeof(data), 0x19U);
    for (size_t pass = 0U; pass < 2U; ++pass) {
        const uint8_t fill = pass == 0U ? 0x55U : 0xaaU;
        struct mscpd_transfer_engine *engine = NULL;
        struct mscpd_transfer_buffer_handle buffer;
        struct mscpd_transfer_handle transfer;
        struct mscpd_transfer_packet *request = &packets[pass][0];

        memset(packets[pass], fill, sizeof(packets[pass]));
        CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_buffer_register(engine, 1U, data, sizeof(data),
            MSCPD_TRANSFER_BUFFER_WRITE, &buffer) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_start_receive(engine, 1U, 2U, 3U, buffer, 0U, 4U,
            0U, sizeof(data), MSCPD_PPC_REQ_DAT0, 0U, &transfer, request)
            == MSCPD_TRANSFER_OK);
        CHECK(request->preparation == 0U && request->data_offset == 0U
            && request->data_length == 0U && !request->final);
        CHECK(request->size == 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE);
        CHECK(mscpd_transfer_cancel(engine, transfer, NULL) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_buffer_register(engine, 1U, data, sizeof(data),
            MSCPD_TRANSFER_BUFFER_READ, &buffer) == MSCPD_TRANSFER_OK);
        for (uint32_t with_message = 0U; with_message <= 1U; ++with_message) {
            CHECK(mscpd_transfer_start_send_with_message(engine, 1U, 2U, 3U,
                buffer, 0U, 4U, 0U, sizeof(data),
                (struct mscpd_span){message, with_message ? message_size : 0U},
                0U, &transfer) == MSCPD_TRANSFER_OK);
            for (uint32_t part = 0U; part < 2U; ++part) {
                uint32_t index = 1U + 2U * with_message + part;
                struct mscpd_transfer_packet *packet = &packets[pass][index];
                if (pass == 0U) {
                    CHECK(mscpd_transfer_prepare_send(engine, transfer, packet)
                        == MSCPD_TRANSFER_OK);
                } else {
                    uint8_t external[MSCPD_TRANSFER_PACKET_HARD_MAX + 2U];
                    const size_t size = packets[0][index].size;
                    memset(external, fill, sizeof(external));
                    CHECK(size > 1U && size < sizeof(external) - 1U);
                    CHECK(mscpd_transfer_prepare_send_into(engine, transfer,
                        (struct mscpd_mut_span){external + 1U, size - 1U}, packet)
                        == MSCPD_TRANSFER_CAPACITY);
                    CHECK(memcmp(external, packet->bytes, sizeof(packet->bytes)) == 0);
                    CHECK(mscpd_transfer_prepare_send_into(engine, transfer,
                        (struct mscpd_mut_span){external + 1U, size}, packet)
                        == MSCPD_TRANSFER_OK);
                    CHECK(packet->size == size && external[0] == fill && external[size + 1U] == fill);
                    CHECK(packet->bytes[0] == fill);
                    memcpy(packet->bytes, external + 1U, size);
                }
                CHECK(packet->preparation != 0U && packet->final == (part == 1U));
                CHECK(packet->data_offset == part * config.maximum_segment_bytes);
                CHECK(packet->data_length == (part == 0U ? config.maximum_segment_bytes : 1U));
                CHECK(mscpd_transfer_commit_send(engine, packet, index, 0U)
                    == MSCPD_TRANSFER_OK);
            }
            CHECK(mscpd_transfer_cancel(engine, transfer, NULL) == MSCPD_TRANSFER_OK);
            CHECK(mscpd_transfer_prepare_send(engine, transfer, request)
                == MSCPD_TRANSFER_BAD_STATE);
        }
        mscpd_transfer_engine_destroy(engine);
        for (size_t i = 0U; i < 5U; ++i) {
            const struct mscpd_transfer_packet *packet = &packets[pass][i];
            CHECK(packet->size > 0U && packet->size <= sizeof(packet->bytes));
            size_t j = packet->size;
            while (j < sizeof(packet->bytes) && packet->bytes[j] == fill) {
                ++j;
            }
            CHECK(j == sizeof(packet->bytes));
        }
    }
    for (size_t i = 0U; i < 5U; ++i) {
        const struct mscpd_transfer_packet *a = &packets[0][i], *b = &packets[1][i];
        CHECK(a->size == b->size && a->size <= sizeof(a->bytes)
            && memcmp(a->bytes, b->bytes, a->size) == 0);
        CHECK(a->transfer.slot == b->transfer.slot
            && a->transfer.generation == b->transfer.generation);
    }
}

static void test_send_transfer_segmentation_and_ack(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet packet;
    struct mscpd_transfer_completion completion;
    struct mscpd_ppc_view ppc;
    struct mscpd_scs_block_lp block;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_wire_error error;
    uint8_t data[3000];
    uint8_t final_message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    size_t final_size;
    size_t sent = 0U;
    uint32_t sequence = 100U;

    fill_pattern(data, sizeof(data), 3U);
    final_size = final_scs_message(final_message);
    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 7U, data, sizeof(data),
        MSCPD_TRANSFER_BUFFER_READ, &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_send_with_message(engine, 7U,
        UINT32_C(0x20001), UINT32_C(0x90001), buffer, 0U,
        UINT32_C(0xdeadbeef), 64U, sizeof(data),
        (struct mscpd_span){final_message, final_size}, 10U, &transfer)
        == MSCPD_TRANSFER_OK);
    while (sent < sizeof(data)) {
        CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet)
            == MSCPD_TRANSFER_OK);
        CHECK(mscpd_ppc_decode((struct mscpd_span){packet.bytes, packet.size},
            &ppc, &error) == MSCPD_WIRE_OK);
        if (packet.final) {
            CHECK(ppc.opcode == MSCPD_PPC_SNT_DATWM_LP);
            CHECK(mscpd_scs_decode_block_lp(ppc.payload, &block, &error)
                == MSCPD_WIRE_OK);
            descriptor = block.descriptor;
            CHECK(block.data.size == packet.data_length);
            CHECK(memcmp(block.data.data, data + sent, block.data.size) == 0);
        } else {
            CHECK(ppc.opcode == MSCPD_PPC_SNT_DATWM);
            CHECK(mscpd_scs_decode_block_descriptor(ppc.payload, &descriptor,
                &error) == MSCPD_WIRE_OK);
            CHECK(ppc.payload.size == MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE
                + packet.data_length);
            CHECK(memcmp(ppc.payload.data + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE,
                data + sent, packet.data_length) == 0);
        }
        CHECK(descriptor.transfer_length == sizeof(data) - sent);
        CHECK(descriptor.send_name == buffer.name);
        CHECK(descriptor.send_offset == sent);
        CHECK(descriptor.receive_name == UINT32_C(0xdeadbeef));
        CHECK(descriptor.receive_offset == 64U + sent);
        CHECK(mscpd_transfer_commit_send(engine, &packet, sequence, 11U + sent)
            == MSCPD_TRANSFER_OK);
        sent += packet.data_length;
        ++sequence;
    }
    CHECK(sent == sizeof(data));
    CHECK(mscpd_transfer_active(engine) == 1U);
    CHECK(mscpd_transfer_transmit_acked(engine, 7U, sequence - 2U,
        &completion) == MSCPD_TRANSFER_BAD_STATE);
    CHECK(mscpd_transfer_transmit_acked(engine, 7U, sequence - 1U,
        &completion) == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_COMPLETE);
    CHECK(completion.direction == MSCPD_TRANSFER_SEND);
    CHECK(completion.transferred == sizeof(data));
    CHECK(mscpd_transfer_active(engine) == 0U);
    CHECK(mscpd_transfer_transmit_acked(engine, 7U, sequence - 1U,
        &completion) == MSCPD_TRANSFER_BAD_STATE);

    CHECK(mscpd_transfer_start_send_with_message(engine, 7U,
        UINT32_C(0x20001), UINT32_C(0x90002), buffer, 0U,
        UINT32_C(0xdeadbeef), 64U, MSCPD_TRANSFER_SEGMENT_HARD_MAX,
        (struct mscpd_span){final_message, final_size}, 4000U, &transfer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet)
        == MSCPD_TRANSFER_OK);
    CHECK(!packet.final
        && packet.data_length == MSCPD_TRANSFER_SEGMENT_HARD_MAX);
    CHECK(mscpd_transfer_commit_send(engine, &packet, sequence++, 4001U)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet)
        == MSCPD_TRANSFER_OK);
    CHECK(packet.final && packet.data_length == 0U);
    CHECK(mscpd_ppc_decode((struct mscpd_span){packet.bytes, packet.size},
        &ppc, &error) == MSCPD_WIRE_OK);
    CHECK(ppc.opcode == MSCPD_PPC_SNT_DATWM_LP);
    CHECK(mscpd_scs_decode_block_lp(ppc.payload, &block, &error)
        == MSCPD_WIRE_OK);
    CHECK(block.data.size == 0U);
    CHECK(mscpd_transfer_commit_send(engine, &packet, sequence, 4002U)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_transmit_acked(engine, 7U, sequence, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_COMPLETE
        && completion.transferred == MSCPD_TRANSFER_SEGMENT_HARD_MAX);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
}

static void descriptor_for_receive(
    struct mscpd_scs_block_descriptor *descriptor,
    uint32_t remaining,
    uint32_t cursor,
    uint32_t receive_name,
    uint32_t response_id
)
{
    memset(descriptor, 0, sizeof(*descriptor));
    descriptor->local_connection = UINT32_C(0x21001);
    descriptor->response_id = response_id;
    descriptor->transfer_length = remaining;
    descriptor->send_name = UINT32_C(0xdeadbeef);
    descriptor->send_offset = 100U + cursor;
    descriptor->receive_name = receive_name;
    descriptor->receive_offset = cursor;
}

static void test_receive_transfer_duplicates_gaps_zero_and_stale(unsigned int length_mode)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_buffer_handle newer_buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet request;
    struct mscpd_transfer_completion completion;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_scs_block_descriptor decoded;
    struct mscpd_ppc_view ppc;
    struct mscpd_wire_error error;
    struct completion_log completion_log;
    uint8_t source[3000];
    uint8_t destination[3000];
    uint8_t unchanged[100];
    uint8_t segment[MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + MSCPD_TRANSFER_SEGMENT_HARD_MAX];
    size_t size;
    bool duplicate;

    fill_pattern(source, sizeof(source), 9U);
    memset(destination, 0xa5, sizeof(destination));
    memset(unchanged, 0xa5, sizeof(unchanged));
    memset(&completion_log, 0, sizeof(completion_log));
    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 7U, destination,
        sizeof(destination), MSCPD_TRANSFER_BUFFER_WRITE, &buffer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91001), buffer, 0U, UINT32_C(0xdeadbeef), 100U,
        sizeof(destination), MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_ppc_decode((struct mscpd_span){request.bytes, request.size},
        &ppc, &error) == MSCPD_WIRE_OK);
    CHECK(ppc.opcode == MSCPD_PPC_REQ_DAT0);
    CHECK(mscpd_scs_decode_block_descriptor(ppc.payload, &decoded, &error)
        == MSCPD_WIRE_OK);
    CHECK(decoded.receive_name == buffer.name && decoded.transfer_length == 3000U);

    descriptor_for_receive(&descriptor, 3000U, 0U, buffer.name,
        UINT32_C(0x91001));
    /* VAX: remaining count; Alpha: segment size; the third value is irrelevant. */
    if (length_mode != 0U) {
        descriptor.transfer_length = length_mode == 1U ? 1426U : UINT32_MAX;
    }
    size = encode_data_segment(segment, sizeof(segment), &descriptor,
        source, 1426U);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT,
        (struct mscpd_span){segment, size}, 2U, &duplicate, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(!duplicate);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT,
        (struct mscpd_span){segment, size}, 3U, &duplicate, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(duplicate);

    descriptor_for_receive(&descriptor, 1574U, 1426U, buffer.name,
        UINT32_C(0x91001));
    if (length_mode != 0U) {
        descriptor.transfer_length = length_mode == 1U ? 1000U : 0U;
    }
    size = encode_data_segment(segment, sizeof(segment), &descriptor,
        source + 1426U, 1000U);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT,
        (struct mscpd_span){segment, size}, 4U, &duplicate, &completion)
        == MSCPD_TRANSFER_OK);
    descriptor_for_receive(&descriptor, 574U, 2426U, buffer.name,
        UINT32_C(0x91001));
    if (length_mode == 2U) {
        descriptor.transfer_length = UINT32_MAX;
    }
    size = encode_data_segment(segment, sizeof(segment), &descriptor,
        source + 2426U, 574U);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT_LP,
        (struct mscpd_span){segment, size}, 5U, &duplicate, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_COMPLETE);
    CHECK(completion.transferred == sizeof(destination));
    CHECK(memcmp(source, destination, sizeof(source)) == 0);

    memset(destination, 0xa5, 100U);
    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91002), buffer, 0U, UINT32_C(0xdeadbeef), 100U,
        100U, MSCPD_PPC_REQ_DAT1, 6U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    descriptor_for_receive(&descriptor, 100U, 1U, buffer.name,
        UINT32_C(0x91002));
    size = encode_data_segment(segment, sizeof(segment), &descriptor, source, 20U);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT,
        (struct mscpd_span){segment, size}, 7U, &duplicate, &completion)
        == MSCPD_TRANSFER_PROTOCOL);
    CHECK(completion.status == MSCPD_TRANSFER_FAILED_PROTOCOL);
    CHECK(memcmp(destination, unchanged, sizeof(unchanged)) == 0);

    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91003), buffer, 0U, UINT32_C(0xdeadbeef), 100U,
        0U, MSCPD_PPC_REQ_DAT2, 8U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    descriptor_for_receive(&descriptor, 0U, 0U, buffer.name,
        UINT32_C(0x91003));
    size = encode_data_segment(segment, sizeof(segment), &descriptor, NULL, 0U);
    CHECK(mscpd_transfer_receive_segment(engine, 7U, MSCPD_PPC_RET_DAT_LP,
        (struct mscpd_span){segment, size}, 9U, &duplicate, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_COMPLETE
        && completion.transferred == 0U);

    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91004), buffer, 0U, UINT32_C(0xdeadbeef), 100U,
        32U, MSCPD_PPC_REQ_DAT0, 10U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    descriptor_for_receive(&descriptor, 32U, 0U, buffer.name,
        UINT32_C(0x91004));
    size = encode_data_segment(segment, sizeof(segment), &descriptor, source, 32U);
    CHECK(mscpd_transfer_cancel_connection(engine, 7U, record_completion,
        &completion_log) == 1U);
    CHECK(completion_log.last.status == MSCPD_TRANSFER_CANCELLED);
    CHECK(mscpd_transfer_receive_segment(engine, 8U, MSCPD_PPC_RET_DAT_LP,
        (struct mscpd_span){segment, size}, 11U, &duplicate, &completion)
        == MSCPD_TRANSFER_BAD_STATE);

    CHECK(mscpd_transfer_buffer_register(engine, 8U, destination,
        sizeof(destination), MSCPD_TRANSFER_BUFFER_WRITE, &newer_buffer)
        == MSCPD_TRANSFER_OK);
    CHECK(newer_buffer.name != buffer.name);
    memset(destination, 0xa5, 32U);
    CHECK(mscpd_transfer_start_receive(engine, 8U, UINT32_C(0x21001),
        UINT32_C(0x91004), newer_buffer, 0U, UINT32_C(0xdeadbeef), 100U,
        32U, MSCPD_PPC_REQ_DAT0, 12U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_receive_segment(engine, 8U, MSCPD_PPC_RET_DAT_LP,
        (struct mscpd_span){segment, size}, 13U, &duplicate, &completion)
        == MSCPD_TRANSFER_PROTOCOL);
    CHECK(completion.status == MSCPD_TRANSFER_FAILED_PROTOCOL);
    CHECK(memcmp(destination, unchanged, 32U) == 0);
    CHECK(mscpd_transfer_start_receive(engine, 8U, UINT32_C(0x21002),
        UINT32_C(0x92001), newer_buffer, 0U, UINT32_C(0xfeedbeef), 0U,
        32U, MSCPD_PPC_REQ_DAT0, 14U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_tick(engine, 14U + config.timeout_ms,
        record_completion, &completion_log) == 1U);
    CHECK(completion_log.last.status == MSCPD_TRANSFER_TIMED_OUT);
    CHECK(mscpd_transfer_buffer_unregister(engine, newer_buffer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
}

static void test_receive_actual_payload_bounds(void)
{
    /* ignoring XCT_LEN does not remove payload/LP/token bounds. */
    for (unsigned int mode = 0U; mode < 5U; ++mode) {
        struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
        struct mscpd_transfer_engine *engine = NULL;
        struct mscpd_transfer_buffer_handle buffer;
        struct mscpd_transfer_handle transfer;
        struct mscpd_transfer_packet request;
        struct mscpd_transfer_completion completion;
        struct mscpd_scs_block_descriptor descriptor;
        uint8_t destination[1600], source[1600], segment[1600];
        uint32_t count = mode == 1U ? 100U : mode == 2U ? 101U
            : mode == 4U ? 1427U : 10U;
        uint32_t requested = mode == 4U ? 1600U : 100U;
        uint8_t opcode = mode == 0U ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        bool duplicate;
        size_t size;

        memset(destination, 0xa5, sizeof(destination));
        fill_pattern(source, sizeof(source), 17U);
        CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_buffer_register(engine, 7U, destination,
            sizeof(destination), MSCPD_TRANSFER_BUFFER_WRITE, &buffer)
            == MSCPD_TRANSFER_OK);
        CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
            UINT32_C(0x91001), buffer, 0U, UINT32_C(0xdeadbeef), 100U,
            requested, MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
            == MSCPD_TRANSFER_OK);
        descriptor_for_receive(&descriptor, UINT32_MAX, 0U, buffer.name,
            UINT32_C(0x91001));
        if (mode == 3U) { descriptor.send_name ^= 1U; }
        size = encode_data_segment(segment, sizeof(segment), &descriptor, source, count);
        CHECK(mscpd_transfer_receive_segment(engine, 7U, opcode,
            (struct mscpd_span){segment, size}, 2U, &duplicate, &completion)
            == MSCPD_TRANSFER_PROTOCOL);
        CHECK(!duplicate && completion.status == MSCPD_TRANSFER_FAILED_PROTOCOL);
        CHECK(completion.transferred == 0U && mscpd_transfer_active(engine) == 0U);
        for (size_t i = 0U; i < sizeof(destination); ++i) {
            CHECK(destination[i] == 0xa5U);
        }
        CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
        mscpd_transfer_engine_destroy(engine);
    }
}

static void test_transfer_limits_and_maximum(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_buffer_handle extra;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet packet;
    struct completion_log completion_log;
    uint8_t final_message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    uint8_t *bytes;
    size_t final_size = final_scs_message(final_message);

    bytes = malloc(MSCPD_TRANSFER_BYTES_HARD_MAX + 1U);
    CHECK(bytes != NULL);
    if (bytes == NULL) {
        return;
    }
    memset(&completion_log, 0, sizeof(completion_log));
    CHECK(config.timeout_ms == MSCPD_TRANSFER_WATCHDOG_MS);
    config.maximum_buffers = 1U;
    config.maximum_transfers = 1U;
    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 9U, bytes,
        MSCPD_TRANSFER_BYTES_HARD_MAX + 1U, MSCPD_TRANSFER_BUFFER_READ,
        &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 9U, bytes, 1U,
        MSCPD_TRANSFER_BUFFER_READ, &extra) == MSCPD_TRANSFER_CAPACITY);
    CHECK(mscpd_transfer_start_send_with_message(engine, 9U,
        UINT32_C(0x22001), UINT32_C(0x93001), buffer, 0U,
        UINT32_C(0xdeadbeef), 0U, MSCPD_TRANSFER_BYTES_HARD_MAX,
        (struct mscpd_span){final_message, final_size}, 1U, &transfer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet)
        == MSCPD_TRANSFER_OK);
    CHECK(packet.data_length == MSCPD_TRANSFER_SEGMENT_HARD_MAX);
    CHECK(mscpd_transfer_start_send_with_message(engine, 9U,
        UINT32_C(0x22001), UINT32_C(0x93002), buffer, 0U,
        UINT32_C(0xdeadbeef), 0U, 512U,
        (struct mscpd_span){final_message, final_size}, 2U, &transfer)
        == MSCPD_TRANSFER_CAPACITY);
    CHECK(mscpd_transfer_start_send_with_message(engine, 9U,
        UINT32_C(0x22001), UINT32_C(0x93003), buffer, 0U,
        UINT32_C(0xdeadbeef), 0U, MSCPD_TRANSFER_BYTES_HARD_MAX + 1U,
        (struct mscpd_span){final_message, final_size}, 3U, &transfer)
        == MSCPD_TRANSFER_RANGE);
    CHECK(mscpd_transfer_cancel_connection(engine, 9U, record_completion,
        &completion_log) == 1U);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
    free(bytes);
}

static void test_transfer_cancel_one(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet packet;
    struct mscpd_transfer_completion completion;
    uint8_t bytes[512];
    uint8_t final_message[MSCPD_TRANSFER_MESSAGE_HARD_MAX];
    size_t final_size = final_scs_message(final_message);

    fill_pattern(bytes, sizeof(bytes), 19U);
    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 9U, bytes, sizeof(bytes),
        MSCPD_TRANSFER_BUFFER_READ, &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_send_with_message(engine, 9U,
        UINT32_C(0x22001), UINT32_C(0x93001), buffer, 0U,
        UINT32_C(0xdeadbeef), 0U, sizeof(bytes),
        (struct mscpd_span){final_message, final_size}, 1U, &transfer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_cancel(engine, transfer, &completion)
        == MSCPD_TRANSFER_OK);
    CHECK(completion.status == MSCPD_TRANSFER_CANCELLED
        && completion.transferred == 0U);
    CHECK(mscpd_transfer_active(engine) == 0U);
    CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet)
        == MSCPD_TRANSFER_BAD_STATE);
    CHECK(mscpd_transfer_cancel(engine, transfer, &completion)
        == MSCPD_TRANSFER_BAD_STATE);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
}

struct target_flow {
    struct mscpd_scs_session *session;
    struct mscpd_scs_handle connection;
    struct mscpd_mscp_host_handle host;
    struct action_log scs;
    struct mscpd_mscp_action last;
    unsigned int counts[MSCPD_MSCP_ACTION_FATAL + 1U];
    uint64_t now;
};

static void record_target_flow(void *context, const struct mscpd_mscp_action *action)
{
    struct target_flow *flow = context;

    flow->last = *action;
    ++flow->counts[action->type];
    if (action->type == MSCPD_MSCP_ACTION_SEND_END) {
        CHECK(mscpd_scs_session_reply_application(flow->session, flow->connection,
            (struct mscpd_span){action->message, action->message_size},
            flow->now, record_scs, &flow->scs) == MSCPD_SCS_SESSION_OK);
    }
}

static void target_flow_command(struct target_flow *flow,
    struct mscpd_mscp_target *target, uint8_t opcode, uint32_t reference,
    uint32_t argument)
{
    struct mscpd_scs_connection_info info;
    uint8_t raw[36] = {0};
    uint8_t wire[MSCPD_SCS_WIRE_HARD_MAX];
    struct mscpd_mut_span bytes = {raw, sizeof(raw)};
    size_t size;

    ++flow->now;
    CHECK(mscpd_wire_write_le32(bytes, 0U, reference) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le16(bytes, 4U, 0x4001U) == MSCPD_WIRE_OK);
    raw[8] = opcode;
    CHECK(mscpd_wire_write_le32(bytes, 12U, argument) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_session_connection_info(flow->session, flow->connection, &info));
    if (opcode == 0x21U) {
        CHECK(mscpd_wire_write_le32(bytes, 20U, 0x12345678U) == MSCPD_WIRE_OK);
        CHECK(mscpd_wire_write_le32(bytes, 24U, info.local_connection) == MSCPD_WIRE_OK);
    }
    size = encode_application(wire, sizeof(wire), info.local_connection,
        info.remote_connection, 1U, raw, sizeof(raw));
    CHECK(mscpd_scs_session_receive(flow->session, 7U,
        (struct mscpd_span){wire, size}, flow->now, record_scs, &flow->scs)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_mscp_target_receive_host(target, flow->host,
        (struct mscpd_span){raw, sizeof(raw)}, record_target_flow, flow)
        == MSCPD_MSCP_TARGET_OK);
}

/* real SCS credit accounting, target, and segmented transfer.
 * ABORT/GTCMD before the first fragment, between fragments, and between the
 * final LP and ACK. */
static void test_abort_after_scs_handoff(void)
{
    const uint8_t id[6] = {0xdfU, 4U, 0U, 0U, 0U, 0U};
    const uint8_t connect_data[4] = {'V', '5', '.', '0'};
    struct mscpd_scs_session_config scs_config = mscpd_scs_target_ro_config(id);
    struct mscpd_mscp_target_config target_config = mscpd_mscp_target_ro_config(id, 223U, 7U);
    struct mscpd_transfer_config transfer_config = mscpd_transfer_target_ro_config();
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_transfer_engine *engine = NULL;
    struct target_flow flow = {0};
    struct mscpd_scs_connection_info info;
    struct mscpd_mscp_request_info request_info;
    struct mscpd_mscp_request_handle request;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_completion completion;
    struct mscpd_storage_result storage = {MSCPD_STORAGE_OK, 2048U, 0};
    uint8_t data[2048] = {0};
    uint8_t final[MSCPD_SCS_WIRE_HARD_MAX];
    size_t final_size = 0U;
    uint32_t sequence = 100U;
    uint32_t progress = UINT32_MAX;
    unsigned int stage;

    flow.now = 103U;
    CHECK(mscpd_scs_session_create(&scs_config, &flow.session) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(flow.session, 7U, 100U) == MSCPD_SCS_SESSION_OK);
    flow.connection = open_service(flow.session, &scs_config, scs_config.disk.process,
        connect_data, sizeof(connect_data), 0xf3000006U, 10U, 2U, 101U, &flow.scs);
    CHECK(mscpd_mscp_target_create(&target_config, &target) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, 1U, &flow.host)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_transfer_engine_create(&transfer_config, &engine) == MSCPD_TRANSFER_OK);
    target_flow_command(&flow, target, 0x04U, 1U, 0U);
    target_flow_command(&flow, target, 0x09U, 2U, 0U);
    target_flow_command(&flow, target, 0x21U, 3U, sizeof(data));
    request = flow.last.request;
    CHECK(mscpd_mscp_target_storage_complete(target, request, &storage,
        record_target_flow, &flow) == MSCPD_MSCP_TARGET_OK);
    CHECK(flow.last.type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(mscpd_scs_session_prepare_reply_application(flow.session, flow.connection,
        (struct mscpd_span){flow.last.message, flow.last.message_size}, flow.now,
        (struct mscpd_mut_span){final, sizeof(final)}, &final_size) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_connection_info(flow.session, flow.connection, &info));
    CHECK(mscpd_transfer_buffer_register(engine, flow.connection.generation,
        data, sizeof(data), MSCPD_TRANSFER_BUFFER_READ, &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_send_with_message(engine, flow.connection.generation,
        info.local_connection, 0x90000001U, buffer, 0U, 0x12345678U, 0U,
        sizeof(data), (struct mscpd_span){final, final_size}, flow.now, &transfer)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_mscp_target_commit_read_end(target, request) == MSCPD_MSCP_TARGET_OK);
    for (stage = 0U; stage < 3U; ++stage) {
        unsigned int ends = flow.counts[MSCPD_MSCP_ACTION_SEND_END];
        struct mscpd_transfer_packet packet;

        target_flow_command(&flow, target, 0x01U, 10U + stage * 2U, 3U);
        CHECK(flow.counts[MSCPD_MSCP_ACTION_SEND_END] == ends + 1U);
        CHECK(flow.counts[MSCPD_MSCP_ACTION_CANCEL_TRANSFER] == 0U);
        target_flow_command(&flow, target, 0x02U, 11U + stage * 2U, 3U);
        CHECK(mscpd_wire_read_le32((struct mscpd_span){flow.last.message,
            flow.last.message_size}, 16U, &progress) == MSCPD_WIRE_OK);
        CHECK(progress == 0U);
        CHECK(mscpd_mscp_target_request_info(target, request, &request_info));
        CHECK(request_info.end_committed && !request_info.abort_requested);
        CHECK(mscpd_mscp_target_outstanding(target) == 1U);
        if (stage < 2U) {
            CHECK(mscpd_transfer_prepare_send(engine, transfer, &packet) == MSCPD_TRANSFER_OK);
            CHECK(packet.final == (stage == 1U));
            CHECK(mscpd_transfer_commit_send(engine, &packet, sequence + stage, flow.now)
                == MSCPD_TRANSFER_OK);
            if (!packet.final) {
                CHECK(mscpd_transfer_transmit_acked(engine, flow.connection.generation,
                    sequence + stage, &completion) == MSCPD_TRANSFER_BAD_STATE);
            }
        }
    }
    CHECK(mscpd_scs_session_connection_info(flow.session, flow.connection, &info));
    CHECK(info.delivered_unreleased == 0U && info.send_credit > 0U);
    CHECK(mscpd_transfer_transmit_acked(engine, flow.connection.generation,
        sequence + 1U, &completion) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_mscp_target_transfer_complete(target, request, true,
        record_target_flow, &flow) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    CHECK(flow.counts[MSCPD_MSCP_ACTION_FATAL] == 0U);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
    mscpd_mscp_target_destroy(target);
    mscpd_scs_session_destroy(flow.session);
}

struct releasing_completion {
    struct mscpd_transfer_engine *engine;
    struct mscpd_transfer_buffer_handle buffer;
    enum mscpd_transfer_completion_status expected;
    unsigned int called;
};

static void release_in_completion(void *context,
    const struct mscpd_transfer_completion *completion)
{
    struct releasing_completion *release = context;

    ++release->called;
    CHECK(completion->status == release->expected);
    CHECK(mscpd_transfer_active(release->engine) == 0U);
    CHECK(mscpd_transfer_buffer_unregister(release->engine, release->buffer)
        == MSCPD_TRANSFER_OK);
}

static void test_completion_releases_buffer_before_callback(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct releasing_completion release = {0};
    uint8_t buffer[512];

    config.maximum_buffers = 1U;
    config.maximum_transfers = 1U;
    CHECK(mscpd_transfer_engine_create(&config, &release.engine) == MSCPD_TRANSFER_OK);
    for (unsigned int i = 0U; i < 20U; ++i) {
        struct mscpd_transfer_handle transfer;
        struct mscpd_transfer_packet request;
        uint64_t now = (uint64_t)i * ((uint64_t)config.timeout_ms + 1U) + 1U;
        enum mscpd_transfer_status status = mscpd_transfer_buffer_register(
            release.engine, 7U, buffer, sizeof(buffer), MSCPD_TRANSFER_BUFFER_WRITE,
            &release.buffer);

        CHECK(status == MSCPD_TRANSFER_OK);
        if (status != MSCPD_TRANSFER_OK) {
            break;
        }
        CHECK(mscpd_transfer_start_receive(release.engine, 7U, 8U, i + 1U,
            release.buffer, 0U, 9U, 0U, sizeof(buffer), MSCPD_PPC_REQ_DAT0,
            now, &transfer, &request) == MSCPD_TRANSFER_OK);
        if (i % 2U == 0U) {
            release.expected = MSCPD_TRANSFER_TIMED_OUT;
            CHECK(mscpd_transfer_tick(release.engine, now + config.timeout_ms,
                release_in_completion, &release) == 1U);
        } else {
            release.expected = MSCPD_TRANSFER_CANCELLED;
            CHECK(mscpd_transfer_cancel_connection(release.engine, 7U,
                release_in_completion, &release) == 1U);
        }
        CHECK(release.called == i + 1U);
    }
    mscpd_transfer_engine_destroy(release.engine);
}

static void test_transfer_clock_monotonicity_and_saturation(void)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_handle rejected;
    struct mscpd_transfer_packet request;
    uint8_t bytes[32];

    CHECK(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_buffer_register(engine, 7U, bytes, sizeof(bytes),
        MSCPD_TRANSFER_BUFFER_WRITE, &buffer) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91001), buffer, 0U, UINT32_C(0xdeadbeef), 0U,
        sizeof(bytes), MSCPD_PPC_REQ_DAT0, 100U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_tick(engine, 99U, NULL, NULL) == 0U);
    CHECK(mscpd_transfer_active(engine) == 1U);
    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91002), buffer, 0U, UINT32_C(0xdeadbeef), 0U,
        sizeof(bytes), MSCPD_PPC_REQ_DAT0, 99U, &rejected, &request)
        == MSCPD_TRANSFER_INVALID);
    CHECK(mscpd_transfer_tick(engine,
        100U + (uint64_t)config.timeout_ms - 1U, NULL, NULL) == 0U);
    CHECK(mscpd_transfer_tick(engine,
        100U + (uint64_t)config.timeout_ms, NULL, NULL) == 1U);
    CHECK(mscpd_transfer_active(engine) == 0U);

    CHECK(mscpd_transfer_start_receive(engine, 7U, UINT32_C(0x21001),
        UINT32_C(0x91003), buffer, 0U, UINT32_C(0xdeadbeef), 0U,
        sizeof(bytes), MSCPD_PPC_REQ_DAT0, UINT64_MAX - 1U,
        &transfer, &request) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_tick(engine, UINT64_MAX - 1U, NULL, NULL) == 0U);
    CHECK(mscpd_transfer_tick(engine, UINT64_MAX, NULL, NULL) == 1U);
    CHECK(mscpd_transfer_active(engine) == 0U);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
}

static void test_scs_outbound_directory(void)
{
    const uint8_t id[6] = {1};
    struct mscpd_scs_session_config client_config = mscpd_scs_target_ro_config(id);
    struct mscpd_scs_session_config server_config = mscpd_scs_target_ro_config(id);
    struct mscpd_scs_session *client = NULL, *server = NULL;
    struct mscpd_scs_open_request open = {0};
    struct action_log from_client = {0}, from_server = {0};
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_directory_message query = {0}, reply;
    struct mscpd_wire_error error;
    uint8_t query_bytes[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE];

    client_config.allow_outbound = true;
    client_config.disk_enabled = false;
    server_config.initial_local_connection += 42U;
    memcpy(open.local_process, "CLUSTER CLIENT  ", 16U);
    memcpy(open.remote_process, server_config.directory.process, 16U);
    open.credit = 3;
    CHECK(mscpd_scs_session_create(&client_config, &client) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_create(&server_config, &server) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(client, 1, 0) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(server, 2, 0) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_connect(client, 1, &open, 1, record_scs, &from_client, &handle)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_receive(server, 2,
        (struct mscpd_span){from_client.sent[0], from_client.sent_size[0]},
        2, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    CHECK(from_server.sent_count == 2U);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(mscpd_scs_session_receive(client, 1,
            (struct mscpd_span){from_server.sent[i], from_server.sent_size[i]},
            3, record_scs, &from_client) == MSCPD_SCS_SESSION_OK);
    }
    CHECK(from_client.counts[MSCPD_SCS_ACTION_CONNECTED] == 1U);
    CHECK(mscpd_scs_session_connection_info(client, handle, &info));
    CHECK(info.remote_connection == server_config.initial_local_connection && info.send_credit == 1U);
    CHECK(mscpd_scs_session_receive(server, 2,
        (struct mscpd_span){from_client.sent[1], from_client.sent_size[1]},
        4, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    memcpy(query.process, server_config.disk.process, sizeof(query.process));
    CHECK(mscpd_scs_directory_encode(&query,
        (struct mscpd_mut_span){query_bytes, sizeof(query_bytes)}, &error) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_session_send_application(client, handle,
        (struct mscpd_span){query_bytes, sizeof(query_bytes)}, 5, record_scs, &from_client)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_receive(server, 2,
        (struct mscpd_span){from_client.sent[2], from_client.sent_size[2]},
        6, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_receive(client, 1,
        (struct mscpd_span){from_server.sent[2], from_server.sent_size[2]},
        7, record_scs, &from_client) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_directory_decode((struct mscpd_span){from_client.application,
        from_client.application_size}, &reply, &error) == MSCPD_WIRE_OK);
    CHECK(reply.status == MSCPD_SCS_DIRECTORY_PRESENT);

    /* A refused second connect must leave the original connection open. */
    struct mscpd_scs_handle rejected;
    memcpy(open.remote_process, "MISSING SERVICE ", 16U);
    CHECK(mscpd_scs_session_connect(client, 1, &open, 8, record_scs, &from_client, &rejected)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_receive(server, 2,
        (struct mscpd_span){from_client.sent[3], from_client.sent_size[3]},
        9, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_receive(client, 1,
        (struct mscpd_span){from_server.sent[3], from_server.sent_size[3]},
        10, record_scs, &from_client) == MSCPD_SCS_SESSION_OK);
    CHECK(!mscpd_scs_session_connection_info(client, rejected, &info));
    CHECK(mscpd_scs_session_connection_info(client, handle, &info));
    CHECK(info.state == MSCPD_SCS_CONNECTION_OPEN);

    /* The directory's credit confirmation can arrive after local close starts. */
    CHECK(mscpd_scs_session_release_application(client, handle, 11, record_scs, &from_client)
        == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_disconnect(client, handle, 0, 12, record_scs, &from_client)
        == MSCPD_SCS_SESSION_OK);
    for (size_t i = 4; i < 6; ++i) {
        CHECK(mscpd_scs_session_receive(server, 2,
            (struct mscpd_span){from_client.sent[i], from_client.sent_size[i]},
            13, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    }
    CHECK(from_server.sent_count == 7U);
    for (size_t i = 4; i < 7; ++i) {
        CHECK(mscpd_scs_session_receive(client, 1,
            (struct mscpd_span){from_server.sent[i], from_server.sent_size[i]},
            14, record_scs, &from_client) == MSCPD_SCS_SESSION_OK);
    }
    CHECK(from_client.sent_count == 7U);
    CHECK(mscpd_scs_session_receive(server, 2,
        (struct mscpd_span){from_client.sent[6], from_client.sent_size[6]},
        15, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
    CHECK(!mscpd_scs_session_connection_info(client, handle, &info));
    CHECK(from_client.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 0U);
    CHECK(from_server.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 0U);
    mscpd_scs_session_destroy(client);
    mscpd_scs_session_destroy(server);
}

struct cluster_negotiation {
    uint8_t expected[16];
    uint8_t reply[16];
    uint16_t refusal;
    unsigned int calls;
};

static uint16_t negotiate_test_cluster(void *context, const uint8_t process[16],
    const uint8_t data[16], uint8_t reply[16])
{
    struct cluster_negotiation *negotiation = context;
    ++negotiation->calls;
    CHECK(memcmp(process, "VMS$VAXcluster  ", 16U) == 0);
    CHECK(memcmp(data, negotiation->expected, 16U) == 0);
    memcpy(reply, negotiation->reply, 16U);
    return negotiation->refusal;
}

static void test_cluster_listener(void)
{
    struct mscpd_scs_session_config client_config = mscpd_scs_target_ro_config(NULL);
    struct mscpd_scs_session_config server_config = mscpd_scs_target_ro_config(NULL);
    struct mscpd_scs_session *client = NULL, *server = NULL;
    struct cluster_negotiation negotiation = {
        {1, 27, 1, 3, 2, 0, 1, 0, 1, 0, 1, 8, 0, 0, 6, 0},
        {0, 30, 1, 25, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0, 6, 0}, 0, 0
    };
    struct mscpd_scs_open_request open = {0};
    struct mscpd_scs_handle handle;
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_control reject;
    struct mscpd_wire_error error;
    struct action_log from_client = {0}, from_server = {0};

    server_config.disk_enabled = false;
    server_config.initial_local_connection += 42U;
    CHECK(!mscpd_scs_session_config_valid(&server_config));
    CHECK(!mscpd_scs_session_config_enable_cluster(&server_config, 0, 0, negotiation.reply,
        negotiate_test_cluster, &negotiation));
    CHECK(mscpd_scs_session_config_enable_cluster(&server_config, 32, 0, negotiation.reply,
        negotiate_test_cluster, &negotiation));
    CHECK(mscpd_scs_session_config_valid(&server_config));
    CHECK(mscpd_scs_session_create(&server_config, &server) == MSCPD_SCS_SESSION_OK);
    client_config.allow_outbound = true;
    CHECK(mscpd_scs_session_create(&client_config, &client) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(client, 1, 0) == MSCPD_SCS_SESSION_OK);
    CHECK(mscpd_scs_session_channel_open(server, 7, 0) == MSCPD_SCS_SESSION_OK);
    memcpy(open.local_process, server_config.cluster.process, 16U);
    memcpy(open.remote_process, open.local_process, 16U);
    memcpy(open.data, negotiation.expected, 16U);
    open.credit = 10;
    for (unsigned int attempt = 0; attempt < 2; ++attempt) {
        negotiation.refusal = attempt == 0U ? UINT16_C(0x8004) : 0U;
        memset(&from_client, 0, sizeof(from_client));
        memset(&from_server, 0, sizeof(from_server));
        CHECK(mscpd_scs_session_connect(client, 1, &open, 10U * attempt + 1U,
            record_scs, &from_client, &handle) == MSCPD_SCS_SESSION_OK);
        CHECK(mscpd_scs_session_receive(server, 7,
            (struct mscpd_span){from_client.sent[0], from_client.sent_size[0]},
            10U * attempt + 2U, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
        CHECK(from_server.sent_count == 2U);
        if (attempt == 0U) {
            CHECK(mscpd_scs_decode_control((struct mscpd_span){from_server.sent[1], from_server.sent_size[1]},
                &reject, &error) == MSCPD_WIRE_OK);
            CHECK(reject.common.type == MSCPD_SCS_REJ_REQ && reject.status == negotiation.refusal);
        }
        for (size_t i = 0; i < from_server.sent_count; ++i) {
            CHECK(mscpd_scs_session_receive(client, 1,
                (struct mscpd_span){from_server.sent[i], from_server.sent_size[i]},
                10U * attempt + 3U, record_scs, &from_client) == MSCPD_SCS_SESSION_OK);
        }
        CHECK(from_client.sent_count == 2U);
        if (!attempt) CHECK(from_client.disconnect_reason == negotiation.refusal);
        CHECK(mscpd_scs_session_receive(server, 7,
            (struct mscpd_span){from_client.sent[1], from_client.sent_size[1]},
            10U * attempt + 4U, record_scs, &from_server) == MSCPD_SCS_SESSION_OK);
        CHECK(from_server.counts[MSCPD_SCS_ACTION_CONNECTED] == attempt);
        CHECK(from_client.counts[MSCPD_SCS_ACTION_CONNECTED] == attempt);
        CHECK(mscpd_scs_session_connection_info(client, handle, &info) == (attempt == 1U));
        CHECK(from_server.counts[MSCPD_SCS_ACTION_CLOSE_CHANNEL] == 0U);
        CHECK(from_server.counts[MSCPD_SCS_ACTION_DISCONNECTED] == 0U);
    }
    CHECK(negotiation.calls == 2U);
    CHECK(from_server.last_service == MSCPD_SCS_SERVICE_CLUSTER);
    CHECK(memcmp(from_server.peer_data, negotiation.expected, 16U) == 0);
    CHECK(memcmp(from_client.peer_data, negotiation.reply, 16U) == 0);
    CHECK(info.send_credit == 32U && info.peer_credit_available == 10U);
    struct action_log directory = {0};
    struct mscpd_scs_handle dir_handle = open_service(server, &server_config, server_config.directory.process,
        NULL, 0U, UINT32_C(0x00024001), 3U, 0U, 20U, &directory);
    struct mscpd_scs_connection_info dir_info;
    struct mscpd_scs_directory_message query = {0}, answer;
    struct mscpd_scs_message response;
    uint8_t query_data[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE], wire[MSCPD_SCS_WIRE_HARD_MAX];
    CHECK(mscpd_scs_session_connection_info(server, dir_handle, &dir_info));
    memcpy(query.process, open.remote_process, sizeof(query.process));
    CHECK(mscpd_scs_directory_encode(&query, (struct mscpd_mut_span){query_data, sizeof(query_data)},
        &error) == MSCPD_WIRE_OK);
    size_t wire_size = encode_application(wire, sizeof(wire), dir_info.local_connection,
        dir_info.remote_connection, 0U, query_data, sizeof(query_data));
    size_t before = directory.sent_count;
    CHECK(mscpd_scs_session_receive(server, 7, (struct mscpd_span){wire, wire_size}, 24,
        record_scs, &directory) == MSCPD_SCS_SESSION_OK);
    CHECK(directory.sent_count == before + 1U);
    CHECK(mscpd_scs_decode_message((struct mscpd_span){directory.sent[before], directory.sent_size[before]},
        &response, &error) == MSCPD_WIRE_OK);
    CHECK(mscpd_scs_directory_decode(response.body, &answer, &error) == MSCPD_WIRE_OK);
    CHECK(answer.status == MSCPD_SCS_DIRECTORY_PRESENT);
    CHECK(memcmp(answer.information, negotiation.reply, sizeof(answer.information)) == 0);
    mscpd_scs_session_destroy(client);
    mscpd_scs_session_destroy(server);
}

int main(void)
{
    test_cluster_listener();
    test_scs_outbound_directory();
    test_control_codecs();
    test_scs_disk_credit_and_stale_connection();
    test_scs_peer_disconnect();
    test_scs_disconnect_timeouts();
    test_scs_messages_during_disconnect();
    test_scs_tape_listener();
    test_scs_dup_listener();
    test_scs_directory_reject_and_timeout();
    test_scs_clock_monotonicity_and_saturation();
    test_scs_reply_application();
    test_packet_initialization();
    test_send_transfer_segmentation_and_ack();
    test_receive_transfer_duplicates_gaps_zero_and_stale(0U);
    test_receive_transfer_duplicates_gaps_zero_and_stale(1U);
    test_receive_transfer_duplicates_gaps_zero_and_stale(2U);
    test_receive_actual_payload_bounds();
    test_transfer_limits_and_maximum();
    test_transfer_cancel_one();
    test_abort_after_scs_handoff();
    test_completion_releases_buffer_before_callback();
    test_transfer_clock_monotonicity_and_saturation();
    (void)printf("scs/transfer: %u checks, %u failures\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
