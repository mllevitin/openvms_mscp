/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/scs/session.h"
#include "mscpd/mscp/limits.h"

#include "mscpd/wire/scs.h"

#include <stdlib.h>
#include <string.h>

struct connection {
    bool used;
    uint32_t generation;
    enum mscpd_scs_connection_state state;
    enum mscpd_scs_service service;
    uint32_t local_connection;
    uint32_t remote_connection;
    uint16_t send_credit;
    uint16_t peer_credit_available;
    uint16_t minimum_credit;
    uint16_t delivered_unreleased;
    uint16_t credit_confirmation_pending;
    uint64_t deadline_ms;
    uint8_t local_process[16];
    uint8_t remote_process[16];
    uint8_t remote_connect_data[16];
    /* DISCONNECTED was emitted when the host asked to close. */
    bool disconnect_emitted;
    uint16_t disconnect_reason;
};

struct mscpd_scs_session {
    struct mscpd_scs_session_config config;
    bool channel_open;
    uint32_t channel_generation;
    uint32_t next_local_connection;
    uint64_t last_now_ms;
    struct connection connections[MSCPD_SCS_CONNECTION_HARD_MAX];
};

/*
 * The literals use C string syntax for readability only. They are copied to
 * the wire as fixed-width fields without the terminating NUL.
 */
static const char directory_process_name[] = "SCS$DIRECTORY   ";
static const uint8_t cluster_process_name[16] = "VMS$VAXcluster  ";
static const char disk_process_name[] = "MSCP$DISK       ";
static const char tape_process_name[] = "MSCP$TAPE       ";
static const char dup_process_name[] = "MSCP$DUP        ";
static const char disk_connect_data_prefix[] = "V5.0";
static const char tape_connect_data_prefix[] = "V5.2";

_Static_assert(sizeof(directory_process_name) - 1U
    == MSCPD_SCS_PROCESS_NAME_SIZE, "invalid SCS directory process name");
_Static_assert(sizeof(disk_process_name) - 1U
    == MSCPD_SCS_PROCESS_NAME_SIZE, "invalid MSCP disk process name");
_Static_assert(sizeof(tape_process_name) - 1U
    == MSCPD_SCS_PROCESS_NAME_SIZE, "invalid TMSCP tape process name");
_Static_assert(sizeof(disk_connect_data_prefix) - 1U == 4U,
    "invalid MSCP disk connection-data prefix");
_Static_assert(sizeof(tape_connect_data_prefix) - 1U == 4U,
    "invalid TMSCP tape connection-data prefix");

static uint64_t deadline_after(uint64_t now_ms, uint32_t interval_ms)
{
    if (UINT64_MAX - now_ms < interval_ms) {
        return UINT64_MAX;
    }
    return now_ms + interval_ms;
}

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

struct mscpd_scs_session_config mscpd_scs_target_ro_config(
    const uint8_t local_system_id[6]
)
{
    struct mscpd_scs_session_config config;

    memset(&config, 0, sizeof(config));
    config.maximum_connections = MSCPD_SCS_CONNECTION_HARD_MAX;
    config.maximum_credit = MSCPD_SCS_CREDIT_DEFAULT_MAX;
    config.maximum_message = MSCPD_SCS_MESSAGE_HARD_MAX;
    config.handshake_timeout_ms = MSCPD_SCS_CONTROL_WATCHDOG_MS;
    config.initial_local_connection = UINT32_C(0x00010001);

    config.directory.service = MSCPD_SCS_SERVICE_DIRECTORY;
    memcpy(config.directory.process, directory_process_name,
        sizeof(config.directory.process));
    config.directory.initial_credit = 1U;
    config.directory.minimum_credit = 0U;

    config.disk.service = MSCPD_SCS_SERVICE_MSCP_DISK;
    memcpy(config.disk.process, disk_process_name, sizeof(config.disk.process));
    config.disk.initial_credit = MSCPD_MSCP_CREDITS_DEFAULT;
    config.disk.minimum_credit = 1U;
    memcpy(config.disk.required_connection_data, disk_connect_data_prefix,
        sizeof(disk_connect_data_prefix) - 1U);
    config.disk.required_connection_data_size =
        (uint8_t)(sizeof(disk_connect_data_prefix) - 1U);
    if (local_system_id != NULL) {
        memcpy(config.disk.response_connection_data + 8U, local_system_id, 6U);
    }
    config.disk.response_connection_data[14] = 4U;
    config.disk.response_connection_data[15] = 1U;
    config.disk_enabled = true;
    return config;
}

bool mscpd_scs_session_config_enable_tape(
    struct mscpd_scs_session_config *config
)
{
    if (config == NULL) {
        return false;
    }
    config->tape.service = MSCPD_SCS_SERVICE_TMSCP_TAPE;
    memcpy(config->tape.process, tape_process_name,
        sizeof(config->tape.process));
    config->tape.initial_credit = 30U;
    config->tape.minimum_credit = 1U;
    memcpy(config->tape.required_connection_data,
        tape_connect_data_prefix, sizeof(tape_connect_data_prefix) - 1U);
    config->tape.required_connection_data_size =
        (uint8_t)(sizeof(tape_connect_data_prefix) - 1U);
    /* VMS 7.3 TMSCP returns VERSION=0 and CF_MLTHS=0x0004 as the
     * four-byte ACCEPT connection data at TSRV$W_VERSION. */
    config->tape.response_connection_data[2] = 4U;
    config->tape_enabled = true;
    return true;
}

bool mscpd_scs_session_config_enable_dup(
    struct mscpd_scs_session_config *config
)
{
    if (config == NULL) {
        return false;
    }
    /* VMS SET HOST/HSC offers credit 20, minimum 3, and sixteen spaces of
     * connection data; DUP runs one command at a time. */
    config->dup.service = MSCPD_SCS_SERVICE_DUP;
    memcpy(config->dup.process, dup_process_name, sizeof(config->dup.process));
    config->dup.initial_credit = 4U;
    config->dup.minimum_credit = 1U;
    config->dup_enabled = true;
    return true;
}

