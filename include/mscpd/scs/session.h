/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_SCS_SESSION_H
#define MSCPD_SCS_SESSION_H

#include "mscpd/scs/directory.h"
#include "mscpd/wire/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_SCS_CONNECTION_HARD_MAX 4U
#define MSCPD_SCS_CREDIT_DEFAULT_MAX 64U
#define MSCPD_SCS_CREDIT_HARD_MAX 128U
#define MSCPD_SCS_MESSAGE_HARD_MAX 216U
#define MSCPD_SCS_WIRE_HARD_MAX 218U
#define MSCPD_SCS_CONTROL_WATCHDOG_MS UINT32_C(90000)

enum mscpd_scs_session_status {
    MSCPD_SCS_SESSION_OK = 0,
    MSCPD_SCS_SESSION_INVALID,
    MSCPD_SCS_SESSION_BAD_STATE,
    MSCPD_SCS_SESSION_CAPACITY,
    MSCPD_SCS_SESSION_CREDIT,
    MSCPD_SCS_SESSION_PROTOCOL
};

enum mscpd_scs_service {
    MSCPD_SCS_SERVICE_NONE = 0,
    MSCPD_SCS_SERVICE_DIRECTORY,
    MSCPD_SCS_SERVICE_MSCP_DISK,
    MSCPD_SCS_SERVICE_TMSCP_TAPE,
    MSCPD_SCS_SERVICE_DUP,
    MSCPD_SCS_SERVICE_OUTBOUND,
    MSCPD_SCS_SERVICE_CLUSTER
};

enum mscpd_scs_connection_state {
    MSCPD_SCS_CONNECTION_FREE = 0,
    MSCPD_SCS_CONNECTION_ACCEPT_SENT,
    MSCPD_SCS_CONNECTION_OPEN,
    MSCPD_SCS_CONNECTION_DISCONNECT_SENT,
    /* SCA 6.3: our DISCONNECT_REQ was acknowledged; waiting for the peer's. */
    MSCPD_SCS_CONNECTION_DISCONNECT_ACK,
    /* Both sides have sent DISCONNECT_REQ; waiting for the last response. */
    MSCPD_SCS_CONNECTION_DISCONNECT_MATCH,
    MSCPD_SCS_CONNECTION_CONNECT_SENT,
    MSCPD_SCS_CONNECTION_CONNECT_ACK,
    MSCPD_SCS_CONNECTION_REJECT_SENT
};

struct mscpd_scs_handle {
    uint32_t slot;
    uint32_t generation;
};

struct mscpd_scs_listener_config {
    enum mscpd_scs_service service;
    uint8_t process[MSCPD_SCS_PROCESS_NAME_SIZE];
    uint16_t initial_credit;
    uint16_t minimum_credit;
    uint8_t required_connection_data[16];
    uint8_t required_connection_data_size;
    uint8_t response_connection_data[16];
};

/* Called synchronously after a cluster listener matches and SCS reserves
 * a connection. Return zero and fill local_data to accept, or return the
 * SYSAP rejection reason. Neither buffer survives this call. */
typedef uint16_t (*mscpd_scs_negotiate_fn)(void *context,
    const uint8_t remote_process[16], const uint8_t remote_data[16],
    uint8_t local_data[16]);

struct mscpd_scs_session_config {
    uint8_t maximum_connections;
    uint16_t maximum_credit;
    uint16_t maximum_message;
    uint32_t handshake_timeout_ms;
    uint32_t initial_local_connection;
    struct mscpd_scs_listener_config directory;
    struct mscpd_scs_listener_config disk;
    struct mscpd_scs_listener_config tape;
    struct mscpd_scs_listener_config dup;
    struct mscpd_scs_listener_config cluster;
    mscpd_scs_negotiate_fn negotiate_cluster;
    void *cluster_context;
    uint8_t cluster_information[16];
    bool disk_enabled;
    bool tape_enabled;
    bool dup_enabled;
    bool allow_outbound;
};

enum mscpd_scs_action_type {
    MSCPD_SCS_ACTION_SEND = 0,
    MSCPD_SCS_ACTION_APPLICATION,
    MSCPD_SCS_ACTION_CONNECTED,
    /* Once per connection: it carries no more application messages. When
     * the host asks to close, this comes with its DISCONNECT_REQ, and the
     * session finishes the handshake and frees the slot later by itself. */
    MSCPD_SCS_ACTION_DISCONNECTED,
    MSCPD_SCS_ACTION_DIRECTORY_PRESENT,
    MSCPD_SCS_ACTION_CLOSE_CHANNEL
};