bool mscpd_scs_session_config_enable_cluster(struct mscpd_scs_session_config *config,
    uint16_t initial_credit, uint16_t minimum_credit, const uint8_t information[16],
    mscpd_scs_negotiate_fn negotiate, void *context)
{
    if (config == NULL || information == NULL || negotiate == NULL || initial_credit == 0U
        || initial_credit > config->maximum_credit || minimum_credit > config->maximum_credit) {
        return false;
    }
    config->cluster.service = MSCPD_SCS_SERVICE_CLUSTER;
    memcpy(config->cluster.process, cluster_process_name, sizeof(cluster_process_name));
    config->cluster.initial_credit = initial_credit;
    config->cluster.minimum_credit = minimum_credit;
    memcpy(config->cluster_information, information, sizeof(config->cluster_information));
    config->negotiate_cluster = negotiate;
    config->cluster_context = context;
    return true;
}

bool mscpd_scs_session_config_disable_disk(
    struct mscpd_scs_session_config *config
)
{
    if (config == NULL) {
        return false;
    }
    config->disk_enabled = false;
    return true;
}

static bool listener_valid(
    const struct mscpd_scs_listener_config *listener,
    enum mscpd_scs_service expected_service,
    uint16_t maximum_credit
)
{
    return listener->service == expected_service
        && !all_zero(listener->process, sizeof(listener->process))
        && listener->initial_credit > 0U
        && listener->initial_credit <= maximum_credit
        && listener->minimum_credit <= maximum_credit
        && listener->required_connection_data_size
            <= sizeof(listener->required_connection_data);
}

bool mscpd_scs_session_config_valid(const struct mscpd_scs_session_config *config)
{
    return config != NULL
        && config->maximum_connections >= 2U
        && config->maximum_connections <= MSCPD_SCS_CONNECTION_HARD_MAX
        && config->maximum_credit > 0U
        && config->maximum_credit <= MSCPD_SCS_CREDIT_HARD_MAX
        && config->maximum_message >= MSCPD_SCS_HEADER_SIZE
        && config->maximum_message <= MSCPD_SCS_MESSAGE_HARD_MAX
        && config->handshake_timeout_ms > 0U
        && config->initial_local_connection != 0U
        && listener_valid(&config->directory, MSCPD_SCS_SERVICE_DIRECTORY,
            config->maximum_credit)
        && (config->disk_enabled
            || config->tape_enabled || config->allow_outbound || config->negotiate_cluster != NULL)
        && (config->negotiate_cluster == NULL
            || (listener_valid(&config->cluster, MSCPD_SCS_SERVICE_CLUSTER, config->maximum_credit)
                && memcmp(config->cluster.process, cluster_process_name, sizeof(cluster_process_name)) == 0
                && memcmp(config->directory.process, cluster_process_name, sizeof(cluster_process_name)) != 0
                && (!config->disk_enabled || memcmp(config->disk.process, cluster_process_name, 16U) != 0)
                && (!config->tape_enabled || memcmp(config->tape.process, cluster_process_name, 16U) != 0)
                && (!config->dup_enabled || memcmp(config->dup.process, cluster_process_name, 16U) != 0)))
        && (!config->disk_enabled
            || listener_valid(&config->disk, MSCPD_SCS_SERVICE_MSCP_DISK,
                config->maximum_credit))
        && (!config->tape_enabled
            || listener_valid(&config->tape,
                MSCPD_SCS_SERVICE_TMSCP_TAPE, config->maximum_credit))
        && (!config->dup_enabled
            || listener_valid(&config->dup, MSCPD_SCS_SERVICE_DUP,
                config->maximum_credit))
        && (!config->disk_enabled
            || memcmp(config->directory.process, config->disk.process,
                MSCPD_SCS_PROCESS_NAME_SIZE) != 0)
        && (!config->tape_enabled
            || (memcmp(config->directory.process, config->tape.process,
                    MSCPD_SCS_PROCESS_NAME_SIZE) != 0
                && (!config->disk_enabled
                    || memcmp(config->disk.process, config->tape.process,
                        MSCPD_SCS_PROCESS_NAME_SIZE) != 0)));
}

enum mscpd_scs_session_status mscpd_scs_session_create(
    const struct mscpd_scs_session_config *config,
    struct mscpd_scs_session **result
)
{
    struct mscpd_scs_session *session;

    if (result == NULL || !mscpd_scs_session_config_valid(config)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    *result = NULL;
    session = calloc(1U, sizeof(*session));
    if (session == NULL) {
        return MSCPD_SCS_SESSION_CAPACITY;
    }
    session->config = *config;
    session->next_local_connection = config->initial_local_connection;
    *result = session;
    return MSCPD_SCS_SESSION_OK;
}

void mscpd_scs_session_destroy(struct mscpd_scs_session *session)
{
    if (session != NULL) {
        memset(session, 0, sizeof(*session));
        free(session);
    }
}

static bool advance_time(struct mscpd_scs_session *session, uint64_t now_ms)
{
    if (now_ms < session->last_now_ms) {
        return false;
    }
    session->last_now_ms = now_ms;
    return true;
}

static void emit(
    const struct connection *connection,
    size_t slot,
    enum mscpd_scs_action_type type,
    enum mscpd_scs_session_status status,
    struct mscpd_span bytes,
    mscpd_scs_action_fn function,
    void *context
)
{
    struct mscpd_scs_action action;

    if (function == NULL) {
        return;
    }
    memset(&action, 0, sizeof(action));
    action.type = type;
    action.service = MSCPD_SCS_SERVICE_NONE;
    action.status = status;
    action.bytes = bytes;
    if (connection != NULL) {
        action.service = connection->service;
        action.handle.slot = (uint32_t)slot;
        action.handle.generation = connection->generation;
        action.local_connection = connection->local_connection;
        action.remote_connection = connection->remote_connection;
        if (type == MSCPD_SCS_ACTION_DISCONNECTED)
            action.disconnect_reason = connection->disconnect_reason;
    }
    function(context, &action);
}

static void emit_directory_present(
    const struct connection *connection,
    size_t slot,
    enum mscpd_scs_service service,
    mscpd_scs_action_fn function,
    void *context
)
{
    struct mscpd_scs_action action;

    if (function == NULL) {
        return;
    }
    memset(&action, 0, sizeof(action));
    action.type = MSCPD_SCS_ACTION_DIRECTORY_PRESENT;
    action.service = service;
    action.status = MSCPD_SCS_SESSION_OK;
    action.handle.slot = (uint32_t)slot;
    action.handle.generation = connection->generation;
    action.local_connection = connection->local_connection;
    action.remote_connection = connection->remote_connection;
    function(context, &action);
}

static void invalidate_connection(
    struct connection *connection,
    size_t slot,
    enum mscpd_scs_session_status status,
    mscpd_scs_action_fn action,
    void *context
)
{
    if (!connection->used) {
        return;
    }
    if (!connection->disconnect_emitted) {
        emit(connection, slot, MSCPD_SCS_ACTION_DISCONNECTED, status,
            (struct mscpd_span){NULL, 0U}, action, context);
    }
    connection->used = false;
    connection->state = MSCPD_SCS_CONNECTION_FREE;
    ++connection->generation;
    if (connection->generation == 0U) {
        ++connection->generation;
    }
}

static void invalidate_all(
    struct mscpd_scs_session *session,
    enum mscpd_scs_session_status status,
    mscpd_scs_action_fn action,
    void *context
)
{
    size_t index;

    for (index = 0U; index < session->config.maximum_connections; ++index) {
        invalidate_connection(&session->connections[index], index, status,
            action, context);
    }
}

enum mscpd_scs_session_status mscpd_scs_session_channel_open(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    uint64_t now_ms
)
{
    if (session == NULL || channel_generation == 0U
        || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    invalidate_all(session, MSCPD_SCS_SESSION_BAD_STATE, NULL, NULL);
    session->channel_open = true;
    session->channel_generation = channel_generation;
    return MSCPD_SCS_SESSION_OK;
}

void mscpd_scs_session_channel_closed(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    if (session == NULL || !session->channel_open
        || channel_generation != session->channel_generation) {
        return;
    }
    invalidate_all(session, MSCPD_SCS_SESSION_BAD_STATE, action, action_context);
    session->channel_open = false;
}

static enum mscpd_scs_session_status protocol_failure(
    struct mscpd_scs_session *session,
    mscpd_scs_action_fn action,
    void *context
)
{
    invalidate_all(session, MSCPD_SCS_SESSION_PROTOCOL, action, context);
    session->channel_open = false;
    emit(NULL, 0U, MSCPD_SCS_ACTION_CLOSE_CHANNEL, MSCPD_SCS_SESSION_PROTOCOL,
        (struct mscpd_span){NULL, 0U}, action, context);
    return MSCPD_SCS_SESSION_PROTOCOL;
}

static const struct mscpd_scs_listener_config *find_listener(
    const struct mscpd_scs_session *session,
    const uint8_t process[16]
)
{
    if (memcmp(process, session->config.directory.process, 16U) == 0) {
        return &session->config.directory;
    }
    if (session->config.disk_enabled
        && memcmp(process, session->config.disk.process, 16U) == 0) {
        return &session->config.disk;
    }
    if (session->config.tape_enabled
        && memcmp(process, session->config.tape.process, 16U) == 0) {
        return &session->config.tape;
    }
    if (session->config.dup_enabled
        && memcmp(process, session->config.dup.process, 16U) == 0) {
        return &session->config.dup;
    }
    if (session->config.negotiate_cluster != NULL && memcmp(process, cluster_process_name, 16U) == 0) {
        return &session->config.cluster;
    }
    return NULL;
}

static struct connection *allocate_connection(
    struct mscpd_scs_session *session,
    size_t *slot
)
{
    size_t index;

    for (index = 0U; index < session->config.maximum_connections; ++index) {
        struct connection *connection = &session->connections[index];

        if (!connection->used) {
            uint32_t generation = connection->generation + 1U;

            if (generation == 0U) {
                generation = 1U;
            }
            memset(connection, 0, sizeof(*connection));
            connection->used = true;
            connection->generation = generation;
            connection->local_connection = session->next_local_connection++;
            if (session->next_local_connection == 0U) {
                ++session->next_local_connection;
            }
            *slot = index;
            return connection;
        }
    }
    return NULL;
}

static struct connection *find_connection(
    struct mscpd_scs_session *session,
    uint32_t local_connection,
    uint32_t remote_connection,
    size_t *slot
)
{
    size_t index;

    for (index = 0U; index < session->config.maximum_connections; ++index) {
        struct connection *connection = &session->connections[index];

        if (connection->used
            && connection->local_connection == local_connection
            && connection->remote_connection == remote_connection) {
            *slot = index;
            return connection;
        }
    }
    return NULL;
}

static struct connection *connection_from_handle(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    size_t *slot
)
{
    struct connection *connection;

    if (handle.slot >= session->config.maximum_connections) {
        return NULL;
    }
    connection = &session->connections[handle.slot];
    if (!connection->used || connection->generation != handle.generation) {
        return NULL;
    }
    *slot = handle.slot;
    return connection;
}

static void common_message(
    struct mscpd_scs_message *message,
    uint16_t type,
    uint16_t length,
    uint16_t credit,
    uint32_t destination,
    uint32_t source
)
{
    memset(message, 0, sizeof(*message));
    message->length = length;
    message->ppd_type = 4U;
    message->type = type;
    message->credit = credit;
    message->destination_connection = destination;
    message->source_connection = source;
}

static void send_control(
    const struct connection *connection,
    size_t slot,
    uint16_t type,
    uint16_t credit,
    uint16_t minimum_credit,
    uint16_t status,
    uint32_t destination,
    uint32_t source,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_CONTROL_MAX_SIZE];
    uint16_t length;
    size_t wire_size;

    switch (type) {
    case MSCPD_SCS_CON_RSP:
        length = 22U;
        break;
    case MSCPD_SCS_ACCP_RSP:
    case MSCPD_SCS_REJ_REQ:
    case MSCPD_SCS_DISC_REQ:
        length = 18U;
        break;
    default:
        length = 14U;
        break;
    }
    memset(&control, 0, sizeof(control));
    common_message(&control.common, type, length, credit, destination, source);
    control.minimum_credit = minimum_credit;
    control.status = status;
    wire_size = (size_t)length + 2U;
    if (mscpd_scs_encode_control(&control,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error) == MSCPD_WIRE_OK) {
        emit(connection, slot, MSCPD_SCS_ACTION_SEND, MSCPD_SCS_SESSION_OK,
            (struct mscpd_span){bytes, wire_size}, action, context);
    }
}

static void send_connect_response(
    const struct mscpd_scs_connect *request,
    uint16_t status,
    mscpd_scs_action_fn action,
    void *context
)
{
    send_control(NULL, 0U, MSCPD_SCS_CON_RSP, 0U, 0U, status,
        request->common.source_connection,
        request->common.destination_connection, action, context);
}

static void send_accept_request(
    const struct mscpd_scs_listener_config *listener,
    const struct mscpd_scs_connect *request,
    const uint8_t response_data[16],
    const struct connection *connection,
    size_t slot,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_connect accept;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];

    memset(&accept, 0, sizeof(accept));
    common_message(&accept.common, MSCPD_SCS_ACCP_REQ, 66U,
        listener->initial_credit, connection->remote_connection,
        connection->local_connection);
    accept.minimum_credit = listener->minimum_credit;
    accept.status = 0U;
    memcpy(accept.destination_process, request->source_process, 16U);
    memcpy(accept.source_process, listener->process, 16U);
    memcpy(accept.connection_data, response_data, sizeof(accept.connection_data));
    if (mscpd_scs_encode_connect(&accept,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error) == MSCPD_WIRE_OK) {
        emit(connection, slot, MSCPD_SCS_ACTION_SEND, MSCPD_SCS_SESSION_OK,
            (struct mscpd_span){bytes, sizeof(bytes)}, action, context);
    }
}