struct mscpd_scs_action {
    enum mscpd_scs_action_type type;
    enum mscpd_scs_service service;
    enum mscpd_scs_session_status status;
    struct mscpd_scs_handle handle;
    uint32_t local_connection;
    uint32_t remote_connection;
    /* SYSAP reason from a peer DISC_REQ or REJ_REQ. Zero for a local close or transport failure. */
    uint16_t disconnect_reason;
    struct mscpd_span bytes;
};

typedef void (*mscpd_scs_action_fn)(
    void *context,
    const struct mscpd_scs_action *action
);

struct mscpd_scs_connection_info {
    enum mscpd_scs_connection_state state;
    enum mscpd_scs_service service;
    uint32_t local_connection;
    uint32_t remote_connection;
    uint16_t send_credit;
    uint16_t peer_credit_available;
    uint16_t delivered_unreleased;
    uint16_t credit_confirmation_pending;
    /* SCS process names, space padded: ours and the requesting SYSAP's. */
    uint8_t local_process[16];
    uint8_t remote_process[16];
};

struct mscpd_scs_session;

struct mscpd_scs_session_config mscpd_scs_target_ro_config(
    const uint8_t local_system_id[6]
);
bool mscpd_scs_session_config_enable_tape(
    struct mscpd_scs_session_config *config
);
/* Listen on MSCP$DUP, the Diagnostic and Utility Protocol server. */
bool mscpd_scs_session_config_enable_dup(
    struct mscpd_scs_session_config *config
);
/* Register a connection-manager endpoint on this peer's SCS session.
 * The caller owns context for the lifetime of the session. */
bool mscpd_scs_session_config_enable_cluster(struct mscpd_scs_session_config *config,
    uint16_t initial_credit, uint16_t minimum_credit, const uint8_t information[16],
    mscpd_scs_negotiate_fn negotiate, void *context);
bool mscpd_scs_session_config_disable_disk(
    struct mscpd_scs_session_config *config
);
bool mscpd_scs_session_config_valid(const struct mscpd_scs_session_config *config);
enum mscpd_scs_session_status mscpd_scs_session_create(
    const struct mscpd_scs_session_config *config,
    struct mscpd_scs_session **result
);
void mscpd_scs_session_destroy(struct mscpd_scs_session *session);
enum mscpd_scs_session_status mscpd_scs_session_channel_open(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    uint64_t now_ms
);
void mscpd_scs_session_channel_closed(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    mscpd_scs_action_fn action,
    void *action_context
);
struct mscpd_scs_open_request {
    uint8_t local_process[MSCPD_SCS_PROCESS_NAME_SIZE];
    uint8_t remote_process[MSCPD_SCS_PROCESS_NAME_SIZE];
    uint8_t data[16];
    uint16_t credit;
    uint16_t minimum_credit;
};

/* A successful start allocates a handle. CONNECTED carries the 16 bytes of
 * remote SYSAP data. Rejection, channel loss and timeout retire the handle. */
enum mscpd_scs_session_status mscpd_scs_session_connect(
    struct mscpd_scs_session *session, uint32_t channel_generation,
    const struct mscpd_scs_open_request *request, uint64_t now_ms,
    mscpd_scs_action_fn action, void *context, struct mscpd_scs_handle *handle);
enum mscpd_scs_session_status mscpd_scs_session_receive(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    struct mscpd_span message,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
enum mscpd_scs_session_status mscpd_scs_session_send_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
enum mscpd_scs_session_status mscpd_scs_session_reply_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
enum mscpd_scs_session_status mscpd_scs_session_prepare_reply_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_span payload,
    uint64_t now_ms,
    struct mscpd_mut_span output,
    size_t *result_size
);
enum mscpd_scs_session_status mscpd_scs_session_release_application(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
enum mscpd_scs_session_status mscpd_scs_session_disconnect(
    struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    uint16_t reason,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
enum mscpd_scs_session_status mscpd_scs_session_tick(
    struct mscpd_scs_session *session,
    uint32_t channel_generation,
    uint64_t now_ms,
    mscpd_scs_action_fn action,
    void *action_context
);
bool mscpd_scs_session_connection_info(
    const struct mscpd_scs_session *session,
    struct mscpd_scs_handle handle,
    struct mscpd_scs_connection_info *result
);
const char *mscpd_scs_session_status_name(enum mscpd_scs_session_status status);

#endif