static enum mscpd_scs_session_status receive_connect(
    struct mscpd_scs_session *session,
    struct mscpd_span input,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_connect request;
    struct mscpd_wire_error error;
    const struct mscpd_scs_listener_config *listener;
    struct connection *connection;
    size_t slot;

    if (mscpd_scs_decode_connect(input, &request, &error) != MSCPD_WIRE_OK
        || request.common.wire_size != input.size
        || request.common.destination_connection != 0U
        || request.common.source_connection == 0U
        || request.status != MSCPD_SCS_STNORMAL) {
        return protocol_failure(session, action, context);
    }
    listener = find_listener(session, request.destination_process);
    if (listener == NULL
        || (listener->required_connection_data_size != 0U
            && memcmp(request.connection_data, listener->required_connection_data,
                listener->required_connection_data_size) != 0)) {
        send_connect_response(&request, MSCPD_SCS_STNOMAT, action, context);
        return MSCPD_SCS_SESSION_OK;
    }
    if (request.common.credit < listener->minimum_credit
        || request.minimum_credit > listener->initial_credit
        || request.common.credit > session->config.maximum_credit
        || request.minimum_credit > session->config.maximum_credit) {
        send_connect_response(&request, MSCPD_SCS_STINSFCR, action, context);
        return MSCPD_SCS_SESSION_OK;
    }
    connection = allocate_connection(session, &slot);
    if (connection == NULL) {
        send_connect_response(&request, MSCPD_SCS_STNORS, action, context);
        return MSCPD_SCS_SESSION_OK;
    }
    uint8_t response_data[16];
    uint16_t reject_reason = 0U;
    memcpy(response_data, listener->response_connection_data, sizeof(response_data));
    if (listener->service == MSCPD_SCS_SERVICE_CLUSTER) {
        reject_reason = session->config.negotiate_cluster(session->config.cluster_context,
            request.source_process, request.connection_data, response_data);
        memcpy(connection->remote_connect_data, request.connection_data,
            sizeof(connection->remote_connect_data));
    }
    connection->state = reject_reason == 0U ? MSCPD_SCS_CONNECTION_ACCEPT_SENT
                                            : MSCPD_SCS_CONNECTION_REJECT_SENT;
    connection->service = listener->service;
    connection->remote_connection = request.common.source_connection;
    connection->send_credit = request.common.credit;
    connection->peer_credit_available = listener->initial_credit;
    connection->minimum_credit = listener->minimum_credit;
    memcpy(connection->local_process, listener->process, 16U);
    memcpy(connection->remote_process, request.source_process, 16U);
    connection->deadline_ms = deadline_after(now_ms,
        session->config.handshake_timeout_ms);
    send_connect_response(&request, MSCPD_SCS_STNORMAL, action, context);
    if (reject_reason != 0U) {
        /* No application connection was established on this listener. */
        connection->disconnect_emitted = true;
        send_control(connection, slot, MSCPD_SCS_REJ_REQ, 0U, 0U, reject_reason,
            connection->remote_connection, connection->local_connection, action, context);
    } else {
        send_accept_request(listener, &request, response_data, connection, slot, action, context);
    }
    return MSCPD_SCS_SESSION_OK;
}

static bool credit_add_valid(
    const struct mscpd_scs_session *session,
    const struct connection *connection,
    uint16_t credit
)
{
    /* A disk client can grant reply credits in every command of a burst.
     * Those credits belong to the client and consume no local request slots. */
    uint32_t total = (uint32_t)connection->send_credit + credit;
    uint32_t limit = connection->service == MSCPD_SCS_SERVICE_MSCP_DISK
        ? UINT16_MAX : session->config.maximum_credit;

    return credit <= session->config.maximum_credit && total <= limit;
}

static enum mscpd_scs_session_status send_application_internal(
    struct mscpd_scs_session *session,
    struct connection *connection,
    size_t slot,
    struct mscpd_span payload,
    uint16_t returned_credit,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_WIRE_HARD_MAX];
    size_t wire_size;

    if (connection->send_credit == 0U) {
        return MSCPD_SCS_SESSION_CREDIT;
    }
    if (!mscpd_checked_add_size(MSCPD_SCS_HEADER_SIZE, payload.size, &wire_size)
        || wire_size > session->config.maximum_message
        || wire_size > sizeof(bytes)
        || returned_credit > session->config.maximum_credit
            - connection->peer_credit_available) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    common_message(&message, MSCPD_SCS_APPL_MSG,
        (uint16_t)(14U + payload.size), returned_credit,
        connection->remote_connection, connection->local_connection);
    if (mscpd_scs_encode_message(&message, payload,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error) != MSCPD_WIRE_OK) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    --connection->send_credit;
    connection->peer_credit_available += returned_credit;
    emit(connection, slot, MSCPD_SCS_ACTION_SEND, MSCPD_SCS_SESSION_OK,
        (struct mscpd_span){bytes, wire_size}, action, context);
    return MSCPD_SCS_SESSION_OK;
}

static enum mscpd_scs_session_status prepare_application_internal(
    struct mscpd_scs_session *session,
    struct connection *connection,
    struct mscpd_span payload,
    uint16_t returned_credit,
    struct mscpd_mut_span output,
    size_t *result_size
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;
    size_t wire_size;

    if (result_size == NULL || output.data == NULL || connection->send_credit == 0U) {
        return MSCPD_SCS_SESSION_CREDIT;
    }
    *result_size = 0U;
    if (!mscpd_checked_add_size(MSCPD_SCS_HEADER_SIZE, payload.size, &wire_size)
        || wire_size > session->config.maximum_message
        || wire_size > output.size
        || returned_credit > session->config.maximum_credit
            - connection->peer_credit_available) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    common_message(&message, MSCPD_SCS_APPL_MSG,
        (uint16_t)(14U + payload.size), returned_credit,
        connection->remote_connection, connection->local_connection);
    if (mscpd_scs_encode_message(&message, payload, output, &error)
        != MSCPD_WIRE_OK) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    --connection->send_credit;
    connection->peer_credit_available += returned_credit;
    *result_size = wire_size;
    return MSCPD_SCS_SESSION_OK;
}

static enum mscpd_scs_session_status handle_directory(
    struct mscpd_scs_session *session,
    struct connection *connection,
    size_t slot,
    struct mscpd_span body,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_directory_message request;
    struct mscpd_scs_directory_message response;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE];
    enum mscpd_scs_service published_service = MSCPD_SCS_SERVICE_NONE;
    enum mscpd_scs_session_status status;

    if (mscpd_scs_directory_decode(body, &request, &error) != MSCPD_WIRE_OK
        || request.status != 0U || request.reserved != 0U) {
        return protocol_failure(session, action, context);
    }
    memset(&response, 0, sizeof(response));
    memcpy(response.process, request.process, sizeof(response.process));
    response.status = MSCPD_SCS_DIRECTORY_ABSENT;
    if (session->config.disk_enabled
        && memcmp(request.process, session->config.disk.process,
        sizeof(request.process)) == 0) {
        response.status = MSCPD_SCS_DIRECTORY_PRESENT;
        published_service = MSCPD_SCS_SERVICE_MSCP_DISK;
        memcpy(response.information, session->config.disk.process,
            sizeof(response.information));
    } else if (session->config.tape_enabled
        && memcmp(request.process, session->config.tape.process,
        sizeof(request.process)) == 0) {
        response.status = MSCPD_SCS_DIRECTORY_PRESENT;
        published_service = MSCPD_SCS_SERVICE_TMSCP_TAPE;
        memcpy(response.information, session->config.tape.process,
            sizeof(response.information));
    }
    if (session->config.negotiate_cluster != NULL
        && memcmp(request.process, cluster_process_name, sizeof(request.process)) == 0) {
        response.status = MSCPD_SCS_DIRECTORY_PRESENT;
        published_service = MSCPD_SCS_SERVICE_CLUSTER;
        memcpy(response.information, session->config.cluster_information, sizeof(response.information));
    }
    if (mscpd_scs_directory_encode(&response,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error) != MSCPD_WIRE_OK) {
        return protocol_failure(session, action, context);
    }
    status = send_application_internal(session, connection, slot,
        (struct mscpd_span){bytes, sizeof(bytes)}, 1U, action, context);
    if (status == MSCPD_SCS_SESSION_OK
        && published_service != MSCPD_SCS_SERVICE_NONE) {
        emit_directory_present(connection, slot, published_service,
            action, context);
    }
    return status;
}

static enum mscpd_scs_session_status receive_application(
    struct mscpd_scs_session *session,
    const struct mscpd_scs_message *message,
    struct connection *connection,
    size_t slot,
    mscpd_scs_action_fn action,
    void *context
)
{
    if (connection->state == MSCPD_SCS_CONNECTION_DISCONNECT_SENT
        || connection->state == MSCPD_SCS_CONNECTION_DISCONNECT_ACK) {
        /* SCA 9.7.2: messages already in transit when this side asked to
         * disconnect still arrive. The connection is closing; drop them. */
        return MSCPD_SCS_SESSION_OK;
    }
    if (connection->state != MSCPD_SCS_CONNECTION_OPEN
        || connection->peer_credit_available == 0U
        || !credit_add_valid(session, connection, message->credit)
        || connection->delivered_unreleased == UINT16_MAX) {
        return protocol_failure(session, action, context);
    }
    connection->send_credit += message->credit;
    --connection->peer_credit_available;
    if (connection->service == MSCPD_SCS_SERVICE_DIRECTORY) {
        return handle_directory(session, connection, slot, message->body,
            action, context);
    }
    ++connection->delivered_unreleased;
    emit(connection, slot, MSCPD_SCS_ACTION_APPLICATION, MSCPD_SCS_SESSION_OK,
        message->body, action, context);
    return MSCPD_SCS_SESSION_OK;
}

static enum mscpd_scs_session_status receive_control(
    struct mscpd_scs_session *session,
    struct mscpd_span input,
    const struct mscpd_scs_message *message,
    struct connection *connection,
    size_t slot,
    mscpd_scs_action_fn action,
    void *context
)
{
    struct mscpd_scs_control control;
    struct mscpd_wire_error error;

    if (mscpd_scs_decode_control(input, &control, &error) != MSCPD_WIRE_OK
        || control.common.wire_size != input.size) {
        return protocol_failure(session, action, context);
    }
    switch (message->type) {
    case MSCPD_SCS_ACCP_RSP:
        if (connection->state != MSCPD_SCS_CONNECTION_ACCEPT_SENT
            || control.common.credit != 0U
            || control.minimum_credit != connection->minimum_credit) {
            return protocol_failure(session, action, context);
        }
        if (control.status != MSCPD_SCS_STNORMAL) {
            invalidate_connection(connection, slot, MSCPD_SCS_SESSION_BAD_STATE,
                action, context);
            return MSCPD_SCS_SESSION_BAD_STATE;
        }
        connection->state = MSCPD_SCS_CONNECTION_OPEN;
        connection->deadline_ms = 0U;
        emit(connection, slot, MSCPD_SCS_ACTION_CONNECTED,
            MSCPD_SCS_SESSION_OK, connection->service == MSCPD_SCS_SERVICE_CLUSTER
                ? (struct mscpd_span){connection->remote_connect_data, sizeof(connection->remote_connect_data)}
                : (struct mscpd_span){NULL, 0U}, action, context);
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_REJ_RSP:
        if (connection->state != MSCPD_SCS_CONNECTION_REJECT_SENT || control.common.credit != 0U) {
            return protocol_failure(session, action, context);
        }
        invalidate_connection(connection, slot, MSCPD_SCS_SESSION_BAD_STATE, action, context);
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_CR_REQ:
        /* The peer may have granted credit before receiving our DISC_REQ.
         * Confirm it on the same connection while the request is in flight. */
        if ((connection->state != MSCPD_SCS_CONNECTION_OPEN
                && connection->state != MSCPD_SCS_CONNECTION_DISCONNECT_SENT)
            || !credit_add_valid(session, connection, control.common.credit)) {
            return protocol_failure(session, action, context);
        }
        connection->send_credit += control.common.credit;
        send_control(connection, slot, MSCPD_SCS_CR_RSP,
            control.common.credit, 0U, 0U, connection->remote_connection,
            connection->local_connection, action, context);
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_CR_RSP:
        /* A confirmation for credits already offered may cross our disconnect
         * request. It settles the earlier credit grant until the peer closes. */
        if ((connection->state != MSCPD_SCS_CONNECTION_OPEN
                && connection->state != MSCPD_SCS_CONNECTION_DISCONNECT_SENT
                && connection->state != MSCPD_SCS_CONNECTION_DISCONNECT_ACK
                && connection->state != MSCPD_SCS_CONNECTION_DISCONNECT_MATCH)
            || control.common.credit > connection->credit_confirmation_pending) {
            return protocol_failure(session, action, context);
        }
        connection->credit_confirmation_pending -= control.common.credit;
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_REJ_REQ:
        connection->disconnect_reason = control.status;
        send_control(connection, slot, MSCPD_SCS_REJ_RSP, 0U, 0U, 0U,
            connection->remote_connection, connection->local_connection,
            action, context);
        invalidate_connection(connection, slot, MSCPD_SCS_SESSION_BAD_STATE,
            action, context);
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_DISC_REQ:
        connection->disconnect_reason = control.status;
        /* SCA 6.3: a connection closes only after both sides have sent
         * DISCONNECT_REQ. This side always agrees at once. */
        send_control(connection, slot, MSCPD_SCS_DISC_RSP, 0U, 0U, 0U,
            connection->remote_connection, connection->local_connection,
            action, context);
        if (connection->state == MSCPD_SCS_CONNECTION_OPEN) {
            send_control(connection, slot, MSCPD_SCS_DISC_REQ, 0U, 0U, 0U,
                connection->remote_connection, connection->local_connection,
                action, context);
            connection->state = MSCPD_SCS_CONNECTION_DISCONNECT_MATCH;
            connection->deadline_ms = deadline_after(session->last_now_ms,
                session->config.handshake_timeout_ms);
            /* The service stops using the connection now, so replies still
             * owed are retired; SCS finishes the handshake on its own. */
            connection->disconnect_emitted = true;
            emit(connection, slot, MSCPD_SCS_ACTION_DISCONNECTED,
                MSCPD_SCS_SESSION_OK, (struct mscpd_span){NULL, 0U},
                action, context);
        } else if (connection->state == MSCPD_SCS_CONNECTION_DISCONNECT_SENT) {
            connection->state = MSCPD_SCS_CONNECTION_DISCONNECT_MATCH;
        } else {
            invalidate_connection(connection, slot, MSCPD_SCS_SESSION_OK,
                action, context);
        }
        return MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_DISC_RSP:
        if (connection->state == MSCPD_SCS_CONNECTION_DISCONNECT_SENT) {
            connection->state = MSCPD_SCS_CONNECTION_DISCONNECT_ACK;
            return MSCPD_SCS_SESSION_OK;
        }
        if (connection->state != MSCPD_SCS_CONNECTION_DISCONNECT_MATCH) {
            return protocol_failure(session, action, context);
        }
        invalidate_connection(connection, slot, MSCPD_SCS_SESSION_OK,
            action, context);
        return MSCPD_SCS_SESSION_OK;
    default:
        return protocol_failure(session, action, context);
    }
}

enum mscpd_scs_session_status mscpd_scs_session_connect(
    struct mscpd_scs_session *session, uint32_t channel_generation,
    const struct mscpd_scs_open_request *request, uint64_t now_ms,
    mscpd_scs_action_fn action, void *context, struct mscpd_scs_handle *handle)
{
    struct mscpd_scs_connect wire = {0};
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_CONNECT_SIZE];
    size_t slot;
    if (session == NULL || request == NULL || action == NULL || handle == NULL
        || !advance_time(session, now_ms)
        || request->credit > session->config.maximum_credit
        || request->minimum_credit > session->config.maximum_credit
        || all_zero(request->local_process, sizeof(request->local_process))
        || all_zero(request->remote_process, sizeof(request->remote_process))) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    if (!session->config.allow_outbound || !session->channel_open
        || channel_generation != session->channel_generation) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    struct connection *c = allocate_connection(session, &slot);
    if (c == NULL) {
        return MSCPD_SCS_SESSION_CAPACITY;
    }
    c->service = MSCPD_SCS_SERVICE_OUTBOUND;
    c->state = MSCPD_SCS_CONNECTION_CONNECT_SENT;
    c->deadline_ms = deadline_after(now_ms, session->config.handshake_timeout_ms);
    c->peer_credit_available = request->credit;
    c->minimum_credit = request->minimum_credit;
    memcpy(c->remote_process, request->remote_process, sizeof(c->remote_process));
    memcpy(c->local_process, request->local_process, sizeof(c->local_process));
    common_message(&wire.common, MSCPD_SCS_CON_REQ, 66U, request->credit, 0U, c->local_connection);
    wire.status = MSCPD_SCS_STNORMAL;
    wire.minimum_credit = request->minimum_credit;
    memcpy(wire.destination_process, c->remote_process, sizeof(wire.destination_process));
    memcpy(wire.source_process, c->local_process, sizeof(wire.source_process));
    memcpy(wire.connection_data, request->data, sizeof(wire.connection_data));
    if (mscpd_scs_encode_connect(&wire, (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error)
        != MSCPD_WIRE_OK) {
        c->used = false;
        return MSCPD_SCS_SESSION_INVALID;
    }
    handle->slot = (uint32_t)slot;
    handle->generation = c->generation;
    emit(c, slot, MSCPD_SCS_ACTION_SEND, MSCPD_SCS_SESSION_OK,
        (struct mscpd_span){bytes, sizeof(bytes)}, action, context);
    return MSCPD_SCS_SESSION_OK;
}

/* Before ACCEPT the peer has no bound connection ID. Only a pending outbound
 * request addressed to our local ID can acquire the peer's ID. */
static enum mscpd_scs_session_status receive_outbound_handshake(
    struct mscpd_scs_session *session, const struct mscpd_scs_message *message,
    struct mscpd_span input, mscpd_scs_action_fn action, void *context)
{
    size_t slot;
    struct connection *c = find_connection(session, message->destination_connection, 0U, &slot);
    struct mscpd_wire_error error;
    struct mscpd_scs_control control;
    if (c == NULL || c->service != MSCPD_SCS_SERVICE_OUTBOUND) {
        return protocol_failure(session, action, context);
    }
    if (message->type == MSCPD_SCS_CON_RSP) {
        if (c->state != MSCPD_SCS_CONNECTION_CONNECT_SENT || message->source_connection != 0U
            || message->credit != 0U
            || mscpd_scs_decode_control(input, &control, &error) != MSCPD_WIRE_OK) {
            return protocol_failure(session, action, context);
        }
        if (control.status != MSCPD_SCS_STNORMAL) {
            invalidate_connection(c, slot, MSCPD_SCS_SESSION_BAD_STATE, action, context);
            return MSCPD_SCS_SESSION_OK;
        }
        c->state = MSCPD_SCS_CONNECTION_CONNECT_ACK;
        return MSCPD_SCS_SESSION_OK;
    }
    if (c->state != MSCPD_SCS_CONNECTION_CONNECT_ACK || message->source_connection == 0U) {
        return protocol_failure(session, action, context);
    }
    if (message->type == MSCPD_SCS_REJ_REQ) {
        if (mscpd_scs_decode_control(input, &control, &error) != MSCPD_WIRE_OK) {
            return protocol_failure(session, action, context);
        }
        c->disconnect_reason = control.status;
        send_control(c, slot, MSCPD_SCS_REJ_RSP, 0U, 0U, 0U,
            message->source_connection, c->local_connection, action, context);
        invalidate_connection(c, slot, MSCPD_SCS_SESSION_BAD_STATE, action, context);
        return MSCPD_SCS_SESSION_OK;
    }
    struct mscpd_scs_connect accept;
    if (mscpd_scs_decode_connect(input, &accept, &error) != MSCPD_WIRE_OK
        || accept.status != 0U
        || memcmp(accept.destination_process, c->local_process, sizeof(c->local_process)) != 0
        || memcmp(accept.source_process, c->remote_process, sizeof(c->remote_process)) != 0) {
        return protocol_failure(session, action, context);
    }
    c->remote_connection = message->source_connection;
    if (message->credit < c->minimum_credit || message->credit > session->config.maximum_credit
        || accept.minimum_credit > c->peer_credit_available) {
        send_control(c, slot, MSCPD_SCS_ACCP_RSP, 0U, accept.minimum_credit,
            MSCPD_SCS_STINSFCR, c->remote_connection, c->local_connection, action, context);
        invalidate_connection(c, slot, MSCPD_SCS_SESSION_CREDIT, action, context);
        return MSCPD_SCS_SESSION_OK;
    }
    c->send_credit = message->credit;
    c->state = MSCPD_SCS_CONNECTION_OPEN;
    c->deadline_ms = 0U;
    send_control(c, slot, MSCPD_SCS_ACCP_RSP, 0U, accept.minimum_credit, MSCPD_SCS_STNORMAL,
        c->remote_connection, c->local_connection, action, context);
    emit(c, slot, MSCPD_SCS_ACTION_CONNECTED, MSCPD_SCS_SESSION_OK,
        (struct mscpd_span){accept.connection_data, sizeof(accept.connection_data)}, action, context);
    return MSCPD_SCS_SESSION_OK;
}

enum mscpd_scs_session_status mscpd_scs_session_receive(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    struct mscpd_span input,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    struct mscpd_scs_message message;
    struct mscpd_wire_error error;
    struct connection *connection;
    size_t slot;

    if (session == NULL || input.data == NULL
        || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    if (!session->channel_open
        || channel_generation != session->channel_generation) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    if (mscpd_scs_decode_message(input, &message, &error) != MSCPD_WIRE_OK
        || message.wire_size != input.size) {
        return protocol_failure(session, action, action_context);
    }
    if (message.type == MSCPD_SCS_CON_REQ) {
        return receive_connect(session, input, now_ms, action, action_context);
    }
    if (message.type == MSCPD_SCS_CON_RSP || message.type == MSCPD_SCS_ACCP_REQ
        || (message.type == MSCPD_SCS_REJ_REQ
            && find_connection(session, message.destination_connection, 0U, &slot) != NULL)) {
        return receive_outbound_handshake(session, &message, input, action, action_context);
    }
    connection = find_connection(session, message.destination_connection,
        message.source_connection, &slot);
    if (connection == NULL) {
        return protocol_failure(session, action, action_context);
    }
    if (message.type == MSCPD_SCS_APPL_MSG) {
        if (message.wire_size > session->config.maximum_message) {
            return protocol_failure(session, action, action_context);
        }
        return receive_application(session, &message, connection, slot,
            action, action_context);
    }
    return receive_control(session, input, &message, connection, slot,
        action, action_context);
}

enum mscpd_scs_session_status mscpd_scs_session_send_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    struct connection *connection;
    size_t slot;

    if (session == NULL || (payload.data == NULL && payload.size != 0U)
        || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    connection = connection_from_handle(session, handle, &slot);
    if (connection == NULL || connection->state != MSCPD_SCS_CONNECTION_OPEN) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    return send_application_internal(session, connection, slot, payload, 0U,
        action, action_context);
}

enum mscpd_scs_session_status mscpd_scs_session_reply_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    struct connection *connection;
    size_t slot;
    enum mscpd_scs_session_status status;

    if (session == NULL || (payload.data == NULL && payload.size != 0U)
        || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    connection = connection_from_handle(session, handle, &slot);
    if (connection == NULL || connection->state != MSCPD_SCS_CONNECTION_OPEN) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    if (connection->delivered_unreleased == 0U
        || connection->peer_credit_available >= session->config.maximum_credit) {
        return MSCPD_SCS_SESSION_CREDIT;
    }
    status = send_application_internal(session, connection, slot, payload, 1U,
        action, action_context);
    if (status == MSCPD_SCS_SESSION_OK) {
        --connection->delivered_unreleased;
    }
    return status;
}

enum mscpd_scs_session_status mscpd_scs_session_prepare_reply_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    struct mscpd_mut_span output,
    size_t *result_size
)
{
    struct connection *connection;
    size_t slot;
    enum mscpd_scs_session_status status;

    if (session == NULL || (payload.data == NULL && payload.size != 0U)
        || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    connection = connection_from_handle(session, handle, &slot);
    (void)slot;
    if (connection == NULL || connection->state != MSCPD_SCS_CONNECTION_OPEN) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    if (connection->delivered_unreleased == 0U
        || connection->peer_credit_available >= session->config.maximum_credit) {
        return MSCPD_SCS_SESSION_CREDIT;
    }
    status = prepare_application_internal(session, connection, payload, 1U,
        output, result_size);
    if (status == MSCPD_SCS_SESSION_OK) {
        --connection->delivered_unreleased;
    }
    return status;
}

enum mscpd_scs_session_status mscpd_scs_session_release_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    struct connection *connection;
    size_t slot;

    if (session == NULL || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    connection = connection_from_handle(session, handle, &slot);
    if (connection == NULL || connection->state != MSCPD_SCS_CONNECTION_OPEN) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    if (connection->delivered_unreleased == 0U
        || connection->peer_credit_available >= session->config.maximum_credit) {
        return MSCPD_SCS_SESSION_CREDIT;
    }
    --connection->delivered_unreleased;
    ++connection->peer_credit_available;
    ++connection->credit_confirmation_pending;
    send_control(connection, slot, MSCPD_SCS_CR_REQ, 1U, 0U, 0U,
        connection->remote_connection, connection->local_connection,
        action, action_context);
    return MSCPD_SCS_SESSION_OK;
}

enum mscpd_scs_session_status mscpd_scs_session_disconnect(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    uint16_t reason,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    struct connection *connection;
    size_t slot;

    if (session == NULL || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    connection = connection_from_handle(session, handle, &slot);
    if (connection == NULL || connection->state != MSCPD_SCS_CONNECTION_OPEN) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    send_control(connection, slot, MSCPD_SCS_DISC_REQ, 0U, 0U, reason,
        connection->remote_connection, connection->local_connection,
        action, action_context);
    connection->state = MSCPD_SCS_CONNECTION_DISCONNECT_SENT;
    connection->deadline_ms = deadline_after(now_ms,
        session->config.handshake_timeout_ms);
    return MSCPD_SCS_SESSION_OK;
}

enum mscpd_scs_session_status mscpd_scs_session_tick(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
)
{
    size_t index;

    if (session == NULL || !advance_time(session, now_ms)) {
        return MSCPD_SCS_SESSION_INVALID;
    }
    if (!session->channel_open
        || channel_generation != session->channel_generation) {
        return MSCPD_SCS_SESSION_BAD_STATE;
    }
    for (index = 0U; index < session->config.maximum_connections; ++index) {
        const struct connection *connection = &session->connections[index];

        if (connection->used && connection->deadline_ms != 0U
            && now_ms >= connection->deadline_ms) {
            return protocol_failure(session, action, action_context);
        }
    }
    return MSCPD_SCS_SESSION_OK;
}

bool mscpd_scs_session_connection_info(
    const struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_scs_connection_info *result
)
{
    const struct connection *connection;

    if (session == NULL || result == NULL
        || handle.slot >= session->config.maximum_connections) {
        return false;
    }
    connection = &session->connections[handle.slot];
    if (!connection->used || connection->generation != handle.generation) {
        return false;
    }
    memset(result, 0, sizeof(*result));
    result->state = connection->state;
    result->service = connection->service;
    result->local_connection = connection->local_connection;
    result->remote_connection = connection->remote_connection;
    result->send_credit = connection->send_credit;
    result->peer_credit_available = connection->peer_credit_available;
    result->delivered_unreleased = connection->delivered_unreleased;
    result->credit_confirmation_pending = connection->credit_confirmation_pending;
    memcpy(result->local_process, connection->local_process, 16U);
    memcpy(result->remote_process, connection->remote_process, 16U);
    return true;
}

const char *mscpd_scs_session_status_name(enum mscpd_scs_session_status status)
{
    static const char *const names[] = {
        "OK", "INVALID", "BAD_STATE", "CAPACITY", "CREDIT", "PROTOCOL"
    };

    if ((unsigned int)status >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[status];
}
