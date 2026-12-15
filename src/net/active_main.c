/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/dlm/master.h"
#include "mscpd/dlm/search.h"
#include "mscpd/net/packet.h"
#include "mscpd/cluster/initial.h"
#include "mscpd/cluster/quorum_io.h"
#include "mscpd/cluster/admission.h"
#include "mscpd/cluster/reconfig.h"
#include "mscpd/cluster/directory.h"
#include "mscpd/config/yaml.h"
#include "mscpd/daemon/storage_worker.h"
#include "mscpd/daemon/tape_worker.h"
#include "mscpd/daemon/shutdown.h"
#include "mscpd/dup/server.h"
#include "mscpd/mscp/target.h"
#include "mscpd/mscp/limits.h"
#include "mscpd/nisca/authorization.h"
#include "mscpd/nisca/transport.h"
#include "mscpd/scs/session.h"
#include "mscpd/storage/backend.h"
#include "mscpd/tape/backend.h"
#include "mscpd/tmscp/target.h"
#include "mscpd/transfer/engine.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/mscp.h"
#include "mscpd/wire/scs.h"
#include "mscpd/wire/tmscp.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#ifdef MSCPD_FRAME_TRACE
#define FRAME_TRACE(...) ((void)printf(__VA_ARGS__))
#define FRAME_LABEL(label) (label)
#else
#define FRAME_TRACE(...) ((void)0)
#define FRAME_LABEL(label) NULL
#endif

#define ACTIVE_FRAME_BYTES 2048U
#define ACTIVE_CC_MAINT UINT32_C(0x80000008)
#define ACTIVE_CC_PORT_FCN UINT32_C(0x83ff0180)
#define ACTIVE_CC_STA_INFO UINT32_C(0x00000400)
#define ACTIVE_CC_NODE_HW_CMDNAS 16U
#define ACTIVE_CC_NODE_HW_X86_64 4U
#define ACTIVE_TR_DATA_EXT UINT8_C(0x41)
#define ACTIVE_TR_ACK_EXT UINT8_C(0x48)
#define ACTIVE_TR_SEQUENCE_EXT UINT8_C(0x4b)
#define ACTIVE_TR_RSVP UINT8_C(0x10)
#define ACTIVE_TR_LAST_ACCEPTED UINT16_C(0x0001)
#define ACTIVE_TR_RETRANSMIT_FLAGS UINT8_C(0x38)
#define ACTIVE_PPD_MAX_DATAGRAM 576U
#define ACTIVE_PPD_MAX_MESSAGE 216U
#define ACTIVE_MAX_STATIC_PEERS 2U
#define ACTIVE_MAX_PEERS MSCPD_MSCP_ACCESS_MAX_HOSTS
#define ACTIVE_POLL_DESCRIPTORS (1U + MSCPD_MSCP_TARGET_MAX_UNITS \
    + MSCPD_TMSCP_TARGET_MAX_UNITS)
/* Includes storage buffers still owned by a worker after host detach. */
#define ACTIVE_IO_SLOTS MSCPD_STORAGE_WORKER_MAX_JOBS
_Static_assert(MSCPD_MSCP_TARGET_MAX_COMMANDS <= 16U, "disk response IDs reserve four slot bits");
_Static_assert(MSCPD_MSCP_TARGET_MAX_COMMANDS <= MSCPD_STORAGE_WRITE_GROUP_MAX,
    "one full disk group must fit in a worker submission");
#define ACTIVE_PREFLIGHT_RETRY_MS UINT32_C(250)
#define ACTIVE_PREFLIGHT_WAIT_MAX_MS UINT32_C(60000)
#define ACTIVE_SERVICE_DISCOVERY_WATCHDOG_MS MSCPD_SCS_CONTROL_WATCHDOG_MS

static volatile sig_atomic_t stop_requested;

struct active_unit_option {
    const struct mscpd_drive_profile *drive_profile;
    const char *path;
    uint16_t unit_number;
    bool writable;
    enum mscpd_storage_backend_type backend_type;
};

struct active_tape_option {
    const char *path;
    uint16_t unit_number;
    bool writable;
};

enum cluster_probe_mode { CLUSTER_NONE, CLUSTER_CONNECT, CLUSTER_STATUS, CLUSTER_PREPARE, CLUSTER_JOIN };

struct active_options {
    const char *interface_name;
    const char *cluster_password_path;
    const char *node_name;
    uint16_t group;
    uint8_t local_ethernet[6];
    uint8_t local_system_id[6];
    uint8_t remote_ethernet[ACTIVE_MAX_PEERS][6];
    uint8_t remote_system_id[ACTIVE_MAX_PEERS][6];
    uint8_t local_scs_system_id[6];
    uint8_t remote_scs_system_id[ACTIVE_MAX_PEERS][6];
    size_t remote_count;
    size_t maximum_peers;
    bool discover_peers;
    uint8_t allocation_class;
    uint32_t duration_ms, reconnect_seconds;
    uint8_t lock_directory_weight;
    uint16_t node_votes, expected_votes, quorum_disk_votes;
    const char *quorum_disk;
    uint8_t quorum_name[16];
    uint32_t quorum_lbn, quorum_interval_ms;
    bool run_forever;
    bool scs_probe;
    const char *lookup_process;
    const char *lock_name;
    bool release_on_input, master_ex, convert_ex, has_release_value;
    uint8_t release_value[16];
    bool unix_node;
    bool hsc50;
    enum cluster_probe_mode cluster_probe;
    char unix_release[8];
    bool tmscp_probe;
    bool tmscp_enabled;
    bool tmscp_writable;
    bool mscp_enabled;
    bool mscp_writable;
    bool validate_config_only;
    bool preflight_config;
    uint32_t preflight_wait_ms;
    struct active_unit_option units[MSCPD_MSCP_TARGET_MAX_UNITS];
    size_t unit_count;
    struct active_tape_option tapes[MSCPD_TMSCP_TARGET_MAX_UNITS];
    size_t tape_count;
    bool active_confirmed;
    bool local_scs_system_id_explicit;
    bool console_enabled;
    struct mscpd_config loaded_config;
};

_Static_assert(MSCPD_CONFIG_MAX_DEVICES == MSCPD_MSCP_TARGET_MAX_UNITS,
    "configuration and target unit limits must match");

struct active_runtime;
struct active_peer;

struct active_read {
    /* The disk I/O slot owns its buffer through completion. */
    bool used;
    bool buffer_registered;
    bool transfer_started;
    bool packet_waiting;
    bool receiving;
    /* Host data for COMP or verification after READ or WRITE. */
    bool fetching;
    struct mscpd_mscp_request_handle request;
    uint32_t storage_channel;
    struct mscpd_scs_handle scs;
    struct mscpd_transfer_buffer_handle buffer_handle;
    struct mscpd_transfer_handle transfer;
    uint32_t waiting_sequence;
    uint8_t *buffer;
    uint32_t length;
    uint32_t capacity;
    struct active_peer *peer;
    struct active_unit *unit;
};

struct active_unit {
    uint64_t refresh_id;
    struct mscpd_storage *storage;
    struct mscpd_storage_worker *worker;
    struct mscpd_storage_info info;
    uint16_t unit_number;
    bool writable;
};

struct active_tape_io {
    bool used;
    bool buffer_registered;
    bool transfer_started;
    bool packet_waiting;
    bool receiving;
    struct mscpd_tmscp_request_handle request;
    struct mscpd_scs_handle scs;
    struct mscpd_transfer_buffer_handle buffer_handle;
    struct mscpd_transfer_handle transfer;
    uint32_t waiting_sequence;
    uint8_t *buffer;
    uint32_t length;
    struct active_peer *peer;
    struct active_tape_unit *unit;
};

struct active_tape_unit {
    struct mscpd_tape *tape;
    struct mscpd_tape_worker *worker;
    struct mscpd_tape_info info;
    uint16_t unit_number;
    bool writable;
};

struct waiting_disk_output {
    struct waiting_disk_output *next;
    struct mscpd_mscp_action action;
};

/* The DUP connection of one host: the HSC console (SET HOST/HSC). */
struct active_dup {
    struct mscpd_dup_server server;
    struct mscpd_scs_handle connection;
    struct mscpd_transfer_buffer_handle buffer_handle;
    struct mscpd_transfer_handle transfer;
    uint32_t waiting_sequence;
    uint32_t transfers;
    uint32_t receive_size;
    bool connected;
    bool buffer_registered;
    bool transfer_started;
    bool packet_waiting;
    bool receiving;
};

struct active_peer {
    struct active_dup dup;
    struct waiting_disk_output *first_output;
    struct waiting_disk_output *last_output;
    size_t waiting_outputs;
    struct active_runtime *runtime;
    size_t index;
    bool used;
    struct mscpd_nisca_peer *peer;
    struct mscpd_scs_session *scs;
    struct mscpd_transfer_engine *transfer;
    struct mscpd_nisca_config transport_config;
    uint8_t remote_scs_system_id[6];
    bool scs_identity_known;
    /* The node name from the peer's PPD START, for SHOW CONNECTIONS. */
    char remote_node_name[9];
    struct mscpd_mscp_host_handle mscp_host;
    bool mscp_host_attached;
    bool channel_opened;
    bool ppd_start_received;
    bool ppd_stack_received;
    bool ppd_ack_received;
    bool ppd_opened;
    uint64_t sent_cc;
    uint64_t sent_tr;
    uint64_t application_packets_ignored;
    uint32_t vc_generation;
    struct mscpd_cluster_initial cluster_link;
    struct mscpd_cluster_connect cm_offer;
    struct mscpd_cluster_status cm_status;
    struct mscpd_cm_stream cm_stream;
    uint64_t reconnect_deadline_ms, retry_at_ms;
    bool incoming_pending;
    struct mscpd_scs_handle dialing;
    bool cm_has_status;
    struct mscpd_scs_handle outbound_connection;
    bool outbound_verified;
    bool outbound_closed;
    bool remote_disconnect, long_break;
    uint32_t rundown_csid;
    uint64_t scs_directory_connections;
    uint64_t scs_disk_connections;
    uint64_t scs_tape_connections;
    uint64_t scs_applications;
    uint64_t mscp_commands;
    uint64_t tmscp_commands;
    uint64_t mscp_reads;
    uint64_t mscp_reads_completed;
    uint64_t mscp_write_refusals;
    uint64_t mscp_writes;
    uint64_t mscp_writes_completed;
    uint64_t link_address_updates;
    uint64_t link_address_restarts;
    uint64_t remote_ppd_incarnation;
    uint64_t negotiating_incarnation;
    uint64_t service_discovery_deadline_ms;
    uint64_t service_discovery_restarts;
    uint8_t service_discovery_pending;
    bool remote_ppd_incarnation_known;
    bool service_discovery_recovery_used;
    struct mscpd_scs_handle current_mscp_connection;
    bool current_mscp_connection_valid;
    /* Per SCS identity, across disk reconnects for this controller incarnation. */
    bool sent_mscp_error_log;
    struct mscpd_scs_handle current_tmscp_connection;
    bool current_tmscp_connection_valid;
    bool channel_close_requested;
};

struct active_remaster {
    enum {
        RM_IDLE, RM_ACCEPTED, RM_FROZEN, RM_REBUILDING, RM_RESUMING,
        RM_COPY_REQUESTED, RM_COPY_DONE
    } phase;
    uint32_t old_master, new_master, copy_response_id;
    bool value_current;
    uint16_t original_rebuild, original_partial, expected, received, pending;
    struct {
        uint32_t csid, response_id;
        bool done;
    } member[MSCPD_CLUSTER_SLOTS];
};

struct active_join_coordinator {
    struct active_peer *candidate;
    struct mscpd_cluster_identity identity;
    struct mscpd_cluster_enter enter;
    struct mscpd_cm_reservation reservation;
    struct mscpd_cm_lock_sequence locks;
    struct mscpd_cm_descriptions descriptions;
    struct mscpd_cm_commit commit;
    uint32_t joiner;
};

struct active_runtime {
    uint64_t next_refresh_id;
    struct active_join_coordinator coordinator;
    uint8_t ready_members[MSCPD_CLUSTER_VECTOR_BYTES];
    struct active_remaster remaster;
    struct mscpd_packet *packet;
    struct mscpd_mscp_target *mscp;
    struct mscpd_tmscp_target *tmscp;
    struct active_options options;
    struct mscpd_join *admission;
    struct mscpd_quorum_io disk_io;
    int disk_error;
    struct mscpd_quorum_change quorum_change;
    struct mscpd_reconfig reconfig;
    struct mscpd_join_addition *addition;
    bool incumbent_rebuild, addition_prepared, removing_members;
    bool replacing_master;
    uint32_t replacement_response_id;
    uint64_t replacement_retry_at_ms;
    struct active_peer *admission_coordinator;
    struct active_peer *lock_master;
    enum { LOCK_IDLE, LOCK_MASTER_HELD, LOCK_MASTER_WAITING, LOCK_MASTER_DRAINING, LOCK_REQUESTED, LOCK_WAITING, LOCK_HELD, LOCK_DEQUEUING, LOCK_RETURNING_DIRECTORY, LOCK_DONE, LOCK_UNAVAILABLE } lock_phase;
    uint32_t lock_response_id, lock_directory_csid, directory_registration_id;
    bool lock_queried[ACTIVE_MAX_PEERS];
    struct mscpd_dlm_process_copy process_copy;
    struct mscpd_dlm_master master;
    uint16_t release_sequence;
    bool conversion_submitted, initial_lock_deadlocked;
    uint32_t admission_highest;
    uint64_t admission_retry_at_ms, reservation_until_ms;
    struct mscpd_cm_transition idle_transition;
    uint64_t admission_start_ms, admission_reference_time, search_expiration;
    bool proposal_seen, admission_released;
    uint16_t directory_weights[MSCPD_CLUSTER_SLOTS];
    struct mscpd_dlm_search_owner search_owner;
    uint32_t response_serial;
    struct mscpd_directory_store *directory_store;
    uint64_t ppd_incarnation;
    uint8_t authorization[8];
    uint64_t now_ms;
    bool failed;
    bool shutting_down;
    bool fatal_cm_restart;
    bool quorum_sampled, quorate;
    uint32_t quorum_loss_generation;
    bool release_deferred;
    uint64_t unrouted_frames;
    struct active_peer peers[ACTIVE_MAX_PEERS];
    size_t peer_count;
    size_t peer_limit;
    struct active_unit units[MSCPD_MSCP_TARGET_MAX_UNITS];
    size_t unit_count;
    struct active_tape_unit tapes[MSCPD_TMSCP_TARGET_MAX_UNITS];
    size_t tape_count;
    struct active_read reads[ACTIVE_IO_SLOTS];
    struct active_tape_io tape_ios[MSCPD_TMSCP_TARGET_MAX_COMMANDS];
};

static void process_scs_action(
    void *context,
    const struct mscpd_scs_action *action
);
static void process_action(
    void *context,
    const struct mscpd_nisca_action *action
);
static void process_tmscp_action(
    void *context,
    const struct mscpd_tmscp_action *action
);
static bool attach_mscp_host(struct active_peer *active_peer);
static uint64_t deadline_after_ms(uint64_t now_ms, uint32_t interval_ms);
static bool peer_busy(const struct active_peer *peer);
static bool pump_all_transfers(struct active_peer *active_peer);
static bool send_transfer_ppc(
    struct active_peer *active_peer,
    struct mscpd_span payload,
    bool ack_requested,
    uint32_t *sequence
);

static time_t active_start_seconds;

#if defined(__NetBSD__)
#define ACTIVE_UNIX_SOFTWARE "NBSD"
#else
#define ACTIVE_UNIX_SOFTWARE "LNUX"
#endif

/* Direct CLI launches have no YAML configuration. */
static const struct mscpd_controller_identity *controller_identity(
    const struct active_options *options)
{
    return options->loaded_config.version == 0U ? &mscpd_default_controller_identity
        : &options->loaded_config.identity;
}

/* Keep the printable part of a space-padded PPD node name. */
static void remember_node_name(
    struct active_peer *active_peer,
    const uint8_t name[8]
)
{
    size_t length = 0U;

    while (length < 8U && name[length] > 0x20U && name[length] < 0x7fU) {
        active_peer->remote_node_name[length] = (char)name[length];
        ++length;
    }
    active_peer->remote_node_name[length] = '\0';
}

/* Copy a space-padded SCS process name as a C string. */
static void process_text(char output[17], const uint8_t name[16])
{
    size_t length = 16U;

    memcpy(output, name, 16U);
    while (length > 0U && (output[length - 1U] == ' '
            || output[length - 1U] == '\0')) {
        --length;
    }
    output[length] = '\0';
}

/* The connection state names of SCA section 6. */
static const char *scs_state_text(enum mscpd_scs_connection_state state)
{
    switch (state) {
    case MSCPD_SCS_CONNECTION_CONNECT_SENT: return "CONNECT_SENT";
    case MSCPD_SCS_CONNECTION_CONNECT_ACK: return "CONNECT_ACK";
    case MSCPD_SCS_CONNECTION_ACCEPT_SENT: return "ACCEPT_SENT";
    case MSCPD_SCS_CONNECTION_OPEN: return "OPEN";
    case MSCPD_SCS_CONNECTION_DISCONNECT_SENT: return "DISCONNECT_SENT";
    case MSCPD_SCS_CONNECTION_DISCONNECT_ACK: return "DISCONNECT_ACK";
    case MSCPD_SCS_CONNECTION_DISCONNECT_MATCH: return "DISCONNECT_MATCH";
    default: return "CLOSED";
    }
}

static void dup_status_connection(
    const struct active_peer *active_peer,
    struct mscpd_scs_handle handle,
    struct mscpd_dup_node *node
)
{
    struct mscpd_scs_connection_info info;
    struct mscpd_dup_connection *connection;

    if (node->connection_count == MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS
        || !mscpd_scs_session_connection_info(active_peer->scs, handle,
            &info)) {
        return;
    }
    connection = &node->connections[node->connection_count++];
    process_text(connection->local_process, info.local_process);
    process_text(connection->remote_process, info.remote_process);
    connection->state = scs_state_text(info.state);
    connection->credits = info.send_credit;
    connection->open = info.state == MSCPD_SCS_CONNECTION_OPEN;
}

/* Snapshot for the console's SHOW DISKS and SHOW CONNECTIONS. MC-1, HV-0
 * are the revisions GET UNIT STATUS reports for every unit. */
static void dup_status(void *context, struct mscpd_dup_status *status)
{
    const struct active_runtime *runtime = context;
    size_t index;

    for (index = 0U; index < runtime->unit_count
            && status->disk_count < MSCPD_DUP_STATUS_MAX_DISKS; ++index) {
        uint16_t wire_unit = mscpd_mscp_target_wire_unit(runtime->mscp,
            runtime->units[index].unit_number);
        struct mscpd_mscp_unit_config config;
        struct mscpd_dup_disk *disk;
        size_t peer;

        if (!mscpd_mscp_target_unit_config(runtime->mscp, wire_unit,
                &config)) {
            continue;
        }
        disk = &status->disks[status->disk_count++];
        disk->unit = runtime->units[index].unit_number;
        disk->offline = mscpd_mscp_target_unit_offline(runtime->mscp, wire_unit);
        mscpd_dup_media_name(config.media_identifier, disk->type);
        disk->microcode_version = 1U;
        disk->hardware_version = 0U;
        for (peer = 0U; peer < runtime->peer_count; ++peer) {
            const struct active_peer *active_peer = &runtime->peers[peer];

            if (active_peer->mscp_host_attached
                && mscpd_mscp_target_host_unit_online(runtime->mscp,
                    active_peer->mscp_host, wire_unit)) {
                disk->online = true;
            }
        }
    }
    for (index = 0U; index < runtime->peer_count
            && status->node_count < MSCPD_DUP_STATUS_MAX_NODES; ++index) {
        const struct active_peer *active_peer = &runtime->peers[index];
        struct mscpd_dup_node *node;

        if (!active_peer->used || !active_peer->scs_identity_known) {
            continue;
        }
        node = &status->nodes[status->node_count++];
        memcpy(node->system_id, active_peer->remote_scs_system_id, 6U);
        memcpy(node->name, active_peer->remote_node_name, sizeof(node->name));
        node->open = active_peer->ppd_opened;
        if (active_peer->scs == NULL) {
            continue;
        }
        if (active_peer->current_mscp_connection_valid) {
            dup_status_connection(active_peer,
                active_peer->current_mscp_connection, node);
        }
        if (active_peer->current_tmscp_connection_valid) {
            dup_status_connection(active_peer,
                active_peer->current_tmscp_connection, node);
        }
        if (active_peer->dup.connected) {
            dup_status_connection(active_peer, active_peer->dup.connection,
                node);
        }
    }
}

static bool dup_same_connection(
    const struct active_peer *active_peer,
    struct mscpd_scs_handle handle
)
{
    return active_peer->dup.connected
        && active_peer->dup.connection.slot == handle.slot
        && active_peer->dup.connection.generation == handle.generation;
}

static void dup_reset(struct active_peer *active_peer);

static enum mscpd_dup_refresh_result start_optical_refresh(
    void *context, uint16_t number, uint64_t *id);

/* A new MSCP$DUP connection starts with an idle server. Each host gets one
 * console; a second connection from the same host is disconnected. */
static void dup_connected(
    struct active_peer *active_peer,
    struct mscpd_scs_handle handle
)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_dup_console_info program;

    if (active_peer->dup.connected) {
        (void)printf("time_ms=%" PRIu64 " layer=dup peer=%zu"
            " action=refuse_second_console\n", runtime->now_ms,
            active_peer->index);
        (void)mscpd_scs_session_disconnect(active_peer->scs, handle, 0U,
            runtime->now_ms, process_scs_action, active_peer);
        return;
    }
    dup_reset(active_peer);
    memset(&program, 0, sizeof(program));
    program.node_name = runtime->options.node_name != NULL
        ? runtime->options.node_name : "";
    program.model = controller_identity(&runtime->options)->hardware_type;
    program.version = controller_identity(&runtime->options)->software_version;
    memcpy(program.system_id, runtime->options.local_scs_system_id, 6U);
    program.boot_seconds = (uint64_t)active_start_seconds;
    program.status = dup_status;
    program.status_context = runtime;
    program.refresh = start_optical_refresh;
    program.refresh_context = active_peer;
    mscpd_dup_server_init(&active_peer->dup.server, &program);
    active_peer->dup.connection = handle;
    active_peer->dup.connected = true;
}

static void dup_release_transfer(struct active_peer *active_peer)
{
    struct active_dup *dup = &active_peer->dup;

    dup->transfer_started = false;
    dup->packet_waiting = false;
    dup->receiving = false;
    if (dup->buffer_registered) {
        (void)mscpd_transfer_buffer_unregister(active_peer->transfer,
            dup->buffer_handle);
        dup->buffer_registered = false;
    }
}

static void dup_reset(struct active_peer *active_peer)
{
    struct active_dup *dup = &active_peer->dup;

    if (dup->transfer_started) {
        struct mscpd_transfer_completion completion;

        (void)mscpd_transfer_cancel(active_peer->transfer, dup->transfer,
            &completion);
    }
    dup_release_transfer(active_peer);
    mscpd_dup_server_reset(&dup->server);
}

static bool dup_reply(
    struct active_peer *active_peer,
    const uint8_t end[MSCPD_DUP_END_SIZE]
)
{
    return mscpd_scs_session_reply_application(active_peer->scs,
        active_peer->dup.connection,
        (struct mscpd_span){end, MSCPD_DUP_END_SIZE},
        active_peer->runtime->now_ms, process_scs_action, active_peer)
        == MSCPD_SCS_SESSION_OK;
}

/* Carry out what the DUP server asked for: a reply, or a block transfer
 * to or from the host buffer named in the command. */
static bool run_dup_action(
    struct active_peer *active_peer,
    const struct mscpd_dup_action *action
)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct active_dup *dup = &active_peer->dup;
    struct mscpd_scs_connection_info info;
    enum mscpd_transfer_buffer_access access;
    uint32_t response_id;

    if (action->type == MSCPD_DUP_ACTION_REPLY) {
        return dup_reply(active_peer, action->end);
    }
    access = action->type == MSCPD_DUP_ACTION_SEND_TO_HOST
        ? MSCPD_TRANSFER_BUFFER_READ : MSCPD_TRANSFER_BUFFER_WRITE;
    if (!mscpd_scs_session_connection_info(active_peer->scs, dup->connection,
            &info)
        || mscpd_transfer_buffer_register(active_peer->transfer,
            dup->connection.generation, action->data, action->data_size,
            access, &dup->buffer_handle) != MSCPD_TRANSFER_OK) {
        return false;
    }
    dup->buffer_registered = true;
    /* Reserve 0xd for DUP; the engine keys IDs by
     * connection generation only, which another connection can share. */
    response_id = UINT32_C(0xd0000000)
        | (++dup->transfers & UINT32_C(0x00ffffff));
    if (action->type == MSCPD_DUP_ACTION_SEND_TO_HOST) {
        uint8_t final_message[MSCPD_SCS_WIRE_HARD_MAX];
        size_t final_size = 0U;

        /* The end message follows the data. */
        if (mscpd_scs_session_prepare_reply_application(active_peer->scs,
                dup->connection,
                (struct mscpd_span){action->end, MSCPD_DUP_END_SIZE},
                runtime->now_ms,
                (struct mscpd_mut_span){final_message, sizeof(final_message)},
                &final_size) != MSCPD_SCS_SESSION_OK
            || mscpd_transfer_start_send_with_message(active_peer->transfer,
                dup->connection.generation, info.local_connection,
                response_id, dup->buffer_handle, 0U, action->buffer_name,
                action->buffer_offset, action->data_size,
                (struct mscpd_span){final_message, final_size},
                runtime->now_ms, &dup->transfer) != MSCPD_TRANSFER_OK) {
            return false;
        }
        dup->transfer_started = true;
        dup->receiving = false;
        return pump_all_transfers(active_peer);
    } else {
        struct mscpd_transfer_packet request;

        if (mscpd_transfer_start_receive(active_peer->transfer,
                dup->connection.generation, info.local_connection,
                response_id, dup->buffer_handle, 0U, action->buffer_name,
                action->buffer_offset, action->data_size, MSCPD_PPC_REQ_DAT0,
                runtime->now_ms, &dup->transfer, &request)
                != MSCPD_TRANSFER_OK) {
            return false;
        }
        dup->transfer_started = true;
        dup->receiving = true;
        dup->receive_size = action->data_size;
        if (!send_transfer_ppc(active_peer,
                (struct mscpd_span){request.bytes, request.size}, true,
                &dup->waiting_sequence)) {
            return false;
        }
        dup->packet_waiting = true;
        return true;
    }
}

/* A console fault ends that console session, not the controller. */
static void dup_fail(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_scs_connection_info info;

    (void)printf("time_ms=%" PRIu64 " layer=dup peer=%zu action=fail\n",
        runtime->now_ms, active_peer->index);
    dup_reset(active_peer);
    if (active_peer->dup.connected
        && mscpd_scs_session_connection_info(active_peer->scs,
            active_peer->dup.connection, &info)
        && info.state == MSCPD_SCS_CONNECTION_OPEN) {
        (void)mscpd_scs_session_disconnect(active_peer->scs,
            active_peer->dup.connection, 0U, runtime->now_ms,
            process_scs_action, active_peer);
    }
}

static void process_dup_message(
    struct active_peer *active_peer,
    const struct mscpd_scs_action *action
)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_dup_action dup_action;

    if (!dup_same_connection(active_peer, action->handle)) {
        if (mscpd_scs_session_release_application(active_peer->scs,
                action->handle, runtime->now_ms, process_scs_action,
                active_peer) != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
        }
        return;
    }
    mscpd_dup_server_command(&active_peer->dup.server, action->bytes,
        &dup_action);
    if (!run_dup_action(active_peer, &dup_action)) {
        dup_fail(active_peer);
    }
}

/* A failed transfer leaves the host waiting for an end message that will
 * not come, so it ends the console session. */
static void finish_dup_transfer(struct active_peer *active_peer, bool success)
{
    struct mscpd_dup_action dup_action;

    dup_release_transfer(active_peer);
    if (!success) {
        (void)mscpd_dup_server_transfer_done(&active_peer->dup.server, false,
            (uint64_t)time(NULL), &dup_action);
        dup_fail(active_peer);
    } else if (mscpd_dup_server_transfer_done(&active_peer->dup.server, true,
            (uint64_t)time(NULL), &dup_action)
        && !dup_reply(active_peer, dup_action.end)) {
        dup_fail(active_peer);
    }
}

static bool peer_failures_are_local(const struct active_runtime *runtime)
{
    return runtime->options.discover_peers || runtime->peer_count > 1U;
}

static bool data_transfer_enabled(const struct active_runtime *runtime)
{
    return runtime->options.mscp_enabled || runtime->options.tmscp_enabled;
}

static void request_peer_channel_close(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;

    if (runtime->shutting_down) {
        return;
    }
    if (!peer_failures_are_local(runtime)) {
        runtime->failed = true;
    } else {
        /* Defer closing until the NISCA callback returns: the transport may
         * currently be iterating over its reorder cache. */
        active_peer->channel_close_requested = true;
    }
}

static bool service_peer_channel_close(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;

    if (!active_peer->channel_close_requested) {
        return true;
    }
    active_peer->channel_close_requested = false;
    if (mscpd_nisca_peer_close(active_peer->peer, process_action, active_peer)
        != MSCPD_NISCA_OK) {
        runtime->failed = true;
        return false;
    }
    return !runtime->failed;
}

static uint8_t service_discovery_bit(enum mscpd_scs_service service)
{
    if (service != MSCPD_SCS_SERVICE_MSCP_DISK
        && service != MSCPD_SCS_SERVICE_TMSCP_TAPE) {
        return 0U;
    }
    return (uint8_t)(UINT8_C(1) << (unsigned int)service);
}

static bool service_connected(
    const struct active_peer *active_peer,
    enum mscpd_scs_service service
)
{
    if (service == MSCPD_SCS_SERVICE_MSCP_DISK) {
        return active_peer->current_mscp_connection_valid;
    }
    if (service == MSCPD_SCS_SERVICE_TMSCP_TAPE) {
        return active_peer->current_tmscp_connection_valid;
    }
    return false;
}

static void service_discovery_present(
    struct active_peer *active_peer,
    enum mscpd_scs_service service
)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t bit = service_discovery_bit(service);

    if (bit == 0U || service_connected(active_peer, service)) {
        return;
    }
    if (active_peer->service_discovery_recovery_used) {
        (void)printf("time_ms=%" PRIu64
            " layer=scs peer=%zu action=service_discovery_watchdog_suppressed"
            " service=%u reason=retry_used\n",
            runtime->now_ms, active_peer->index, (unsigned int)service);
        return;
    }
    active_peer->service_discovery_pending |= bit;
    if (active_peer->service_discovery_deadline_ms == 0U) {
        active_peer->service_discovery_deadline_ms = deadline_after_ms(
            runtime->now_ms, ACTIVE_SERVICE_DISCOVERY_WATCHDOG_MS);
        (void)printf("time_ms=%" PRIu64
            " layer=scs peer=%zu action=service_discovery_watchdog_armed"
            " pending=0x%02x timeout_ms=%" PRIu32 "\n",
            runtime->now_ms, active_peer->index,
            active_peer->service_discovery_pending,
            ACTIVE_SERVICE_DISCOVERY_WATCHDOG_MS);
    }
}

static void service_discovery_connected(
    struct active_peer *active_peer,
    enum mscpd_scs_service service
)
{
    uint8_t bit = service_discovery_bit(service);

    active_peer->service_discovery_pending &= (uint8_t)~bit;
    if (active_peer->service_discovery_pending == 0U) {
        active_peer->service_discovery_deadline_ms = 0U;
    }
}

static bool tick_service_discovery(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t unresolved = active_peer->service_discovery_pending;

    if (active_peer->service_discovery_deadline_ms == 0U
        || runtime->now_ms < active_peer->service_discovery_deadline_ms) {
        return true;
    }
    if (active_peer->current_mscp_connection_valid) {
        unresolved &= (uint8_t)~service_discovery_bit(
            MSCPD_SCS_SERVICE_MSCP_DISK);
    }
    if (active_peer->current_tmscp_connection_valid) {
        unresolved &= (uint8_t)~service_discovery_bit(
            MSCPD_SCS_SERVICE_TMSCP_TAPE);
    }
    if (unresolved == 0U) {
        active_peer->service_discovery_pending = 0U;
        active_peer->service_discovery_deadline_ms = 0U;
        return true;
    }
    if (peer_busy(active_peer)) {
        return true;
    }
    active_peer->service_discovery_pending = 0U;
    active_peer->service_discovery_deadline_ms = 0U;
    active_peer->service_discovery_recovery_used = true;
    ++active_peer->service_discovery_restarts;
    (void)printf("time_ms=%" PRIu64
        " layer=scs peer=%zu action=service_discovery_recovery"
        " unresolved=0x%02x restart_count=%" PRIu64 "\n",
        runtime->now_ms, active_peer->index, unresolved,
        active_peer->service_discovery_restarts);
    request_peer_channel_close(active_peer);
    return service_peer_channel_close(active_peer);
}

static void request_stop(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static void usage(const char *program)
{
    (void)fprintf(stderr,
        "Usage: %s --config /ABS/mscpd.yaml "
        "[--validate-config-only | --preflight-config "
        "[--preflight-wait-ms N]]\n"
        "       %s --interface IFACE --group N "
        "[--scs-system-id=ID] "
        "(--accept-cluster-peers N | "
        "--remote-mac MAC --remote-system ID --remote-scs-system ID "
        "[--remote2-mac MAC --remote2-system ID --remote2-scs-system ID]) "
        "--node-name NAME --cluster-password-file /ABS/PATH "
        "(--duration-ms N | --run-forever) "
        "[--scs-probe | --tmscp-probe | --lookup-process NAME | --cluster-connect | --cluster-status | --cluster-prepare | --cluster-join [--reconnect-seconds N] [--lock-directory-weight N] [--node-votes N] [--expected-votes N] [--quorum-disk RAW_DEVICE --quorum-lbn N --quorum-name VMS_DEVICE [--quorum-disk-votes N] [--quorum-interval SECONDS]] "
        "[--cluster-wait-ex NAME [--release-on-input] | --cluster-convert-ex NAME --release-on-input | --cluster-master-ex NAME --release-on-input [--release-value HEX32]] | "
        "--mscp-read-only (--read-only-image /ABS/PATH | "
        "(--read-only-unit N:/ABS/PATH | "
        "--read-only-block-unit N:/ABS/DEVICE | "
        "--read-only-optical-unit N:/ABS/DEVICE) [...]) --allocation-class N] "
        "[--mscp-read-write (--writable-image /ABS/PATH | "
        "(--read-only-unit N:/ABS/PATH | --writable-unit N:/ABS/PATH | "
        "--read-only-block-unit N:/ABS/DEVICE | "
        "--read-only-optical-unit N:/ABS/DEVICE | "
        "--writable-block-unit N:/ABS/DEVICE) [...]) "
        "--allocation-class N] "
        "(--controller-profile cmdnas-hsc|hsc50 | --node-profile unix-x86-64) "
        "--active-confirmed "
        "[--validate-config-only | --preflight-config "
        "[--preflight-wait-ms N]]\n",
        program, program);
}

static int hex_digit(char value)
{
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

static bool parse_address(const char *text, uint8_t result[6])
{
    size_t index;

    if (text == NULL || strlen(text) != 17U) {
        return false;
    }
    for (index = 0U; index < 6U; ++index) {
        int high = hex_digit(text[index * 3U]);
        int low = hex_digit(text[index * 3U + 1U]);

        if (high < 0 || low < 0 || (index != 5U && text[index * 3U + 2U] != ':')) {
            return false;
        }
        result[index] = (uint8_t)((unsigned int)high << 4U | (unsigned int)low);
    }
    return true;
}

static bool local_address_is_zero(const uint8_t address[6])
{
    static const uint8_t zero[6];

    return memcmp(address, zero, sizeof(zero)) == 0;
}

static bool resolve_local_identity(
    struct active_options *options,
    const uint8_t interface_mac[6]
)
{
    static const uint8_t ni_prefix[4] = {0xaaU, 0x00U, 0x04U, 0x00U};

    if (options == NULL || interface_mac == NULL
        || local_address_is_zero(interface_mac)
        || (interface_mac[0] & UINT8_C(1)) != 0U) {
        return false;
    }
    memcpy(options->local_ethernet, interface_mac, 6U);
    if (!options->local_scs_system_id_explicit) {
        memset(options->local_scs_system_id, 0,
            sizeof(options->local_scs_system_id));
        options->local_scs_system_id[0] = interface_mac[4];
        options->local_scs_system_id[1] = interface_mac[5];
    }
    if ((options->local_scs_system_id[0]
            | options->local_scs_system_id[1]) == 0U) {
        return false;
    }
    memcpy(options->local_system_id, ni_prefix, sizeof(ni_prefix));
    options->local_system_id[4] = options->local_scs_system_id[0];
    options->local_system_id[5] = options->local_scs_system_id[1];
    return true;
}

static bool parse_u32(const char *text, uint32_t minimum, uint32_t maximum, uint32_t *result)
{
    char *end = NULL;
    unsigned long value;

    errno = 0;
    value = strtoul(text, &end, 0);
    if (errno != 0 || end == text || *end != '\0'
        || value < minimum || value > maximum) {
        return false;
    }
    *result = (uint32_t)value;
    return true;
}

static bool add_unit_option(
    struct active_options *options,
    uint16_t unit_number,
    const char *path,
    bool writable,
    enum mscpd_storage_backend_type backend_type
)
{
    size_t index;

    if (options == NULL || path == NULL || path[0] != '/'
        || unit_number == 0U
        || unit_number > MSCPD_MSCP_TARGET_MAX_UNIT_NUMBER
        || options->unit_count >= MSCPD_MSCP_TARGET_MAX_UNITS
        || (backend_type != MSCPD_STORAGE_BACKEND_FILE_IMAGE
            && backend_type != MSCPD_STORAGE_BACKEND_BLOCK_DEVICE
            && backend_type != MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE)
        || (backend_type == MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE
            && writable)) {
        return false;
    }
    for (index = 0U; index < options->unit_count; ++index) {
        if (options->units[index].unit_number == unit_number) {
            return false;
        }
    }
    options->units[options->unit_count].unit_number = unit_number;
    options->units[options->unit_count].path = path;
    options->units[options->unit_count].writable = writable;
    options->units[options->unit_count].backend_type = backend_type;
    ++options->unit_count;
    return true;
}

static bool add_tape_option(
    struct active_options *options,
    uint16_t unit_number,
    const char *path,
    bool writable
)
{
    size_t index;

    if (options == NULL || path == NULL || path[0] != '/'
        || unit_number >= MSCPD_TMSCP_SLUN
        || options->tape_count >= MSCPD_TMSCP_TARGET_MAX_UNITS) {
        return false;
    }
    for (index = 0U; index < options->tape_count; ++index) {
        if (options->tapes[index].unit_number == unit_number) {
            return false;
        }
    }
    options->tapes[options->tape_count].unit_number = unit_number;
    options->tapes[options->tape_count].path = path;
    options->tapes[options->tape_count].writable = writable;
    ++options->tape_count;
    return true;
}

static bool parse_unit_option(
    struct active_options *options,
    const char *text,
    bool writable,
    enum mscpd_storage_backend_type backend_type
)
{
    uint32_t unit_number = 0U;
    size_t index = 0U;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    while (text[index] != '\0' && text[index] != ':') {
        unsigned int digit;

        if (text[index] < '0' || text[index] > '9') {
            return false;
        }
        digit = (unsigned int)(text[index] - '0');
        if (unit_number
            > (MSCPD_MSCP_TARGET_MAX_UNIT_NUMBER - digit) / 10U) {
            return false;
        }
        unit_number = unit_number * 10U + digit;
        ++index;
    }
    if (index == 0U || text[index] != ':' || text[index + 1U] != '/') {
        return false;
    }
    return add_unit_option(options, (uint16_t)unit_number,
        text + index + 1U, writable, backend_type);
}

static bool node_name_valid(const char *name)
{
    size_t length;
    size_t index;

    if (name == NULL) {
        return false;
    }
    length = strlen(name);
    if (length == 0U || length > 7U) {
        return false;
    }
    for (index = 0U; index < length; ++index) {
        unsigned char value = (unsigned char)name[index];
        if (!isupper(value) && !isdigit(value) && value != '$' && value != '_') {
            return false;
        }
    }
    return true;
}

static bool options_complete(const struct active_options *options)
{
    static const uint8_t zero[6];

    return options->interface_name != NULL
        && options->cluster_password_path != NULL
        && options->cluster_password_path[0] == '/'
        && node_name_valid(options->node_name)
        && options->group != 0U
        && (!options->local_scs_system_id_explicit
            || (memcmp(options->local_scs_system_id, zero, sizeof(zero)) != 0
                && (options->local_scs_system_id[0]
                    | options->local_scs_system_id[1]) != 0U))
        && options->maximum_peers >= 1U
        && options->maximum_peers <= ACTIVE_MAX_PEERS
        && (options->discover_peers
            || (options->remote_count >= 1U
                && options->remote_count <= ACTIVE_MAX_STATIC_PEERS
                && memcmp(options->remote_ethernet[0], zero, sizeof(zero)) != 0
                && memcmp(options->remote_system_id[0], zero, sizeof(zero)) != 0
                && memcmp(options->remote_scs_system_id[0], zero,
                    sizeof(zero)) != 0))
        && ((options->duration_ms != 0U) != options->run_forever)
        && (!options->run_forever
            || options->mscp_enabled || options->tmscp_enabled || options->cluster_probe == CLUSTER_JOIN)
        && options->active_confirmed;
}

static bool parse_yaml_options(
    int argc,
    char **argv,
    struct active_options *result
)
{
    struct mscpd_config_error error;
    enum mscpd_config_status status;
    int argument;
    size_t index;
    bool wait_seen = false;

    if (argc < 3 || strcmp(argv[1], "--config") != 0) {
        return false;
    }
    for (argument = 3; argument < argc; ++argument) {
        if (strcmp(argv[argument], "--validate-config-only") == 0
            && !result->validate_config_only) {
            result->validate_config_only = true;
        } else if (strcmp(argv[argument], "--preflight-config") == 0
            && !result->preflight_config) {
            result->preflight_config = true;
        } else if (strcmp(argv[argument], "--preflight-wait-ms") == 0
            && !wait_seen && argument + 1 < argc
            && parse_u32(argv[++argument], 1U,
                ACTIVE_PREFLIGHT_WAIT_MAX_MS,
                &result->preflight_wait_ms)) {
            wait_seen = true;
        } else {
            return false;
        }
    }
    if ((result->validate_config_only && result->preflight_config)
        || (result->preflight_wait_ms != 0U && !result->preflight_config)) {
        return false;
    }
    status = mscpd_config_load_file(argv[2], &result->loaded_config, &error);
    if (status == MSCPD_CONFIG_OK) {
        status = mscpd_config_validate_runtime(&result->loaded_config, &error);
    }
    if (status != MSCPD_CONFIG_OK) {
        (void)fprintf(stderr,
            "Configuration rejected: status=%s line=%zu reason=%s\n",
            mscpd_config_status_name(status), error.line,
            error.message[0] != '\0' ? error.message : "unspecified");
        return false;
    }
    result->interface_name = result->loaded_config.interface_name;
    result->cluster_password_path = result->loaded_config.password_file;
    result->node_name = result->loaded_config.node_name;
    result->group = result->loaded_config.group;
    result->maximum_peers = result->loaded_config.maximum_peers;
    result->discover_peers = true;
    result->allocation_class = result->loaded_config.allocation_class;
    result->run_forever = true;
    result->active_confirmed = true;
    result->hsc50 = strcmp(result->loaded_config.controller_profile, "hsc50") == 0;
    result->console_enabled = result->loaded_config.console;
    if (result->loaded_config.scs_system_id_explicit) {
        memcpy(result->local_scs_system_id,
            result->loaded_config.scs_system_id,
            sizeof(result->local_scs_system_id));
        result->local_scs_system_id_explicit = true;
    }
    for (index = 0U; index < result->loaded_config.device_count; ++index) {
        const struct mscpd_config_device *device
            = &result->loaded_config.devices[index];
        bool writable = device->access == MSCPD_CONFIG_ACCESS_READ_WRITE;

        if (device->service == MSCPD_CONFIG_SERVICE_TMSCP) {
            if (!add_tape_option(result, device->unit, device->path,
                    writable)) {
                return false;
            }
            result->tmscp_enabled = true;
            result->tmscp_writable = result->tmscp_writable || writable;
        } else {
            enum mscpd_storage_backend_type backend_type;

            if (device->backend == MSCPD_CONFIG_BACKEND_FILE_IMAGE) {
                backend_type = MSCPD_STORAGE_BACKEND_FILE_IMAGE;
            } else if (device->backend == MSCPD_CONFIG_BACKEND_BLOCK_DEVICE) {
                backend_type = MSCPD_STORAGE_BACKEND_BLOCK_DEVICE;
            } else {
                backend_type = MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE;
            }
            if (!add_unit_option(result, device->unit, device->path,
                    writable, backend_type)) {
                return false;
            }
            result->units[result->unit_count - 1U].drive_profile = device->drive_profile;
            result->mscp_enabled = true;
            result->mscp_writable = result->mscp_writable || writable;
        }
    }
    return options_complete(result);
}

static bool parse_options(int argc, char **argv, struct active_options *result)
{
    uint32_t value;
    bool profile = false;
    bool configured_writable = false;
    bool reconnect_option = false;
    bool quorum_lbn_set = false, quorum_votes_set = false;
    bool weight_option = false, node_votes_option = false, expected_votes_option = false;
    bool legacy_image = false;
    bool explicit_units = false;
    bool remote2_mac = false;
    bool remote2_system = false;
    bool remote2_scs_system = false;
    bool remote_mac = false;
    bool remote_system = false;
    bool remote_scs_system = false;
    bool discover_peers = false;
    bool scs_system_id_option = false;
    int index;

    memset(result, 0, sizeof(*result));
    result->quorum_disk_votes = 1U;
    result->expected_votes = 1U;
    result->reconnect_seconds = 20U; /* OpenVMS RECNXINTERVAL default. */
    if (argc >= 2 && strcmp(argv[1], "--config") == 0) {
        return parse_yaml_options(argc, argv, result);
    }
    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--interface") == 0 && index + 1 < argc) {
            result->interface_name = argv[++index];
        } else if (strcmp(argv[index], "--group") == 0 && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, UINT32_C(0xfeff), &value)) {
                return false;
            }
            result->group = (uint16_t)value;
        } else if (strncmp(argv[index], "--scs-system-id=", 16U) == 0) {
            const char *system_id = argv[index] + 16U;

            if (scs_system_id_option) {
                return false;
            }
            scs_system_id_option = true;
            if (system_id[0] != '\0') {
                if (!parse_address(system_id, result->local_scs_system_id)) {
                    return false;
                }
                result->local_scs_system_id_explicit = true;
            }
        } else if (strcmp(argv[index], "--scs-system-id") == 0
            && index + 1 < argc) {
            if (scs_system_id_option
                || !parse_address(argv[++index], result->local_scs_system_id)) {
                return false;
            }
            scs_system_id_option = true;
            result->local_scs_system_id_explicit = true;
        } else if (strcmp(argv[index], "--remote-mac") == 0 && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_ethernet[0])) {
                return false;
            }
            remote_mac = true;
        } else if (strcmp(argv[index], "--remote-system") == 0 && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_system_id[0])) {
                return false;
            }
            remote_system = true;
        } else if (strcmp(argv[index], "--remote-scs-system") == 0
            && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_scs_system_id[0])) {
                return false;
            }
            remote_scs_system = true;
        } else if (strcmp(argv[index], "--accept-cluster-peers") == 0
            && index + 1 < argc) {
            if (discover_peers
                || !parse_u32(argv[++index], 1U, ACTIVE_MAX_PEERS, &value)) {
                return false;
            }
            result->maximum_peers = (size_t)value;
            result->discover_peers = true;
            discover_peers = true;
        } else if (strcmp(argv[index], "--remote2-mac") == 0
            && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_ethernet[1])) {
                return false;
            }
            remote2_mac = true;
        } else if (strcmp(argv[index], "--remote2-system") == 0
            && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_system_id[1])) {
                return false;
            }
            remote2_system = true;
        } else if (strcmp(argv[index], "--remote2-scs-system") == 0
            && index + 1 < argc) {
            if (!parse_address(argv[++index], result->remote_scs_system_id[1])) {
                return false;
            }
            remote2_scs_system = true;
        } else if (strcmp(argv[index], "--node-name") == 0 && index + 1 < argc) {
            result->node_name = argv[++index];
        } else if (strcmp(argv[index], "--cluster-password-file") == 0
            && index + 1 < argc) {
            result->cluster_password_path = argv[++index];
        } else if (strcmp(argv[index], "--duration-ms") == 0 && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, UINT32_C(3600000),
                &result->duration_ms)) {
                return false;
            }
        } else if (strcmp(argv[index], "--lock-directory-weight") == 0 && index + 1 < argc) {
            if (weight_option || !parse_u32(argv[++index], 0U, UINT8_MAX, &value))
                return false;
            weight_option = true;
            result->lock_directory_weight = (uint8_t)value;
        } else if (strcmp(argv[index], "--quorum-disk") == 0 && index + 1 < argc) {
            if (result->quorum_disk || !argv[index + 1][0]) return false;
            result->quorum_disk = argv[++index];
        } else if (strcmp(argv[index], "--quorum-name") == 0 && index + 1 < argc) {
            const char *name = argv[++index];
            size_t length = strlen(name);
            if (!length || length >= sizeof(result->quorum_name) || result->quorum_name[0]) return false;
            result->quorum_name[0] = (uint8_t)length;
            memcpy(result->quorum_name + 1, name, length);
        } else if (strcmp(argv[index], "--quorum-lbn") == 0 && index + 1 < argc) {
            if (quorum_lbn_set || !parse_u32(argv[++index], 0U, UINT32_MAX - 1U, &result->quorum_lbn)) return false;
            quorum_lbn_set = true;
        } else if (strcmp(argv[index], "--quorum-interval") == 0 && index + 1 < argc) {
            if (result->quorum_interval_ms || !parse_u32(argv[++index], 1U, 32767U, &value)) return false;
            result->quorum_interval_ms = value * 1000U;
        } else if (strcmp(argv[index], "--quorum-disk-votes") == 0 && index + 1 < argc) {
            if (quorum_votes_set || !parse_u32(argv[++index], 0U, 127U, &value)) return false;
            result->quorum_disk_votes = (uint16_t)value;
            quorum_votes_set = true;
        } else if (strcmp(argv[index], "--node-votes") == 0 && index + 1 < argc) {
            if (node_votes_option || !parse_u32(argv[++index], 0U, 127U, &value)) return false;
            result->node_votes = (uint16_t)value;
            node_votes_option = true;
        } else if (strcmp(argv[index], "--expected-votes") == 0 && index + 1 < argc) {
            if (expected_votes_option || !parse_u32(argv[++index], 1U, 127U, &value)) return false;
            result->expected_votes = (uint16_t)value;
            expected_votes_option = true;
        } else if (strcmp(argv[index], "--reconnect-seconds") == 0 && index + 1 < argc) {
            if (reconnect_option || !parse_u32(argv[++index], 1U, UINT16_MAX, &result->reconnect_seconds)) {
                return false;
            }
            reconnect_option = true;
        } else if (strcmp(argv[index], "--run-forever") == 0) {
            if (result->run_forever) {
                return false;
            }
            result->run_forever = true;
        } else if (strcmp(argv[index], "--lookup-process") == 0 && index + 1 < argc) {
            const char *name = argv[++index];
            size_t length = strlen(name);
            if (result->scs_probe || length == 0U || length > MSCPD_SCS_PROCESS_NAME_SIZE) {
                return false;
            }
            result->scs_probe = true;
            result->lookup_process = name;
        } else if (strcmp(argv[index], "--release-on-input") == 0) {
            if (result->release_on_input) {
                return false;
            }
            result->release_on_input = true;
        } else if (strcmp(argv[index], "--release-value") == 0 && index + 1 < argc) {
            const char *hex = argv[++index];
            if (result->has_release_value || strlen(hex) != 2U * sizeof(result->release_value)) {
                return false;
            }
            for (size_t i = 0; i < sizeof(result->release_value); ++i) {
                int hi = hex_digit(hex[2U * i]), lo = hex_digit(hex[2U * i + 1U]);
                if (hi < 0 || lo < 0) {
                    return false;
                }
                result->release_value[i] = (uint8_t)(hi * 16 + lo);
            }
            result->has_release_value = true;
        } else if ((strcmp(argv[index], "--cluster-wait-ex") == 0 || strcmp(argv[index], "--cluster-master-ex") == 0
                       || strcmp(argv[index], "--cluster-convert-ex") == 0)
            && index + 1 < argc) {
            result->master_ex = strcmp(argv[index], "--cluster-master-ex") == 0;
            result->convert_ex = strcmp(argv[index], "--cluster-convert-ex") == 0;
            const char *name = argv[++index];
            if (result->lock_name != NULL || !*name || strlen(name) > 31U) {
                return false;
            }
            result->lock_name = name;
        } else if (strcmp(argv[index], "--cluster-connect") == 0
            || strcmp(argv[index], "--cluster-status") == 0 || strcmp(argv[index], "--cluster-prepare") == 0
            || strcmp(argv[index], "--cluster-join") == 0) {
            if (result->scs_probe) {
                return false;
            }
            if (strcmp(argv[index], "--cluster-connect") == 0) {
                result->cluster_probe = CLUSTER_CONNECT;
            } else if (strcmp(argv[index], "--cluster-status") == 0) {
                result->cluster_probe = CLUSTER_STATUS;
            } else if (strcmp(argv[index], "--cluster-join") == 0) {
                result->cluster_probe = CLUSTER_JOIN;
            } else {
                result->cluster_probe = CLUSTER_PREPARE;
            }
            result->scs_probe = true;
        } else if (strcmp(argv[index], "--scs-probe") == 0) {
            if (result->lookup_process != NULL || result->cluster_probe != CLUSTER_NONE) {
                return false;
            }
            result->scs_probe = true;
        } else if (strcmp(argv[index], "--tmscp-probe") == 0) {
            if (result->lookup_process != NULL || result->cluster_probe != CLUSTER_NONE) {
                return false;
            }
            result->scs_probe = true;
            result->tmscp_probe = true;
        } else if (strcmp(argv[index], "--mscp-read-only") == 0) {
            if (result->mscp_enabled) {
                return false;
            }
            result->mscp_enabled = true;
        } else if (strcmp(argv[index], "--mscp-read-write") == 0) {
            if (result->mscp_enabled) {
                return false;
            }
            result->mscp_enabled = true;
            result->mscp_writable = true;
        } else if (strcmp(argv[index], "--read-only-image") == 0
            && index + 1 < argc) {
            if (legacy_image || explicit_units
                || !add_unit_option(result, 1U, argv[index + 1], false,
                    MSCPD_STORAGE_BACKEND_FILE_IMAGE)) {
                return false;
            }
            ++index;
            legacy_image = true;
        } else if (strcmp(argv[index], "--writable-image") == 0
            && index + 1 < argc) {
            if (legacy_image || explicit_units
                || !add_unit_option(result, 1U, argv[index + 1], true,
                    MSCPD_STORAGE_BACKEND_FILE_IMAGE)) {
                return false;
            }
            ++index;
            legacy_image = true;
            configured_writable = true;
        } else if (strcmp(argv[index], "--read-only-unit") == 0
            && index + 1 < argc) {
            if (legacy_image
                || !parse_unit_option(result, argv[++index], false,
                    MSCPD_STORAGE_BACKEND_FILE_IMAGE)) {
                return false;
            }
            explicit_units = true;
        } else if (strcmp(argv[index], "--writable-unit") == 0
            && index + 1 < argc) {
            if (legacy_image
                || !parse_unit_option(result, argv[++index], true,
                    MSCPD_STORAGE_BACKEND_FILE_IMAGE)) {
                return false;
            }
            explicit_units = true;
            configured_writable = true;
        } else if (strcmp(argv[index], "--read-only-block-unit") == 0
            && index + 1 < argc) {
            if (legacy_image
                || !parse_unit_option(result, argv[++index], false,
                    MSCPD_STORAGE_BACKEND_BLOCK_DEVICE)) {
                return false;
            }
            explicit_units = true;
        } else if (strcmp(argv[index], "--writable-block-unit") == 0
            && index + 1 < argc) {
            if (legacy_image
                || !parse_unit_option(result, argv[++index], true,
                    MSCPD_STORAGE_BACKEND_BLOCK_DEVICE)) {
                return false;
            }
            explicit_units = true;
            configured_writable = true;
        } else if (strcmp(argv[index], "--read-only-optical-unit") == 0
            && index + 1 < argc) {
            if (legacy_image
                || !parse_unit_option(result, argv[++index], false,
                    MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE)) {
                return false;
            }
            explicit_units = true;
        } else if (strcmp(argv[index], "--allocation-class") == 0
            && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, UINT8_MAX, &value)) {
                return false;
            }
            result->allocation_class = (uint8_t)value;
        } else if (strcmp(argv[index], "--controller-profile") == 0
            && index + 1 < argc) {
            result->hsc50 = strcmp(argv[++index], "hsc50") == 0;
            if (profile || (!result->hsc50 && strcmp(argv[index], "cmdnas-hsc") != 0)) {
                return false;
            }
            profile = true;
        } else if (strcmp(argv[index], "--node-profile") == 0 && index + 1 < argc) {
#if defined(__x86_64__) && (defined(__linux__) || defined(__NetBSD__))
            if (profile || strcmp(argv[++index], "unix-x86-64") != 0) {
                return false;
            }
            struct utsname host;
            if (uname(&host) != 0) {
                return false;
            }
            memset(result->unix_release, ' ', sizeof(result->unix_release));
            memcpy(result->unix_release, host.release,
                strnlen(host.release, sizeof(result->unix_release)));
            result->unix_node = true;
            profile = true;
#else
            return false;
#endif
        } else if (strcmp(argv[index], "--active-confirmed") == 0) {
            if (result->active_confirmed) {
                return false;
            }
            result->active_confirmed = true;
        } else if (strcmp(argv[index], "--validate-config-only") == 0) {
            result->validate_config_only = true;
        } else if (strcmp(argv[index], "--preflight-config") == 0) {
            result->preflight_config = true;
        } else if (strcmp(argv[index], "--preflight-wait-ms") == 0
            && index + 1 < argc) {
            if (result->preflight_wait_ms != 0U
                || !parse_u32(argv[++index], 1U,
                    ACTIVE_PREFLIGHT_WAIT_MAX_MS,
                    &result->preflight_wait_ms)) {
                return false;
            }
        } else {
            return false;
        }
    }
    if (remote_mac != remote_system || remote_system != remote_scs_system) {
        return false;
    }
    result->remote_count = remote_mac
        ? (remote2_mac && remote2_system && remote2_scs_system ? 2U : 1U)
        : 0U;
    if (!result->discover_peers) {
        result->maximum_peers = result->remote_count;
    }
    return profile
        && ((result->quorum_disk != NULL) == quorum_lbn_set)
        && ((result->quorum_disk != NULL) == (result->quorum_name[0] != 0U))
        && (!(result->quorum_disk || quorum_votes_set || result->quorum_interval_ms) || result->cluster_probe == CLUSTER_JOIN)
        && (!(quorum_votes_set || result->quorum_interval_ms) || result->quorum_disk)
        && (!(reconnect_option || weight_option || node_votes_option || expected_votes_option) || result->cluster_probe == CLUSTER_JOIN)
        && (!result->release_on_input || result->lock_name != NULL)
        && (!(result->master_ex || result->convert_ex) || result->release_on_input)
        && (!result->has_release_value || result->master_ex)
        && (!result->lock_name || result->cluster_probe == CLUSTER_JOIN)
        && (result->cluster_probe == CLUSTER_NONE || result->unix_node)
        && (!result->unix_node || ((result->lookup_process != NULL || result->cluster_probe != CLUSTER_NONE)
            && (!result->run_forever || result->cluster_probe == CLUSTER_JOIN)
            && !result->tmscp_enabled && !result->console_enabled))
        && (discover_peers != remote_mac)
        && (remote2_mac == remote2_system)
        && (remote2_system == remote2_scs_system)
        && (result->discover_peers || result->remote_count == 1U
            || (memcmp(result->remote_ethernet[0], result->remote_ethernet[1], 6U) != 0
                && memcmp(result->remote_system_id[0],
                    result->remote_system_id[1], 6U) != 0
                && memcmp(result->remote_scs_system_id[0],
                    result->remote_scs_system_id[1], 6U) != 0))
        && configured_writable == result->mscp_writable
        && (!result->discover_peers
            || (result->run_forever && result->mscp_enabled) || result->cluster_probe == CLUSTER_JOIN)
        && !(result->mscp_enabled && result->scs_probe)
        && (!result->mscp_enabled
            || (result->unit_count != 0U
                && result->allocation_class != 0U))
        && (result->unit_count == 0U || result->mscp_enabled)
        && (result->allocation_class == 0U || result->mscp_enabled)
        && !(result->validate_config_only && result->preflight_config)
        && (result->preflight_wait_ms == 0U || result->preflight_config)
        && options_complete(result);
}

static void clear_secret(void *data, size_t length)
{
    volatile uint8_t *bytes = data;

    while (length != 0U) {
        *bytes++ = 0U;
        --length;
    }
}

static bool read_cluster_password(
    const char *path,
    uint8_t result[MSCPD_NISCA_AUTHORIZATION_SIZE]
)
{
    struct stat status;
    uint8_t bytes[MSCPD_NISCA_CLUSTER_PASSWORD_MAX + 3U];
    size_t done = 0U;
    int descriptor;
    const char *failure = NULL;

    descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0) {
        (void)fprintf(stderr, "Cannot open cluster password file '%s': %s\n",
            path, strerror(errno));
        return false;
    }
    if (fstat(descriptor, &status) != 0) {
        failure = strerror(errno);
    } else if (!S_ISREG(status.st_mode)) {
        failure = "expected a regular file";
    } else if ((status.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        failure = "group or other permissions set (use 0600)";
    }
    while (failure == NULL && done < sizeof(bytes)) {
        ssize_t count = read(descriptor, bytes + done, sizeof(bytes) - done);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            failure = strerror(errno);
            break;
        }
        if (count == 0) {
            break;
        }
        done += (size_t)count;
    }
    if (failure != NULL) {
        (void)fprintf(stderr, "Cannot read cluster password file '%s': %s\n", path, failure);
    }
    if (close(descriptor) != 0) {
        (void)fprintf(stderr, "Cannot close cluster password file '%s': %s\n",
            path, strerror(errno));
        clear_secret(bytes, sizeof(bytes));
        return false;
    }
    if (failure == NULL) {
        if (done != 0U && bytes[done - 1U] == '\n') {
            --done;
            if (done != 0U && bytes[done - 1U] == '\r') {
                --done;
            }
        }
        if (mscpd_nisca_authorization_from_password(bytes, done, result)
                != MSCPD_NISCA_AUTHORIZATION_OK) {
            failure = "invalid password length or character";
            (void)fprintf(stderr, "Cluster password file '%s': %s\n", path, failure);
        }
    }
    clear_secret(bytes, sizeof(bytes));
    return failure == NULL;
}

enum active_preflight_status {
    ACTIVE_PREFLIGHT_READY = 0,
    ACTIVE_PREFLIGHT_RETRY,
    ACTIVE_PREFLIGHT_REJECTED
};

static bool preflight_storage_retryable(
    const struct mscpd_storage_result *result
)
{
    if (result == NULL) {
        return false;
    }
    if (result->status == MSCPD_STORAGE_LOCKED
        || result->status == MSCPD_STORAGE_BACKEND_CHANGED) {
        return true;
    }
    return result->status == MSCPD_STORAGE_IO
        && (result->saved_errno == ENOENT
            || result->saved_errno == ENODEV
            || result->saved_errno == ENXIO
#ifdef ENOMEDIUM
            || result->saved_errno == ENOMEDIUM
#endif
            || result->saved_errno == EBUSY
            || result->saved_errno == EAGAIN);
}

static bool storage_result_requires_restart(
    const struct mscpd_storage_result *result
)
{
    return result != NULL
        && result->status == MSCPD_STORAGE_BACKEND_CHANGED;
}

static void report_backend_failure(const char *kind, const char *operation,
    const char *path, const char *status, int error)
{
    (void)fprintf(stderr, "Cannot %s %s '%s': %s%s%s\n", operation, kind, path,
        status, error == 0 ? "" : " - ", error == 0 ? "" : strerror(error));
}

static const struct mscpd_drive_profile *resolve_drive_profile(
    const struct active_unit_option *option, uint64_t blocks)
{
    const struct mscpd_drive_profile *drive = option->drive_profile;

    if (drive != NULL && blocks != drive->blocks) {
        (void)fprintf(stderr, "Warning: unit %u drive_profile=%s expects %" PRIu32
            " blocks, backend has %" PRIu64 " blocks, using generic\n",
            (unsigned int)option->unit_number, drive->name, drive->blocks, blocks);
        return NULL;
    }
    return drive;
}

static enum active_preflight_status preflight_runtime_backends_once(
    const struct active_options *options
)
{
    uint8_t authorization[MSCPD_NISCA_AUTHORIZATION_SIZE];
    struct mscpd_storage *storages[MSCPD_MSCP_TARGET_MAX_UNITS] = {NULL};
    struct mscpd_storage_info infos[MSCPD_MSCP_TARGET_MAX_UNITS];
    struct mscpd_tape *tapes[MSCPD_TMSCP_TARGET_MAX_UNITS] = {NULL};
    struct mscpd_tape_info tape_infos[MSCPD_TMSCP_TARGET_MAX_UNITS];
    enum active_preflight_status status = ACTIVE_PREFLIGHT_READY;

    bool valid = read_cluster_password(options->cluster_password_path,
        authorization);
    clear_secret(authorization, sizeof(authorization));
    if (!valid) {
        return ACTIVE_PREFLIGHT_REJECTED;
    }
    for (size_t index = 0U; index < options->unit_count; ++index) {
        const struct mscpd_storage_config config = {
            .type = options->units[index].backend_type,
            .path = options->units[index].path,
            .mode = options->units[index].writable ? MSCPD_STORAGE_READ_WRITE
                : MSCPD_STORAGE_READ_ONLY,
            .block_size = MSCPD_STORAGE_BLOCK_SIZE
        };
        struct mscpd_storage_result result = mscpd_storage_open_config(
            &config, &storages[index]);

        if (result.status != MSCPD_STORAGE_OK) {
            report_backend_failure("disk", "open", config.path,
                mscpd_storage_status_name(result.status), result.saved_errno);
            status = preflight_storage_retryable(&result)
                ? ACTIVE_PREFLIGHT_RETRY : ACTIVE_PREFLIGHT_REJECTED;
            valid = false;
            break;
        }
        result = mscpd_storage_info(storages[index], &infos[index]);
        if (result.status != MSCPD_STORAGE_OK) {
            report_backend_failure("disk", "inspect", config.path,
                mscpd_storage_status_name(result.status), result.saved_errno);
            status = ACTIVE_PREFLIGHT_REJECTED;
            valid = false;
            break;
        }
        if (infos[index].block_count > MSCPD_MSCP_GEOMETRY_MAX_BLOCKS) {
            (void)fprintf(stderr, "Disk '%s': %" PRIu64 " blocks exceed OpenVMS geometry limit %" PRIu32 "\n",
                config.path, infos[index].block_count, MSCPD_MSCP_GEOMETRY_MAX_BLOCKS);
            valid = false;
            status = ACTIVE_PREFLIGHT_REJECTED;
            break;
        }
        (void)resolve_drive_profile(&options->units[index], infos[index].block_count);
        for (size_t previous = 0U; previous < index; ++previous) {
            if (mscpd_storage_same_identity(
                    &infos[previous], &infos[index])) {
                (void)fprintf(stderr, "Duplicate disk paths '%s' and '%s' refer to the same device\n",
                    options->units[previous].path, config.path);
                valid = false;
                status = ACTIVE_PREFLIGHT_REJECTED;
                break;
            }
        }
        if (!valid) {
            break;
        }
    }
    for (size_t index = 0U; valid && index < options->tape_count; ++index) {
        const struct mscpd_tape_config config = {
            .path = options->tapes[index].path,
            .mode = options->tapes[index].writable
                ? MSCPD_TAPE_READ_WRITE : MSCPD_TAPE_READ_ONLY
        };
        struct mscpd_tape_result result = mscpd_tape_open(
            &config, &tapes[index]);

        if (result.status != MSCPD_TAPE_OK) {
            report_backend_failure("tape", "open", config.path,
                mscpd_tape_status_name(result.status), result.saved_errno);
            valid = false;
            status = ACTIVE_PREFLIGHT_REJECTED;
            break;
        }
        result = mscpd_tape_probe(tapes[index], &tape_infos[index]);
        if (result.status != MSCPD_TAPE_OK
            && result.status != MSCPD_TAPE_NO_MEDIA) {
            report_backend_failure("tape", "probe", config.path,
                mscpd_tape_status_name(result.status), result.saved_errno);
            valid = false;
            status = ACTIVE_PREFLIGHT_REJECTED;
            break;
        }
        for (size_t previous = 0U; previous < index; ++previous) {
            if (tape_infos[previous].device == tape_infos[index].device) {
                (void)fprintf(stderr, "Duplicate tape paths '%s' and '%s' refer to the same device\n",
                    options->tapes[previous].path, config.path);
                valid = false;
                status = ACTIVE_PREFLIGHT_REJECTED;
                break;
            }
        }
    }
    for (size_t index = 0U; index < options->unit_count; ++index) {
        if (storages[index] != NULL) {
            struct mscpd_storage_result result = mscpd_storage_close(&storages[index]);
            if (result.status != MSCPD_STORAGE_OK) {
                report_backend_failure("disk", "close", options->units[index].path,
                    mscpd_storage_status_name(result.status), result.saved_errno);
                valid = false;
                status = ACTIVE_PREFLIGHT_REJECTED;
            }
        }
    }
    for (size_t index = 0U; index < options->tape_count; ++index) {
        if (tapes[index] != NULL) {
            struct mscpd_tape_result result = mscpd_tape_close(&tapes[index]);
            if (result.status != MSCPD_TAPE_OK) {
                report_backend_failure("tape", "close", options->tapes[index].path,
                    mscpd_tape_status_name(result.status), result.saved_errno);
                valid = false;
                status = ACTIVE_PREFLIGHT_REJECTED;
            }
        }
    }
    return valid ? ACTIVE_PREFLIGHT_READY : status;
}

static bool monotonic_ms(uint64_t *result);

static bool preflight_runtime_backends(const struct active_options *options)
{
    uint64_t now_ms = 0U;
    uint64_t deadline_ms;
    unsigned int attempt = 0U;

    if (options == NULL || !monotonic_ms(&now_ms)) {
        (void)fprintf(stderr, "Cannot start preflight timer\n");
        return false;
    }
    deadline_ms = now_ms > UINT64_MAX - options->preflight_wait_ms
        ? UINT64_MAX : now_ms + options->preflight_wait_ms;
    for (;;) {
        enum active_preflight_status status;

        ++attempt;
        status = preflight_runtime_backends_once(options);
        if (status == ACTIVE_PREFLIGHT_READY) {
            return true;
        }
        if (status != ACTIVE_PREFLIGHT_RETRY
            || options->preflight_wait_ms == 0U
            || !monotonic_ms(&now_ms) || now_ms >= deadline_ms) {
            return false;
        }
        (void)fprintf(stderr,
            "Runtime backends not ready: attempt=%u remaining_ms=%" PRIu64
            "\n", attempt, deadline_ms - now_ms);
        {
            uint64_t remaining_ms = deadline_ms - now_ms;
            uint32_t sleep_ms = remaining_ms < ACTIVE_PREFLIGHT_RETRY_MS
                ? (uint32_t)remaining_ms : ACTIVE_PREFLIGHT_RETRY_MS;
            struct timespec delay = {
                .tv_sec = (time_t)(sleep_ms / UINT32_C(1000)),
                .tv_nsec = (long)(sleep_ms % UINT32_C(1000)) * 1000000L
            };

            while (nanosleep(&delay, &delay) != 0) {
                if (errno != EINTR) {
                    return false;
                }
            }
        }
    }
}

static bool monotonic_ms(uint64_t *result)
{
    struct timespec value;
    uint64_t seconds;
    uint64_t milliseconds;
    uint64_t sample;

    if (result == NULL || clock_gettime(CLOCK_MONOTONIC, &value) != 0
        || value.tv_sec < 0 || value.tv_nsec < 0
        || value.tv_nsec >= 1000000000L) {
        return false;
    }
    seconds = (uint64_t)value.tv_sec;
    milliseconds = (uint64_t)value.tv_nsec / UINT64_C(1000000);
    if (seconds > (UINT64_MAX - milliseconds) / UINT64_C(1000)) {
        return false;
    }
    sample = seconds * UINT64_C(1000) + milliseconds;
    if (sample < *result) {
        return false;
    }
    *result = sample;
    return true;
}

static uint64_t deadline_after_ms(uint64_t now_ms, uint32_t interval_ms)
{
    return UINT64_MAX - now_ms < interval_ms
        ? UINT64_MAX : now_ms + interval_ms;
}

static bool random_bytes(uint8_t *output, size_t size)
{
    int descriptor = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t done = 0U;

    if (descriptor < 0) {
        return false;
    }
    while (done < size) {
        ssize_t count = read(descriptor, output + done, size - done);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(descriptor);
            return false;
        }
        if (count == 0) {
            (void)close(descriptor);
            return false;
        }
        done += (size_t)count;
    }
    return close(descriptor) == 0;
}

static uint32_t id_low(const uint8_t id[6])
{
    return (uint32_t)id[0]
        | (uint32_t)id[1] << 8U
        | (uint32_t)id[2] << 16U
        | (uint32_t)id[3] << 24U;
}

static uint16_t id_high(const uint8_t id[6])
{
    return (uint16_t)((uint16_t)id[4] | (uint16_t)((uint16_t)id[5] << 8U));
}

static void counted_text(uint8_t *output, size_t output_size, const char *text)
{
    size_t length = strlen(text);

    memset(output, 0, output_size);
    if (length > output_size - 1U) {
        length = output_size - 1U;
    }
    output[0] = (uint8_t)length;
    memcpy(output + 1U, text, length);
}

static bool build_cc_frame(
    const struct active_peer *active_peer,
    uint8_t type,
    bool multicast,
    uint8_t output[ACTIVE_FRAME_BYTES],
    size_t *result_size
)
{
    const struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;
    uint8_t group_address[6];

    memset(&envelope, 0, sizeof(envelope));
    memset(&cc, 0, sizeof(cc));
    mscpd_nisca_group_address(runtime->options.group, group_address);
    memcpy(envelope.destination_mac,
        multicast ? group_address
            : active_peer->transport_config.remote_ethernet, 6U);
    memcpy(envelope.source_mac, runtime->options.local_ethernet, 6U);
    envelope.pdu_length = MSCPD_NISCA_DX_SIZE + MSCPD_NISCA_CC15_SIZE;
    envelope.dx.destination_low = id_low(
        multicast ? group_address
            : active_peer->transport_config.remote_system_id);
    envelope.dx.destination_high = id_high(
        multicast ? group_address
            : active_peer->transport_config.remote_system_id);
    envelope.dx.group = runtime->options.group;
    envelope.dx.source_low = id_low(runtime->options.local_system_id);
    envelope.dx.source_high = id_high(runtime->options.local_system_id);

    cc.type = type;
    cc.flags = multicast ? 0xa0U : 0xb0U;
    cc.maintenance = ACTIVE_CC_MAINT;
    cc.minor = 5U;
    cc.major = 1U;
    counted_text(cc.node_name, sizeof(cc.node_name), runtime->options.node_name);
    cc.port_functions = ACTIVE_CC_PORT_FCN;
    cc.station_info = ACTIVE_CC_STA_INFO;
    cc.pipe_quota = 8U;
    cc.protocol_services = 3U;
    if (!multicast) {
        memcpy(cc.authorization, runtime->authorization, sizeof(cc.authorization));
        cc.channel_sequence = active_peer->transport_config.local_channel_sequence;
        cc.receive_cache = active_peer->transport_config.receive_cache;
    }
    cc.bus_buffer_size = 1426U;
    counted_text(cc.device_name, sizeof(cc.device_name), runtime->options.interface_name);
    memcpy(cc.lan_address, runtime->options.local_ethernet, sizeof(cc.lan_address));
    cc.device_type = 0U;
    cc.node_hardware_type = runtime->options.unix_node
        ? ACTIVE_CC_NODE_HW_X86_64 : ACTIVE_CC_NODE_HW_CMDNAS;
    cc.load_class = 100U;

    if (mscpd_nisca_encode_prefix(&envelope, MSCPD_NISCA_CC15_SIZE,
        (struct mscpd_mut_span){output, ACTIVE_FRAME_BYTES}, &error) != MSCPD_WIRE_OK
        || mscpd_nisca_encode_cc15(&cc,
            (struct mscpd_mut_span){output + MSCPD_NISCA_PREFIX_SIZE,
                ACTIVE_FRAME_BYTES - MSCPD_NISCA_PREFIX_SIZE},
            &error) != MSCPD_WIRE_OK) {
        return false;
    }
    *result_size = MSCPD_NISCA_PREFIX_SIZE + MSCPD_NISCA_CC15_SIZE;
    return true;
}

static bool send_cc(struct active_peer *active_peer, uint8_t type, bool multicast)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t frame[ACTIVE_FRAME_BYTES];
    size_t length = 0U;
    enum mscpd_packet_status status;

    if (!build_cc_frame(active_peer, type, multicast, frame, &length)) {
        return false;
    }
    status = mscpd_packet_send(runtime->packet, frame, length);
    memset(frame, 0, sizeof(frame));
    if (status != MSCPD_PACKET_OK) {
        (void)fprintf(stderr, "time_ms=%" PRIu64
            " layer=packet action=send_cc status=%s\n",
            runtime->now_ms, mscpd_packet_status_name(status));
        return false;
    }
    ++active_peer->sent_cc;
    FRAME_TRACE("time_ms=%" PRIu64 " layer=nisca channel=%u action=send_cc"
        " type=%s destination=%s\n",
        runtime->now_ms,
        (unsigned int)active_peer->transport_config.local_channel_sequence,
        mscpd_cc_type_name(type), multicast ? "group" : "peer");
    return true;
}

static bool send_group_hello(struct active_runtime *runtime)
{
    struct active_peer sender;

    if (!runtime->options.discover_peers) {
        return send_cc(&runtime->peers[0], MSCPD_CC_HELLO, true);
    }
    memset(&sender, 0, sizeof(sender));
    sender.runtime = runtime;
    if (!send_cc(&sender, MSCPD_CC_HELLO, true)) {
        return false;
    }
    return true;
}

static bool build_tr_frame(
    const struct active_peer *active_peer,
    struct mscpd_span ppc,
    uint8_t flags,
    uint32_t acknowledgement,
    uint32_t message_sequence,
    uint32_t last_accepted,
    uint8_t output[ACTIVE_FRAME_BYTES],
    size_t *result_size
)
{
    const struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    size_t body_size;

    if (!mscpd_checked_add_size(MSCPD_NISCA_TR15_SIZE, ppc.size, &body_size)
        || body_size > UINT16_MAX - MSCPD_NISCA_DX_SIZE) {
        return false;
    }
    memset(&envelope, 0, sizeof(envelope));
    memcpy(envelope.destination_mac,
        active_peer->transport_config.remote_ethernet, 6U);
    memcpy(envelope.source_mac, runtime->options.local_ethernet, 6U);
    envelope.pdu_length = (uint16_t)(MSCPD_NISCA_DX_SIZE + body_size);
    envelope.dx.destination_low = id_low(
        active_peer->transport_config.remote_system_id);
    envelope.dx.destination_high = id_high(
        active_peer->transport_config.remote_system_id);
    envelope.dx.group = runtime->options.group;
    envelope.dx.source_low = id_low(runtime->options.local_system_id);
    envelope.dx.source_high = id_high(runtime->options.local_system_id);
    memset(&tr, 0, sizeof(tr));
    tr.flags = flags;
    tr.ack_compat = (uint16_t)acknowledgement;
    tr.ack_sequence = acknowledgement;
    tr.remote_channel_sequence =
        mscpd_nisca_peer_remote_channel_sequence(active_peer->peer);
    if (ppc.size != 0U) {
        tr.sequence_compat = (uint16_t)message_sequence;
        tr.message_sequence = message_sequence;
    }
    tr.last_accepted = last_accepted;
    tr.flags_extension = ACTIVE_TR_LAST_ACCEPTED;
    tr.ppc = ppc;
    if (tr.remote_channel_sequence == 0U
        || mscpd_nisca_encode_prefix(&envelope, body_size,
            (struct mscpd_mut_span){output, ACTIVE_FRAME_BYTES}, &error)
            != MSCPD_WIRE_OK
        || mscpd_nisca_encode_tr15(&tr,
            (struct mscpd_mut_span){output + MSCPD_NISCA_PREFIX_SIZE,
                ACTIVE_FRAME_BYTES - MSCPD_NISCA_PREFIX_SIZE},
            &error) != MSCPD_WIRE_OK) {
        return false;
    }
    if (ppc.size != 0U) {
        memcpy(output + MSCPD_NISCA_PREFIX_SIZE + MSCPD_NISCA_TR15_SIZE,
            ppc.data, ppc.size);
    }
    *result_size = MSCPD_NISCA_PREFIX_SIZE + body_size;
    return true;
}

static bool send_tr(
    struct active_peer *active_peer,
    struct mscpd_span ppc,
    uint8_t flags,
    uint32_t acknowledgement,
    uint32_t message_sequence,
    uint32_t last_accepted,
    const char *kind
)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t frame[ACTIVE_FRAME_BYTES];
    size_t length = 0U;
    enum mscpd_packet_status status;

    if (!build_tr_frame(active_peer, ppc, flags, acknowledgement, message_sequence,
        last_accepted, frame, &length)) {
        return false;
    }
    status = mscpd_packet_send(runtime->packet, frame, length);
    memset(frame, 0, sizeof(frame));
    /* A retried frame still owns a transmit slot and has a retry timer.
     * Do not charge another credit or allocate a new sequence number. */
    if (status == MSCPD_PACKET_AGAIN
        && (flags & ACTIVE_TR_RETRANSMIT_FLAGS) == ACTIVE_TR_RETRANSMIT_FLAGS) {
        return true;
    }
    if (status == MSCPD_PACKET_AGAIN && flags == ACTIVE_TR_ACK_EXT) {
        if (!mscpd_nisca_peer_defer_ack(active_peer->peer)) {
            request_peer_channel_close(active_peer);
        }
        return true;
    }
    if (status != MSCPD_PACKET_OK) {
        return false;
    }
    ++active_peer->sent_tr;
    (void)kind; /* Used only by the debug trace. */
    FRAME_TRACE("time_ms=%" PRIu64 " layer=nisca action=send_tr kind=%s"
        " remote_channel=%u ack=%" PRIu32 "\n",
        runtime->now_ms, kind,
        (unsigned int)mscpd_nisca_peer_remote_channel_sequence(active_peer->peer),
        acknowledgement);
    return true;
}

static bool send_ppd(struct active_peer *active_peer, uint16_t type)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_ppd_start value;
    struct mscpd_ppc_view ppc;
    struct mscpd_wire_error error;
    uint8_t payload[MSCPD_PPD_START_SIZE];
    uint8_t ppc_bytes[1U + MSCPD_PPD_START_SIZE];
    size_t payload_size;

    memset(&value, 0, sizeof(value));
    if (type == MSCPD_PPD_ACK) {
        if (mscpd_ppd_encode_ack((struct mscpd_mut_span){payload, sizeof(payload)},
            &error) != MSCPD_WIRE_OK) {
            return false;
        }
        payload_size = 4U;
    } else {
        const struct mscpd_controller_identity *identity = controller_identity(&runtime->options);

        value.type = type;
        memcpy(value.system_id, runtime->options.local_scs_system_id, 6U);
        value.protocol = 1U;
        value.max_datagram = ACTIVE_PPD_MAX_DATAGRAM;
        value.max_message = ACTIVE_PPD_MAX_MESSAGE;
        memcpy(value.software_type, runtime->options.unix_node ? ACTIVE_UNIX_SOFTWARE : "HSC ", 4U);
        memcpy(value.software_version, runtime->options.unix_node
            ? runtime->options.unix_release : identity->software_version, 4U);
        value.software_incarnation = runtime->ppd_incarnation;
        memcpy(value.hardware_type, runtime->options.unix_node ? "X64 " : identity->hardware_type, 4U);
        if (runtime->options.unix_node) {
            memset(value.hardware_version, ' ', sizeof(value.hardware_version));
        } else {
            memcpy(value.hardware_version, identity->hardware_version, sizeof(value.hardware_version));
        }
        memset(value.node_name, ' ', sizeof(value.node_name));
        memcpy(value.node_name, runtime->options.node_name,
            strlen(runtime->options.node_name));
        value.current_time = 0U;
        if (mscpd_ppd_encode_start(&value,
            (struct mscpd_mut_span){payload, sizeof(payload)}, &error)
            != MSCPD_WIRE_OK) {
            return false;
        }
        payload_size = sizeof(payload);
    }
    ppc.opcode = MSCPD_PPC_SNT_DG;
    ppc.payload.data = payload;
    ppc.payload.size = payload_size;
    if (mscpd_ppc_encode(&ppc, (struct mscpd_mut_span){ppc_bytes, sizeof(ppc_bytes)},
        &error) != MSCPD_WIRE_OK) {
        return false;
    }
    return send_tr(active_peer, (struct mscpd_span){ppc_bytes, 1U + payload_size},
        ACTIVE_TR_DATA_EXT, 0U, 0U, 0U,
        FRAME_LABEL(type == MSCPD_PPD_START ? "PPD_START"
            : type == MSCPD_PPD_STACK ? "PPD_STACK" : "PPD_ACK"));
}

static bool send_scs(struct active_peer *active_peer, struct mscpd_span message)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_ppc_view ppc;
    struct mscpd_wire_error error;
    uint8_t ppc_bytes[1U + MSCPD_SCS_WIRE_HARD_MAX];
    uint8_t frame[ACTIVE_FRAME_BYTES];
    uint32_t sequence;
    uint32_t cached_sequence;
    uint32_t acknowledgement;
    uint32_t last_accepted;
    size_t frame_size;

    if (message.data == NULL || message.size > MSCPD_SCS_WIRE_HARD_MAX
        || mscpd_nisca_peer_next_transmit_sequence(active_peer->peer, &sequence)
            != MSCPD_NISCA_OK) {
        return false;
    }
    ppc.opcode = MSCPD_PPC_SNT_SEQ;
    ppc.payload = message;
    if (mscpd_ppc_encode(&ppc,
        (struct mscpd_mut_span){ppc_bytes, sizeof(ppc_bytes)}, &error)
        != MSCPD_WIRE_OK) {
        return false;
    }
    acknowledgement = mscpd_nisca_peer_receive_acknowledgement(active_peer->peer);
    last_accepted = mscpd_nisca_peer_receive_last_accepted(active_peer->peer);
    if (!build_tr_frame(active_peer,
        (struct mscpd_span){ppc_bytes, 1U + message.size},
        ACTIVE_TR_SEQUENCE_EXT, acknowledgement, sequence, last_accepted,
        frame, &frame_size)) {
        return false;
    }
    if (mscpd_nisca_peer_cache_transmit(active_peer->peer,
        (struct mscpd_span){frame, frame_size}, runtime->now_ms,
        &cached_sequence) != MSCPD_NISCA_OK || cached_sequence != sequence) {
        return false;
    }
    if (mscpd_packet_send(runtime->packet, frame, frame_size) != MSCPD_PACKET_OK) {
        return false;
    }
    ++active_peer->sent_tr;
    FRAME_TRACE("time_ms=%" PRIu64
        " layer=scs action=send sequence=%" PRIu32 " bytes=%zu\n",
        runtime->now_ms, sequence, message.size);
    return true;
}

static bool send_transfer_ppc(
    struct active_peer *active_peer,
    struct mscpd_span ppc,
    bool request_ack,
    uint32_t *result_sequence
)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t frame[ACTIVE_FRAME_BYTES];
    uint32_t sequence;
    uint32_t cached_sequence;
    uint32_t acknowledgement;
    uint32_t last_accepted;
    size_t frame_size;

    if (result_sequence == NULL || ppc.data == NULL || ppc.size == 0U
        || mscpd_nisca_peer_next_transmit_sequence(active_peer->peer, &sequence)
            != MSCPD_NISCA_OK) {
        return false;
    }
    acknowledgement = mscpd_nisca_peer_receive_acknowledgement(active_peer->peer);
    last_accepted = mscpd_nisca_peer_receive_last_accepted(active_peer->peer);
    if (!build_tr_frame(active_peer, ppc,
        (uint8_t)(ACTIVE_TR_SEQUENCE_EXT
            | (request_ack ? ACTIVE_TR_RSVP : 0U)),
        acknowledgement, sequence, last_accepted, frame, &frame_size)) {
        return false;
    }
    if (mscpd_nisca_peer_cache_transmit(active_peer->peer,
        (struct mscpd_span){frame, frame_size}, runtime->now_ms,
        &cached_sequence) != MSCPD_NISCA_OK || cached_sequence != sequence) {
        return false;
    }
    if (mscpd_packet_send(runtime->packet, frame, frame_size) != MSCPD_PACKET_OK) {
        return false;
    }
    ++active_peer->sent_tr;
    *result_sequence = sequence;
    FRAME_TRACE("time_ms=%" PRIu64
        " layer=transfer action=send sequence=%" PRIu32 " bytes=%zu\n",
        runtime->now_ms, sequence, ppc.size);
    return true;
}

static struct active_read *read_from_request(
    struct active_runtime *runtime,
    struct mscpd_mscp_request_handle request
)
{
    size_t index;

    if (request.slot >= MSCPD_MSCP_TARGET_MAX_COMMANDS) {
        return NULL;
    }
    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        struct active_read *read = &runtime->reads[index];

        if (read->used && read->request.slot == request.slot
            && read->request.generation == request.generation) {
            return read;
        }
    }
    return NULL;
}

static struct active_unit *active_unit_from_wire(
    struct active_runtime *runtime,
    uint16_t wire_unit
)
{
    size_t index;

    for (index = 0U; index < runtime->unit_count; ++index) {
        if (mscpd_mscp_target_wire_unit(runtime->mscp, runtime->units[index].unit_number)
            == wire_unit) {
            return &runtime->units[index];
        }
    }
    return NULL;
}

static struct active_read *allocate_read(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        if (!runtime->reads[index].used) {
            return &runtime->reads[index];
        }
    }
    return NULL;
}

static uint64_t read_local_id(
    const struct active_runtime *runtime,
    const struct active_read *read
)
{
    return (uint64_t)(read - runtime->reads) + 1U;
}

static struct active_read *read_from_transfer(
    struct active_peer *active_peer,
    struct mscpd_transfer_handle transfer
)
{
    struct active_runtime *runtime = active_peer->runtime;
    size_t index;

    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        struct active_read *read = &runtime->reads[index];

        if (read->used && read->peer == active_peer && read->transfer_started
            && read->transfer.slot == transfer.slot
            && read->transfer.generation == transfer.generation) {
            return read;
        }
    }
    return NULL;
}

static void release_read(struct active_runtime *runtime, struct active_read *read)
{
    struct active_peer *active_peer;

    if (read == NULL) {
        return;
    }
    active_peer = read->peer;
    if (active_peer == NULL) {
        runtime->failed = true;
        return;
    }
    if (read->transfer_started) {
        struct mscpd_transfer_completion completion;

        (void)mscpd_transfer_cancel(active_peer->transfer,
            read->transfer, &completion);
        read->transfer_started = false;
    }
    if (read->buffer_registered) {
        (void)mscpd_transfer_buffer_unregister(
            active_peer->transfer, read->buffer_handle);
        read->buffer_registered = false;
    }
    if (read->buffer != NULL) {
        memset(read->buffer, 0, read->capacity);
        free(read->buffer);
    }
    memset(read, 0, sizeof(*read));
}

static bool pump_read_transfer(
    struct active_runtime *runtime,
    struct active_read *read
)
{
    struct active_peer *active_peer;
    struct mscpd_transfer_packet packet;
    size_t transmit_limit;
    size_t transmitted;
    uint32_t sequence;

    if (read == NULL || read->peer == NULL || read->receiving) {
        return false;
    }
    active_peer = read->peer;
    if (!read->transfer_started || read->packet_waiting) {
        return read != NULL;
    }
    transmit_limit = mscpd_nisca_peer_transmit_window(active_peer->peer);
    if (transmit_limit > 1U) {
        --transmit_limit;
    }
    transmitted = mscpd_nisca_peer_tx_cached(active_peer->peer);
    if (transmit_limit == 0U || transmitted >= transmit_limit) {
        return true;
    }
    if (mscpd_transfer_prepare_send(active_peer->transfer, read->transfer, &packet)
        != MSCPD_TRANSFER_OK
        || !send_transfer_ppc(active_peer,
            (struct mscpd_span){packet.bytes, packet.size},
            packet.final || transmitted + 1U >= transmit_limit, &sequence)
        || mscpd_transfer_commit_send(active_peer->transfer, &packet, sequence,
            runtime->now_ms) != MSCPD_TRANSFER_OK) {
        return false;
    }
    if (packet.final) {
        read->packet_waiting = true;
        read->waiting_sequence = sequence;
    }
    return true;
}

static bool pump_read_transfers(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;
    bool progressed;

    do {
        size_t index;
        size_t before = mscpd_nisca_peer_tx_cached(active_peer->peer);

        for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
            struct active_read *read = &runtime->reads[index];

            if (read->used && read->peer == active_peer
                && read->transfer_started && !read->receiving
                && !read->fetching && !read->packet_waiting
                && !pump_read_transfer(runtime, read)) {
                return false;
            }
        }
        progressed = mscpd_nisca_peer_tx_cached(active_peer->peer) > before;
    } while (progressed);
    return true;
}

static struct active_tape_unit *active_tape_unit_from_wire(
    struct active_runtime *runtime,
    uint16_t wire_unit
)
{
    size_t index;

    for (index = 0U; index < runtime->tape_count; ++index) {
        if ((uint16_t)(MSCPD_TMSCP_SLUN | runtime->tapes[index].unit_number)
            == wire_unit) {
            return &runtime->tapes[index];
        }
    }
    return NULL;
}

static struct active_tape_io *tape_io_from_request(
    struct active_runtime *runtime,
    struct mscpd_tmscp_request_handle request
)
{
    size_t index;

    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        struct active_tape_io *io = &runtime->tape_ios[index];

        if (io->used && io->request.slot == request.slot
            && io->request.generation == request.generation) {
            return io;
        }
    }
    return NULL;
}

static struct active_tape_io *allocate_tape_io(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        if (!runtime->tape_ios[index].used) {
            return &runtime->tape_ios[index];
        }
    }
    return NULL;
}

static uint64_t tape_io_local_id(
    const struct active_runtime *runtime,
    const struct active_tape_io *io
)
{
    return (uint64_t)(io - runtime->tape_ios) + 1U;
}

static struct active_tape_io *tape_io_from_transfer(
    struct active_peer *active_peer,
    struct mscpd_transfer_handle transfer
)
{
    struct active_runtime *runtime = active_peer->runtime;
    size_t index;

    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        struct active_tape_io *io = &runtime->tape_ios[index];

        if (io->used && io->peer == active_peer && io->transfer_started
            && io->transfer.slot == transfer.slot
            && io->transfer.generation == transfer.generation) {
            return io;
        }
    }
    return NULL;
}

static void release_tape_io(
    struct active_runtime *runtime,
    struct active_tape_io *io
)
{
    struct active_peer *active_peer;

    if (io == NULL) {
        return;
    }
    active_peer = io->peer;
    if (active_peer == NULL) {
        runtime->failed = true;
        return;
    }
    if (io->transfer_started) {
        struct mscpd_transfer_completion completion;

        (void)mscpd_transfer_cancel(active_peer->transfer,
            io->transfer, &completion);
        io->transfer_started = false;
    }
    if (io->buffer_registered) {
        (void)mscpd_transfer_buffer_unregister(
            active_peer->transfer, io->buffer_handle);
        io->buffer_registered = false;
    }
    if (io->buffer != NULL) {
        memset(io->buffer, 0, io->length);
        free(io->buffer);
    }
    memset(io, 0, sizeof(*io));
}

static bool pump_tape_transfer(
    struct active_runtime *runtime,
    struct active_tape_io *io
)
{
    struct active_peer *active_peer;
    struct mscpd_transfer_packet packet;
    size_t transmit_limit;
    size_t transmitted;
    uint32_t sequence;

    if (io == NULL || io->peer == NULL || io->receiving) {
        return false;
    }
    active_peer = io->peer;
    if (!io->transfer_started || io->packet_waiting) {
        return true;
    }
    transmit_limit = mscpd_nisca_peer_transmit_window(active_peer->peer);
    if (transmit_limit > 1U) {
        --transmit_limit;
    }
    transmitted = mscpd_nisca_peer_tx_cached(active_peer->peer);
    if (transmit_limit == 0U || transmitted >= transmit_limit) {
        return true;
    }
    if (mscpd_transfer_prepare_send(active_peer->transfer, io->transfer,
            &packet) != MSCPD_TRANSFER_OK
        || !send_transfer_ppc(active_peer,
            (struct mscpd_span){packet.bytes, packet.size},
            packet.final || transmitted + 1U >= transmit_limit, &sequence)
        || mscpd_transfer_commit_send(active_peer->transfer, &packet, sequence,
            runtime->now_ms) != MSCPD_TRANSFER_OK) {
        return false;
    }
    if (packet.final) {
        io->packet_waiting = true;
        io->waiting_sequence = sequence;
    }
    return true;
}

static bool pump_tape_transfers(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;
    bool progressed;

    do {
        size_t index;
        size_t before = mscpd_nisca_peer_tx_cached(active_peer->peer);

        for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
            struct active_tape_io *io = &runtime->tape_ios[index];

            if (io->used && io->peer == active_peer && io->transfer_started
                && !io->receiving && !io->packet_waiting
                && !pump_tape_transfer(runtime, io)) {
                return false;
            }
        }
        progressed = mscpd_nisca_peer_tx_cached(active_peer->peer) > before;
    } while (progressed);
    return true;
}

static bool pump_dup_transfer(struct active_peer *active_peer)
{
    struct active_dup *dup = &active_peer->dup;
    struct mscpd_transfer_packet packet;
    size_t transmit_limit;
    size_t transmitted;
    uint32_t sequence;

    while (dup->transfer_started && !dup->receiving && !dup->packet_waiting) {
        transmit_limit = mscpd_nisca_peer_transmit_window(active_peer->peer);
        if (transmit_limit > 1U) {
            --transmit_limit;
        }
        transmitted = mscpd_nisca_peer_tx_cached(active_peer->peer);
        if (transmit_limit == 0U || transmitted >= transmit_limit) {
            return true;
        }
        if (mscpd_transfer_prepare_send(active_peer->transfer, dup->transfer,
                &packet) != MSCPD_TRANSFER_OK
            || !send_transfer_ppc(active_peer,
                (struct mscpd_span){packet.bytes, packet.size},
                packet.final || transmitted + 1U >= transmit_limit, &sequence)
            || mscpd_transfer_commit_send(active_peer->transfer, &packet,
                sequence, active_peer->runtime->now_ms) != MSCPD_TRANSFER_OK) {
            return false;
        }
        if (packet.final) {
            dup->packet_waiting = true;
            dup->waiting_sequence = sequence;
        }
    }
    return true;
}

static bool pump_all_transfers(struct active_peer *active_peer)
{
    return pump_read_transfers(active_peer)
        && pump_tape_transfers(active_peer)
        && pump_dup_transfer(active_peer);
}

static bool mscp_host_equal(
    struct mscpd_mscp_host_handle left,
    struct mscpd_mscp_host_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static struct active_peer *peer_from_mscp_host(
    struct active_runtime *runtime,
    struct mscpd_mscp_host_handle host
)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        struct active_peer *active_peer = &runtime->peers[index];

        if (active_peer->mscp_host_attached
            && mscp_host_equal(active_peer->mscp_host, host)) {
            return active_peer;
        }
    }
    return NULL;
}

static struct mscpd_scs_handle connection_for_mscp_action(
    struct active_runtime *runtime,
    struct active_peer *active_peer,
    const struct mscpd_mscp_action *action,
    bool *valid
)
{
    struct mscpd_scs_handle result = {0U, 0U};
    struct active_read *read;

    if (active_peer != NULL && active_peer->current_mscp_connection_valid) {
        *valid = true;
        return active_peer->current_mscp_connection;
    }
    read = read_from_request(runtime, action->request);
    if (read != NULL && read->peer == active_peer) {
        *valid = true;
        return read->scs;
    }
    *valid = false;
    return result;
}

static void process_mscp_action(void *context, const struct mscpd_mscp_action *action);

static void remove_disk_output(struct active_peer *peer, struct waiting_disk_output *entry,
    struct waiting_disk_output *previous)
{
    if (previous != NULL) {
        previous->next = entry->next;
    } else {
        peer->first_output = entry->next;
    }
    if (peer->last_output == entry) {
        peer->last_output = previous;
    }
    --peer->waiting_outputs;
    free(entry);
}

static bool remove_waiting_transfer(struct active_peer *peer, struct mscpd_mscp_request_handle request)
{
    struct waiting_disk_output *previous = NULL;
    for (struct waiting_disk_output *entry = peer->first_output; entry != NULL; entry = entry->next) {
        if ((entry->action.type == MSCPD_MSCP_ACTION_READ_TRANSFER
                || entry->action.type == MSCPD_MSCP_ACTION_WRITE_TRANSFER
                || entry->action.type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER)
            && entry->action.request.slot == request.slot
            && entry->action.request.generation == request.generation) {
            remove_disk_output(peer, entry, previous);
            return true;
        }
        previous = entry;
    }
    return false;
}

static void discard_disk_output(struct active_peer *peer)
{
    while (peer->first_output != NULL) {
        remove_disk_output(peer, peer->first_output, NULL);
    }
}

static struct mscpd_storage_job disk_write_job(struct active_runtime *runtime,
    struct active_read *read, uint64_t offset, uint32_t length, bool verify)
{
    read->storage_channel = read->peer->vc_generation;
    return (struct mscpd_storage_job){
        .local_id = read_local_id(runtime, read),
        .generation = {read->storage_channel, read->storage_channel,
            read->scs.generation, read->request.generation},
        .storage = read->unit->storage,
        .operation = verify ? MSCPD_STORAGE_JOB_WRITE_SYNC_VERIFY : MSCPD_STORAGE_JOB_WRITE_SYNC,
        .offset = offset,
        .buffer = read->buffer,
        .length = length
    };
}

static bool submit_write_group(struct active_runtime *runtime, const struct mscpd_mscp_action *action)
{
    struct mscpd_storage_job jobs[MSCPD_STORAGE_WRITE_GROUP_MAX];
    struct active_unit *unit = active_unit_from_wire(runtime, action->unit);
    if (unit == NULL || !unit->writable || action->group_count < 2U
        || action->group_count > MSCPD_STORAGE_WRITE_GROUP_MAX) {
        return false;
    }
    for (size_t i = 0U; i < action->group_count; ++i) {
        struct active_read *read = read_from_request(runtime, action->group[i]);
        struct mscpd_mscp_request_info info;
        if (read == NULL || read->unit != unit || !read->receiving || read->transfer_started
            || !mscpd_mscp_target_request_info(runtime->mscp, action->group[i], &info)
            || info.state != MSCPD_MSCP_REQUEST_STORAGE || read->length != info.byte_count) {
            return false;
        }
        /* One group can contain requests from different peers. */
        FRAME_TRACE("time_ms=%" PRIu64 " layer=mscp peer=%zu action=group_write"
            " request=%" PRIu32 "/%" PRIu32 " bytes=%" PRIu32 "\n",
            runtime->now_ms, read->peer->index, read->request.slot,
            read->request.generation, info.byte_count);
        jobs[i] = disk_write_job(runtime, read,
            (uint64_t)info.logical_block * MSCPD_STORAGE_BLOCK_SIZE, info.byte_count, false);
    }
    return mscpd_storage_worker_submit_writes(unit->worker, jobs, action->group_count)
        == MSCPD_STORAGE_WORKER_OK;
}

static void send_mscp_error_log(struct active_peer *peer, struct mscpd_scs_handle connection,
    const struct mscpd_mscp_compare_log *log)
{
    uint8_t packet[1U + MSCPD_SCS_HEADER_SIZE + MSCPD_MSCP_TARGET_MESSAGE_MAX];
    struct mscpd_scs_connection_info info;
    struct mscpd_scs_message scs = {0};
    struct mscpd_wire_error error;

    struct mscpd_mut_span body = {packet + 1U + MSCPD_SCS_HEADER_SIZE, MSCPD_MSCP_TARGET_MESSAGE_MAX};
    size_t size;
    if (mscpd_mscp_encode_compare_log(log, !peer->sent_mscp_error_log, body, &size, &error) != MSCPD_WIRE_OK
        || !mscpd_scs_session_connection_info(peer->scs, connection, &info)
        || info.state != MSCPD_SCS_CONNECTION_OPEN || info.service != MSCPD_SCS_SERVICE_MSCP_DISK) {
        peer->runtime->failed = true;
        return;
    }
    scs.type = MSCPD_SCS_APPL_DG;
    scs.ppd_type = MSCPD_PPD_SCS_DG;
    scs.length = (uint16_t)(MSCPD_SCS_HEADER_SIZE - 2U + size);
    scs.source_connection = info.local_connection;
    scs.destination_connection = info.remote_connection;
    packet[0] = MSCPD_PPC_SNT_DG;
    if (mscpd_scs_encode_message(&scs, (struct mscpd_span){body.data, size},
            (struct mscpd_mut_span){packet + 1U, sizeof(packet) - 1U}, &error) != MSCPD_WIRE_OK) {
        peer->runtime->failed = true;
        return;
    }
    /* Datagram delivery is best effort and uses no sequential credits. */
    if (send_tr(peer, (struct mscpd_span){packet, 1U + MSCPD_SCS_HEADER_SIZE + size},
            ACTIVE_TR_DATA_EXT, 0U, 0U, 0U, FRAME_LABEL("MSCP_ERROR_LOG"))) {
        peer->sent_mscp_error_log = true;
    } else {
        (void)fprintf(stderr, "MSCP error-log datagram send failed for peer %zu\n", peer->index);
    }
}

static void execute_mscp_action(
    void *context,
    const struct mscpd_mscp_action *action
)
{
    struct active_runtime *runtime = context;
    struct active_peer *active_peer;
    struct active_read *read;
    bool connection_valid;
    struct mscpd_scs_handle connection;

    if (runtime->failed) {
        return;
    }
    active_peer = peer_from_mscp_host(runtime, action->host);
    connection = connection_for_mscp_action(runtime, active_peer, action,
        &connection_valid);
    (void)printf("time_ms=%" PRIu64 " layer=mscp peer=%zu action=%u request=%" PRIu32
        "/%" PRIu32 " bytes=%" PRIu32 "\n",
        runtime->now_ms,
        active_peer == NULL ? ACTIVE_MAX_PEERS : active_peer->index,
        (unsigned int)action->type,
        action->request.slot, action->request.generation, action->byte_count);
    switch (action->type) {
    case MSCPD_MSCP_ACTION_SEND_ERROR_LOG:
        if (active_peer == NULL || !connection_valid) {
            runtime->failed = true;
        } else {
            send_mscp_error_log(active_peer, connection, &action->compare_log);
        }
        return;
    case MSCPD_MSCP_ACTION_SEND_END:
    case MSCPD_MSCP_ACTION_TERMINATE:
        if (active_peer == NULL || !connection_valid
            || mscpd_scs_session_reply_application(active_peer->scs, connection,
                (struct mscpd_span){action->message, action->message_size},
                runtime->now_ms, process_scs_action, active_peer)
                != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
            return;
        }
        if (action->message_size > 8U
            && (action->message[8] & UINT8_C(0x3f)) == UINT8_C(0x22)
            && action->message_size > 11U
            && action->message[10] == 6U && action->message[11] == 0U) {
            ++active_peer->mscp_write_refusals;
        }
        /* Verified reads return a separate END after their last comparison. */
        if (action->message_size == 32U && action->message[8] == UINT8_C(0xa1)
            && action->message[10] == 0U && action->message[11] == 0U
            && action->request.generation != 0U) {
            ++active_peer->mscp_reads_completed;
        }
        if (action->message_size == 36U
            && action->message[8] == UINT8_C(0xa2)
            && action->message[10] == 0U && action->message[11] == 0U
            && (action->message[12] != 0U || action->message[13] != 0U
                || action->message[14] != 0U || action->message[15] != 0U)) {
            ++active_peer->mscp_writes_completed;
        }
        if (action->type == MSCPD_MSCP_ACTION_TERMINATE
            && mscpd_scs_session_disconnect(active_peer->scs, connection, 0U,
                runtime->now_ms, process_scs_action, active_peer)
                != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
        }
        return;
    case MSCPD_MSCP_ACTION_READ_STORAGE:
    case MSCPD_MSCP_ACTION_WRITE_TRANSFER:
    case MSCPD_MSCP_ACTION_COMPARE_TRANSFER:
    case MSCPD_MSCP_ACTION_SYNC_STORAGE: {
        struct mscpd_storage_job job;
        struct mscpd_scs_connection_info info;
        enum mscpd_storage_worker_status status;
        struct active_unit *unit = active_unit_from_wire(runtime, action->unit);
        bool sync = action->type == MSCPD_MSCP_ACTION_SYNC_STORAGE;
        bool refetch = action->type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER;
        bool write = action->type == MSCPD_MSCP_ACTION_WRITE_TRANSFER;

        if (unit == NULL || active_peer == NULL || !connection_valid
            || action->request.slot >= MSCPD_MSCP_TARGET_MAX_COMMANDS
            || !mscpd_scs_session_connection_info(active_peer->scs,
                connection, &info)
            || (!sync && action->remote_connection != info.local_connection)) {
            runtime->failed = true;
            return;
        }
        if (action->reuse_buffer) {
            read = read_from_request(runtime, action->request);
            /* The prior operation has completed. Reuse its allocation for
             * retries, verification and subsequent chunks, including a short tail. */
            if (read == NULL || read->peer != active_peer || read->unit != unit
                || read->transfer_started || read->buffer == NULL
                || action->byte_count > read->capacity) {
                runtime->failed = true;
                return;
            }
            if (read->buffer_registered) {
                if (mscpd_transfer_buffer_unregister(active_peer->transfer,
                        read->buffer_handle) != MSCPD_TRANSFER_OK) {
                    runtime->failed = true;
                    return;
                }
                read->buffer_registered = false;
            }
        } else {
            read = allocate_read(runtime);
            if (read == NULL) {
                runtime->failed = true;
                return;
            }
            memset(read, 0, sizeof(*read));
            if (!sync) {
                read->capacity = action->byte_count;
                read->buffer = malloc(read->capacity);
                if (read->buffer == NULL) {
                    runtime->failed = true;
                    return;
                }
            }
        }
        read->used = true;
        read->request = action->request;
        read->scs = connection;
        read->length = action->byte_count;
        read->peer = active_peer;
        read->unit = unit;
        if (write || refetch) {
            struct mscpd_transfer_packet request;
            uint32_t response_id = (refetch ? UINT32_C(0xe0000000) : UINT32_C(0xa0000000))
                | ((action->request.generation & UINT32_C(0x00ffffff)) << 4U)
                | action->request.slot;

            if ((write && !unit->writable)
                || mscpd_transfer_buffer_register(active_peer->transfer,
                    connection.generation, read->buffer, read->length,
                    MSCPD_TRANSFER_BUFFER_WRITE, &read->buffer_handle)
                    != MSCPD_TRANSFER_OK) {
                runtime->failed = true;
                return;
            }
            read->buffer_registered = true;
            /* REQ_DAT0 is the low-priority queue, with no fallback. */
            if (mscpd_transfer_start_receive(active_peer->transfer,
                connection.generation, info.local_connection, response_id,
                read->buffer_handle, 0U, action->remote_buffer_name,
                action->remote_buffer_offset, action->byte_count,
                MSCPD_PPC_REQ_DAT0, runtime->now_ms, &read->transfer,
                &request) != MSCPD_TRANSFER_OK) {
                runtime->failed = true;
                return;
            }
            read->transfer_started = true;
            if (write && !read->receiving) {
                read->receiving = true;
                ++active_peer->mscp_writes;
            }
            read->fetching = refetch;
            if (!send_transfer_ppc(active_peer,
                (struct mscpd_span){request.bytes, request.size},
                true,
                &read->waiting_sequence)) {
                runtime->failed = true;
                return;
            }
            read->packet_waiting = true;
            if (refetch) {
                (void)printf("time_ms=%" PRIu64 " layer=mscp peer=%zu action=compare_fetch"
                    " request=%" PRIu32 "/%" PRIu32 " bytes=%" PRIu32 "\n",
                    runtime->now_ms, active_peer->index, action->request.slot,
                    action->request.generation, action->byte_count);
            }
            return;
        }
        memset(&job, 0, sizeof(job));
        job.local_id = read_local_id(runtime, read);
        read->storage_channel = active_peer->vc_generation;
        job.generation.channel = read->storage_channel;
        job.generation.virtual_circuit = read->storage_channel;
        job.generation.connection = connection.generation;
        job.generation.request = action->request.generation;
        job.storage = unit->storage;
        job.operation = sync ? MSCPD_STORAGE_JOB_SYNC
            : MSCPD_STORAGE_JOB_READ;
        job.offset = action->storage_offset;
        job.buffer = read->buffer;
        job.length = read->length;
        status = mscpd_storage_worker_submit(unit->worker, &job);
        if (status != MSCPD_STORAGE_WORKER_OK) {
            release_read(runtime, read);
            runtime->failed = true;
        } else if (!sync && !action->reuse_buffer) {
            ++active_peer->mscp_reads;
        }
        return;
    }
    case MSCPD_MSCP_ACTION_WRITE_GROUP:
        if (!submit_write_group(runtime, action)) {
            runtime->failed = true;
        }
        return;
    case MSCPD_MSCP_ACTION_RELEASE_WRITE:
        release_read(runtime, read_from_request(runtime, action->request));
        return;
    case MSCPD_MSCP_ACTION_WRITE_STORAGE:
    case MSCPD_MSCP_ACTION_ERASE_STORAGE: {
        struct mscpd_storage_job job;
        struct active_unit *unit = active_unit_from_wire(runtime, action->unit);
        bool erase = action->type == MSCPD_MSCP_ACTION_ERASE_STORAGE;

        read = read_from_request(runtime, action->request);
        if (unit != NULL && erase && read == NULL && connection_valid
            && action->request.slot < MSCPD_MSCP_TARGET_MAX_COMMANDS
            && action->byte_count > 0U
            && action->byte_count <= MSCPD_STORAGE_MAX_TRANSFER) {
            read = allocate_read(runtime);
            if (read == NULL) {
                runtime->failed = true;
                return;
            }
            memset(read, 0, sizeof(*read));
            read->capacity = action->byte_count;
            read->buffer = calloc(1U, read->capacity);
            if (read->buffer == NULL) {
                runtime->failed = true;
                return;
            }
            read->used = true;
            read->request = action->request;
            read->scs = connection;
            read->length = action->byte_count;
            read->peer = active_peer;
            read->unit = unit;
        }
        if (unit == NULL || read == NULL || read->unit != unit || !unit->writable
            || (!erase && !read->receiving) || read->transfer_started
            || action->byte_count == 0U || action->byte_count > read->length
            || (!erase && read->length != action->byte_count)) {
            runtime->failed = true;
            return;
        }
        job = disk_write_job(runtime, read, action->storage_offset, action->byte_count, action->verify);
        if (mscpd_storage_worker_submit(unit->worker, &job)
            != MSCPD_STORAGE_WORKER_OK) {
            runtime->failed = true;
        }
        return;
    }
    case MSCPD_MSCP_ACTION_READ_TRANSFER: {
        struct mscpd_scs_connection_info info;
        uint8_t final_message[MSCPD_SCS_WIRE_HARD_MAX];
        size_t final_size = 0U;
        uint32_t response_id;

        read = read_from_request(runtime, action->request);
        if (read == NULL || read->unit == NULL
            || mscpd_mscp_target_wire_unit(runtime->mscp, read->unit->unit_number)
                != action->unit
            || !connection_valid
            || active_peer == NULL
            || !mscpd_scs_session_connection_info(active_peer->scs,
                connection, &info)
            || action->remote_connection != info.local_connection
            /* Only the last plain READ chunk can carry the command reply. */
            || (action->message_size != 0U && mscpd_scs_session_prepare_reply_application(
                active_peer->scs, connection,
                (struct mscpd_span){action->message, action->message_size},
                runtime->now_ms,
                (struct mscpd_mut_span){final_message, sizeof(final_message)},
                &final_size) != MSCPD_SCS_SESSION_OK)
            || mscpd_transfer_buffer_register(active_peer->transfer,
                connection.generation, read->buffer, read->length,
                MSCPD_TRANSFER_BUFFER_READ, &read->buffer_handle)
                != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        read->buffer_registered = true;
        response_id = UINT32_C(0x90000000)
            | ((action->request.generation & UINT32_C(0x00ffffff)) << 4U)
            | action->request.slot;
        if (response_id == 0U
            || mscpd_transfer_start_send_with_message(active_peer->transfer,
                connection.generation, info.local_connection, response_id,
                read->buffer_handle, 0U, action->remote_buffer_name,
                action->remote_buffer_offset, action->byte_count,
                (struct mscpd_span){final_message, final_size},
                runtime->now_ms, &read->transfer) != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        read->transfer_started = true;
        if ((final_size != 0U && mscpd_mscp_target_commit_read_end(runtime->mscp,
                read->request) != MSCPD_MSCP_TARGET_OK)
            || !pump_read_transfers(active_peer)) {
            runtime->failed = true;
        }
        return;
    }
    case MSCPD_MSCP_ACTION_COMPARE_STORAGE: {
        struct mscpd_storage_job job;

        read = read_from_request(runtime, action->request);
        if (read == NULL || read->unit == NULL || read->buffer == NULL
            || read->transfer_started || active_peer == NULL
            || action->byte_count != read->length) {
            runtime->failed = true;
            return;
        }
        memset(&job, 0, sizeof(job));
        job.local_id = read_local_id(runtime, read);
        read->storage_channel = active_peer->vc_generation;
        job.generation.channel = read->storage_channel;
        job.generation.virtual_circuit = read->storage_channel;
        job.generation.connection = read->scs.generation;
        job.generation.request = action->request.generation;
        job.storage = read->unit->storage;
        job.operation = MSCPD_STORAGE_JOB_COMPARE;
        job.offset = action->storage_offset;
        job.buffer = read->buffer;
        job.length = read->length;
        if (mscpd_storage_worker_submit(read->unit->worker, &job)
                != MSCPD_STORAGE_WORKER_OK) {
            runtime->failed = true;
        }
        return;
    }
    case MSCPD_MSCP_ACTION_CANCEL_STORAGE: {
        struct mscpd_storage_generation generation;

        read = read_from_request(runtime, action->request);
        if (read == NULL || read->unit == NULL
            || mscpd_mscp_target_wire_unit(runtime->mscp, read->unit->unit_number)
                != action->unit) {
            runtime->failed = true;
            return;
        }
        generation.channel = read->storage_channel;
        generation.virtual_circuit = read->storage_channel;
        generation.connection = read->scs.generation;
        generation.request = read->request.generation;
        (void)mscpd_storage_worker_cancel_queued(read->unit->worker,
            read_local_id(runtime, read), &generation);
        return;
    }
    case MSCPD_MSCP_ACTION_CANCEL_TRANSFER: {
        struct mscpd_transfer_completion completion;

        read = read_from_request(runtime, action->request);
        if ((read == NULL || !read->transfer_started) && active_peer != NULL
            && remove_waiting_transfer(active_peer, action->request)) {
            if (mscpd_mscp_target_transfer_complete(runtime->mscp, action->request, false,
                    process_mscp_action, runtime) != MSCPD_MSCP_TARGET_OK) {
                runtime->failed = true;
            }
            release_read(runtime, read);
            return;
        }
        if (read != NULL && read->receiving && read->fetching && read->transfer_started) {
            /* The host already owns this REQ_DAT. Drain its return (or timeout)
             * before completing ABORT, as for the original WRITE payload. */
            return;
        }
        if (read == NULL || read->unit == NULL
            || mscpd_mscp_target_wire_unit(runtime->mscp, read->unit->unit_number)
                != action->unit
            || !read->transfer_started
            || mscpd_transfer_cancel(read->peer->transfer, read->transfer,
                &completion) != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        read->transfer_started = false;
        if (mscpd_mscp_target_transfer_complete(runtime->mscp, read->request,
            false, process_mscp_action, runtime) != MSCPD_MSCP_TARGET_OK) {
            runtime->failed = true;
        }
        release_read(runtime, read);
        return;
    }
    case MSCPD_MSCP_ACTION_FATAL:
        runtime->failed = true;
        return;
    }
}

static uint16_t disk_connection_credits(const struct active_options *options)
{
    return options->loaded_config.mscp_credits != 0U
        ? options->loaded_config.mscp_credits : MSCPD_MSCP_CREDITS_DEFAULT;
}

/* SCS credits for MSCP replies are granted by the client. The transport
 * cache is a separate resource. Leave a slot for a control frame such as
 * the response to the credit grant that unblocks this connection. */
static bool disk_output_ready(struct active_peer *peer, enum mscpd_mscp_action_type type)
{
    struct mscpd_scs_connection_info info;
    size_t capacity = peer->transport_config.transmit_cache;
    size_t required = type == MSCPD_MSCP_ACTION_TERMINATE ? 2U : 1U;

    if (!peer->current_mscp_connection_valid
        || !mscpd_scs_session_connection_info(peer->scs, peer->current_mscp_connection, &info)) {
        peer->runtime->failed = true;
        return false;
    }
    if (type != MSCPD_MSCP_ACTION_WRITE_TRANSFER && type != MSCPD_MSCP_ACTION_COMPARE_TRANSFER
        && info.send_credit == 0U) {
        return false;
    }
    if (type == MSCPD_MSCP_ACTION_READ_TRANSFER) {
        return true; /* The read transfer engine schedules its own frames. */
    }
    if (capacity > required) {
        --capacity;
    }
    return mscpd_nisca_peer_tx_cached(peer->peer) + required <= capacity;
}

static void process_mscp_action(void *context, const struct mscpd_mscp_action *action)
{
    struct active_runtime *runtime = context;
    if (runtime->failed) {
        return;
    }
    if (action->type == MSCPD_MSCP_ACTION_SEND_END
        || action->type == MSCPD_MSCP_ACTION_TERMINATE
        || action->type == MSCPD_MSCP_ACTION_READ_TRANSFER
        || action->type == MSCPD_MSCP_ACTION_WRITE_TRANSFER
        || action->type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER) {
        struct active_peer *peer = peer_from_mscp_host(runtime, action->host);
        if (peer == NULL) {
            runtime->failed = true;
            return;
        }
        if (peer->first_output != NULL || !disk_output_ready(peer, action->type)) {
            struct waiting_disk_output *entry;
            /* Every waiting action still owns the incoming credit of its command. */
            if (runtime->failed
                || peer->waiting_outputs >= disk_connection_credits(&runtime->options)) {
                runtime->failed = true;
                return;
            }
            entry = malloc(sizeof(*entry));
            if (entry == NULL) {
                runtime->failed = true;
                return;
            }
            entry->action = *action;
            entry->next = NULL;
            if (peer->last_output != NULL) {
                peer->last_output->next = entry;
            } else {
                peer->first_output = entry;
            }
            peer->last_output = entry;
            ++peer->waiting_outputs;
            return;
        }
    }
    execute_mscp_action(runtime, action);
}

static void drain_disk_output(struct active_peer *peer)
{
    while (!peer->runtime->failed && peer->first_output != NULL
        && disk_output_ready(peer, peer->first_output->action.type)) {
        struct mscpd_mscp_action action = peer->first_output->action;
        remove_disk_output(peer, peer->first_output, NULL);
        execute_mscp_action(peer->runtime, &action);
    }
}

static enum mscpd_dup_refresh_result start_optical_refresh(
    void *context, uint16_t number, uint64_t *id)
{
    struct active_peer *peer = context;
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_storage_worker_info info;
    struct mscpd_storage_job job = { .operation = MSCPD_STORAGE_JOB_REFRESH_OPTICAL };

    if (runtime->mscp == NULL) {
        return MSCPD_DUP_REFRESH_NOT_OPTICAL;
    }
    uint16_t wire = mscpd_mscp_target_wire_unit(runtime->mscp, number);
    struct active_unit *unit = active_unit_from_wire(runtime, wire);

    if (unit == NULL || unit->info.type != MSCPD_STORAGE_BACKEND_OPTICAL_DEVICE) {
        return MSCPD_DUP_REFRESH_NOT_OPTICAL;
    }
    if (stop_requested || runtime->failed
        || mscpd_storage_worker_get_info(unit->worker, &info) != MSCPD_STORAGE_WORKER_OK
        || !info.accepting) {
        return MSCPD_DUP_REFRESH_FAILED;
    }
    /* A detached request can still own a worker slot or a transfer buffer. */
    if (unit->refresh_id != 0U || info.outstanding != 0U) {
        return MSCPD_DUP_REFRESH_BUSY;
    }
    for (size_t i = 0U; i < ACTIVE_IO_SLOTS; ++i) {
        if (runtime->reads[i].used && runtime->reads[i].unit == unit) {
            return MSCPD_DUP_REFRESH_BUSY;
        }
    }
    /* Block ONLINE before the worker touches the medium. */
    if (!mscpd_mscp_target_set_removable_media(runtime->mscp, wire, 0U)) {
        return MSCPD_DUP_REFRESH_BUSY;
    }
    job.storage = unit->storage;
    if (++runtime->next_refresh_id == 0U) {
        ++runtime->next_refresh_id;
    }
    job.local_id = runtime->next_refresh_id;
    if (mscpd_storage_worker_submit(unit->worker, &job) != MSCPD_STORAGE_WORKER_OK) {
        (void)fprintf(stderr, "Unit %u optical refresh submission failed, drive offline\n",
            (unsigned int)number);
        return MSCPD_DUP_REFRESH_FAILED;
    }
    unit->refresh_id = job.local_id;
    *id = job.local_id;
    (void)printf("layer=dup peer=%zu unit=%u action=refresh\n", peer->index, (unsigned int)number);
    return MSCPD_DUP_REFRESH_STARTED;
}

static void finish_optical_refresh(struct active_runtime *runtime,
    struct active_unit *unit, const struct mscpd_storage_completion *completion)
{
    const struct mscpd_storage_result *result = &completion->result;
    uint16_t wire = mscpd_mscp_target_wire_unit(runtime->mscp, unit->unit_number);
    uint64_t id = unit->refresh_id;
    enum mscpd_dup_refresh_status status = MSCPD_DUP_DISC_ERROR;

    if (id == 0U || completion->job.local_id != id || completion->job.storage != unit->storage) {
        (void)fprintf(stderr, "Unexpected optical completion for unit %u\n",
            (unsigned int)unit->unit_number);
        runtime->failed = true;
        return;
    }
    unit->refresh_id = 0U;
    if (result->status != MSCPD_STORAGE_OK) {
        if (result->status == MSCPD_STORAGE_MEDIA_CHANGED) {
            status = MSCPD_DUP_DISC_CHANGED;
        }
        (void)fprintf(stderr, "layer=storage unit=%u action=refresh status=%s errno=%d offline=1\n",
            (unsigned int)unit->unit_number, mscpd_storage_status_name(result->status),
            result->saved_errno);
    } else if (mscpd_storage_info(unit->storage, &unit->info).status != MSCPD_STORAGE_OK
        || !mscpd_mscp_target_set_removable_media(runtime->mscp, wire, unit->info.block_count)) {
        (void)fprintf(stderr, "Unit %u rejected new optical capacity, drive offline\n",
            (unsigned int)unit->unit_number);
    } else {
        status = MSCPD_DUP_DISC_CHECKED;
        (void)printf("layer=storage unit=%u action=refresh status=%s blocks=%" PRIu64 "\n",
            (unsigned int)unit->unit_number, unit->info.block_count == 0U ? "empty" : "ready",
            unit->info.block_count);
    }
    /* The initiating session can disappear while the drive spins up. */
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        struct active_dup *dup = &runtime->peers[i].dup;
        if (dup->connected && dup->server.active && dup->server.console.refresh_id == id) {
            mscpd_dup_console_refresh_done(&dup->server.console, id, status,
                unit->info.block_count);
            break;
        }
    }
}

static void process_storage_completions(
    struct active_runtime *runtime,
    struct active_unit *unit
)
{
    bool restart_required = false;
    /* A long ERASE must not starve poll()/GTCMD even on a fast backend. */
    for (size_t handled = 0U; handled < MSCPD_STORAGE_WORKER_MAX_JOBS; ++handled) {
        struct mscpd_storage_completion completion;
        enum mscpd_storage_worker_status status =
            mscpd_storage_worker_take_completion(
                unit->worker, &completion);
        struct active_read *read;
        struct mscpd_mscp_request_info info;
        uint64_t slot_value;

        if (status == MSCPD_STORAGE_WORKER_EMPTY
            || status == MSCPD_STORAGE_WORKER_STOPPED) {
            break;
        }
        if (status == MSCPD_STORAGE_WORKER_OK
            && completion.job.operation == MSCPD_STORAGE_JOB_REFRESH_OPTICAL) {
            finish_optical_refresh(runtime, unit, &completion);
            if (storage_result_requires_restart(&completion.result)) {
                restart_required = true;
            }
            continue;
        }
        if (status != MSCPD_STORAGE_WORKER_OK || completion.job.local_id == 0U) {
            runtime->failed = true;
            return;
        }
        slot_value = completion.job.local_id - 1U;
        if (slot_value >= ACTIVE_IO_SLOTS) {
            runtime->failed = true;
            return;
        }
        read = &runtime->reads[(size_t)slot_value];
        if (!read->used || read->peer == NULL || read->unit != unit
            || completion.job.storage != unit->storage
            || completion.job.generation.channel != read->storage_channel
            || completion.job.generation.virtual_circuit != read->storage_channel
            || completion.job.generation.request != read->request.generation
            || completion.job.generation.connection != read->scs.generation) {
            runtime->failed = true;
            return;
        }
        (void)printf("time_ms=%" PRIu64 " layer=storage peer=%zu unit=%u"
            " action=completion"
            " operation=%u request=%" PRIu32 "/%" PRIu32
            " status=%s bytes=%" PRIu64 " errno=%d\n",
            runtime->now_ms, read->peer->index,
            (unsigned int)read->unit->unit_number,
            (unsigned int)completion.job.operation,
            read->request.slot, read->request.generation,
            mscpd_storage_status_name(completion.result.status),
            completion.result.bytes_transferred, completion.result.saved_errno);
        if (!mscpd_mscp_target_request_info(runtime->mscp,
            read->request, &info)) {
            /* Host detach invalidated the MSCP request, but the running worker
             * still owned the buffer. Completion only releases the tombstone. */
            release_read(runtime, read);
            continue;
        }
        if (mscpd_mscp_target_storage_complete(runtime->mscp, read->request,
            &completion.result, process_mscp_action, runtime)
            != MSCPD_MSCP_TARGET_OK || runtime->failed) {
            runtime->failed = true;
            return;
        }
        if (storage_result_requires_restart(&completion.result)) {
            restart_required = true;
        }
        if (!mscpd_mscp_target_request_info(runtime->mscp, read->request, &info)) {
            release_read(runtime, read);
        }
    }
    if (restart_required) {
        /* Deliver errors for every published member before stopping the daemon. */
        (void)fprintf(stderr,
            "time_ms=%" PRIu64 " layer=storage unit=%u"
            " action=backend_changed restart_required=1\n",
            runtime->now_ms, (unsigned int)unit->unit_number);
        runtime->failed = true;
    }
}

static void process_tape_completions(
    struct active_runtime *runtime,
    struct active_tape_unit *unit
)
{
    size_t handled;

    for (handled = 0U; handled < MSCPD_TAPE_WORKER_MAX_JOBS; ++handled) {
        struct mscpd_tape_completion completion;
        enum mscpd_tape_worker_status status =
            mscpd_tape_worker_take_completion(unit->worker, &completion);
        struct active_tape_io *io;
        struct mscpd_tmscp_request_info info;
        uint64_t slot_value;

        if (status == MSCPD_TAPE_WORKER_EMPTY
            || status == MSCPD_TAPE_WORKER_STOPPED) {
            return;
        }
        if (status != MSCPD_TAPE_WORKER_OK || completion.cancelled
            || completion.job.local_id == 0U) {
            runtime->failed = true;
            return;
        }
        slot_value = completion.job.local_id - 1U;
        if (slot_value >= MSCPD_TMSCP_TARGET_MAX_COMMANDS) {
            runtime->failed = true;
            return;
        }
        io = &runtime->tape_ios[(size_t)slot_value];
        if (!io->used || io->peer == NULL || io->unit != unit
            || completion.job.tape != unit->tape
            || completion.job.generation.channel != io->peer->vc_generation
            || completion.job.generation.request != io->request.generation
            || completion.job.generation.connection != io->scs.generation) {
            runtime->failed = true;
            return;
        }
        (void)printf("time_ms=%" PRIu64 " layer=tape peer=%zu unit=%u"
            " action=completion operation=%u request=%" PRIu32 "/%" PRIu32
            " status=%s bytes=%" PRIu32 " errno=%d\n",
            runtime->now_ms, io->peer->index,
            (unsigned int)unit->unit_number,
            (unsigned int)completion.job.operation,
            io->request.slot, io->request.generation,
            mscpd_tape_status_name(completion.result.status),
            completion.result.bytes_transferred,
            completion.result.saved_errno);
        if (!mscpd_tmscp_target_request_info(runtime->tmscp,
            io->request, &info)) {
            release_tape_io(runtime, io);
            continue;
        }
        if (mscpd_tmscp_target_tape_complete(runtime->tmscp, io->request,
            &completion.result, process_tmscp_action, runtime)
            != MSCPD_TMSCP_TARGET_OK || runtime->failed) {
            runtime->failed = true;
            return;
        }
        if (completion.result.status == MSCPD_TAPE_BACKEND_CHANGED) {
            (void)fprintf(stderr,
                "time_ms=%" PRIu64 " layer=tape unit=%u"
                " action=backend_changed restart_required=1\n",
                runtime->now_ms, (unsigned int)unit->unit_number);
            runtime->failed = true;
            return;
        }
        if (!mscpd_tmscp_target_request_info(runtime->tmscp,
            io->request, &info)) {
            release_tape_io(runtime, io);
        }
    }
}

static void finish_transfer(
    struct active_runtime *runtime,
    struct active_read *read,
    bool success
)
{
    struct active_peer *active_peer = read->peer;
    struct mscpd_mscp_request_handle request = read->request;
    struct mscpd_mscp_request_info info;

    bool fetched = read->fetching;

    read->transfer_started = false;
    read->packet_waiting = false;
    read->fetching = false;
    if (active_peer == NULL) {
        runtime->failed = true;
        return;
    }
    if (fetched) {
        (void)printf("time_ms=%" PRIu64 " layer=mscp peer=%zu action=compare_fetched"
            " request=%" PRIu32 "/%" PRIu32 " success=%d\n", runtime->now_ms,
            active_peer->index, request.slot, request.generation, success ? 1 : 0);
        if (read->buffer_registered) {
            if (mscpd_transfer_buffer_unregister(active_peer->transfer,
                read->buffer_handle) != MSCPD_TRANSFER_OK) {
                runtime->failed = true;
                return;
            }
            read->buffer_registered = false;
        }
    } else if (read->receiving && read->buffer_registered && success) {
        if (mscpd_transfer_buffer_unregister(active_peer->transfer,
            read->buffer_handle)
            != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        read->buffer_registered = false;
    }
    if (mscpd_mscp_target_transfer_complete(runtime->mscp, request, success,
        process_mscp_action, runtime) != MSCPD_MSCP_TARGET_OK) {
        runtime->failed = true;
    }
    bool finished = !mscpd_mscp_target_request_info(runtime->mscp, request, &info);
    /* Intermediate chunks keep the same request alive. */
    if (!runtime->failed && success && read->used && !read->receiving
        && finished && !fetched) {
        ++active_peer->mscp_reads_completed;
    }
    /* A submitted storage job still owns the slot and its buffer. */
    if (read->used && finished) {
        release_read(runtime, read);
    }
}

static void finish_tape_transfer(
    struct active_runtime *runtime,
    struct active_tape_io *io,
    bool success
)
{
    struct active_peer *active_peer = io->peer;
    struct mscpd_tmscp_request_handle request = io->request;
    struct mscpd_tmscp_request_info info;

    io->transfer_started = false;
    io->packet_waiting = false;
    if (active_peer == NULL) {
        runtime->failed = true;
        return;
    }
    if (io->receiving && io->buffer_registered && success) {
        if (mscpd_transfer_buffer_unregister(active_peer->transfer,
            io->buffer_handle) != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        io->buffer_registered = false;
    }
    if (mscpd_tmscp_target_transfer_complete(runtime->tmscp, request, success,
        process_tmscp_action, runtime) != MSCPD_TMSCP_TARGET_OK) {
        runtime->failed = true;
    }
    if (!mscpd_tmscp_target_request_info(runtime->tmscp, request, &info)) {
        release_tape_io(runtime, io);
    }
}

static void process_transfer_ack(struct active_peer *active_peer, uint32_t sequence)
{
    struct active_runtime *runtime = active_peer->runtime;
    size_t index;

    if (active_peer->dup.transfer_started && active_peer->dup.packet_waiting
        && active_peer->dup.waiting_sequence == sequence) {
        struct mscpd_transfer_completion completion;

        active_peer->dup.packet_waiting = false;
        if (active_peer->dup.receiving) {
            /* The ACK confirms REQ_DAT; the data arrives as RET_DAT. */
            return;
        }
        if (mscpd_transfer_transmit_acked(active_peer->transfer,
                active_peer->dup.connection.generation, sequence, &completion)
            != MSCPD_TRANSFER_OK) {
            dup_fail(active_peer);
            return;
        }
        finish_dup_transfer(active_peer,
            completion.status == MSCPD_TRANSFER_COMPLETE);
        return;
    }

    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        struct active_read *read = &runtime->reads[index];
        struct mscpd_transfer_completion completion;
        enum mscpd_transfer_status status;

        if (!read->used || read->peer != active_peer || !read->transfer_started
            || !read->packet_waiting
            || read->waiting_sequence != sequence) {
            continue;
        }
        read->packet_waiting = false;
        if (read->receiving || read->fetching) {
            /* ACK confirms REQ_DAT but does not complete receive processing. */
            if (!pump_all_transfers(active_peer)) {
                runtime->failed = true;
            }
            return;
        }
        status = mscpd_transfer_transmit_acked(active_peer->transfer,
            read->scs.generation, sequence, &completion);
        if (status == MSCPD_TRANSFER_OK) {
            finish_transfer(runtime, read,
                completion.status == MSCPD_TRANSFER_COMPLETE
                    && completion.transferred == read->length);
        } else {
            runtime->failed = true;
        }
        break;
    }
    for (index = 0U; !runtime->failed
        && index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        struct active_tape_io *io = &runtime->tape_ios[index];
        struct mscpd_transfer_completion completion;
        enum mscpd_transfer_status status;

        if (!io->used || io->peer != active_peer || !io->transfer_started
            || !io->packet_waiting || io->waiting_sequence != sequence) {
            continue;
        }
        io->packet_waiting = false;
        if (io->receiving) {
            if (!pump_all_transfers(active_peer)) {
                runtime->failed = true;
            }
            return;
        }
        status = mscpd_transfer_transmit_acked(active_peer->transfer,
            io->scs.generation, sequence, &completion);
        if (status == MSCPD_TRANSFER_OK) {
            finish_tape_transfer(runtime, io,
                completion.status == MSCPD_TRANSFER_COMPLETE
                    && completion.transferred == io->length);
        } else {
            runtime->failed = true;
        }
        break;
    }
    if (!runtime->failed && !pump_all_transfers(active_peer)) {
        runtime->failed = true;
    }
}

static void process_transfer_timeout(
    void *context,
    const struct mscpd_transfer_completion *completion
)
{
    struct active_peer *active_peer = context;
    struct active_runtime *runtime = active_peer->runtime;
    struct active_read *read = read_from_transfer(active_peer,
        completion->transfer);

    if (active_peer->dup.transfer_started
        && active_peer->dup.transfer.slot == completion->transfer.slot
        && active_peer->dup.transfer.generation
            == completion->transfer.generation) {
        finish_dup_transfer(active_peer, false);
    } else if (read != NULL) {
        finish_transfer(runtime, read, false);
    } else {
        struct active_tape_io *io = tape_io_from_transfer(active_peer,
            completion->transfer);

        if (io == NULL) {
            runtime->failed = true;
            return;
        }
        finish_tape_transfer(runtime, io, false);
    }
}

static bool ppd_identity_accept(
    struct active_peer *active_peer,
    const struct mscpd_ppd_start *value
)
{
    struct active_runtime *runtime = active_peer->runtime;
    static const uint8_t zero[6];
    size_t index;

    if ((runtime->options.cluster_probe == CLUSTER_JOIN && value->software_incarnation == 0U)
        || value->protocol != 1U
        || value->max_datagram != ACTIVE_PPD_MAX_DATAGRAM
        || value->max_message != ACTIVE_PPD_MAX_MESSAGE
        || memcmp(value->system_id, zero, sizeof(zero)) == 0
        || memcmp(value->system_id, runtime->options.local_scs_system_id,
            sizeof(value->system_id)) == 0) {
        return false;
    }
    if (active_peer->scs_identity_known) {
        if (memcmp(value->system_id, active_peer->remote_scs_system_id,
                sizeof(value->system_id)) != 0) {
            return false;
        }
        if (runtime->options.cluster_probe == CLUSTER_JOIN) {
            /* An individual PPD offer cannot replace an established SCS
             * identity. Publish a new incarnation when the path opens. */
            if (active_peer->negotiating_incarnation
                && active_peer->negotiating_incarnation != value->software_incarnation) {
                return false;
            }
            active_peer->negotiating_incarnation = value->software_incarnation;
            return true;
        }
        if (!active_peer->remote_ppd_incarnation_known
            || active_peer->remote_ppd_incarnation
                != value->software_incarnation) {
            active_peer->remote_ppd_incarnation = value->software_incarnation;
            active_peer->remote_ppd_incarnation_known = true;
            active_peer->service_discovery_pending = 0U;
            active_peer->service_discovery_deadline_ms = 0U;
            active_peer->service_discovery_recovery_used = false;
            (void)printf("time_ms=%" PRIu64
                " layer=ppd peer=%zu action=remote_incarnation_updated\n",
                runtime->now_ms, active_peer->index);
        }
        return true;
    }
    if (!runtime->options.discover_peers) {
        return false;
    }
    for (index = 0U; index < runtime->peer_count; ++index) {
        const struct active_peer *other = &runtime->peers[index];

        if (other != active_peer && other->used && other->scs_identity_known
            && memcmp(other->remote_scs_system_id, value->system_id,
                sizeof(value->system_id)) == 0) {
            return false;
        }
    }
    memcpy(active_peer->remote_scs_system_id, value->system_id,
        sizeof(active_peer->remote_scs_system_id));
    active_peer->scs_identity_known = true;
    if (runtime->options.cluster_probe == CLUSTER_JOIN) {
        active_peer->negotiating_incarnation = value->software_incarnation;
        return true;
    }
    active_peer->remote_ppd_incarnation = value->software_incarnation;
    active_peer->remote_ppd_incarnation_known = true;
    active_peer->service_discovery_recovery_used = false;
    (void)printf("time_ms=%" PRIu64
        " layer=ppd peer=%zu action=identity_learned\n",
        runtime->now_ms, active_peer->index);
    return true;
}

static bool opens_remote_service(const struct active_options *options)
{
    return options->lookup_process != NULL || options->cluster_probe != CLUSTER_NONE;
}

static uint32_t member_csid(const struct active_peer *peer);

/* Both directions of a CM connection offer the same receive credits.
 * SCS returns consumed credits immediately, with no flow cushion. */
#define CLUSTER_RECEIVE_CREDITS 10U

static struct mscpd_cluster_connect initial_offer(void)
{
    return (struct mscpd_cluster_connect){
        .eco = 1U, .version = 27U, .kind = MSCPD_CM_INITIAL,
        .ack_limit = (4U * CLUSTER_RECEIVE_CREDITS) / 5U, .cluster_version = 6U
    };
}

static bool recovering_same_member(const struct active_peer *peer)
{
    const struct active_runtime *runtime = peer->runtime;
    return runtime->options.cluster_probe == CLUSTER_JOIN && runtime->admission
        && mscpd_join_recovered(runtime->admission)
        && peer->cluster_link.open_incarnation != 0U
        && peer->cluster_link.open_incarnation == peer->remote_ppd_incarnation && member_csid(peer) != 0U;
}

/* The reconnect offer describes the committed membership. Dynamic quorum for
 * local work includes the local vote and peers with open paths. */
static bool member_votes(const struct active_runtime *runtime, bool only_open, uint16_t *votes, uint16_t *nodes)
{
    uint32_t total = runtime->options.node_votes;
    uint16_t members = 1U;
    if (runtime->admission && (!only_open || runtime->disk_io.watcher)) total += runtime->admission->disk_votes;
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        const struct active_peer *p = &runtime->peers[i];
        if (!member_csid(p)) {
            continue;
        }
        if (!p->cm_has_status) {
            return false;
        }
        ++members;
        if (!only_open || p->cluster_link.connected) {
            total += p->cm_status.node_votes;
        }
    }
    if (total > UINT16_MAX) {
        return false;
    }
    *votes = (uint16_t)total;
    *nodes = members;
    return true;
}

/* Snapshot the committed sequence on entry and on a present-to-absent edge.
 * An incumbent can commit more transitions while it remains below quorum. */
static bool observe_member_quorum(struct active_runtime *runtime)
{
    const struct mscpd_join *view = runtime->admission;
    if (!view || view->phase != MSCPD_JOIN_REBUILD) return true;
    uint16_t votes, members;
    if (!member_votes(runtime, true, &votes, &members)) return false;
    bool present = votes >= view->quorum;
    if (!runtime->quorum_sampled || (runtime->quorate && !present))
        runtime->quorum_loss_generation = view->membership_sequence;
    runtime->quorum_sampled = true;
    runtime->quorate = present;
    return true;
}

static bool check_join_generation(struct active_runtime *runtime, uint32_t generation)
{
    if (!observe_member_quorum(runtime)) return false;
    uint16_t advance = (uint16_t)(generation - runtime->quorum_loss_generation);
    if (runtime->quorate || advance == 0U || advance > INT16_MAX) return true;
    (void)fprintf(stderr, "layer=cluster action=fatal_restart reason=newer_membership_generation\n");
    runtime->fatal_cm_restart = true;
    runtime->failed = true;
    return false;
}

static bool local_reconnect(const struct active_peer *peer, struct mscpd_cluster_connect *offer)
{
    if (!peer->reconnect_deadline_ms || peer->runtime->now_ms >= peer->reconnect_deadline_ms
        || !recovering_same_member(peer)) {
        return false;
    }
    *offer = initial_offer();
    offer->kind = MSCPD_CM_RECONNECT;
    offer->cluster_flags = MSCPD_CM_CLUSTER_MEMBER;
    offer->connection_flags = MSCPD_CM_PEER_MEMBER;
    offer->last_received = peer->cm_stream.received;
    offer->quorum = peer->runtime->admission->quorum;
    return member_votes(peer->runtime, false, &offer->votes, &offer->members);
}

static bool compatible_reconnect(const struct active_peer *peer, const struct mscpd_cluster_connect *offer)
{
    /* Both members retained the connection incarnation. Removal and long
     * breaks use a different membership transition. */
    return offer->kind == MSCPD_CM_RECONNECT && (offer->cluster_flags & MSCPD_CM_CLUSTER_MEMBER)
        && (offer->connection_flags & (MSCPD_CM_PEER_MEMBER | MSCPD_CM_REMOVED | MSCPD_CM_LONG_BREAK)) == MSCPD_CM_PEER_MEMBER
        && offer->version == peer->cm_offer.version && offer->eco == peer->cm_offer.eco
        && mscpd_cm_can_resume(&peer->cm_stream, offer->last_received);
}

static uint16_t accept_member_connect(void *context, const uint8_t process[16],
    const uint8_t remote[16], uint8_t local[16])
{
    struct active_peer *peer = context;
    struct mscpd_cluster_connect offer, reply;
    if (!peer->ppd_opened || peer->cluster_link.connected || peer->incoming_pending) {
        return UINT16_C(0x8004);
    }
    if (!peer->cluster_link.open_incarnation) {
        uint16_t status = mscpd_cluster_initial_accept(&peer->cluster_link, process, remote, local);
        peer->incoming_pending = status == 0U;
        return status;
    }
    if (memcmp(process, "VMS$VAXcluster  ", 16U) != 0 || !local_reconnect(peer, &reply)
        || (peer->cluster_link.outbound_pending && memcmp(peer->remote_scs_system_id,
            peer->runtime->options.local_scs_system_id, 6U) >= 0)
        || mscpd_cluster_decode_connect((struct mscpd_span){remote, 16U}, &offer) != MSCPD_WIRE_OK
        || !compatible_reconnect(peer, &offer)
        || mscpd_cluster_encode_connect(&reply, (struct mscpd_mut_span){local, 16U}) != MSCPD_WIRE_OK) {
        return UINT16_C(0x8004);
    }
    peer->incoming_pending = true;
    return 0U;
}

static bool enable_member_listener(struct mscpd_scs_session_config *config, struct active_peer *peer)
{
    struct mscpd_cluster_connect offer = initial_offer();
    uint8_t info[MSCPD_CLUSTER_CONNECT_SIZE];
    return mscpd_cluster_encode_connect(&offer, (struct mscpd_mut_span){info, sizeof(info)}) == MSCPD_WIRE_OK
        && mscpd_scs_session_config_enable_cluster(config, CLUSTER_RECEIVE_CREDITS, 0U, info, accept_member_connect, peer);
}

static bool open_remote_service(struct active_peer *peer)
{
    const struct active_options *options = &peer->runtime->options;
    struct mscpd_scs_open_request open = { .credit = 3U, .minimum_credit = 1U };
    bool reconnect = peer->reconnect_deadline_ms != 0U;
    if (!reconnect && options->cluster_probe >= CLUSTER_PREPARE && peer->runtime->admission != NULL
        && peer->runtime->admission->phase != MSCPD_JOIN_IDLE
        && !(mscpd_join_recovered(peer->runtime->admission) && !member_csid(peer))) {
        /* A reopened SCS path cannot certify descriptions from the old transaction. */
        return false;
    }
    if (options->cluster_probe != CLUSTER_NONE) {
        struct mscpd_cluster_initial *link = &peer->cluster_link;
        if (reconnect) {
            if (!local_reconnect(peer, &link->local)) {
                return false;
            }
        } else {
            *link = (struct mscpd_cluster_initial){
                .local_max_message = ACTIVE_PPD_MAX_MESSAGE, .remote_max_message = ACTIVE_PPD_MAX_MESSAGE,
                .local = initial_offer()
            };
            if (peer->runtime->admission && peer->runtime->admission->phase == MSCPD_JOIN_REBUILD) {
                link->local.cluster_flags = MSCPD_CM_CLUSTER_MEMBER;
                link->local.quorum = peer->runtime->admission->quorum;
                if (!member_votes(peer->runtime, false, &link->local.votes, &link->local.members)) {
                    return false;
                }
                if (member_csid(peer)) {
                    link->local.connection_flags |= MSCPD_CM_PEER_MEMBER;
                }
            }
            memcpy(link->local_system, options->local_scs_system_id, sizeof(link->local_system));
            memcpy(link->remote_system, peer->remote_scs_system_id, sizeof(link->remote_system));
        }
        link->outbound_pending = true;
        open.credit = CLUSTER_RECEIVE_CREDITS;
        open.minimum_credit = 0U;
        memcpy(open.local_process, "VMS$VAXcluster  ", sizeof(open.local_process));
        memcpy(open.remote_process, open.local_process, sizeof(open.remote_process));
        if (mscpd_cluster_encode_connect(&link->local, (struct mscpd_mut_span){open.data, sizeof(open.data)})
            != MSCPD_WIRE_OK) {
            return false;
        }
    } else {
        memcpy(open.local_process, "SCS$DIR_LOOKUP  ", sizeof(open.local_process));
        memcpy(open.remote_process, "SCS$DIRECTORY   ", sizeof(open.remote_process));
    }
    if (!reconnect) {
        mscpd_cm_stream_clear(&peer->cm_stream);
        peer->cm_has_status = false;
    }
    peer->outbound_verified = false;
    peer->outbound_closed = false;
    if (mscpd_scs_session_connect(peer->scs, peer->vc_generation, &open,
            peer->runtime->now_ms, process_scs_action, peer, &peer->dialing) != MSCPD_SCS_SESSION_OK) {
        return false;
    }
    if (!reconnect) {
        peer->outbound_connection = peer->dialing;
    }
    return true;
}

static bool member_path_consistent(struct active_peer *peer)
{
    struct active_runtime *runtime = peer->runtime;
    if (runtime->options.cluster_probe == CLUSTER_JOIN && mscpd_cluster_incarnation_conflict(
            &peer->cluster_link, peer->remote_ppd_incarnation)) {
        (void)fprintf(stderr, "layer=cluster action=fatal_restart reason=open_incarnation_conflict peer=%zu\n",
            peer->index);
        runtime->fatal_cm_restart = true;
        runtime->failed = true;
        return false;
    }
    return true;
}

static void update_ppd_open(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;

    if (!active_peer->ppd_opened && active_peer->ppd_start_received
        && active_peer->ppd_stack_received && active_peer->ppd_ack_received) {
        if (runtime->options.cluster_probe == CLUSTER_JOIN) {
            active_peer->remote_ppd_incarnation = active_peer->negotiating_incarnation;
            active_peer->remote_ppd_incarnation_known = active_peer->remote_ppd_incarnation != 0U;
            if (!member_path_consistent(active_peer)) {
                return;
            }
        }
        if (!active_peer->scs_identity_known || !attach_mscp_host(active_peer)) {
            runtime->failed = true;
            return;
        }
        active_peer->ppd_opened = true;
        (void)printf("time_ms=%" PRIu64
            " layer=ppd peer=%zu action=path_open role=%s hwtype=%s swtype=%s\n",
            runtime->now_ms, active_peer->index, runtime->options.unix_node ? "Unix" : "HSC",
            runtime->options.unix_node ? "X64" : controller_identity(&runtime->options)->hardware_type,
            runtime->options.unix_node ? ACTIVE_UNIX_SOFTWARE : "HSC");
        if ((runtime->options.scs_probe || runtime->options.mscp_enabled
                || runtime->options.tmscp_enabled)
            && mscpd_scs_session_channel_open(active_peer->scs,
                active_peer->vc_generation, runtime->now_ms)
                != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
        } else if (opens_remote_service(&runtime->options) && !active_peer->reconnect_deadline_ms && !open_remote_service(active_peer)) {
            runtime->failed = true;
        }
    }
}

static uint64_t scs_system_identity(const uint8_t value[6])
{
    return (uint64_t)id_low(value) | (uint64_t)id_high(value) << 32U;
}

static bool attach_mscp_host(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;

    if (!runtime->options.mscp_enabled || active_peer->mscp_host_attached) {
        return true;
    }
    if (mscpd_mscp_target_host_attach(runtime->mscp,
        scs_system_identity(active_peer->remote_scs_system_id),
        &active_peer->mscp_host) != MSCPD_MSCP_TARGET_OK) {
        return false;
    }
    active_peer->mscp_host_attached = true;
    return true;
}

static void cancel_detached_disk_action(void *context, const struct mscpd_mscp_action *action)
{
    struct active_runtime *runtime = context;
    if (action->type == MSCPD_MSCP_ACTION_CANCEL_TRANSFER) {
        /* The target invalidates the handle after this callback. A waiting
         * WRITE that has not requested data yet has no reactor buffer. */
        release_read(runtime, read_from_request(runtime, action->request));
    } else {
        execute_mscp_action(runtime, action);
    }
}

static bool detach_mscp_host(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;

    if (!runtime->options.mscp_enabled || !active_peer->mscp_host_attached) {
        return true;
    }
    discard_disk_output(active_peer);
    if (mscpd_mscp_target_host_detach(runtime->mscp, active_peer->mscp_host,
        cancel_detached_disk_action, runtime) != MSCPD_MSCP_TARGET_OK) {
        return false;
    }
    active_peer->mscp_host_attached = false;
    memset(&active_peer->mscp_host, 0, sizeof(active_peer->mscp_host));
    return true;
}

static struct active_peer *peer_from_tmscp_identity(
    struct active_runtime *runtime,
    uint64_t host_identity
)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        struct active_peer *active_peer = &runtime->peers[index];

        if (active_peer->scs_identity_known
            && scs_system_identity(active_peer->remote_scs_system_id)
                == host_identity) {
            return active_peer;
        }
    }
    return NULL;
}

static struct mscpd_scs_handle connection_for_tmscp_action(
    struct active_runtime *runtime,
    struct active_peer *active_peer,
    const struct mscpd_tmscp_action *action,
    bool *valid
)
{
    struct mscpd_scs_handle result = {0U, 0U};
    struct active_tape_io *io = tape_io_from_request(runtime, action->request);

    /* An asynchronous completion belongs to the SCS connection on which its
     * command arrived.  A newer connection from the same host must not steal
     * the reply while an old worker completion is still in flight. */
    if (io != NULL && io->peer == active_peer) {
        *valid = true;
        return io->scs;
    }
    if (active_peer != NULL && active_peer->current_tmscp_connection_valid) {
        *valid = true;
        return active_peer->current_tmscp_connection;
    }
    *valid = false;
    return result;
}

static enum mscpd_tape_operation tape_worker_operation(
    enum mscpd_tmscp_tape_operation operation
)
{
    switch (operation) {
    case MSCPD_TMSCP_TAPE_WRITE_MARKS:
        return MSCPD_TAPE_JOB_WRITE_MARKS;
    case MSCPD_TMSCP_TAPE_SPACE_RECORDS:
        return MSCPD_TAPE_JOB_SPACE_RECORDS;
    case MSCPD_TMSCP_TAPE_SPACE_MARKS:
        return MSCPD_TAPE_JOB_SPACE_MARKS;
    case MSCPD_TMSCP_TAPE_REWIND:
        return MSCPD_TAPE_JOB_REWIND;
    case MSCPD_TMSCP_TAPE_ERASE:
        return MSCPD_TAPE_JOB_ERASE;
    case MSCPD_TMSCP_TAPE_SYNC:
        return MSCPD_TAPE_JOB_SYNC;
    case MSCPD_TMSCP_TAPE_UNLOAD:
        return MSCPD_TAPE_JOB_UNLOAD;
    default:
        return MSCPD_TAPE_JOB_REWIND;
    }
}

static void process_tmscp_action(
    void *context,
    const struct mscpd_tmscp_action *action
)
{
    struct active_runtime *runtime = context;
    struct active_peer *active_peer = peer_from_tmscp_identity(runtime,
        action->host_identity);
    struct active_tape_io *io;
    struct active_tape_unit *unit;
    struct mscpd_scs_handle connection;
    bool connection_valid;

    if (runtime->failed) {
        return;
    }
    connection = connection_for_tmscp_action(runtime, active_peer, action,
        &connection_valid);
    (void)printf("time_ms=%" PRIu64
        " layer=tmscp peer=%zu action=%u request=%" PRIu32 "/%" PRIu32
        " bytes=%" PRIu32 "\n", runtime->now_ms,
        active_peer == NULL ? ACTIVE_MAX_PEERS : active_peer->index,
        (unsigned int)action->type, action->request.slot,
        action->request.generation, action->byte_count);
    switch (action->type) {
    case MSCPD_TMSCP_ACTION_SEND_END:
    case MSCPD_TMSCP_ACTION_TERMINATE:
        if (active_peer == NULL || !connection_valid
            || mscpd_scs_session_reply_application(active_peer->scs,
                connection,
                (struct mscpd_span){action->message, action->message_size},
                runtime->now_ms, process_scs_action, active_peer)
                != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
            return;
        }
        if (action->type == MSCPD_TMSCP_ACTION_TERMINATE
            && mscpd_scs_session_disconnect(active_peer->scs, connection, 0U,
                runtime->now_ms, process_scs_action, active_peer)
                != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
        }
        return;
    case MSCPD_TMSCP_ACTION_READ_TAPE:
    case MSCPD_TMSCP_ACTION_OPERATE_TAPE: {
        struct mscpd_tape_job job;

        unit = active_tape_unit_from_wire(runtime, action->unit);
        if (unit == NULL || active_peer == NULL || !connection_valid) {
            runtime->failed = true;
            return;
        }
        io = allocate_tape_io(runtime);
        if (io == NULL) {
            runtime->failed = true;
            return;
        }
        memset(io, 0, sizeof(*io));
        if (action->type == MSCPD_TMSCP_ACTION_READ_TAPE) {
            io->buffer = malloc(action->byte_count);
            if (io->buffer == NULL) {
                runtime->failed = true;
                return;
            }
        }
        io->used = true;
        io->request = action->request;
        io->scs = connection;
        io->length = action->byte_count;
        io->peer = active_peer;
        io->unit = unit;
        memset(&job, 0, sizeof(job));
        job.local_id = tape_io_local_id(runtime, io);
        job.generation.channel = active_peer->vc_generation;
        job.generation.connection = connection.generation;
        job.generation.request = action->request.generation;
        job.tape = unit->tape;
        job.operation = action->type == MSCPD_TMSCP_ACTION_READ_TAPE
            ? MSCPD_TAPE_JOB_READ_RECORD
            : tape_worker_operation(action->tape_operation);
        job.buffer = io->buffer;
        job.length = io->length;
        job.count = action->count;
        if (mscpd_tape_worker_submit(unit->worker, &job)
            != MSCPD_TAPE_WORKER_OK) {
            release_tape_io(runtime, io);
            runtime->failed = true;
        }
        return;
    }
    case MSCPD_TMSCP_ACTION_WRITE_TRANSFER: {
        struct mscpd_scs_connection_info info;
        struct mscpd_transfer_packet request;
        uint32_t response_id;

        unit = active_tape_unit_from_wire(runtime, action->unit);
        io = allocate_tape_io(runtime);
        if (unit == NULL || io == NULL || active_peer == NULL
            || !connection_valid || !unit->writable
            || !mscpd_scs_session_connection_info(active_peer->scs,
                connection, &info)
            || action->remote_connection != info.local_connection) {
            runtime->failed = true;
            return;
        }
        memset(io, 0, sizeof(*io));
        io->buffer = malloc(action->byte_count);
        if (io->buffer == NULL) {
            runtime->failed = true;
            return;
        }
        io->used = true;
        io->receiving = true;
        io->request = action->request;
        io->scs = connection;
        io->length = action->byte_count;
        io->peer = active_peer;
        io->unit = unit;
        if (mscpd_transfer_buffer_register(active_peer->transfer,
            connection.generation, io->buffer, io->length,
            MSCPD_TRANSFER_BUFFER_WRITE, &io->buffer_handle)
            != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        io->buffer_registered = true;
        response_id = UINT32_C(0xb0000000)
            | ((action->request.generation & UINT32_C(0x00ffffff)) << 3U)
            | action->request.slot;
        if (mscpd_transfer_start_receive(active_peer->transfer,
            connection.generation, info.local_connection, response_id,
            io->buffer_handle, 0U, action->remote_buffer_name,
            action->remote_buffer_offset, action->byte_count,
            MSCPD_PPC_REQ_DAT0, runtime->now_ms, &io->transfer, &request)
                != MSCPD_TRANSFER_OK
            || !send_transfer_ppc(active_peer,
                (struct mscpd_span){request.bytes, request.size}, true,
                &io->waiting_sequence)) {
            runtime->failed = true;
            return;
        }
        io->transfer_started = true;
        io->packet_waiting = true;
        return;
    }
    case MSCPD_TMSCP_ACTION_WRITE_TAPE: {
        struct mscpd_tape_job job;

        io = tape_io_from_request(runtime, action->request);
        unit = active_tape_unit_from_wire(runtime, action->unit);
        if (io == NULL || unit == NULL || io->unit != unit || !unit->writable
            || !io->receiving || io->transfer_started
            || action->byte_count != io->length) {
            runtime->failed = true;
            return;
        }
        memset(&job, 0, sizeof(job));
        job.local_id = tape_io_local_id(runtime, io);
        job.generation.channel = io->peer->vc_generation;
        job.generation.connection = io->scs.generation;
        job.generation.request = io->request.generation;
        job.tape = unit->tape;
        job.operation = MSCPD_TAPE_JOB_WRITE_RECORD;
        job.buffer = io->buffer;
        job.length = io->length;
        if (mscpd_tape_worker_submit(unit->worker, &job)
            != MSCPD_TAPE_WORKER_OK) {
            runtime->failed = true;
        }
        return;
    }
    case MSCPD_TMSCP_ACTION_READ_TRANSFER: {
        struct mscpd_scs_connection_info info;
        uint8_t final_message[MSCPD_SCS_WIRE_HARD_MAX];
        size_t final_size = 0U;
        uint32_t response_id;

        io = tape_io_from_request(runtime, action->request);
        if (io == NULL || io->unit == NULL || active_peer == NULL
            || io->peer != active_peer || !connection_valid
            || !mscpd_scs_session_connection_info(active_peer->scs,
                connection, &info)
            || action->remote_connection != info.local_connection
            || action->byte_count == 0U || action->byte_count > io->length
            || mscpd_scs_session_prepare_reply_application(active_peer->scs,
                connection,
                (struct mscpd_span){action->message, action->message_size},
                runtime->now_ms,
                (struct mscpd_mut_span){final_message, sizeof(final_message)},
                &final_size) != MSCPD_SCS_SESSION_OK
            || mscpd_transfer_buffer_register(active_peer->transfer,
                connection.generation, io->buffer, action->byte_count,
                MSCPD_TRANSFER_BUFFER_READ, &io->buffer_handle)
                != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        io->buffer_registered = true;
        io->length = action->byte_count;
        response_id = UINT32_C(0xc0000000)
            | ((action->request.generation & UINT32_C(0x00ffffff)) << 3U)
            | action->request.slot;
        if (mscpd_transfer_start_send_with_message(active_peer->transfer,
            connection.generation, info.local_connection, response_id,
            io->buffer_handle, 0U, action->remote_buffer_name,
            action->remote_buffer_offset, action->byte_count,
            (struct mscpd_span){final_message, final_size}, runtime->now_ms,
            &io->transfer) != MSCPD_TRANSFER_OK) {
            runtime->failed = true;
            return;
        }
        io->transfer_started = true;
        if (!pump_all_transfers(active_peer)) {
            runtime->failed = true;
        }
        return;
    }
    default:
        runtime->failed = true;
        return;
    }
}

static bool transmit_cm_message(void *context, struct mscpd_span message)
{
    struct active_peer *peer = context;
    enum mscpd_scs_session_status sent = mscpd_scs_session_send_application(peer->scs,
        peer->outbound_connection, message, peer->runtime->now_ms, process_scs_action, peer);
    if (sent != MSCPD_SCS_SESSION_OK || peer->runtime->failed) {
        (void)fprintf(stderr, "layer=cluster node=%s action=send_failed scs=%s\n",
            peer->remote_node_name, mscpd_scs_session_status_name(sent));
        return false;
    }
    return true;
}

/* CM credits and the NISCA transmit window are independent. Reserve the
 * last slot for control traffic while sending a run of vector entries. */
static bool cm_window_available(const struct active_peer *peer)
{
    size_t window = mscpd_nisca_peer_transmit_window(peer->peer);
    if (window > 1U) --window;
    return mscpd_nisca_peer_tx_cached(peer->peer) < window;
}

static bool drain_cm_stream(struct active_peer *peer)
{
    while (peer->cm_stream.replay_remaining != 0U && cm_window_available(peer)) {
        struct mscpd_scs_connection_info info;
        if (!mscpd_scs_session_connection_info(peer->scs, peer->outbound_connection, &info)) {
            return false;
        }
        if (info.send_credit == 0U) {
            break;
        }
        if (!mscpd_cm_replay_one(&peer->cm_stream, transmit_cm_message, peer)) {
            return false;
        }
    }
    return true;
}

static bool send_cm_message(struct active_peer *peer, const uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE])
{
    struct mscpd_span message = {bytes, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    if (!member_path_consistent(peer)) {
        return false;
    }
    struct mscpd_scs_connection_info info;
    bool no_credit = peer->cluster_link.connected
        && mscpd_scs_session_connection_info(peer->scs, peer->outbound_connection, &info) && !info.send_credit;
    if (peer->reconnect_deadline_ms || peer->cm_stream.replay_remaining || no_credit || !cm_window_available(peer)) {
        return mscpd_cm_queue(&peer->cm_stream, message)
            && (!peer->cluster_link.connected || drain_cm_stream(peer));
    }
    return mscpd_cm_send(&peer->cm_stream, message, transmit_cm_message, peer);
}

static bool outranks_coordinator(const struct mscpd_cluster_connect *candidate, const uint8_t system[6],
    const struct mscpd_cluster_connect *current, const uint8_t current_system[6])
{
    if (candidate->version != current->version) return candidate->version > current->version;
    if (candidate->eco != current->eco) return candidate->eco > current->eco;
    /* At equal version and ECO the last member in signed System ID order wins. */
    return mscpd_cm_system_precedes(current_system, system);
}

static bool preferred_join_coordinator(const struct active_peer *peer, const struct active_peer *current)
{
    return !current || outranks_coordinator(&peer->cm_offer, peer->remote_scs_system_id,
        &current->cm_offer, current->remote_scs_system_id);
}

/* CM draws a short interval after UNLOCK and a long interval after ENTER. */
static bool schedule_join_retry(struct active_runtime *runtime, uint32_t limit_ms)
{
    uint32_t sample;
    if (!random_bytes((uint8_t *)&sample, sizeof(sample))) {
        return false;
    }
    uint32_t minimum_ms = limit_ms / 10U;
    uint32_t interval_ms = minimum_ms + (sample >> 8U) % (limit_ms - minimum_ms);
    runtime->admission_retry_at_ms = deadline_after_ms(runtime->now_ms, interval_ms);
    return true;
}

/* Every configured path must have exchanged status before the candidate can
 * describe its connectivity. Protocol version precedes ECO in the ranking. */
static bool request_admission(struct active_runtime *runtime)
{
    struct active_peer *selected = NULL;
    uint64_t formation = 0U;
    unsigned int known_members = 0U, announced_members = 0U;
    if (runtime->shutting_down || runtime->admission_released || runtime->admission->phase != MSCPD_JOIN_IDLE
        || runtime->now_ms < runtime->admission_retry_at_ms) {
        return true;
    }
    /* A timer-driven scan must also back off if the current view has no candidate. */
    if (runtime->admission_retry_at_ms && !schedule_join_retry(runtime, 20000U)) {
        return false;
    }
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        struct active_peer *p = &runtime->peers[i];
        if (!p->cm_has_status || !p->cluster_link.connected) {
            return true;
        }
        if (!p->cm_status.member) {
            continue;
        }
        if (p->cm_status.formation_time == 0U || (formation != 0U && formation != p->cm_status.formation_time)) {
            return false;
        }
        formation = p->cm_status.formation_time;
        ++known_members;
        if (announced_members < p->cm_status.members) {
            announced_members = p->cm_status.members;
        }
        if (preferred_join_coordinator(p, selected)) {
            selected = p;
        }
    }
    if (selected == NULL || selected->cm_status.shutting_down || known_members < announced_members
        || (runtime->admission_retry_at_ms && selected->cm_stream.replay_remaining)) {
        return true;
    }
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    if ((!runtime->admission_retry_at_ms && !schedule_join_retry(runtime, 20000U))
        || mscpd_cm_first_enter(&selected->cm_stream, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(selected, bytes)) {
        return false;
    }
    runtime->admission_coordinator = selected;
    (void)printf("layer=cluster node=%s action=enter version=%u eco=%u\n", selected->remote_node_name,
        (unsigned int)selected->cm_offer.version, (unsigned int)selected->cm_offer.eco);
    return true;
}

static bool candidate_identity(const struct active_runtime *runtime, const uint8_t system[6],
    struct mscpd_cluster_identity *identity)
{
    memcpy(identity->system_id, system, sizeof(identity->system_id));
    if (memcmp(system, runtime->options.local_scs_system_id, 6U) == 0) {
        identity->incarnation = runtime->ppd_incarnation;
        return true;
    }
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        const struct active_peer *p = &runtime->peers[i];
        if (p->cluster_link.connected && p->remote_ppd_incarnation_known && p->cm_has_status
            && memcmp(system, p->remote_scs_system_id, 6U) == 0) {
            identity->incarnation = p->remote_ppd_incarnation;
            return true;
        }
    }
    return false;
}

static bool send_local_status(struct active_peer *peer)
{
    struct active_runtime *runtime = peer->runtime;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_candidate_status node = {
        .lock_directory_weight = runtime->options.lock_directory_weight,
        .node_votes = runtime->options.node_votes, .expected_votes = runtime->options.expected_votes,
        .reference_time = runtime->admission_reference_time,
        .uptime_seconds = (uint32_t)((runtime->now_ms - runtime->admission_start_ms) / 1000U),
        .vc_timeout_seconds = peer->transport_config.listen_timeout_ms / 1000U
            + (peer->transport_config.listen_timeout_ms % 1000U != 0U)
    };
    if (runtime->options.quorum_disk) {
        node.quorum_direct = true;
        node.quorum_active = runtime->disk_io.active;
        node.quorum_watcher = runtime->disk_io.watcher;
        node.quorum_disk_votes = runtime->options.quorum_disk_votes;
        memcpy(node.quorum_disk_name, runtime->options.quorum_name, sizeof(node.quorum_disk_name));
    }
    memcpy(node.software_version, runtime->options.unix_release, sizeof(node.software_version));
    if (runtime->admission->phase == MSCPD_JOIN_REBUILD) {
        const struct mscpd_join *join = runtime->admission;
        uint16_t votes;
        if (!member_votes(runtime, true, &votes, &node.members)) {
            return false;
        }
        node.formation_time = join->proposal.formation_time;
        node.last_transition = join->timestamp;
        node.highest_transaction = runtime->admission_highest;
        node.quorate = votes >= join->quorum;
    }
    if (mscpd_cm_candidate_status(&node, &peer->cm_stream, (struct mscpd_mut_span){bytes, sizeof(bytes)})
            != MSCPD_WIRE_OK || !send_cm_message(peer, bytes)) {
        return false;
    }
    (void)printf("layer=cluster node=%s action=%s_status votes=%u\n", peer->remote_node_name,
        node.members ? "member" : "candidate", (unsigned int)node.node_votes);
    return true;
}

static bool candidate_status(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    if (mscpd_cluster_decode_p27_status(input, &peer->cm_status) != MSCPD_WIRE_OK
        || peer->cm_status.header.response_id != 0U) {
        return false;
    }
    bool first = !peer->cm_has_status;
    uint32_t highest = peer->cm_status.highest_transaction;
    if ((runtime->admission_highest - highest) & UINT32_C(0x80000000)) {
        runtime->admission_highest = highest;
    }
    peer->cm_has_status = true;
    if (!observe_member_quorum(runtime)) return false;
    if (runtime->options.cluster_probe != CLUSTER_JOIN && first && !send_local_status(peer)) {
        return false;
    }
    return request_admission(runtime);
}

static struct mscpd_cm_transition current_transition(const struct active_runtime *runtime)
{
    struct mscpd_cm_transition current = runtime->idle_transition;
    if (runtime->reconfig.phase) {
        uint8_t phase = runtime->reconfig.phase == MSCPD_RECONFIG_LOCKED ? 0x20U
            : runtime->reconfig.phase == MSCPD_RECONFIG_TOPOLOGY ? 0x30U : 0x40U;
        return (struct mscpd_cm_transition){runtime->reconfig.transaction, phase, 3U};
    }
    const struct mscpd_quorum_change *quorum = &runtime->quorum_change;
    if (quorum->phase) {
        current = (struct mscpd_cm_transition){quorum->transaction, quorum->phase, 4U};
    } else if (runtime->addition && runtime->addition->staged.phase != MSCPD_JOIN_IDLE) {
        const struct mscpd_join *staged = &runtime->addition->staged;
        current = (struct mscpd_cm_transition){staged->transaction,
            staged->phase == MSCPD_JOIN_PREPARED ? 0x40U : 0x20U, 2U};
    }
    return current;
}

static bool answer_transition_reservation(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_cm_transition current = current_transition(runtime);
    if (runtime->admission->phase != MSCPD_JOIN_REBUILD || !member_csid(peer)) {
        return false;
    }
    uint8_t reply[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    return mscpd_cm_reserve_transition(&peer->cm_stream, input, &current, runtime->admission_highest,
        runtime->now_ms, &runtime->reservation_until_ms, (struct mscpd_mut_span){reply, sizeof(reply)})
        == MSCPD_WIRE_OK && send_cm_message(peer, reply);
}

/* Refresh at phase one: a peer can lose disk access between DESC and JOIN.
 * Only a STATUS from the connection that established this incarnation counts. */
static void collect_active_disk_paths(const struct active_runtime *runtime, struct mscpd_join *join)
{
    for (size_t slot = 1; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
        struct mscpd_cluster_member *m = &join->members[slot];
        m->quorum_file_active = false;
        if (!m->csid) continue;
        if (!memcmp(m->identity.system_id, join->local.system_id, sizeof(join->local.system_id))) {
            m->quorum_file_active = runtime->disk_io.active;
            continue;
        }
        for (size_t i = 0; i < runtime->peer_count; ++i) {
            const struct active_peer *p = &runtime->peers[i];
            if (p->cluster_link.connected && p->cm_has_status && p->remote_ppd_incarnation_known
                && p->remote_ppd_incarnation == m->identity.incarnation
                && !memcmp(p->remote_scs_system_id, m->identity.system_id, sizeof(m->identity.system_id))) {
                m->quorum_file_active = p->cm_status.quorum_file_active;
                break;
            }
        }
    }
}

/* Use weights from the same authenticated paths that supplied the identities
 * during DESC. Keep this table provisional throughout a preparation probe. */
static bool prepare_directory(struct active_runtime *runtime, const struct mscpd_join *join,
    bool addition)
{
    uint16_t *weights = runtime->directory_weights;
    uint32_t votes = (join->proposal.flags & MSCPD_CM_PROPOSE_DISK_VOTE) ? join->proposal.quorum_disk_votes : 0U;
    memset(weights, 0, sizeof(runtime->directory_weights));
    struct mscpd_dlm_directory directory;
    for (size_t slot = 0U; slot < MSCPD_CLUSTER_SLOTS; ++slot) {
        const struct mscpd_cluster_member *m = &join->members[slot];
        if (m->csid == 0U) continue;
        if (memcmp(m->identity.system_id, join->local.system_id, 6U) == 0) {
            weights[slot] = runtime->options.lock_directory_weight;
            votes += runtime->options.node_votes;
            continue;
        }
        size_t i;
        for (i = 0U; i < runtime->peer_count; ++i) {
            const struct active_peer *peer = &runtime->peers[i];
            if (peer->cluster_link.connected && peer->cm_has_status && (peer->cm_status.member || (addition && !member_csid(peer)))
                && peer->remote_ppd_incarnation == m->identity.incarnation
                && memcmp(peer->remote_scs_system_id, m->identity.system_id, 6U) == 0) {
                weights[slot] = peer->cm_status.lock_directory_weight;
                votes += peer->cm_status.node_votes;
                break;
            }
        }
        if (i == runtime->peer_count) {
            return false;
        }
    }
    if (runtime->options.cluster_probe == CLUSTER_JOIN
        && ((join->proposal.rebuild_type != 3U && join->proposal.rebuild_type != 1U) || join->proposal.quorum == 0U
            || votes < join->proposal.quorum)) {
        return false;
    }
    if (!mscpd_directory_build(join, weights, &directory)) {
        return false;
    }
    if (join->proposal.rebuild_type == 1U) {
        if (addition) {
            if (!mscpd_directory_merge(runtime->directory_store, join, &directory)) return false;
        } else {
            /* A first admission has no pre-cluster roots in this runtime. */
            if (runtime->options.lock_directory_weight || runtime->lock_phase != LOCK_IDLE
                || runtime->directory_store || runtime->master.next_id) return false;
            bool has_directory_node = false;
            for (size_t i = 0U; i < directory.count; ++i) {
                if (weights[directory.ranges[i].csid & UINT16_MAX]) has_directory_node = true;
            }
            if (!has_directory_node) return false;
        }
    }
    uint32_t start = 0U;
    for (size_t i = 0U; i < directory.count; ++i) {
        const struct mscpd_directory_range *range = &directory.ranges[i];
        (void)printf("layer=dlm action=proposed_directory csid=%08" PRIx32
            " weight=%u first=%" PRIu32 " last=%" PRIu32 "\n", range->csid,
            (unsigned int)weights[range->csid & UINT16_MAX], start, range->end - 1U);
        start = range->end;
    }
    return true;
}

static bool release_process_lock(struct active_runtime *runtime);

/* A nominee may change between ENTER and delivery. Candidates retry ENTER;
 * a receiver that is busy or outranked sends no function-specific response. */
static bool defer_enter(struct active_peer *candidate)
{
    const struct active_runtime *runtime = candidate->runtime;
    const struct mscpd_join *view = runtime->admission;
    if (runtime->shutting_down || runtime->quorum_change.phase || runtime->reconfig.phase || runtime->coordinator.candidate
        || runtime->admission_released || runtime->remaster.phase != RM_IDLE
        || mscpd_directory_moving(runtime->directory_store)
        || (runtime->addition && runtime->addition->staged.phase != MSCPD_JOIN_IDLE)
        || member_csid(candidate) || !candidate->cluster_link.connected || !candidate->cm_has_status
        || candidate->reconnect_deadline_ms
        || !mscpd_join_recovered(view))
        return true;

    struct mscpd_cluster_connect local = initial_offer();
    uint32_t candidate_votes = 0U;
    for (size_t i = 0; i < runtime->peer_count; ++i) {
        const struct active_peer *p = &runtime->peers[i];
        if (member_csid(p)) {
            if (!p->cluster_link.connected || outranks_coordinator(&p->cm_offer, p->remote_scs_system_id,
                    &local, runtime->options.local_scs_system_id)) return true;
        } else if (p->cluster_link.connected && !p->reconnect_deadline_ms && p->cm_has_status) {
            candidate_votes += p->cm_status.node_votes;
        }
    }
    if (!candidate->cm_status.quorum_file_noaccess && !candidate->cm_status.quorum_file_active) {
        uint16_t votes, members;
        if (!member_votes(runtime, true, &votes, &members)
            || votes + candidate_votes < view->quorum) return true;
    }
    return runtime->now_ms < runtime->reservation_until_ms;
}

static bool start_local_join(struct active_peer *candidate, const struct mscpd_cluster_enter *enter);

static bool prepare_member_addition(struct active_runtime *runtime, const struct mscpd_join *stage)
{
    return (stage->proposal.rebuild_type == 1U
        || runtime->lock_phase == LOCK_IDLE || runtime->lock_phase == LOCK_HELD
        || runtime->lock_phase == LOCK_WAITING || runtime->lock_phase == LOCK_MASTER_HELD
        || runtime->lock_phase == LOCK_MASTER_WAITING)
        && prepare_directory(runtime, stage, true);
}

static bool stage_admission_request(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_join *join = runtime->admission;
    struct mscpd_cluster_identity endpoint;
    bool accepted = false;
    enum mscpd_wire_status status = MSCPD_WIRE_INVALID;
    if (!header->response && header->function == 2U) {
        struct mscpd_cluster_enter enter;
        if (mscpd_cluster_decode_enter(input, &enter) != MSCPD_WIRE_OK) return false;
        if (join->phase != MSCPD_JOIN_REBUILD) return true;
        if (enter.generation_valid && enter.formation_time == join->proposal.formation_time
            && memcmp(enter.founder, join->proposal.founder, sizeof(enter.founder)) == 0
            && !check_join_generation(runtime, enter.generation)) return false;
        if (defer_enter(peer)) return true;
        return start_local_join(peer, &enter);
    }
    if (!header->response && join->phase == MSCPD_JOIN_REBUILD && runtime->addition) {
        struct mscpd_join_addition *change = runtime->addition;
        uint32_t sender = member_csid(peer);
        switch (header->function) {
        case 3U: {
            /* The proposal determines whether existing roots need registration. */
            bool ready = runtime->remaster.phase == RM_IDLE && !runtime->quorum_change.phase
                && !runtime->reconfig.phase && !mscpd_directory_moving(runtime->directory_store);
            for (size_t i = 0U; ready && i < runtime->peer_count; ++i) {
                const struct active_peer *p = &runtime->peers[i];
                if (member_csid(p) && !p->cluster_link.connected) {
                    ready = false;
                }
            }
            status = mscpd_addition_lock(change, join, sender, &runtime->admission_highest,
                ready, input, &accepted);
            if (accepted && runtime->coordinator.reservation.response_id)
                runtime->coordinator = (struct active_join_coordinator){0};
            break;
        }
        case 5U:
            if (candidate_identity(runtime, input.data + 20U, &endpoint)) {
                status = mscpd_addition_description(change, sender, &endpoint, input);
            }
            accepted = status == MSCPD_WIRE_OK;
            break;
        case 9U: {
            struct mscpd_cluster_join proposal;
            if (sender != 0U && sender == change->coordinator
                && mscpd_cluster_decode_join(input, &proposal) == MSCPD_WIRE_OK
                && (proposal.flags & MSCPD_CM_PROPOSE_GENERATION_VALID)
                && !check_join_generation(runtime, proposal.generation)) return false;
            collect_active_disk_paths(runtime, &change->staged);
            status = mscpd_addition_prepare(change, join, sender, input);
            accepted = status == MSCPD_WIRE_OK && prepare_member_addition(runtime, &change->staged);
            runtime->addition_prepared = accepted;
            break;
        }
        case 4U:
            if (mscpd_addition_cancel(change, sender, input) != MSCPD_WIRE_OK) {
                return false;
            }
            runtime->addition_prepared = false;
            return !runtime->release_deferred || release_process_lock(runtime);
        default:
            return false;
        }
        uint8_t reply[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        (void)printf("layer=cluster node=%s action=member_addition function=%u accepted=%u\n",
            peer->remote_node_name, (unsigned int)header->function, accepted ? 1U : 0U);
        return mscpd_cm_join_response(&change->staged, &peer->cm_stream, header, accepted,
            (struct mscpd_mut_span){reply, sizeof(reply)}) == MSCPD_WIRE_OK && send_cm_message(peer, reply);
    }
    if (header->response) {
        return false;
    }
    /* ENTER nominates a member. The member whose JOIN LOCK is accepted owns
     * the transaction, including when its reply crosses a later nomination. */
    if (peer != runtime->admission_coordinator
        && !(header->function == 3U && runtime->admission_coordinator && peer->cm_has_status
            && peer->cm_status.member && peer->cm_status.formation_time
            && peer->cm_status.formation_time == runtime->admission_coordinator->cm_status.formation_time)) {
        return false;
    }
    switch (header->function) {
    case 3U: { /* Coordination LOCK */
        struct mscpd_cluster_identity local;
        if (header->response_id == 0U || !candidate_identity(runtime, runtime->options.local_scs_system_id, &local)
            || !candidate_identity(runtime, peer->remote_scs_system_id, &endpoint)) {
            return false;
        }
        status = mscpd_join_receive_lock(join, &runtime->admission_highest, true,
            &local, &endpoint, input, &accepted);
        if (accepted) {
            runtime->admission_coordinator = peer;
            runtime->admission_retry_at_ms = 0U;
        }
        break;
    }
    case 5U: /* Node description, acknowledged individually */
        if (header->response_id == 0U) {
            return false;
        }
        if (candidate_identity(runtime, input.data + 20U, &endpoint)) {
            status = mscpd_join_description(join, input, &endpoint);
            accepted = status == MSCPD_WIRE_OK;
        }
        break;
    case 6U: /* Empty slot, only the cumulative sequence ACK is required */
        return header->response_id == 0U && mscpd_join_description(join, input, NULL) == MSCPD_WIRE_OK;
    case 9U: { /* Phase-one proposal */
        uint64_t formation;
        if (mscpd_cm_slots_complete(join) && mscpd_wire_read_le64(input, 32U, &formation) == MSCPD_WIRE_OK
            && formation == peer->cm_status.formation_time) {
            collect_active_disk_paths(runtime, join);
            status = mscpd_join_prepare(join, input);
            if (status == MSCPD_WIRE_OK && !prepare_directory(runtime, join, false)) {
                status = MSCPD_WIRE_INVALID;
            }
        }
        runtime->proposal_seen = status == MSCPD_WIRE_OK;
        accepted = runtime->proposal_seen && runtime->options.cluster_probe == CLUSTER_JOIN;
        break;
    }
    case 4U: { /* Coordinator cancelled the transition before PH2. */
        uint32_t transaction;
        if (header->response_id != 0U || mscpd_wire_read_le32(input, 12U, &transaction) != MSCPD_WIRE_OK
            || transaction != join->transaction || input.data[16] != 0x50U || input.data[17] != 2U
            || runtime->admission_released) return false;
        if (runtime->options.cluster_probe == CLUSTER_JOIN) {
            if (join->phase != MSCPD_JOIN_COLLECTING && join->phase != MSCPD_JOIN_PREPARED) return false;
            if (!schedule_join_retry(runtime, 5000U)) return false;
            /* No member state was committed. Keep the stream, its nomination,
             * and the highest transaction seen for the next attempt. */
            *join = (struct mscpd_join){0};
            runtime->proposal_seen = false;
        } else {
            if (join->phase != MSCPD_JOIN_PREPARED || !runtime->proposal_seen) return false;
            runtime->admission_released = true;
        }
        (void)printf("layer=cluster node=%s action=unlocked transaction=%" PRIu32 "\n",
            peer->remote_node_name, transaction);
        return true;
    }
    default:
        return false;
    }
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    if (mscpd_cm_join_response(join, &peer->cm_stream, header, accepted,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK || !send_cm_message(peer, bytes)) {
        return false;
    }
    (void)printf("layer=cluster node=%s action=admission_reply function=%u transaction=%" PRIu32
        " checked=%s accepted=%u\n", peer->remote_node_name, (unsigned int)header->function,
        join->transaction, mscpd_wire_status_name(status), accepted ? 1U : 0U);
    return true;
}

static uint32_t next_response_id(struct active_runtime *runtime)
{
    if (++runtime->response_serial == 0U) {
        ++runtime->response_serial;
    }
    return runtime->response_serial;
}

static uint32_t find_member_csid(const struct active_peer *peer, bool match_incarnation)
{
    const struct mscpd_join *join = peer->runtime->admission;
    for (size_t i = 0; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *m = &join->members[i];
        if (m->csid && (!match_incarnation || m->identity.incarnation == peer->remote_ppd_incarnation)
            && memcmp(m->identity.system_id, peer->remote_scs_system_id, sizeof(m->identity.system_id)) == 0) {
            return m->csid;
        }
    }
    return 0U;
}

static uint32_t member_csid(const struct active_peer *peer)
{
    return find_member_csid(peer, true);
}

static struct mscpd_span probe_lock_name(const struct active_runtime *runtime)
{
    return (struct mscpd_span){(const uint8_t *)runtime->options.lock_name, strlen(runtime->options.lock_name)};
}

static bool finish_without_lock(struct active_runtime *runtime, const char *reason)
{
    if (runtime->process_copy.owner && !mscpd_dlm_detach_copy(&runtime->process_copy)) return false;
    runtime->lock_phase = LOCK_UNAVAILABLE;
    runtime->admission_released = true;
    (void)fprintf(stderr, "layer=dlm action=no_remote_master reason=%s\n", reason);
    return true;
}

/* A CM wait retains the peer's identity and accepts queued lock traffic. */
static bool can_send_to_member(const struct active_peer *peer)
{
    return peer->cluster_link.connected || (peer->runtime->now_ms < peer->reconnect_deadline_ms
        && recovering_same_member(peer));
}

static bool send_lock_request(struct active_runtime *runtime, uint32_t csid)
{
    const struct mscpd_join *join = runtime->admission;
    for (size_t i = 0; csid != 0U && i < runtime->peer_count; ++i) {
        struct active_peer *peer = &runtime->peers[i];
        if (!can_send_to_member(peer) || member_csid(peer) != csid) {
            continue;
        }
        /* Within this single recovery do not loop on a changing route. */
        if (runtime->lock_queried[i]) {
            return finish_without_lock(runtime, "repeated_destination");
        }
        runtime->lock_response_id = next_response_id(runtime);
        struct mscpd_dlm_root_request request = {
            .rebuild_sequence = join->rebuild_sequence, .directory_sequence = join->directory_sequence,
            .process_id = (uint32_t)getpid(), .task_pid = (uint32_t)getpid(),
            .process_lock = runtime->process_copy.grant.process_lock,
            .requested_mode = runtime->options.convert_ex ? MSCPD_LOCK_PR : MSCPD_LOCK_EX, .access_mode = 3U,
            .flags = runtime->options.master_ex ? 0x14U : 0x11U, /* SYSTEM plus NOQUEUE or VALBLK */
            .requested_end = UINT32_MAX, .name = probe_lock_name(runtime)
        };
        uint8_t bytes[MSCPD_DLM_P27_SIZE];
        if (mscpd_dlm_encode_root_request(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
                runtime->lock_response_id, &request, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
            || !send_cm_message(peer, bytes)) {
            return false;
        }
        runtime->lock_master = peer;
        runtime->process_copy.request = request;
        runtime->process_copy.master_csid = csid;
        runtime->lock_phase = LOCK_REQUESTED;
        runtime->lock_queried[i] = true;
        (void)printf("layer=dlm action=request_%s peer=%s process_lock=%08" PRIx32 "\n",
            runtime->options.convert_ex ? "pr" : "ex", peer->remote_node_name, request.process_lock);
        return true;
    }
    return finish_without_lock(runtime, "no_connected_master");
}

static bool start_resource_master(struct active_runtime *runtime)
{
    if (!mscpd_master_start(&runtime->master, runtime->admission->rebuild_sequence,
            runtime->admission->directory_sequence)) {
        return false;
    }
    if (runtime->process_copy.owner && !mscpd_dlm_detach_copy(&runtime->process_copy)) return false;
    runtime->lock_phase = LOCK_MASTER_HELD;
    (void)printf("layer=dlm action=master_ex csid=%08" PRIx32 " directory=%08" PRIx32 "\n",
        mscpd_directory_local(runtime->directory_store), runtime->lock_directory_csid);
    return true;
}

static bool request_remote_lock(struct active_runtime *runtime)
{
    struct mscpd_span key = probe_lock_name(runtime);
    uint32_t hash;
    if (mscpd_dlm_root_hash(0U, 3U, key, &hash) != MSCPD_WIRE_OK) {
        return false;
    }
    runtime->lock_directory_csid = mscpd_directory_owner(runtime->directory_store, hash);
    uint32_t master = mscpd_directory_master(runtime->directory_store, 0U, 3U, key);
    if (runtime->options.master_ex) {
        if (master) {
            return finish_without_lock(runtime, "existing_resource_master");
        }
        if (runtime->lock_directory_csid == mscpd_directory_local(runtime->directory_store)) {
            return start_resource_master(runtime);
        }
    }
    if (!mscpd_dlm_attach_copy(&runtime->search_owner, &runtime->process_copy, next_response_id(runtime))) return false;
    return send_lock_request(runtime, master != 0U ? master : runtime->lock_directory_csid);
}

static bool return_directory_entry(struct active_peer *peer)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *join = runtime->admission;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    runtime->release_sequence = mscpd_cm_next(peer->cm_stream.sent);
    if (mscpd_dlm_encode_remove_dir(runtime->release_sequence, peer->cm_stream.received,
            join->rebuild_sequence, join->directory_sequence, 0U, 3U, probe_lock_name(runtime),
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK || !send_cm_message(peer, bytes)) {
        return false;
    }
    runtime->lock_phase = LOCK_RETURNING_DIRECTORY;
    return true;
}

static bool handle_lock_route(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *join = runtime->admission;
    struct mscpd_dlm_root_reply reply;
    if (mscpd_dlm_decode_root_reply(input, &reply) != MSCPD_WIRE_OK
        || reply.rebuild_sequence != join->rebuild_sequence || reply.directory_sequence != join->directory_sequence) {
        return false;
    }
    if (reply.route.kind == MSCPD_ROUTE_RESEND) {
        return runtime->options.master_ex ? finish_without_lock(runtime, "existing_resource_master")
            : send_lock_request(runtime, reply.route.destination);
    }
    if (reply.route.kind == MSCPD_ROUTE_RETRY) {
        return finish_without_lock(runtime, "directory_retry");
    }
    /* Only the authoritative directory can assign a fresh root to this node. */
    if (!runtime->lock_directory_csid || member_csid(peer) != runtime->lock_directory_csid) {
        return false;
    }
    return runtime->options.master_ex ? start_resource_master(runtime) : return_directory_entry(peer);
}

static struct active_peer *destination_member(struct active_runtime *runtime, uint32_t csid)
{
    for (size_t i = 0; i < runtime->peer_count; ++i) {
        if (member_csid(&runtime->peers[i]) == csid && can_send_to_member(&runtime->peers[i])) {
            return &runtime->peers[i];
        }
    }
    return NULL;
}

static bool send_blocking(void *context, uint32_t csid, const struct mscpd_dlm_blocking *notice)
{
    struct active_peer *peer = destination_member(context, csid);
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    return peer && mscpd_dlm_encode_blocking(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
        notice, (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

static bool drain_master(struct active_runtime *runtime)
{
    if (runtime->removing_members && runtime->admission->released_step < 8U) return true;
    bool early = runtime->removing_members && runtime->admission->released_step < 11U;
    uint32_t csid;
    struct mscpd_dlm_grant grant;
    while (early ? mscpd_master_next_unprotected(&runtime->master, &csid, &grant)
                 : mscpd_master_next(&runtime->master, &csid, &grant)) {
        struct active_peer *remote = destination_member(runtime, csid);
        uint8_t bytes[MSCPD_DLM_P27_SIZE];
        if (!remote || mscpd_dlm_encode_grant(mscpd_cm_next(remote->cm_stream.sent), remote->cm_stream.received,
                0, &grant, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
            || !send_cm_message(remote, bytes)) {
            return false;
        }
    }
    if (runtime->lock_phase == LOCK_MASTER_WAITING && runtime->master.local.state == MSCPD_LOCK_GRANTED) {
        struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
        if (runtime->master.local.use_value) {
            copy->grant.value_invalid = runtime->master.local.value_invalid;
            copy->grant.value_sequence = runtime->master.root.value_sequence;
            memcpy(copy->grant.value, runtime->master.local.value, sizeof(copy->grant.value));
        }
        copy->grant.granted_mode = (uint8_t)runtime->master.local.held;
        copy->grant.requested_mode = copy->grant.granted_mode;
        copy->grant.granted_start = copy->request.requested_start;
        copy->grant.granted_end = copy->request.requested_end;
        copy->state = MSCPD_LOCK_GRANTED;
        runtime->lock_phase = LOCK_MASTER_HELD;
        (void)printf("layer=dlm action=granted_local process_lock=%08" PRIx32 " mode=%u\n",
            copy->grant.process_lock, (unsigned int)copy->grant.granted_mode);
    }
    if (!mscpd_master_notify(&runtime->master, send_blocking, runtime))
        return false;
    if (runtime->lock_phase == LOCK_MASTER_DRAINING && !runtime->master.copies
        && !runtime->removing_members) {
        if (runtime->lock_master) {
            return return_directory_entry(runtime->lock_master);
        }
        runtime->lock_phase = LOCK_DONE;
        runtime->admission_released = true;
    }
    return true;
}

static bool pending_removal(const struct active_runtime *runtime)
{
    for (size_t i = 0; i < runtime->peer_count; ++i)
        if (runtime->peers[i].long_break) return true;
    return false;
}

static bool release_process_lock(struct active_runtime *runtime)
{
    uint16_t votes, members;
    if (runtime->remaster.phase != RM_IDLE || !mscpd_join_recovered(runtime->admission)
        || runtime->reconfig.phase || pending_removal(runtime)
        || runtime->coordinator.candidate || (runtime->addition && runtime->addition->staged.phase != MSCPD_JOIN_IDLE)) {
        runtime->release_deferred = true;
        return true;
    }
    if (!member_votes(runtime, true, &votes, &members)) {
        return false;
    }
    if (votes < runtime->admission->quorum) {
        if (!runtime->release_deferred) {
            (void)printf("layer=dlm action=release_wait_quorum votes=%u required=%u\n",
                (unsigned int)votes, (unsigned int)runtime->admission->quorum);
        }
        runtime->release_deferred = true;
        return true;
    }
    runtime->release_deferred = false;
    if (runtime->lock_phase == LOCK_MASTER_HELD) {
        if (!mscpd_master_release(&runtime->master, runtime->options.has_release_value ? runtime->options.release_value : NULL)) {
            return false;
        }
        if (runtime->process_copy.owner && !mscpd_dlm_detach_copy(&runtime->process_copy)) return false;
        runtime->lock_phase = LOCK_MASTER_DRAINING;
        return drain_master(runtime);
    }
    struct mscpd_dlm_grant request = runtime->process_copy.grant;
    request.rebuild_sequence = runtime->admission->rebuild_sequence;
    request.directory_sequence = runtime->admission->directory_sequence;
    struct active_peer *peer = runtime->lock_master;
    if (runtime->lock_phase != LOCK_HELD || !peer || !can_send_to_member(peer)) {
        return false;
    }
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    runtime->release_sequence = mscpd_cm_next(peer->cm_stream.sent);
    if (mscpd_dlm_encode_dequeue(runtime->release_sequence, peer->cm_stream.received, &request,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK || !send_cm_message(peer, bytes)) {
        return false;
    }
    runtime->process_copy.state = MSCPD_LOCK_FREE;
    runtime->lock_phase = LOCK_DEQUEUING;
    return true;
}

/* The qualification client starts with PR and asks for EX on the first input.
 * Consume that trigger so that retaining PR after a canceled conversion needs
 * a separate, explicit release. */
static bool lock_input(struct active_runtime *runtime)
{
    if (!runtime->options.convert_ex || runtime->conversion_submitted) return release_process_lock(runtime);
    if ((runtime->lock_phase != LOCK_HELD && runtime->lock_phase != LOCK_MASTER_HELD)
        || runtime->process_copy.grant.granted_mode != MSCPD_LOCK_PR) return false;
    const struct mscpd_join *view = runtime->admission;
    uint16_t votes, members;
    if (!member_votes(runtime, true, &votes, &members)) return false;
    if (votes < view->quorum || runtime->remaster.phase != RM_IDLE || !mscpd_join_recovered(view)
        || (runtime->addition && runtime->addition->staged.phase != MSCPD_JOIN_IDLE)) return true;
    char trigger;
    ssize_t count = read(STDIN_FILENO, &trigger, 1U);
    if (count < 0 && (errno == EINTR || errno == EAGAIN)) return true;
    if (count != 1) return false;
    struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
    if (runtime->lock_phase == LOCK_MASTER_HELD) {
        enum mscpd_lock_result result = mscpd_dlm_convert(&runtime->master.local, MSCPD_LOCK_EX, false, false);
        if (result != MSCPD_LOCK_PENDING && result != MSCPD_LOCK_SUCCESS) return false;
        runtime->conversion_submitted = true;
        copy->request.flags = MSCPD_DLM_ENQ_CONVERT;
        copy->request.requested_mode = MSCPD_LOCK_EX;
        copy->request_sequence = runtime->master.local.request_sequence;
        copy->state = runtime->master.local.state;
        runtime->lock_phase = LOCK_MASTER_WAITING;
        return drain_master(runtime);
    }
    struct active_peer *peer = runtime->lock_master;
    if (!peer || !can_send_to_member(peer)) return false;
    struct mscpd_dlm_root_request conversion = copy->request;
    conversion.rebuild_sequence = view->rebuild_sequence;
    conversion.directory_sequence = view->directory_sequence;
    conversion.requested_mode = MSCPD_LOCK_EX;
    conversion.flags = MSCPD_DLM_ENQ_CONVERT;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    uint32_t id = next_response_id(runtime);
    if (mscpd_dlm_encode_conversion(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received, id,
            &conversion, &copy->grant, (struct mscpd_span){0}, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(peer, bytes)) return false;
    copy->request = conversion;
    runtime->lock_response_id = id;
    runtime->lock_phase = LOCK_REQUESTED;
    runtime->conversion_submitted = true;
    (void)printf("layer=dlm action=convert_ex master=%s process_lock=%08" PRIx32 "\n",
        peer->remote_node_name, copy->grant.process_lock);
    return true;
}

static bool send_search(void *context, uint32_t destination, bool redo, const struct mscpd_dlm_search *message)
{
    struct active_peer *peer = destination_member(context, destination);
    if (!peer) return false;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    uint16_t sequence = mscpd_cm_next(peer->cm_stream.sent);
    enum mscpd_wire_status status = redo
        ? mscpd_dlm_encode_redo_search(sequence, peer->cm_stream.received, message, output)
        : mscpd_dlm_encode_search(sequence, peer->cm_stream.received, message, output);
    return status == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

static bool process_deadlock_found(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_dlm_deadlock_found notice;
    const struct mscpd_join *view = runtime->admission;
    if (!member_csid(peer) || mscpd_dlm_decode_deadlock_found(input, &notice) != MSCPD_WIRE_OK
        || notice.rebuild_sequence != view->rebuild_sequence || notice.directory_sequence != view->directory_sequence
        || notice.victim_csid != mscpd_directory_local(runtime->directory_store)) return false;
    struct mscpd_dlm_process_copy *copy = mscpd_dlm_find_copy(&runtime->search_owner, notice.victim_lock);
    bool redo = notice.origin_csid != 0U;
    if (copy && !copy->remastering && (copy->state == MSCPD_LOCK_WAITING || copy->state == MSCPD_LOCK_CONVERTING)) {
        bool converting = copy->state == MSCPD_LOCK_CONVERTING;
        struct active_peer *master = destination_member(runtime, copy->master_csid);
        if (!master) return false;
        uint16_t seq = mscpd_cm_next(master->cm_stream.sent);
        struct mscpd_dlm_grant held = copy->grant;
        held.rebuild_sequence = view->rebuild_sequence;
        held.directory_sequence = view->directory_sequence;
        uint8_t bytes[MSCPD_DLM_P27_SIZE];
        struct mscpd_mut_span out = {bytes, sizeof(bytes)};
        enum mscpd_wire_status status = converting
            ? mscpd_dlm_encode_cancel_conversion(seq, master->cm_stream.received, &held, out)
            : mscpd_dlm_encode_dequeue(seq, master->cm_stream.received, &held, out);
        if (status != MSCPD_WIRE_OK || !send_cm_message(master, bytes)) return false;
        redo = redo && (notice.origin_csid != copy->master_csid || notice.origin_lock != held.master_lock);
        (void)printf("layer=dlm action=deadlock process_lock=%08" PRIx32 " master_lock=%08" PRIx32
            " retained=%u held_mode=%u\n", held.process_lock, held.master_lock, converting ? 1U : 0U,
            (unsigned int)held.granted_mode);
        if (converting) {
            copy->state = MSCPD_LOCK_GRANTED;
            copy->conversion_canceled = true;
            copy->request.requested_mode = held.granted_mode;
            copy->request.requested_start = held.granted_start;
            copy->request.requested_end = held.granted_end;
            if (copy == &runtime->process_copy) runtime->lock_phase = LOCK_HELD;
        } else if (copy == &runtime->process_copy) {
            runtime->initial_lock_deadlocked = true;
            copy->state = MSCPD_LOCK_FREE;
            runtime->release_sequence = seq;
            runtime->lock_phase = LOCK_DEQUEUING;
        } else if (!mscpd_dlm_detach_copy(copy)) return false;
    }
    if (!redo) return true;
    struct mscpd_dlm_search retry = {.origin_lock = notice.origin_lock, .origin_csid = notice.origin_csid,
        .rebuild_sequence = notice.rebuild_sequence, .directory_sequence = notice.directory_sequence,
        .lifetime = notice.lifetime};
    return send_search(runtime, notice.origin_csid, true, &retry);
}

static bool process_lock_message(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_dlm_grant *lock = &runtime->process_copy.grant;
    const struct mscpd_join *join = runtime->admission;
    if (!peer->cluster_link.connected) {
        return false;
    }
    if (header->function == MSCPD_DLM_DEADLOCK_FOUND) return process_deadlock_found(peer, input);
    if (header->function == MSCPD_DLM_SEARCH_DEADLOCK) {
        struct mscpd_dlm_search search;
        if (mscpd_dlm_decode_search(input, &search) != MSCPD_WIRE_OK
            || runtime->options.master_ex || !member_csid(peer)
            || search.rebuild_sequence != join->rebuild_sequence || search.directory_sequence != join->directory_sequence) {
            return false;
        }
        size_t origin = search.origin_csid & UINT16_MAX;
        if (origin >= MSCPD_CLUSTER_SLOTS || join->members[origin].csid != search.origin_csid) {
            return false;
        }
        const struct mscpd_dlm_process_copy *copy = mscpd_dlm_find_copy(&runtime->search_owner, search.next_lock);
        if (!mscpd_dlm_search_process(&runtime->search_expiration, &runtime->search_owner,
                mscpd_directory_local(runtime->directory_store), &search, send_search, runtime)) return false;
        if (copy && copy == runtime->search_owner.copies && !copy->next
            && copy->state != MSCPD_LOCK_FREE && !copy->remastering
            && search.expiration == runtime->search_owner.visited_expiration) {
            (void)printf("layer=dlm action=search_end process_lock=%08" PRIx32 " origin=%08" PRIx32 "\n",
                search.next_lock, search.origin_csid);
        }
        return true;
    }
    if (header->response) {
        if (runtime->lock_master != peer) return false;
        struct mscpd_dlm_lock_reply reply;
        if (runtime->lock_phase != LOCK_REQUESTED || header->response_id != runtime->lock_response_id
            || input.size != MSCPD_DLM_P27_SIZE) {
            return false;
        }
        if (runtime->options.master_ex && input.data[34] == 0xfcU) {
            return finish_without_lock(runtime, "request_not_queued");
        }
        bool converting = runtime->conversion_submitted;
        enum mscpd_wire_status status = converting ? mscpd_dlm_decode_conversion_reply(input, &reply)
                                                   : mscpd_dlm_decode_lock_reply(input, &reply);
        if (!converting && status == MSCPD_WIRE_UNSUPPORTED) {
            return handle_lock_route(peer, input);
        }
        if (status != MSCPD_WIRE_OK || reply.process_lock != lock->process_lock || reply.rebuild_sequence != join->rebuild_sequence
            || reply.directory_sequence != join->directory_sequence) {
            return false;
        }
        if (converting && reply.master_lock != lock->master_lock) return false;
        lock->master_lock = reply.master_lock;
        if (reply.result == MSCPD_DLM_REPLY_QUEUED) {
            runtime->process_copy.request_sequence = reply.request_sequence;
            runtime->process_copy.state = converting ? MSCPD_LOCK_CONVERTING : MSCPD_LOCK_WAITING;
            runtime->lock_phase = LOCK_WAITING;
            (void)printf("layer=dlm action=queued master=%s master_lock=%08" PRIx32 "\n",
                peer->remote_node_name, lock->master_lock);
            return true;
        }
        lock->rebuild_sequence = reply.rebuild_sequence;
        lock->directory_sequence = reply.directory_sequence;
        lock->lock_status_high = reply.lock_status_high;
        lock->granted_mode = runtime->process_copy.request.requested_mode;
        lock->requested_mode = lock->granted_mode;
        lock->granted_start = runtime->process_copy.request.requested_start;
        lock->granted_end = runtime->process_copy.request.requested_end;
        lock->value_sequence = reply.value_sequence;
        lock->value_invalid = reply.value_invalid;
        memcpy(lock->value, reply.value, sizeof(lock->value));
    } else {
        struct mscpd_dlm_grant grant;
        if (header->response_id || input.size != MSCPD_DLM_P27_SIZE || mscpd_dlm_decode_grant(input, &grant) != MSCPD_WIRE_OK
            || grant.rebuild_sequence != join->rebuild_sequence || grant.directory_sequence != join->directory_sequence) return false;
        enum mscpd_dlm_grant_result result = mscpd_dlm_process_granted(&runtime->search_owner, member_csid(peer), &grant);
        if (result == MSCPD_DLM_GRANT_INVALID) return false;
        if (result == MSCPD_DLM_GRANT_STALE || grant.process_lock != lock->process_lock) return true;
    }
    (void)printf("layer=dlm action=granted_%s master=%s value_valid=%u",
        lock->granted_mode == MSCPD_LOCK_PR ? "pr" : "ex", peer->remote_node_name, lock->value_invalid ? 0U : 1U);
    if (!lock->value_invalid) {
        (void)printf(" value=");
        for (size_t i = 0U; i < sizeof(lock->value); ++i) {
            (void)printf("%02x", (unsigned int)lock->value[i]);
        }
    }
    (void)putchar('\n');
    runtime->process_copy.state = MSCPD_LOCK_GRANTED;
    runtime->lock_phase = LOCK_HELD;
    return (!runtime->options.master_ex && runtime->options.release_on_input) || release_process_lock(runtime);
}

static bool release_local_barrier(struct active_runtime *runtime);

static bool send_next_ready(struct active_runtime *runtime)
{
    if (!runtime->admission_coordinator) return release_local_barrier(runtime);
    struct mscpd_join *join = runtime->admission;
    struct active_peer *peer = runtime->admission_coordinator;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    uint32_t id = next_response_id(runtime);
    return mscpd_join_ready(join, join->transaction, join->released_step + 1U,
        mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received, id,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

static bool register_master_root(struct active_runtime *runtime, struct active_peer *directory)
{
    const struct mscpd_join *join = runtime->admission;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    uint32_t id = next_response_id(runtime);
    if (mscpd_dlm_encode_enter_dir(mscpd_cm_next(directory->cm_stream.sent), directory->cm_stream.received,
            id, join->rebuild_sequence, join->directory_sequence, 0U, 3U, probe_lock_name(runtime),
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(directory, bytes)) return false;
    runtime->directory_registration_id = id;
    return true;
}

static bool finish_root_registration(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *join = runtime->admission;
    struct mscpd_dlm_enter_dir_reply reply;
    if (!runtime->directory_registration_id || runtime->lock_master != peer
        || join->released_step != 4U || join->barrier != MSCPD_JOIN_LOCAL_WORK
        || member_csid(peer) != runtime->lock_directory_csid
        || mscpd_dlm_decode_enter_dir_reply(input, &reply) != MSCPD_WIRE_OK
        || reply.header.response_id != runtime->directory_registration_id) return false;
    if (reply.result == MSCPD_DIR_RETRY || reply.rebuild_sequence != join->rebuild_sequence
        || reply.directory_sequence != join->directory_sequence) return register_master_root(runtime, peer);
    runtime->directory_registration_id = 0U;
    return send_next_ready(runtime);
}

/* Child locks follow their parent at the same master. Only the locally
 * mastered root has a directory entry. Process copies keep their master. */
static bool rebuild_root_directory(struct active_runtime *runtime)
{
    struct mscpd_join *join = runtime->admission;
    if (join->rebuild_type == 2U) {
        struct mscpd_dlm_directory directory;
        return mscpd_directory_build(join, runtime->directory_weights, &directory)
            && mscpd_directory_partial(runtime->directory_store, join, &directory);
    }
    struct mscpd_directory_store *store = mscpd_directory_store_create(join, runtime->directory_weights, 65536U);
    if (!store) return false;
    mscpd_directory_store_destroy(runtime->directory_store);
    runtime->directory_store = store;
    runtime->search_expiration = 0U;
    runtime->search_owner.visited_expiration = 0U;
    if (!runtime->incumbent_rebuild || !runtime->options.lock_name) return true;
    uint32_t hash;
    if (mscpd_dlm_root_hash(0U, 3U, probe_lock_name(runtime), &hash) != MSCPD_WIRE_OK) return false;
    runtime->lock_directory_csid = mscpd_directory_owner(store, hash);
    if (runtime->lock_phase != LOCK_MASTER_HELD && runtime->lock_phase != LOCK_MASTER_WAITING
        && runtime->lock_phase != LOCK_MASTER_DRAINING) return true;
    runtime->master.directory = join->directory_sequence;
    if (runtime->lock_directory_csid == mscpd_directory_local(store)) {
        runtime->lock_master = NULL;
        return true;
    }
    runtime->lock_master = destination_member(runtime, runtime->lock_directory_csid);
    return runtime->lock_master && register_master_root(runtime, runtime->lock_master);
}

static unsigned int replacement_step(const struct active_runtime *runtime)
{
    return runtime->options.lock_directory_weight ? 5U : 6U;
}

static bool describe_process_copy(const struct mscpd_dlm_process_copy *process,
    struct mscpd_dlm_rebuild_lock *copy)
{
    const struct mscpd_dlm_grant *held = &process->grant;
    *copy = (struct mscpd_dlm_rebuild_lock){.request = process->request,
        .request_sequence = process->request_sequence, .granted_mode = held->granted_mode,
        .granted_start = held->granted_start, .granted_end = held->granted_end,
        .value_sequence = held->value_sequence, .resource_status = held->value_invalid ? 2U : 0U};
    switch (process->state) {
    case MSCPD_LOCK_GRANTED: copy->state = MSCPD_REBUILT_GRANTED; break;
    case MSCPD_LOCK_WAITING: copy->state = MSCPD_REBUILT_WAITING; break;
    case MSCPD_LOCK_CONVERTING: copy->state = MSCPD_REBUILT_CONVERTING; break;
    default: return false;
    }
    copy->request.lock_status_high = held->lock_status_high;
    copy->lock_status = (uint8_t)(held->lock_status & 0x0cU); /* ASYNC and BLKASTQED */
    if (copy->request.blocking_ast) copy->rebuild_flags |= 1U;
    memcpy(copy->value, held->value, sizeof(copy->value));
    return mscpd_dlm_root_hash(copy->request.group, copy->request.access_mode, copy->request.name,
        &copy->hash) == MSCPD_WIRE_OK;
}

static bool send_replacement_copy(struct active_runtime *runtime, uint32_t target)
{
    struct active_peer *peer = destination_member(runtime, target);
    const struct mscpd_join *view = runtime->admission;
    struct mscpd_dlm_rebuild_lock copy;
    if (!peer || !runtime->replacing_master || runtime->replacement_response_id
        || view->released_step != replacement_step(runtime)
        || !describe_process_copy(&runtime->process_copy, &copy)) return false;
    copy.request.rebuild_sequence = view->rebuild_sequence;
    copy.request.directory_sequence = view->directory_sequence;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    uint32_t id = next_response_id(runtime);
    if (mscpd_dlm_encode_failover_lock(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
            id, &copy, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(peer, bytes)) return false;
    runtime->lock_master = peer;
    runtime->replacement_response_id = id;
    runtime->replacement_retry_at_ms = 0U;
    (void)printf("layer=dlm action=rebuild_copy target=%08" PRIx32 " process_lock=%08" PRIx32
        " state=%u\n", target, copy.request.process_lock, (unsigned int)copy.state);
    return true;
}

/* If the directory is remote, only its DO_LOCAL reply grants authority. */
static bool restore_local_root(struct active_runtime *runtime, struct active_peer *directory)
{
    const struct mscpd_join *view = runtime->admission;
    uint32_t local = mscpd_directory_local(runtime->directory_store);
    struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
    if (!runtime->replacing_master || view->released_step != replacement_step(runtime) || !local
        || runtime->lock_directory_csid != (directory ? member_csid(directory) : local)
        || mscpd_directory_master(runtime->directory_store, 0U, 3U, probe_lock_name(runtime))
        || !mscpd_master_restore_process(&runtime->master, view->rebuild_sequence, view->directory_sequence, copy))
        return false;
    (void)printf("layer=dlm action=replace_master previous=%08" PRIx32 " local=%08" PRIx32
        " process_lock=%08" PRIx32 " state=%u\n", copy->master_csid, local, copy->grant.process_lock,
        (unsigned int)copy->state);
    copy->master_csid = local;
    copy->grant.master_lock = copy->grant.process_lock;
    copy->grant.rebuild_sequence = view->rebuild_sequence;
    copy->grant.directory_sequence = view->directory_sequence;
    runtime->lock_master = directory;
    runtime->lock_phase = copy->state == MSCPD_LOCK_GRANTED ? LOCK_MASTER_HELD : LOCK_MASTER_WAITING;
    return true;
}

static bool rebuild_process_root(struct active_runtime *runtime)
{
    uint32_t target = runtime->lock_directory_csid;
    if (target == mscpd_directory_local(runtime->directory_store)) {
        target = mscpd_directory_master(runtime->directory_store, 0U, 3U, probe_lock_name(runtime));
        if (!target) return restore_local_root(runtime, NULL);
    }
    return send_replacement_copy(runtime, target);
}

/* A successful rebuild installs a master lock ID. It does not grant
 * the requested mode to a waiting or converting process. */
static bool replacement_reply(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *view = runtime->admission;
    uint32_t sender = member_csid(peer), id = runtime->replacement_response_id;
    if (!sender || !id || !runtime->replacing_master || peer != runtime->lock_master
        || view->released_step != replacement_step(runtime) || input.size != MSCPD_DLM_P27_SIZE) return false;
    if (input.data[34] == MSCPD_DLM_REPLY_GRANTED) {
        struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
        struct mscpd_dlm_rebuild_reply reply;
        if (mscpd_dlm_decode_rebuilt_grant(input, id, copy->grant.process_lock, &reply) != MSCPD_WIRE_OK
            || reply.rebuild_sequence != view->rebuild_sequence
            || reply.partial_sequence != view->directory_sequence) return false;
        (void)printf("layer=dlm action=replace_remote previous=%08" PRIx32 " master=%08" PRIx32
            " process_lock=%08" PRIx32 " master_lock=%08" PRIx32 "\n",
            copy->master_csid, sender, reply.process_lock, reply.master_lock);
        copy->master_csid = sender;
        copy->grant.master_lock = reply.master_lock;
        copy->grant.rebuild_sequence = view->rebuild_sequence;
        copy->grant.directory_sequence = view->directory_sequence;
        runtime->replacement_response_id = 0U;
        runtime->replacing_master = false;
    } else {
        struct mscpd_dlm_root_reply reply;
        if (mscpd_dlm_decode_root_reply(input, &reply) != MSCPD_WIRE_OK || reply.header.response_id != id
            || reply.rebuild_sequence != view->rebuild_sequence
            || reply.directory_sequence != view->directory_sequence) return false;
        runtime->replacement_response_id = 0U;
        if (reply.route.kind == MSCPD_ROUTE_RETRY) {
            runtime->replacement_retry_at_ms = deadline_after_ms(runtime->now_ms, 1000U);
            return true;
        }
        if (sender != runtime->lock_directory_csid) return false;
        if (reply.route.kind == MSCPD_ROUTE_RESEND)
            return reply.route.destination != sender && send_replacement_copy(runtime, reply.route.destination);
        if (reply.route.kind != MSCPD_ROUTE_DO_LOCAL || !restore_local_root(runtime, peer)) return false;
    }
    return send_next_ready(runtime);
}

static bool release_local_barrier(struct active_runtime *runtime)
{
    struct mscpd_join *join = runtime->admission;
    if (runtime->directory_registration_id) return true;
    uint32_t local = mscpd_directory_local(runtime->directory_store);
    if (!local) return false;
    size_t index = local & UINT16_MAX;
    runtime->ready_members[index / 8U] |= (uint8_t)(1U << (index % 8U));
    if (memcmp(runtime->ready_members, join->proposal.member_map, sizeof(runtime->ready_members))) return true;

    uint32_t step = join->released_step + 1U;
    for (size_t i = MSCPD_CLUSTER_SLOTS - 1U; i > 0U; --i) {
        uint32_t target = join->members[i].csid;
        if (!target || target == local) continue;
        struct active_peer *peer = destination_member(runtime, target);
        uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        if (!peer || mscpd_cm_dostep(&peer->cm_stream, join->transaction, step,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK || !send_cm_message(peer, bytes))
            return false;
    }
    memset(runtime->ready_members, 0, sizeof(runtime->ready_members));
    join->released_step = step;
    (void)printf("layer=cluster action=release_step transaction=%" PRIu32 " step=%" PRIu32 "\n",
        join->transaction, step);
    if (step == 4U && !rebuild_root_directory(runtime)) return false;
    if (mscpd_join_recovered(join)) {
        runtime->incumbent_rebuild = false;
        return !runtime->release_deferred || release_process_lock(runtime);
    }
    return true;
}

static bool coordinate_ready(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_join *join = runtime->admission;
    struct mscpd_cluster_step step;
    uint32_t sender = member_csid(peer);
    if (!sender || mscpd_cluster_decode_step(input, &step) != MSCPD_WIRE_OK
        || step.kind != MSCPD_CLUSTER_READY || !step.header.response_id) return false;
    bool accepted = step.transaction == join->transaction && runtime->incumbent_rebuild
        && !runtime->admission_coordinator && !mscpd_join_recovered(join);
    size_t slot = sender & UINT16_MAX;
    uint8_t bit = (uint8_t)(1U << (slot % 8U));
    if (accepted && (step.step != join->released_step + 1U || (runtime->ready_members[slot / 8U] & bit))) {
        (void)fprintf(stderr, "layer=cluster action=fatal_restart reason=inconsistent_ready node=%s"
            " transaction=%" PRIu32 " step=%" PRIu32 "\n", peer->remote_node_name, step.transaction, step.step);
        runtime->fatal_cm_restart = true;
        runtime->failed = true;
        return false;
    }
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    if (mscpd_cm_transition_reply(&peer->cm_stream, &runtime->idle_transition, &step.header,
            accepted, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(peer, bytes)) return false;
    if (!accepted) return true;
    runtime->ready_members[slot / 8U] |= bit;
    return release_local_barrier(runtime);
}

static bool continue_member_recovery(struct active_runtime *runtime)
{
    struct mscpd_join *join = runtime->admission;
    if (mscpd_join_recovered(join)) {
        if (runtime->incumbent_rebuild) {
            if (runtime->removing_members) {
                runtime->removing_members = false;
                if (runtime->lock_phase == LOCK_MASTER_DRAINING && !runtime->master.copies
                    && !drain_master(runtime)) return false;
                (void)printf("layer=cluster action=removal_complete transaction=%" PRIu32 "\n", join->transaction);
            }
            runtime->incumbent_rebuild = false;
            return !runtime->release_deferred || release_process_lock(runtime);
        }
        if (runtime->options.lock_name != NULL) return request_remote_lock(runtime);
        runtime->admission_released = !runtime->options.run_forever;
        return true;
    }

    return send_next_ready(runtime);
}

static bool begin_member_recovery(struct active_runtime *runtime, bool addition)
{
    struct mscpd_join *join = runtime->admission;
    memset(runtime->ready_members, 0, sizeof(runtime->ready_members));
    if (!observe_member_quorum(runtime)) return false;
    (void)printf("layer=cluster action=committed transaction=%" PRIu32 " directory_sequence=%u\n",
        join->transaction, (unsigned int)join->directory_sequence);
    if (join->rebuild_type == 1U) {
        if (addition) {
            struct mscpd_dlm_directory directory;
            if (!mscpd_directory_build(join, runtime->directory_weights, &directory)
                || !mscpd_directory_merge(runtime->directory_store, join, &directory)) return false;
        } else {
            runtime->directory_store = mscpd_directory_store_create(join, runtime->directory_weights, 65536U);
            if (!runtime->directory_store) return false;
        }
        join->barrier = MSCPD_JOIN_MERGE_COMPLETE;
        (void)printf("layer=cluster action=merge_complete transaction=%" PRIu32 "\n", join->transaction);
    }
    return continue_member_recovery(runtime);
}

/* A directory rebuild drops old directory entries and accepts registrations
 * under the new map at barrier four. An incumbent can retain a process copy
 * at a surviving master. A merge leaves an incumbent's directory and
 * lock queues in place and has no numbered recovery barriers. */
static bool recovery_message(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_join *join = runtime->admission;
    bool addition = header->function == 10U && join->phase == MSCPD_JOIN_REBUILD && runtime->addition;
    if ((!addition && runtime->admission_coordinator != peer) || !runtime->proposal_seen
        || (runtime->admission_released && !runtime->incumbent_rebuild)) {
        return false;
    }
    if (header->function == 10U) {
        if (addition) {
            if (!runtime->addition_prepared
                || mscpd_addition_commit(runtime->addition, join, member_csid(peer), input) != MSCPD_WIRE_OK) {
                return false;
            }
            runtime->admission_coordinator = peer;
            runtime->incumbent_rebuild = true;
            runtime->addition_prepared = false;
        } else if (mscpd_join_phase_two(join, input) != MSCPD_WIRE_OK) {
            return false;
        }
        return begin_member_recovery(runtime, addition);
    } else {
        if (mscpd_join_receive_step(join, input) != MSCPD_WIRE_OK) {
            return false;
        }
        if (join->barrier != MSCPD_JOIN_LOCAL_WORK) {
            return true;
        }
        if (!header->response && runtime->removing_members && join->released_step == 2U) {
            for (size_t i = 0; i < runtime->peer_count; ++i) {
                struct active_peer *p = &runtime->peers[i];
                if (!p->rundown_csid) continue;
                if (mscpd_master_has_member(&runtime->master, p->rundown_csid)) {
                    if (!mscpd_master_rundown_member(&runtime->master, p->rundown_csid)) return false;
                    (void)printf("layer=dlm action=member_rundown csid=%08" PRIx32 " transaction=%" PRIu32 "\n",
                        p->rundown_csid, join->transaction);
                }
                p->rundown_csid = 0U;
            }
        }
        if (!header->response && join->released_step == 4U) {
            if (!rebuild_root_directory(runtime)) return false;
            if (runtime->directory_registration_id) return true;
        }
        if (!header->response && runtime->replacing_master) {
            if (join->released_step == replacement_step(runtime)) {
                if (!rebuild_process_root(runtime)) return false;
                if (runtime->replacement_response_id) return true;
            }
            if (join->released_step == 8U) {
                mscpd_master_finish_remaster(&runtime->master, false);
                runtime->replacing_master = false;
            }
        }
        if (!header->response && runtime->removing_members && runtime->master.next_id
            && (join->released_step == 8U || join->released_step == 11U)
            && !drain_master(runtime)) return false;
        if (!header->response) {
            (void)printf("layer=cluster action=recovery_step transaction=%" PRIu32 " step=%" PRIu32 "\n",
                join->transaction, join->released_step);
        }
    }
    return continue_member_recovery(runtime);
}

/* 100 ns units since 17 November 1858. */
static bool absolute_vms_time(uint64_t *result)
{
    struct timespec wall;
    if (clock_gettime(CLOCK_REALTIME, &wall) != 0 || wall.tv_sec < 0
        || (uint64_t)wall.tv_sec > UINT64_MAX / UINT64_C(10000000) - UINT64_C(3506716801))
        return false;
    *result = ((uint64_t)wall.tv_sec + UINT64_C(3506716800)) * UINT64_C(10000000)
        + (uint64_t)wall.tv_nsec / 100U;
    return true;
}

static struct active_peer *join_target(struct active_runtime *runtime, uint32_t csid)
{
    struct active_join_coordinator *coord = &runtime->coordinator;
    if (csid && csid == coord->joiner) {
        struct active_peer *p = coord->candidate;
        return p && p->cluster_link.connected && p->remote_ppd_incarnation == coord->identity.incarnation
            && !memcmp(p->remote_scs_system_id, coord->identity.system_id, sizeof(coord->identity.system_id)) ? p : NULL;
    }
    return destination_member(runtime, csid);
}

static bool cancel_local_join(struct active_runtime *runtime)
{
    struct active_join_coordinator *coord = &runtime->coordinator;
    struct mscpd_cm_lock_sequence *locks = &coord->locks;
    if (coord->commit.notified) return false;
    locks->canceling = true;
    if (locks->pending_response) return true;
    while (locks->released < locks->granted) {
        uint32_t target = locks->target[locks->released];
        struct active_peer *p = join_target(runtime, target);
        if (p) {
            uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
            if (mscpd_cm_unlock(locks, target, &p->cm_stream, (struct mscpd_mut_span){bytes, sizeof(bytes)})
                != MSCPD_WIRE_OK || !send_cm_message(p, bytes)) return false;
        } else if (target != coord->joiner) {
            return false;
        }
        ++locks->released;
    }
    if (locks->transaction) {
        runtime->idle_transition = (struct mscpd_cm_transition){locks->transaction, MSCPD_CM_IDLE_PHASE, 2U};
        (void)printf("layer=cluster action=join_cancelled transaction=%" PRIu32 "\n", locks->transaction);
    }
    *coord = (struct active_join_coordinator){0};
    *runtime->addition = (struct mscpd_join_addition){0};
    return !runtime->release_deferred || release_process_lock(runtime);
}

static bool local_join_proposal(struct active_runtime *runtime)
{
    struct active_join_coordinator *coord = &runtime->coordinator;
    struct mscpd_join *stage = &runtime->addition->staged;
    const struct mscpd_cm_lock_sequence *locks = &coord->locks;
    struct mscpd_cm_commit *commit = &coord->commit;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    if (!commit->transaction) {
        collect_active_disk_paths(runtime, stage);
        if (mscpd_cm_begin_commit(commit, &coord->descriptions, stage) != MSCPD_WIRE_OK
            || !prepare_member_addition(runtime, stage)) return cancel_local_join(runtime);
        while (commit->proposed < locks->count) {
            uint32_t id = locks->target[commit->proposed];
            struct active_peer *p = join_target(runtime, id);
            uint64_t now;
            if (!p || !absolute_vms_time(&now)
                || mscpd_cm_propose(commit, locks, stage, id, &p->cm_stream, next_response_id(runtime),
                    now, 0U, output) != MSCPD_WIRE_OK || !send_cm_message(p, bytes)) return false;
        }
    }
    if (commit->pending) return true;
    if (commit->declined) return cancel_local_join(runtime);
    while (commit->notified < locks->count) {
        uint32_t id = locks->target[commit->notified];
        struct active_peer *p = join_target(runtime, id);
        if (!p || mscpd_cm_phase_two(commit, locks, id, &p->cm_stream, output) != MSCPD_WIRE_OK
            || !send_cm_message(p, bytes)) return false;
        ++commit->notified;
    }
    if (mscpd_cm_commit_local(commit, locks, stage) != MSCPD_WIRE_OK) return false;
    (void)printf("layer=cluster action=join_coordinated candidate=%s transaction=%" PRIu32
        " csid=%08" PRIx32 "\n", coord->candidate->remote_node_name, stage->transaction, coord->joiner);
    *runtime->admission = *stage;
    runtime->idle_transition = (struct mscpd_cm_transition){stage->transaction, MSCPD_CM_IDLE_PHASE, 2U};
    runtime->admission_coordinator = NULL;
    runtime->incumbent_rebuild = true;
    *runtime->addition = (struct mscpd_join_addition){0};
    *coord = (struct active_join_coordinator){0};
    return begin_member_recovery(runtime, true);
}

static bool advance_local_join(struct active_runtime *runtime)
{
    struct active_join_coordinator *coord = &runtime->coordinator;
    struct mscpd_cm_lock_sequence *locks = &coord->locks;
    struct mscpd_cm_descriptions *desc = &coord->descriptions;
    struct mscpd_join *stage = &runtime->addition->staged;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    if (locks->canceling || desc->phase == MSCPD_CM_DESC_REJECTED) return cancel_local_join(runtime);
    if (locks->granted < locks->count) {
        uint32_t id = locks->target[locks->granted];
        struct active_peer *p = join_target(runtime, id);
        return p && mscpd_cm_request_lock(locks, id, next_response_id(runtime), &p->cm_stream, output)
            == MSCPD_WIRE_OK && send_cm_message(p, bytes);
    }
    if (desc->phase == MSCPD_CM_DESC_IDLE
        && mscpd_cm_begin_descriptions(desc, locks, stage, coord->joiner) != MSCPD_WIRE_OK)
        return cancel_local_join(runtime);
    while (desc->target) {
        struct active_peer *p = join_target(runtime, desc->target);
        uint32_t response = desc->phase == MSCPD_CM_DESC_VECTOR ? 0U : next_response_id(runtime);
        if (!p || mscpd_cm_describe(desc, stage, &p->cm_stream, response, output) != MSCPD_WIRE_OK
            || !send_cm_message(p, bytes)) return false;
    }
    return desc->phase != MSCPD_CM_DESC_COMPLETE || local_join_proposal(runtime);
}

static bool select_local_join(struct active_runtime *runtime)
{
    struct active_join_coordinator *coord = &runtime->coordinator;
    const struct mscpd_join *view = runtime->admission;
    struct mscpd_join *stage = &runtime->addition->staged;
    struct mscpd_cluster_status local = {
        .node_votes = runtime->options.node_votes, .expected_votes = runtime->options.expected_votes,
        .lock_directory_weight = runtime->options.lock_directory_weight,
        .quorum_disk_votes = runtime->options.quorum_disk_votes,
        .quorum_file_noaccess = !runtime->options.quorum_disk, .quorum_file_active = runtime->disk_io.active
    };
    memcpy(local.quorum_disk_name, runtime->options.quorum_name, sizeof(local.quorum_disk_name));
    struct mscpd_join_selection selection = {
        .candidate = &coord->candidate->cm_status, .identity = coord->identity,
        .enter = coord->enter, .transaction = runtime->admission_highest, .quorate = runtime->quorate
    };
    if (!absolute_vms_time(&selection.timestamp)) return false;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *m = &view->members[i];
        if (!m->csid) continue;
        if (!memcmp(view->local.system_id, m->identity.system_id, sizeof(m->identity.system_id))) {
            selection.incumbent[i] = &local;
        } else {
            struct active_peer *p = destination_member(runtime, m->csid);
            if (!p || !p->cluster_link.connected || !p->cm_has_status) return cancel_local_join(runtime);
            selection.incumbent[i] = &p->cm_status;
        }
    }
    bool accepted;
    enum mscpd_wire_status status = mscpd_join_select(view, &selection, stage, &coord->joiner, &accepted);
    if (status != MSCPD_WIRE_OK || !accepted) return cancel_local_join(runtime);
    if (mscpd_cm_begin_locks(&coord->locks, stage, stage->transaction, stage->timestamp) != MSCPD_WIRE_OK)
        return false;
    return advance_local_join(runtime);
}

static bool start_local_join(struct active_peer *candidate, const struct mscpd_cluster_enter *enter)
{
    struct active_runtime *runtime = candidate->runtime;
    struct active_join_coordinator *coord = &runtime->coordinator;
    uint8_t absent[MSCPD_CLUSTER_VECTOR_BYTES] = {0};
    uint32_t first = mscpd_cm_first_reserver(runtime->admission, absent);
    if (!first || !candidate_identity(runtime, candidate->remote_scs_system_id, &coord->identity)) return false;
    coord->candidate = candidate;
    coord->enter = *enter;
    (void)printf("layer=cluster action=coordinate_join candidate=%s reserver=%08" PRIx32 "\n",
        candidate->remote_node_name, first);
    if (first == mscpd_directory_local(runtime->directory_store)) {
        runtime->admission_highest = mscpd_cm_next_transaction(runtime->admission_highest);
        return select_local_join(runtime);
    }
    struct active_peer *p = destination_member(runtime, first);
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    return p && mscpd_cm_request_join_reservation(&coord->reservation, first, next_response_id(runtime),
        &p->cm_stream, &runtime->idle_transition, (struct mscpd_mut_span){bytes, sizeof(bytes)})
        == MSCPD_WIRE_OK && send_cm_message(p, bytes);
}

static bool coordinator_reply(struct active_peer *peer, struct mscpd_span input, uint8_t function)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_join_coordinator *coord = &runtime->coordinator;
    if (!coord->candidate) return true; /* Late response to a canceled transition. */
    uint32_t sender = peer == coord->candidate ? coord->joiner : member_csid(peer);
    if (!sender || join_target(runtime, sender) != peer) return true;
    enum mscpd_cm_reply_result result;
    enum mscpd_wire_status status;
    switch (function) {
    case MSCPD_CM_RESLOCK:
        status = mscpd_cm_finish_reservation(&coord->reservation, sender, input, &runtime->admission_highest, &result);
        if (status != MSCPD_WIRE_OK) return false;
        if (result == MSCPD_CM_REPLY_STALE) return true;
        return result == MSCPD_CM_REPLY_GRANTED ? select_local_join(runtime) : cancel_local_join(runtime);
    case 3U:
        status = mscpd_cm_finish_lock(&coord->locks, sender, input, &result);
        break;
    case 5U:
        status = mscpd_cm_description_reply(&coord->descriptions, &runtime->addition->staged, sender, input, &result);
        break;
    case 9U:
        status = mscpd_cm_proposal_reply(&coord->commit, &coord->locks, sender, input, &result);
        break;
    default: return false;
    }
    return status == MSCPD_WIRE_OK && (result == MSCPD_CM_REPLY_STALE || advance_local_join(runtime));
}

static bool issue_search_timestamp(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *view = runtime->admission;
    uint32_t local = mscpd_directory_local(runtime->directory_store);
    uint64_t now;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    if (!local || mscpd_directory_owner(runtime->directory_store, 0U) != local || !absolute_vms_time(&now)
        || !mscpd_dlm_timestamp_request(&runtime->search_expiration, now, member_csid(peer),
            view->rebuild_sequence, view->directory_sequence, input, mscpd_cm_next(peer->cm_stream.sent),
            peer->cm_stream.received, (struct mscpd_mut_span){bytes, sizeof(bytes)})) return false;
    (void)printf("layer=dlm action=timestamp peer=%s outcome=%s\n", peer->remote_node_name,
        bytes[9] == MSCPD_DLM_SEARCH_DEADLOCK ? "issued" : "busy");
    return send_cm_message(peer, bytes);
}

static bool remaster_answer(struct active_peer *peer, uint32_t response_id, enum mscpd_dlm_remaster_result result)
{
    const struct mscpd_join *view = peer->runtime->admission;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    return mscpd_dlm_encode_remaster_reply(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
        response_id, view->rebuild_sequence, view->partial_sequence, result,
        (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

static bool resume_remaster_participants(struct active_runtime *runtime)
{
    struct active_remaster *move = &runtime->remaster;
    struct mscpd_span key = probe_lock_name(runtime);
    const struct mscpd_join *view = runtime->admission;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    uint32_t local = mscpd_directory_local(runtime->directory_store);
    if (runtime->lock_directory_csid == local) {
        mscpd_dlm_directory_record entry = {.directory_sequence = view->directory_sequence, .access_mode = 3U, .name = key};
        if (mscpd_dlm_root_hash(0U, 3U, key, &entry.hash) != MSCPD_WIRE_OK ||
            mscpd_directory_remove(runtime->directory_store, move->old_master, &entry) != MSCPD_DIRECTORY_REMOVED) {
            return false;
        }
        runtime->lock_master = NULL;
    } else {
        runtime->lock_master = destination_member(runtime, runtime->lock_directory_csid);
        if (!runtime->lock_master) return false;
    }
    /* The restored process copy now arbitrates remote requests. The local
     * application resumes only after every COMPLETE response is received. */
    struct mscpd_dlm_process_copy *copy = &runtime->process_copy;
    copy->master_csid = local;
    copy->grant.master_lock = copy->grant.process_lock;
    runtime->lock_phase = copy->state == MSCPD_LOCK_GRANTED ? LOCK_MASTER_HELD : LOCK_MASTER_WAITING;
    move->phase = RM_RESUMING;
    mscpd_master_finish_remaster(&runtime->master, move->value_current);
    if (!drain_master(runtime)) return false;
    for (size_t i = 0; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (!move->member[i].csid) continue;
        struct active_peer *recipient = destination_member(runtime, move->member[i].csid);
        uint32_t id = next_response_id(runtime);
        if (!recipient || mscpd_dlm_encode_remaster_complete(mscpd_cm_next(recipient->cm_stream.sent),
                recipient->cm_stream.received, id, view->rebuild_sequence, view->partial_sequence,
                0U, 3U, key, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
            || !send_cm_message(recipient, bytes)) return false;
        move->member[i].response_id = id;
        ++move->pending;
    }
    return move->pending != 0U;
}

static bool remaster_acknowledged(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_remaster *move = &runtime->remaster;
    uint32_t csid = member_csid(peer);
    size_t slot = csid & UINT16_MAX;
    struct mscpd_dlm_remaster_reply reply;
    if (move->phase != RM_RESUMING || !csid || slot >= MSCPD_CLUSTER_SLOTS || move->member[slot].csid != csid
        || !move->member[slot].response_id || !move->pending
        || mscpd_dlm_decode_remaster_reply(input, &reply) != MSCPD_WIRE_OK
        || reply.header.response_id != move->member[slot].response_id || reply.result != MSCPD_RM_ACK
        || reply.rebuild_sequence != runtime->admission->rebuild_sequence
        || reply.partial_sequence != runtime->admission->partial_sequence) return false;
    move->member[slot].response_id = 0U;
    if (--move->pending) return true;
    (void)printf("layer=dlm action=remastered_local old_master=%08" PRIx32 " local=%08" PRIx32
        " process_lock=%08" PRIx32 " value_sequence=%" PRIu32 " participants=%u\n", move->old_master,
        mscpd_directory_local(runtime->directory_store), runtime->process_copy.grant.process_lock,
        runtime->master.root.value_sequence, (unsigned int)move->received);
    runtime->process_copy.remastering = false;
    *move = (struct active_remaster){0};
    return !runtime->release_deferred || release_process_lock(runtime);
}

static bool remaster_owner(struct active_peer *peer, const struct mscpd_dlm_remaster *message)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_remaster *move = &runtime->remaster;
    const struct mscpd_join *view = runtime->admission;
    uint32_t local = mscpd_directory_local(runtime->directory_store), sender = member_csid(peer), hash;
    size_t slot = sender & UINT16_MAX;
    if (!sender || slot >= MSCPD_CLUSTER_SLOTS || message->rebuild_sequence != view->rebuild_sequence ||
        mscpd_dlm_root_hash(message->group, message->access_mode, message->name, &hash) != MSCPD_WIRE_OK ||
        hash != message->hash) return false;
    bool current = message->partial_sequence == view->partial_sequence;
    switch (message->header.function) {
    case MSCPD_DLM_RM_REQ:
        if (!current) return remaster_answer(peer, message->header.response_id, MSCPD_RM_RETRY);
        if ((runtime->lock_phase != LOCK_HELD && runtime->lock_phase != LOCK_WAITING && runtime->lock_phase != LOCK_REQUESTED)
            || peer != runtime->lock_master || move->phase != RM_IDLE) return false;
        move->old_master = sender;
        move->phase = RM_ACCEPTED;
        break;
    case MSCPD_DLM_RM_SHUTDOWN:
        if (!current) return remaster_answer(peer, message->header.response_id, MSCPD_RM_RETRY);
        if (move->phase != RM_ACCEPTED || sender != move->old_master || message->new_master != local) return false;
        move->original_rebuild = message->original_rebuild;
        move->original_partial = message->original_partial;
        runtime->process_copy.remastering = true;
        move->phase = RM_FROZEN;
        break;
    case MSCPD_DLM_RM_PREPARE:
        if (move->phase != RM_FROZEN || sender != move->old_master || !mscpd_master_restore_process(&runtime->master,
                view->rebuild_sequence, view->directory_sequence, &runtime->process_copy)) return false;
        move->phase = RM_REBUILDING;
        break;
    case MSCPD_DLM_RM_RBLD_DONE:
        if (!current) return true;
        if (move->phase != RM_REBUILDING || move->member[slot].done
            || (move->member[slot].csid && move->member[slot].csid != sender)
            || ((sender == move->old_master) != (message->expected_done != 0U))
            || message->expected_done >= MSCPD_CLUSTER_SLOTS) return false;
        move->member[slot].csid = sender;
        move->member[slot].done = true;
        ++move->received;
        if (message->expected_done) move->expected = message->expected_done;
        if (!move->expected || move->received < move->expected) return true;
        return move->received == move->expected && resume_remaster_participants(runtime);
    default:
        return false;
    }
    (void)printf("layer=dlm action=remaster_owner function=%u peer=%s process_lock=%08" PRIx32 "\n",
        (unsigned int)message->header.function, peer->remote_node_name, runtime->process_copy.grant.process_lock);
    return remaster_answer(peer, message->header.response_id, MSCPD_RM_ACK);
}

static bool remaster_value(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_dlm_remaster_value value;
    if (mscpd_dlm_decode_remaster_value(input, &value) != MSCPD_WIRE_OK) return false;
    if (value.rebuild_sequence != runtime->admission->rebuild_sequence || value.partial_sequence != runtime->admission->partial_sequence)
        return true;
    /* An update in flight for an already released process lock is obsolete. */
    if (value.process_lock != runtime->process_copy.grant.process_lock) return true;
    if (runtime->remaster.phase != RM_FROZEN || member_csid(peer) != runtime->remaster.old_master
        || !mscpd_dlm_update_remaster_value(&runtime->process_copy.grant, &value)) return false;
    runtime->remaster.value_current = true;
    return true;
}

static bool rebuild_held_copy(struct active_runtime *runtime, struct active_peer *new_master)
{
    struct active_remaster *move = &runtime->remaster;
    struct mscpd_dlm_rebuild_lock copy;
    if (!describe_process_copy(&runtime->process_copy, &copy)) return false;
    copy.partial_sequence = move->original_partial;
    copy.request.rebuild_sequence = move->original_rebuild;
    if (move->value_current) copy.rebuild_flags |= 4U;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    move->copy_response_id = next_response_id(runtime);
    if (mscpd_dlm_encode_remaster_lock(mscpd_cm_next(new_master->cm_stream.sent), new_master->cm_stream.received,
            move->copy_response_id, &copy, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
        || !send_cm_message(new_master, bytes)) return false;
    move->phase = RM_COPY_REQUESTED;
    return true;
}

static bool remaster_rebuilt_copy(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_remaster *move = &runtime->remaster;
    struct mscpd_dlm_rebuild_reply reply;
    if (move->phase != RM_COPY_REQUESTED || member_csid(peer) != move->new_master
        || mscpd_dlm_decode_rebuilt_grant(input, move->copy_response_id, runtime->process_copy.grant.process_lock,
            &reply) != MSCPD_WIRE_OK || reply.rebuild_sequence != runtime->admission->rebuild_sequence
        || reply.partial_sequence != runtime->admission->partial_sequence) return false;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    if (mscpd_dlm_encode_remaster_done(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
            move->original_rebuild, move->original_partial, 0U, 0U, 3U, probe_lock_name(runtime),
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK || !send_cm_message(peer, bytes)) return false;
    (void)printf("layer=dlm action=rebuilt_remote process_lock=%08" PRIx32 " old_lock=%08" PRIx32
        " new_lock=%08" PRIx32 " new_master=%08" PRIx32 "\n", reply.process_lock, runtime->process_copy.grant.master_lock,
        reply.master_lock, move->new_master);
    runtime->process_copy.grant.master_lock = reply.master_lock;
    runtime->process_copy.master_csid = member_csid(peer);
    runtime->lock_master = peer;
    move->phase = RM_COPY_DONE;
    return true;
}

static bool remaster_process_node(struct active_peer *peer, const struct mscpd_dlm_remaster *message)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_remaster *move = &runtime->remaster;
    const struct mscpd_join *view = runtime->admission;
    uint32_t sender = member_csid(peer), local = mscpd_directory_local(runtime->directory_store), hash;
    bool directory_here = runtime->lock_directory_csid == local;
    struct mscpd_directory_remaster_action action;
    if (runtime->lock_phase != LOCK_HELD || !sender || message->rebuild_sequence != view->rebuild_sequence
        || mscpd_dlm_root_hash(message->group, message->access_mode, message->name, &hash) != MSCPD_WIRE_OK
        || hash != message->hash) return false;
    switch (message->header.function) {
    case MSCPD_DLM_RM_SHUTDOWN:
        if (message->partial_sequence != view->partial_sequence)
            return remaster_answer(peer, message->header.response_id, MSCPD_RM_RETRY);
        if (move->phase != RM_IDLE || peer != runtime->lock_master || sender == message->new_master
            || !destination_member(runtime, message->new_master)) return false;
        if (directory_here && (!mscpd_directory_remaster(runtime->directory_store, sender, message, &action)
                || action.reply != MSCPD_RM_ACK)) return false;
        move->old_master = sender;
        move->new_master = message->new_master;
        move->original_rebuild = message->original_rebuild;
        move->original_partial = message->original_partial;
        runtime->process_copy.remastering = true;
        move->phase = RM_FROZEN;
        return remaster_answer(peer, message->header.response_id, MSCPD_RM_ACK);
    case MSCPD_DLM_RM_RBLD_START: {
        if (move->phase != RM_FROZEN || sender != move->old_master) return false;
        struct active_peer *new_master = destination_member(runtime, move->new_master);
        if (!new_master || (directory_here && (!mscpd_directory_remaster(runtime->directory_store, sender, message, &action)
                    || action.done_to != move->new_master))) return false;
        return rebuild_held_copy(runtime, new_master);
    }
    case MSCPD_DLM_RM_COMPLETE:
        if (message->partial_sequence != view->partial_sequence)
            return remaster_answer(peer, message->header.response_id, MSCPD_RM_RETRY);
        if (move->phase != RM_COPY_DONE || sender != move->new_master
            || (directory_here && (!mscpd_directory_remaster(runtime->directory_store, sender, message, &action)
                    || action.reply != MSCPD_RM_ACK))) return false;
        if (!remaster_answer(peer, message->header.response_id, MSCPD_RM_ACK)) return false;
        runtime->process_copy.remastering = false;
        (void)printf("layer=dlm action=resumed_remote process_lock=%08" PRIx32 " master=%08" PRIx32 "\n",
            runtime->process_copy.grant.process_lock, move->new_master);
        *move = (struct active_remaster){0};
        return !runtime->release_deferred || release_process_lock(runtime);
    default:
        return false;
    }
}

static bool receive_rebuilt_lock(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    struct active_remaster *move = &runtime->remaster;
    uint32_t sender = member_csid(peer);
    size_t slot = sender & UINT16_MAX;
    struct mscpd_dlm_rebuild_lock copy;
    const struct mscpd_join *view = runtime->admission;
    bool failover = header->function == MSCPD_DLM_REBLDLOCK;
    if (!sender || slot >= MSCPD_CLUSTER_SLOTS || view->members[slot].csid != sender) return false;
    if (failover) {
        if (!runtime->removing_members || view->released_step < 4U
            || view->released_step >= 8U || mscpd_dlm_decode_failover_lock(input, &copy) != MSCPD_WIRE_OK
            || copy.request.directory_sequence != view->directory_sequence) return false;
    } else if (move->phase != RM_REBUILDING || move->member[slot].done
        || (move->member[slot].csid && move->member[slot].csid != sender)
        || mscpd_dlm_decode_remaster_lock(input, &copy) != MSCPD_WIRE_OK
        || copy.partial_sequence != view->partial_sequence) return false;
    if (copy.request.rebuild_sequence != view->rebuild_sequence) return false;
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    if (!copy.parent_process_lock && !copy.parent_master_lock) {
        uint32_t hash;
        if (mscpd_dlm_root_hash(copy.request.group, copy.request.access_mode, copy.request.name,
                &hash) != MSCPD_WIRE_OK || hash != copy.hash) return false;
        struct mscpd_span key = runtime->options.lock_name ? probe_lock_name(runtime) : (struct mscpd_span){0};
        bool matching = key.size && !copy.request.group && copy.request.access_mode == 3U
            && key.size == copy.request.name.size && !memcmp(key.data, copy.request.name.data, key.size);
        if (failover && (!matching || !runtime->master.next_id || !runtime->replacing_master)) {
            /* The first survivor to reach the directory can become master
             * before this node starts rebuilding its own process copy. */
            mscpd_dlm_directory_record record = {.hash = hash, .name = copy.request.name,
                .group = copy.request.group, .access_mode = copy.request.access_mode,
                .rebuild_sequence = view->rebuild_sequence, .directory_sequence = view->directory_sequence};
            struct mscpd_directory_route route;
            return mscpd_directory_route_root(runtime->directory_store, sender, &record, &route)
                && mscpd_dlm_encode_root_reply(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
                    header->response_id, view->rebuild_sequence, view->directory_sequence, &route,
                    (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
        }
        if (!matching) return false;
    }
    if (failover && (!runtime->replacing_master || !runtime->master.next_id)) return false;
    if (!mscpd_master_restore_remote(&runtime->master, sender, &copy, mscpd_cm_next(peer->cm_stream.sent),
            peer->cm_stream.received, header->response_id, failover ? view->directory_sequence : view->partial_sequence,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) || !send_cm_message(peer, bytes)) return false;
    if (!failover) move->member[slot].csid = sender;
    (void)printf("layer=dlm action=restored_master_copy peer=%s process_lock=%08" PRIx32
        " state=%u held=%u requested=%u\n", peer->remote_node_name, copy.request.process_lock,
        (unsigned int)copy.state, (unsigned int)copy.granted_mode, (unsigned int)copy.request.requested_mode);
    return true;
}

static bool remaster_directory(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_dlm_remaster message;
    if (mscpd_dlm_decode_remaster(input, &message) != MSCPD_WIRE_OK) {
        return false;
    }
    if (runtime->options.lock_name && runtime->lock_phase != LOCK_IDLE) {
        struct mscpd_span key = probe_lock_name(runtime);
        if (message.group == 0U && message.access_mode == 3U && message.name.size == key.size
            && memcmp(message.name.data, key.data, key.size) == 0) {
            if (runtime->remaster.new_master || (message.header.function == MSCPD_DLM_RM_SHUTDOWN
                    && message.new_master != mscpd_directory_local(runtime->directory_store))) {
                return remaster_process_node(peer, &message);
            }
            return remaster_owner(peer, &message);
        }
    }
    struct mscpd_directory_remaster_action action;
    if (!mscpd_directory_remaster(runtime->directory_store, member_csid(peer), &message, &action)) {
        return false;
    }
    uint8_t bytes[MSCPD_DLM_P27_SIZE];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)};
    enum mscpd_wire_status status;
    struct active_peer *recipient = peer;
    if (action.done_to) {
        recipient = destination_member(runtime, action.done_to);
        if (!recipient) {
            return false;
        }
        status = mscpd_dlm_encode_remaster_done(mscpd_cm_next(recipient->cm_stream.sent), recipient->cm_stream.received,
            action.rebuild, action.partial, 0U, message.group, message.access_mode, message.name, out);
    } else {
        status = mscpd_dlm_encode_remaster_reply(mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
            message.header.response_id, runtime->admission->rebuild_sequence, runtime->admission->partial_sequence,
            action.reply, out);
    }
    (void)printf("layer=dlm action=remaster_directory function=%u peer=%s recipient=%s\n",
        (unsigned int)message.header.function, peer->remote_node_name, recipient->remote_node_name);
    return status == MSCPD_WIRE_OK && send_cm_message(recipient, bytes);
}

static bool directory_message(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    const struct mscpd_join *join = runtime->admission;
    if (header->response || runtime->directory_store == NULL || !peer->cluster_link.connected) {
        return false;
    }
    uint32_t sender = member_csid(peer);
    if (sender == 0U) {
        return false;
    }
    mscpd_dlm_directory_record record;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    uint16_t seq = mscpd_cm_next(peer->cm_stream.sent), ack = peer->cm_stream.received;
    enum mscpd_wire_status status;
    bool serving = runtime->lock_phase == LOCK_MASTER_HELD || runtime->lock_phase == LOCK_MASTER_WAITING
        || runtime->lock_phase == LOCK_MASTER_DRAINING;
    bool matching_key = false;
    /* Process holders resume remote lookup after rebuilding their copy and
     * sending DONE. Only local application activity waits for COMPLETE. */
    bool frozen = runtime->remaster.phase == RM_FROZEN || runtime->remaster.phase == RM_REBUILDING
        || runtime->remaster.phase == RM_COPY_REQUESTED;
    if ((serving || frozen) && header->function == MSCPD_DLM_NEW_LOCK) {
        struct mscpd_dlm_new_lock request;
        if (mscpd_dlm_decode_new_lock(input, &request) != MSCPD_WIRE_OK)
            return false;
        struct mscpd_span key = probe_lock_name(runtime);
        /* Child locks resolve by their two peer-qualified parent IDs at the
         * root's master. Their names do not pass through the root directory. */
        matching_key = request.parent_master_lock || request.parent_process_lock
            || (!request.group && request.access_mode == 3U && request.name.size == key.size
                && memcmp(request.name.data, key.data, key.size) == 0);
        if (frozen && matching_key && runtime->remaster.new_master) {
            struct mscpd_directory_route route = {.kind = MSCPD_ROUTE_RETRY};
            if (sender != runtime->remaster.new_master) {
                route.kind = MSCPD_ROUTE_RESEND;
                route.destination = runtime->remaster.new_master;
            }
            return !request.parent_process_lock && !request.parent_master_lock
                && mscpd_dlm_encode_root_reply(seq, ack, header->response_id, join->rebuild_sequence,
                    join->directory_sequence, &route, output) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
        }
        if (frozen && matching_key) {
            size_t slot = sender & UINT16_MAX;
            if (slot >= MSCPD_CLUSTER_SLOTS || request.parent_master_lock || request.parent_process_lock
                || (runtime->remaster.member[slot].csid && runtime->remaster.member[slot].csid != sender)) return false;
            runtime->remaster.member[slot].csid = sender;
            return mscpd_dlm_encode_remaster_wait(seq, ack, header->response_id, join->rebuild_sequence,
                join->directory_sequence, runtime->remaster.original_rebuild, runtime->remaster.original_partial,
                output) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
        }
    } else if (serving && header->function == MSCPD_DLM_ENTER_DIR) {
        if (mscpd_dlm_decode_enter_dir(input, &record) != MSCPD_WIRE_OK)
            return false;
        struct mscpd_span key = probe_lock_name(runtime);
        matching_key = !record.group && record.access_mode == 3U && record.name.size == key.size
            && memcmp(record.name.data, key.data, key.size) == 0;
    }
    if (serving && ((header->function == MSCPD_DLM_NEW_LOCK && matching_key)
        || header->function == MSCPD_DLM_CONVERT || header->function == MSCPD_DLM_CONVERT_REQUEST
        || header->function == MSCPD_DLM_DEQUEUE)) {
        bool reply;
        return mscpd_master_receive(&runtime->master, sender, input, seq, ack, output, &reply)
            && (!reply || send_cm_message(peer, bytes)) && drain_master(runtime);
    }
    switch (header->function) {
    case MSCPD_DLM_RM_REQ:
    case MSCPD_DLM_RM_SHUTDOWN:
    case MSCPD_DLM_RM_PREPARE:
    case MSCPD_DLM_RM_RBLD_DONE:
    case MSCPD_DLM_RM_RBLD_START:
    case MSCPD_DLM_RM_COMPLETE:
        return remaster_directory(peer, input);
    case MSCPD_DLM_REBLDLOCK:
    case MSCPD_DLM_RM_RBLD_LOCK:
        return receive_rebuilt_lock(peer, input, header);
    case MSCPD_DLM_RM_WRTVALBLK:
        return remaster_value(peer, input);
    case MSCPD_DLM_ENTER_DIR: {
        enum mscpd_dlm_dir_result result;
        if (matching_key) {
            result = MSCPD_DIR_RETRY;
        } else if (mscpd_dlm_decode_enter_dir(input, &record) != MSCPD_WIRE_OK
            || !mscpd_directory_enter(runtime->directory_store, sender, &record, &result)) {
            return false;
        }
        status = mscpd_dlm_encode_enter_dir_reply(seq, ack, header->response_id, join->rebuild_sequence,
            join->directory_sequence, result, output);
        break;
    }
    case MSCPD_DLM_NEW_LOCK: {
        struct mscpd_directory_route route;
        if (mscpd_dlm_decode_root_lookup(input, &record) != MSCPD_WIRE_OK
            || !mscpd_directory_route_root(runtime->directory_store, sender, &record, &route)) {
            return false;
        }
        status = mscpd_dlm_encode_root_reply(seq, ack, header->response_id, join->rebuild_sequence,
            join->directory_sequence, &route, output);
        break;
    }
    case MSCPD_DLM_REMOVE_DIR:
        return mscpd_dlm_decode_remove_dir(input, &record) == MSCPD_WIRE_OK
            && mscpd_directory_remove(runtime->directory_store, sender, &record) != MSCPD_DIRECTORY_INCONSISTENT;
    default:
        return false;
    }
    return status == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

/* Two members may leave together. After our acknowledged release, a peer
 * that already closed its CM connection has no remaining work to replay if
 * it confirmed every message except cumulative ACKs. Let SCS finish its
 * disconnect handshake before retiring this path. */
static void finish_departing_peer(struct active_peer *peer)
{
    struct active_runtime *runtime = peer->runtime;
    /* A release ACK can ride on the coordinator's LOCK. Preserve the
     * disconnected member's identity until PH2 or an explicit abort. */
    if (runtime->reconfig.phase || runtime->removing_members) return;
    if (!peer->remote_disconnect || !peer->reconnect_deadline_ms || !runtime->admission_released
        || runtime->lock_phase != LOCK_DONE || !mscpd_join_recovered(runtime->admission)
        || peer->cluster_link.connected || peer->cm_stream.replay_remaining) return;
    struct mscpd_scs_connection_info info;
    if (mscpd_scs_session_connection_info(peer->scs, peer->outbound_connection, &info)) return;
    const struct mscpd_cm_stream *stream = &peer->cm_stream;
    for (size_t i = 0; i < stream->count; ++i) {
        const uint8_t *bytes = stream->saved[(stream->head + i) % stream->capacity];
        struct mscpd_cluster_header header;
        if (mscpd_cluster_decode_header((struct mscpd_span){bytes, MSCPD_CLUSTER_P27_MESSAGE_SIZE},
                &header) != MSCPD_WIRE_OK || header.facility != 4U || header.response || header.response_id)
            return;
    }
    peer->outbound_closed = true;
    peer->reconnect_deadline_ms = 0U;
}

static bool disconnect_members(struct active_runtime *runtime)
{
    if (!stop_requested && (runtime->reconfig.phase || runtime->removing_members)) return true;
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        struct active_peer *p = &runtime->peers[i];
        finish_departing_peer(p);
        if ((!stop_requested && p->reconnect_deadline_ms) || p->cm_stream.replay_remaining) {
            return true;
        }
    }
    for (size_t i = 0U; i < runtime->peer_count; ++i) {
        struct active_peer *p = &runtime->peers[i];
        if (p->outbound_verified || !p->cluster_link.connected) {
            continue;
        }
        /* Return the last cumulative ACK to each peer before closing. */
        if (p->cm_stream.received != p->cm_stream.last_ack_sent) {
            uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
            if (mscpd_cm_ack(&p->cm_stream, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
                || !send_cm_message(p, bytes)) return false;
            if (p->cm_stream.replay_remaining) return true;
        }
        p->outbound_verified = true;
        if (mscpd_scs_session_disconnect(p->scs, p->outbound_connection, 0U, runtime->now_ms,
                process_scs_action, p) != MSCPD_SCS_SESSION_OK) {
            return false;
        }
    }
    return true;
}

static void complete_release_ack(struct active_peer *peer, uint16_t previous_ack, uint16_t ack)
{
    struct active_runtime *runtime = peer->runtime;
    bool returning_entry = runtime->lock_phase == LOCK_RETURNING_DIRECTORY;
    bool release_acked = (runtime->lock_phase == LOCK_DEQUEUING || returning_entry) && peer == runtime->lock_master
        && mscpd_cm_ack_covers(previous_ack, ack, runtime->release_sequence);
    if (release_acked && !returning_entry && !mscpd_dlm_detach_copy(&runtime->process_copy)) {
        (void)fprintf(stderr, "layer=dlm action=dequeue_ack_missing_process_copy\n");
        runtime->failed = true;
        return;
    }
    if (release_acked && (runtime->options.master_ex || (returning_entry && runtime->master.next_id))) {
        runtime->lock_phase = returning_entry ? LOCK_DONE : LOCK_UNAVAILABLE;
        runtime->admission_released = true;
    } else if (release_acked && returning_entry) {
        if (!finish_without_lock(runtime, "returned_unmastered_resource")) runtime->failed = true;
    } else if (release_acked) {
        runtime->lock_phase = runtime->initial_lock_deadlocked ? LOCK_UNAVAILABLE : LOCK_DONE;
        runtime->admission_released = true;
        (void)printf("layer=dlm action=dequeue_ack master=%s sequence=%u\n", peer->remote_node_name,
            (unsigned int)runtime->release_sequence);
    }
}

static bool receive_reconfiguration(struct active_peer *peer, struct mscpd_span input,
    const struct mscpd_cluster_header *header)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_join *view = runtime->admission;
    struct mscpd_reconfig *change = &runtime->reconfig;
    uint32_t sender = member_csid(peer);
    if (!sender || !runtime->directory_store) return false;
    uint8_t map[MSCPD_CLUSTER_VECTOR_BYTES] = {0};
    uint32_t local = mscpd_directory_local(runtime->directory_store);
    uint32_t votes = runtime->options.node_votes;
    bool removing = false, recoverable = true, replace = false;
    for (size_t i = 1; i < MSCPD_CLUSTER_SLOTS; ++i) {
        uint32_t id = view->members[i].csid;
        if (!id) continue;
        if (id != local) {
            const struct active_peer *p = NULL;
            for (size_t j = 0; j < runtime->peer_count; ++j) {
                if (member_csid(&runtime->peers[j]) == id) {
                    p = &runtime->peers[j];
                    break;
                }
            }
            if (!p || !p->cm_has_status || (!p->cluster_link.connected && !p->reconnect_deadline_ms))
                return false;
            if (!p->cluster_link.connected) {
                removing = true;
                /* A surviving process copy needs a replacement master. */
                for (const struct mscpd_dlm_process_copy *copy = runtime->search_owner.copies;
                     copy; copy = copy->next)
                    if (copy->master_csid == id) {
                        if (copy != &runtime->process_copy || (runtime->lock_phase != LOCK_HELD
                            && runtime->lock_phase != LOCK_WAITING)) recoverable = false;
                        replace = true;
                    }
                continue;
            }
            votes += p->cm_status.node_votes;
        }
        map[i / 8U] |= (uint8_t)(1U << (i % 8U));
    }
    if (replace && (header->function == 8U || header->function == 10U)) {
        struct mscpd_dlm_directory projected;
        uint32_t hash;
        if (runtime->master.next_id
            || !mscpd_directory_project(view, map, runtime->directory_weights, &projected)
            || mscpd_dlm_root_hash(0U, 3U, probe_lock_name(runtime), &hash) != MSCPD_WIRE_OK
            || !mscpd_directory_lookup(&projected, (uint16_t)(hash >> 16U))) recoverable = false;
    }
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    bool accepted = false;
    switch (header->function) {
    case 3U: {
        bool ready = !runtime->quorum_change.phase && runtime->remaster.phase == RM_IDLE
            && (!runtime->addition || runtime->addition->staged.phase == MSCPD_JOIN_IDLE)
            && !mscpd_directory_moving(runtime->directory_store) && mscpd_join_recovered(view);
        if (ready && mscpd_reconfig_begin(change, view, sender, &runtime->admission_highest, input,
                &accepted) != MSCPD_WIRE_OK) return false;
        if (accepted && runtime->coordinator.reservation.response_id)
            runtime->coordinator = (struct active_join_coordinator){0};
        break;
    }
    case 15U:
        return mscpd_reconfig_topology(change, sender, map, input, mscpd_cm_next(peer->cm_stream.sent),
            peer->cm_stream.received, output) == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
    case 8U:
        if (!recoverable) break;
        collect_active_disk_paths(runtime, view);
        if (votes > UINT16_MAX || mscpd_reconfig_reachable(change, view, sender, map, (uint16_t)votes,
                input, &accepted) != MSCPD_WIRE_OK) return false;
        break;
    case 4U:
    case 10U:
        if (header->function == 10U && (!recoverable
            || memcmp(map, change->proposal.member_map, sizeof(map)))) return false;
        if (header->function == 10U && removing) {
            for (size_t i = 0; i < runtime->peer_count; ++i) {
                struct active_peer *p = &runtime->peers[i];
                if (p->reconnect_deadline_ms) p->rundown_csid = member_csid(p);
            }
        }
        if (mscpd_reconfig_finish(change, view, sender, map, input) != MSCPD_WIRE_OK) return false;
        if (header->function == 4U) return !runtime->release_deferred || release_process_lock(runtime);
        if (removing) {
            runtime->removing_members = true;
            runtime->replacing_master = replace;
            for (size_t i = 0; i < runtime->peer_count; ++i) {
                struct active_peer *p = &runtime->peers[i];
                if (!p->reconnect_deadline_ms || find_member_csid(p, false)) continue;
                (void)printf("layer=cluster node=%s action=removed transaction=%" PRIu32 "\n",
                    p->remote_node_name, view->transaction);
                mscpd_cm_stream_clear(&p->cm_stream);
                p->reconnect_deadline_ms = p->retry_at_ms = 0U;
                p->long_break = p->remote_disconnect = p->cm_has_status = false;
                p->cluster_link.open_incarnation = 0U;
                p->outbound_closed = true;
            }
        }
        runtime->admission_coordinator = peer;
        runtime->proposal_seen = true;
        runtime->incumbent_rebuild = true;
        return begin_member_recovery(runtime, true);
    default: return false;
    }
    (void)printf("layer=cluster node=%s action=reconfig_reply function=%u accepted=%u\n",
        peer->remote_node_name, (unsigned int)header->function, accepted ? 1U : 0U);
    struct mscpd_cm_transition current = current_transition(runtime);
    return mscpd_cm_transition_reply(&peer->cm_stream, &current, header, accepted, output)
        == MSCPD_WIRE_OK && send_cm_message(peer, bytes);
}

static bool receive_candidate_message(struct active_peer *peer, struct mscpd_span input)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_cluster_header header;
    uint16_t previous_ack = peer->cm_stream.peer_ack;
    if (input.size < 12U || mscpd_cluster_decode_header(input, &header) != MSCPD_WIRE_OK
        || !mscpd_cm_received(&peer->cm_stream, &header)) {
        return false;
    }
    /* The stream already validated monotonic ACK advancement inside its sent
     * window. Check whether that advancement crossed our release, including wrap. */
    bool ok;
    if (header.facility == 1U && !header.response && input.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE
        && input.data[17] == 3U && (header.function == 3U || header.function == 4U
            || header.function == 8U || header.function == 10U || header.function == 15U)) {
        ok = receive_reconfiguration(peer, input, &header);
    } else if (header.facility == 1U && !header.response && input.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE
        && input.data[17] == 4U && (header.function == 3U || header.function == 4U
            || header.function == 10U || header.function == 13U)) {
        uint8_t reply[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        bool send_reply = false;
        if (header.function == 13U) collect_active_disk_paths(runtime, runtime->admission);
        bool ready = !runtime->reconfig.phase
            && (!runtime->addition || runtime->addition->staged.phase == MSCPD_JOIN_IDLE);
        ok = mscpd_quorum_change_receive(&runtime->quorum_change, runtime->admission, member_csid(peer),
            &runtime->admission_highest, ready, &peer->cm_stream, input, (struct mscpd_mut_span){reply, sizeof(reply)},
            &send_reply) == MSCPD_WIRE_OK && (!send_reply || send_cm_message(peer, reply));
        if (ok && header.function == 10U) ok = observe_member_quorum(runtime);
        if (ok && header.function == 10U)
            (void)printf("layer=cluster action=quorum_commit quorum=%u disk_votes=%u\n",
                (unsigned int)runtime->admission->quorum, (unsigned int)runtime->admission->disk_votes);
        if (ok && runtime->quorum_change.phase && runtime->coordinator.reservation.response_id)
            runtime->coordinator = (struct active_join_coordinator){0};
    } else if (header.facility == 1U && header.response && runtime->options.cluster_probe == CLUSTER_JOIN
        && (header.function == MSCPD_CM_RESLOCK || header.function == 3U
            || header.function == 5U || header.function == 9U)) {
        ok = input.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE && coordinator_reply(peer, input, header.function);
    } else if (header.facility == 1U && !header.response && header.function == 11U
        && runtime->options.cluster_probe == CLUSTER_JOIN) {
        ok = input.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE && coordinate_ready(peer, input);
    } else if (header.facility == 1U && header.function == MSCPD_CM_RESLOCK && !header.response) {
        ok = answer_transition_reservation(peer, input);
    } else if (header.facility == 1U && header.function == 16U && !header.response) {
        uint8_t reply[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        const uint8_t *remote = peer->cm_status.quorum_disk_name;
        const uint8_t *local = runtime->options.quorum_name;
        bool same = local[0] && local[0] == remote[0] && !memcmp(local + 1, remote + 1, local[0]);
        bool trusted = member_csid(peer) && same && runtime->disk_io.watcher;
        ok = input.size == sizeof(reply) && mscpd_cm_quorum_reply(&peer->cm_stream, &header,
            (uint16_t)runtime->admission->membership_sequence, trusted,
            (struct mscpd_mut_span){reply, sizeof(reply)}) == MSCPD_WIRE_OK && send_cm_message(peer, reply);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && !header.response
        && header.function == MSCPD_DLM_TIMESTAMP_REQUEST) {
        ok = issue_search_timestamp(peer, input);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && header.response && header.function == MSCPD_DLM_RM_RESP) {
        ok = remaster_acknowledged(peer, input);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && header.response
        && runtime->replacement_response_id && header.response_id == runtime->replacement_response_id) {
        ok = replacement_reply(peer, input);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && header.response
        && runtime->remaster.phase == RM_COPY_REQUESTED && header.response_id == runtime->remaster.copy_response_id) {
        ok = remaster_rebuilt_copy(peer, input);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && header.response
        && header.function == MSCPD_DLM_ENTER_DIR) {
        ok = finish_root_registration(peer, input);
    } else if (runtime->options.lock_name != NULL && header.facility == MSCPD_CLUSTER_LOCK_MANAGER
        && (header.response || header.function == MSCPD_DLM_GRANTED
            || (!runtime->options.master_ex && (header.function == MSCPD_DLM_SEARCH_DEADLOCK
                || header.function == MSCPD_DLM_DEADLOCK_FOUND)))) {
        ok = process_lock_message(peer, input, &header);
    } else if (runtime->options.cluster_probe == CLUSTER_JOIN && header.facility == MSCPD_CLUSTER_LOCK_MANAGER) {
        ok = directory_message(peer, input, &header);
    } else if (runtime->options.cluster_probe == CLUSTER_JOIN && header.facility == 1U
        && (header.function == 10U || header.function == 11U || header.function == 12U)) {
        ok = input.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE && recovery_message(peer, input, &header);
    } else if (header.facility == MSCPD_CLUSTER_LOCK_INFO && runtime->master.next_id && runtime->directory_store) {
        uint8_t bytes[MSCPD_DLM_P27_SIZE];
        ok = mscpd_master_info(&runtime->master, mscpd_directory_local(runtime->directory_store), member_csid(peer),
            input, mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
            (struct mscpd_mut_span){bytes, sizeof(bytes)}) && send_cm_message(peer, bytes);
    } else if (header.facility == 4U) {
        /* An explicit ACK has no function-specific payload. */
        ok = !header.response && header.response_id == 0U;
    } else if (header.facility == MSCPD_CLUSTER_CWLNM && member_csid(peer)) {
        uint8_t reply[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        ok = input.size == sizeof(reply)
            && mscpd_cm_cwlnm_inactive_reply(&peer->cm_stream, &header,
                (struct mscpd_mut_span){reply, sizeof(reply)}) == MSCPD_WIRE_OK
            && send_cm_message(peer, reply);
    } else if (header.facility == MSCPD_CLUSTER_CSP && peer->cm_has_status
        && (runtime->admission->phase == MSCPD_JOIN_REBUILD
            ? member_csid(peer) != 0U : peer->cm_status.member)) {
        /* After phase two, STATUS from before the peer joined is stale. */
        uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        ok = mscpd_cluster_no_csp(input, mscpd_cm_next(peer->cm_stream.sent), peer->cm_stream.received,
                 (struct mscpd_mut_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK
            && send_cm_message(peer, bytes);
    } else if (input.size != MSCPD_CLUSTER_P27_MESSAGE_SIZE || header.facility != 1U) {
        ok = false;
    } else if (header.function == 1U) {
        ok = candidate_status(peer, input);
    } else {
        ok = stage_admission_request(peer, input, &header);
    }
    if (!ok) {
        (void)fprintf(stderr, "layer=cluster node=%s action=unexpected_admission_message"
            " facility=%u function=%u seq=%u phase=%u\n", peer->remote_node_name,
            (unsigned int)header.facility, (unsigned int)header.function, (unsigned int)header.sequence,
            (unsigned int)runtime->admission->phase);
        return false;
    }
    if (header.facility == 1U && !header.response && (header.function == 4U || header.function == 10U)) {
        /* Both an accepted PH2 and an explicit UNLOCK finish CM coordination. */
        (void)mscpd_wire_read_le32(input, 12U, &runtime->idle_transition.transaction);
        runtime->idle_transition.code = input.data[17];
        runtime->idle_transition.phase = MSCPD_CM_IDLE_PHASE;
        runtime->reservation_until_ms = 0U;
    }
    complete_release_ack(peer, previous_ack, header.acknowledged);
    if (!peer->cm_stream.replay_remaining && mscpd_cm_ack_due(&peer->cm_stream, peer->cm_offer.ack_limit)) {
        uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
        if (mscpd_cm_ack(&peer->cm_stream, (struct mscpd_mut_span){bytes, sizeof(bytes)}) != MSCPD_WIRE_OK
            || !send_cm_message(peer, bytes)) {
            return false;
        }
    }
    if (mscpd_scs_session_release_application(peer->scs, peer->outbound_connection, runtime->now_ms,
            process_scs_action, peer) != MSCPD_SCS_SESSION_OK) {
        return false;
    }
    if (runtime->admission_released) {
        return disconnect_members(runtime);
    }
    return true;
}


/* Each probe completes after its selected CM exchange and a normal SCS disconnect. */
static bool same_scs_handle(struct mscpd_scs_handle a, struct mscpd_scs_handle b)
{
    return a.slot == b.slot && a.generation == b.generation;
}

static void wait_for_member(struct active_peer *peer)
{
    if (!peer->reconnect_deadline_ms) {
        uint64_t seconds = peer->runtime->options.reconnect_seconds;
        if (seconds < peer->cm_status.max_vc_timeout_seconds) {
            seconds = peer->cm_status.max_vc_timeout_seconds;
        }
        uint64_t interval = seconds * UINT64_C(1000);
        uint64_t now = peer->runtime->now_ms;
        peer->reconnect_deadline_ms = UINT64_MAX - now < interval ? UINT64_MAX : now + interval;
        (void)printf("layer=cluster node=%s action=wait_reconnect csid=%08" PRIx32 " received=%u\n",
            peer->remote_node_name, member_csid(peer), (unsigned int)peer->cm_stream.received);
        peer->retry_at_ms = deadline_after_ms(now, 500U);
    } else {
        peer->retry_at_ms = deadline_after_ms(peer->runtime->now_ms, 1000U);
    }
}

static bool finish_reconnect(struct active_peer *peer, const struct mscpd_scs_action *action)
{
    struct mscpd_cluster_connect offer, local;
    uint16_t previous = peer->cm_stream.peer_ack;
    if (!local_reconnect(peer, &local)
        || mscpd_cluster_decode_connect(action->bytes, &offer) != MSCPD_WIRE_OK
        || !compatible_reconnect(peer, &offer)
        || !mscpd_cm_resume(&peer->cm_stream, offer.last_received)) {
        (void)fprintf(stderr, "layer=cluster node=%s action=incompatible_reconnect\n", peer->remote_node_name);
        return mscpd_scs_session_disconnect(peer->scs, action->handle, 0U, peer->runtime->now_ms,
            process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
    }
    peer->cluster_link.connected = true;
    peer->outbound_connection = action->handle;
    peer->reconnect_deadline_ms = 0U;
    peer->remote_disconnect = false;
    peer->cm_offer = offer;
    if (!observe_member_quorum(peer->runtime)) return false;
    (void)printf("layer=cluster node=%s action=reconnected csid=%08" PRIx32
        " received=%u peer_ack=%u replay=%zu\n", peer->remote_node_name, member_csid(peer),
        (unsigned int)peer->cm_stream.received, (unsigned int)offer.last_received, peer->cm_stream.count);
    complete_release_ack(peer, previous, offer.last_received);
    return drain_cm_stream(peer);
}

static bool tick_quorum_disk(struct active_runtime *runtime)
{
    if (!runtime->options.quorum_disk) return true;
    struct mscpd_quorum_io *io = &runtime->disk_io;
    struct mscpd_join *view = runtime->admission;
    bool active = io->active, watcher = io->watcher;
    struct mscpd_quorum_record record = {0};
    uint16_t open_votes = 0U, members = 0U;
    if (!runtime->shutting_down && !runtime->admission_released && mscpd_join_recovered(view)
        && runtime->directory_store && (record.owner_csid = mscpd_directory_local(runtime->directory_store)) != 0U
        && member_votes(runtime, true, &open_votes, &members) && member_votes(runtime, false, &record.votes, &members)) {
        record.flags = open_votes >= view->quorum ? 1U : 0U;
        record.quorum = view->quorum;
        record.formation_time = view->proposal.formation_time;
        record.last_transition_time = view->timestamp;
        record.software_incarnation = view->local.incarnation;
        memcpy(record.owner_system_id, view->local.system_id, sizeof(record.owner_system_id));
        memcpy(record.founder_system_id, view->proposal.founder, sizeof(record.founder_system_id));
        if (!absolute_vms_time(&record.write_time)) return false;
    } else {
        view = NULL;
    }
    /* The member currently participates in established formations. Suspend
     * disk arbitration while a committed peer's incarnation or path is
     * unresolved. Resume only from the resulting verified member view. */
    for (size_t i = 0; view && i < runtime->peer_count; ++i) {
        const struct active_peer *peer = &runtime->peers[i];
        if (member_csid(peer) && !peer->cluster_link.connected) view = NULL;
    }
    uint32_t interval = runtime->options.quorum_interval_ms ? runtime->options.quorum_interval_ms : 3000U;
    int error = mscpd_quorum_io_poll(io, runtime->options.quorum_disk, runtime->options.quorum_lbn,
        runtime->now_ms, interval, view, &record);
    if (error && error != runtime->disk_error) {
        (void)fprintf(stderr, "layer=cluster action=quorum_disk_io error=%d (%s)\n", error, strerror(error));
    }
    if (error || io->active) runtime->disk_error = error;
    if (active == io->active && watcher == io->watcher) return true;
    if (!observe_member_quorum(runtime)) return false;
    (void)printf("layer=cluster action=quorum_disk_state active=%u watcher=%u\n",
        (unsigned int)io->active, (unsigned int)io->watcher);
    for (size_t i = 0; i < runtime->peer_count; ++i) {
        struct active_peer *peer = &runtime->peers[i];
        /* SCS can already be disconnecting while CM awaits confirmation. */
        if (peer->cluster_link.connected && peer->cm_has_status && !peer->outbound_verified
            && !send_local_status(peer)) return false;
    }
    return true;
}

static bool tick_member(struct active_peer *peer)
{
    struct active_runtime *state = peer->runtime;
    if (state->replacement_retry_at_ms && state->now_ms >= state->replacement_retry_at_ms
        && state->lock_master == peer && !rebuild_process_root(state)) return false;
    finish_departing_peer(peer);
    if (peer->reconnect_deadline_ms) {
        if (peer->runtime->now_ms >= peer->reconnect_deadline_ms) {
            if (!peer->long_break) {
                peer->long_break = true;
                struct mscpd_reconfig *change = &peer->runtime->reconfig;
                /* Losing the coordinator before phase one is unambiguous.
                 * Once prepared, never infer an abort from a timeout. */
                if (change->coordinator == member_csid(peer)
                    && (change->phase == MSCPD_RECONFIG_LOCKED || change->phase == MSCPD_RECONFIG_TOPOLOGY))
                    *change = (struct mscpd_reconfig){0};
                (void)printf("layer=cluster node=%s action=long_break\n", peer->remote_node_name);
            }
            return true;
        }
        if (peer->ppd_opened && !peer->cluster_link.outbound_pending && !peer->incoming_pending
            && peer->runtime->now_ms >= peer->retry_at_ms) {
            return open_remote_service(peer);
        }
    } else if (peer->cluster_link.connected && !drain_cm_stream(peer)) {
        return false;
    }
    if (peer->runtime->release_deferred && !release_process_lock(peer->runtime)) {
        return false;
    }
    return !peer->runtime->admission_released || disconnect_members(peer->runtime);
}

static bool handle_cluster_connect(struct active_peer *peer, const struct mscpd_scs_action *action)
{
    struct mscpd_cluster_connect offer;
    bool incoming = action->service == MSCPD_SCS_SERVICE_CLUSTER;
    bool active = same_scs_handle(action->handle, peer->outbound_connection);
    bool dialing = !incoming && same_scs_handle(action->handle, peer->dialing);
    if (action->type == MSCPD_SCS_ACTION_DISCONNECTED && (active || dialing)
        && peer->runtime->options.cluster_probe == CLUSTER_JOIN && !peer->runtime->shutting_down
        && mscpd_cluster_restart_required(action->disconnect_reason, action->status == MSCPD_SCS_SESSION_OK)) {
        (void)fprintf(stderr, "layer=cluster action=fatal_restart reason=cluster_disconnect status=%04x peer=%zu\n",
            (unsigned int)action->disconnect_reason, peer->index);
        peer->runtime->fatal_cm_restart = true;
        peer->runtime->failed = true;
        return false;
    }
    if (action->type == MSCPD_SCS_ACTION_DISCONNECTED && !active) {
        if (dialing) {
            peer->cluster_link.outbound_pending = false;
            if (peer->reconnect_deadline_ms) {
                wait_for_member(peer);
            }
        } else if (incoming && peer->incoming_pending) {
            struct mscpd_scs_connection_info info;
            if (mscpd_scs_session_connection_info(peer->scs, action->handle, &info)
                && info.state == MSCPD_SCS_CONNECTION_ACCEPT_SENT) {
                peer->incoming_pending = false;
            }
        }
        return incoming || dialing;
    }
    if (!active && !(action->type == MSCPD_SCS_ACTION_CONNECTED && (incoming || dialing))) {
        return false;
    }
    switch (action->type) {
    case MSCPD_SCS_ACTION_CONNECTED:
        if (incoming) {
            peer->incoming_pending = false;
        } else if (dialing) {
            peer->cluster_link.outbound_pending = false;
        }
        if (peer->reconnect_deadline_ms) {
            return finish_reconnect(peer, action);
        }
        if (!active && peer->cluster_link.connected) {
            return mscpd_scs_session_disconnect(peer->scs, action->handle, 0U,
                peer->runtime->now_ms, process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
        }
        peer->cluster_link.connected = mscpd_cluster_initial_peer(&peer->cluster_link,
            action->bytes, incoming, &offer);
        if (peer->cluster_link.connected) {
            (void)printf("layer=cluster node=%s action=initial_accept version=%u eco=%u members=%u quorum=%u\n",
                peer->remote_node_name, (unsigned int)offer.version, (unsigned int)offer.eco,
                (unsigned int)offer.members, (unsigned int)offer.quorum);
            peer->outbound_connection = action->handle;
            peer->remote_disconnect = false;
            peer->cluster_link.open_incarnation = peer->remote_ppd_incarnation;
            peer->cm_offer = offer;
            if (peer->runtime->options.cluster_probe == CLUSTER_JOIN) {
                peer->outbound_closed = false;
                return send_local_status(peer);
            }
            if (peer->runtime->options.cluster_probe >= CLUSTER_STATUS) {
                return true;
            }
            peer->outbound_verified = true;
        } else {
            (void)fprintf(stderr, "layer=cluster node=%s action=incompatible_initial_offer\n",
                peer->remote_node_name);
        }
        return mscpd_scs_session_disconnect(peer->scs, action->handle, 0U, peer->runtime->now_ms,
            process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_ACTION_APPLICATION: {
        struct mscpd_cluster_status report;
        if (peer->runtime->options.cluster_probe >= CLUSTER_PREPARE && peer->cluster_link.connected) {
            return member_path_consistent(peer) && receive_candidate_message(peer, action->bytes);
        }
        if (peer->runtime->options.cluster_probe < CLUSTER_STATUS || !peer->cluster_link.connected
            || peer->outbound_verified) {
            return false;
        }
        /* The fresh client has sent no CM messages and did not offer extended status. */
        peer->outbound_verified = mscpd_cluster_decode_p27_status(action->bytes, &report) == MSCPD_WIRE_OK
            && report.header.sequence == 1U && report.header.acknowledged == 0U
            && report.header.response_id == 0U;
        if (peer->outbound_verified) {
            (void)printf("layer=cluster node=%s action=status member=%u members=%u node_quorum=%u"
                " node_votes=%u formation_time=%016" PRIx64 "\n", peer->remote_node_name,
                report.member ? 1U : 0U, (unsigned int)report.members,
                (unsigned int)report.node_quorum, (unsigned int)report.node_votes,
                report.formation_time);
            (void)printf("layer=cluster node=%s action=quorum_status dynamic_quorum=%u"
                " qf_active=%u qf_watcher=%u qf_noaccess=%u disk_votes=%u\n",
                peer->remote_node_name, (unsigned int)report.dynamic_quorum,
                (unsigned int)report.quorum_file_active, (unsigned int)report.quorum_file_watcher,
                (unsigned int)report.quorum_file_noaccess, (unsigned int)report.quorum_disk_votes);
        } else {
            (void)fprintf(stderr, "layer=cluster node=%s action=unexpected_initial_status\n",
                peer->remote_node_name);
        }
        return mscpd_scs_session_release_application(peer->scs, action->handle, peer->runtime->now_ms,
                process_scs_action, peer) == MSCPD_SCS_SESSION_OK
            && mscpd_scs_session_disconnect(peer->scs, action->handle, 0U, peer->runtime->now_ms,
                process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
    }
    case MSCPD_SCS_ACTION_DISCONNECTED:
        peer->cluster_link.outbound_pending = false;
        peer->cluster_link.connected = false;
        if (!observe_member_quorum(peer->runtime)) return false;
        if (!peer->runtime->shutting_down && !peer->outbound_verified && recovering_same_member(peer)) {
            peer->remote_disconnect = action->status == MSCPD_SCS_SESSION_OK;
            wait_for_member(peer);
            return true;
        }
        /* A candidate can close its initial CM connection before membership
         * commits. It has no vote or committed locks to recover. The
         * incumbent coordinator still owns any outstanding transition. */
        const struct mscpd_join *view = peer->runtime->admission;
        if (peer->runtime->options.cluster_probe == CLUSTER_JOIN && view
            && mscpd_join_recovered(view)
            && !peer->outbound_verified && action->status == MSCPD_SCS_SESSION_OK
            && peer->cluster_link.open_incarnation && !find_member_csid(peer, false)) {
            struct active_join_coordinator *coord = &peer->runtime->coordinator;
            if (coord->candidate == peer) {
                if (coord->locks.pending_response && coord->locks.target[coord->locks.granted] == coord->joiner)
                    coord->locks.pending_response = 0U;
                if (!cancel_local_join(peer->runtime)) return false;
            }
            mscpd_cm_stream_clear(&peer->cm_stream);
            peer->cluster_link.open_incarnation = 0U;
            peer->cm_has_status = false;
            peer->outbound_closed = true;
            return true;
        }
        if (dialing && peer->incoming_pending && !peer->cluster_link.open_incarnation) {
            return true;
        }
        peer->outbound_closed = peer->outbound_verified && action->status == MSCPD_SCS_SESSION_OK;
        return peer->outbound_closed;
    default:
        return false;
    }
}

/* A directory query uses a separate connection for each peer. The caller
 * waits for both the application reply and the completed SCS disconnect. */
static bool handle_directory_lookup(struct active_peer *peer, const struct mscpd_scs_action *action)
{
    struct active_runtime *runtime = peer->runtime;
    struct mscpd_scs_directory_message query = {0}, reply;
    struct mscpd_wire_error error;
    uint8_t bytes[MSCPD_SCS_DIRECTORY_MESSAGE_SIZE];
    const char *name = runtime->options.lookup_process;

    if (action->handle.slot != peer->outbound_connection.slot
        || action->handle.generation != peer->outbound_connection.generation) {
        return false;
    }
    memset(query.process, ' ', sizeof(query.process));
    memcpy(query.process, name, strlen(name));
    switch (action->type) {
    case MSCPD_SCS_ACTION_CONNECTED:
        return mscpd_scs_directory_encode(&query,
                (struct mscpd_mut_span){bytes, sizeof(bytes)}, &error) == MSCPD_WIRE_OK
            && mscpd_scs_session_send_application(peer->scs, action->handle,
                (struct mscpd_span){bytes, sizeof(bytes)}, runtime->now_ms,
                process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_ACTION_APPLICATION:
        if (peer->outbound_verified
            || mscpd_scs_directory_decode(action->bytes, &reply, &error) != MSCPD_WIRE_OK
            || memcmp(query.process, reply.process, sizeof(query.process)) != 0
            || (reply.status != MSCPD_SCS_DIRECTORY_PRESENT
                && reply.status != MSCPD_SCS_DIRECTORY_ABSENT
                && reply.status != MSCPD_SCS_DIRECTORY_NO_SUCH_OBJECT)) {
            return false;
        }
        peer->outbound_verified = true;
        (void)printf("layer=scs node=%s process=%s present=%u status=%04x\n",
            peer->remote_node_name, name, reply.status == MSCPD_SCS_DIRECTORY_PRESENT ? 1U : 0U,
            (unsigned int)reply.status);
        return mscpd_scs_session_release_application(peer->scs, action->handle,
                runtime->now_ms, process_scs_action, peer) == MSCPD_SCS_SESSION_OK
            && mscpd_scs_session_disconnect(peer->scs, action->handle, 0U,
                runtime->now_ms, process_scs_action, peer) == MSCPD_SCS_SESSION_OK;
    case MSCPD_SCS_ACTION_DISCONNECTED:
        peer->outbound_closed = peer->outbound_verified && action->status == MSCPD_SCS_SESSION_OK;
        return peer->outbound_closed;
    default:
        return false;
    }
}

static void process_scs_action(
    void *context,
    const struct mscpd_scs_action *action
)
{
    struct active_peer *active_peer = context;
    struct active_runtime *runtime = active_peer->runtime;

#ifdef MSCPD_FRAME_TRACE
    (void)printf("time_ms=%" PRIu64 " layer=scs peer=%zu action=%u service=%u"
        " local=%" PRIu32 " remote=%" PRIu32 " status=%s\n",
        runtime->now_ms, active_peer->index, (unsigned int)action->type,
        (unsigned int)action->service, action->local_connection,
        action->remote_connection, mscpd_scs_session_status_name(action->status));
#else
    if (action->type == MSCPD_SCS_ACTION_CONNECTED
        || action->type == MSCPD_SCS_ACTION_DISCONNECTED
        || action->type == MSCPD_SCS_ACTION_CLOSE_CHANNEL) {
        (void)printf("time_ms=%" PRIu64 " layer=scs peer=%zu service=%u"
            " action=%u status=%s\n", runtime->now_ms, active_peer->index,
            (unsigned int)action->service, (unsigned int)action->type,
            mscpd_scs_session_status_name(action->status));
    }
#endif
    if (action->type == MSCPD_SCS_ACTION_SEND) {
        if (!send_scs(active_peer, action->bytes)) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_SCS_ACTION_DIRECTORY_PRESENT) {
        service_discovery_present(active_peer, action->service);
    } else if (runtime->options.cluster_probe != CLUSTER_NONE && (action->service == MSCPD_SCS_SERVICE_OUTBOUND
            || action->service == MSCPD_SCS_SERVICE_CLUSTER)) {
        if (!handle_cluster_connect(active_peer, action)) {
            runtime->failed = true;
        }
    } else if (runtime->options.lookup_process != NULL && action->service == MSCPD_SCS_SERVICE_OUTBOUND) {
        if (!handle_directory_lookup(active_peer, action)) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_SCS_ACTION_CONNECTED) {
        if (action->service == MSCPD_SCS_SERVICE_DIRECTORY) {
            ++active_peer->scs_directory_connections;
        } else if (action->service == MSCPD_SCS_SERVICE_MSCP_DISK) {
            if (active_peer->current_mscp_connection_valid
                && (active_peer->current_mscp_connection.slot != action->handle.slot
                    || active_peer->current_mscp_connection.generation
                        != action->handle.generation)) {
                runtime->failed = true;
                return;
            }
            ++active_peer->scs_disk_connections;
            active_peer->current_mscp_connection = action->handle;
            active_peer->current_mscp_connection_valid = true;
            service_discovery_connected(active_peer, action->service);
        } else if (action->service == MSCPD_SCS_SERVICE_TMSCP_TAPE) {
            if (active_peer->current_tmscp_connection_valid
                && (active_peer->current_tmscp_connection.slot
                        != action->handle.slot
                    || active_peer->current_tmscp_connection.generation
                        != action->handle.generation)) {
                runtime->failed = true;
                return;
            }
            ++active_peer->scs_tape_connections;
            active_peer->current_tmscp_connection = action->handle;
            active_peer->current_tmscp_connection_valid = true;
            service_discovery_connected(active_peer, action->service);
        } else if (action->service == MSCPD_SCS_SERVICE_DUP) {
            dup_connected(active_peer, action->handle);
        }
    } else if (action->type == MSCPD_SCS_ACTION_APPLICATION) {
        ++active_peer->scs_applications;
        if (runtime->options.mscp_enabled
            && action->service == MSCPD_SCS_SERVICE_MSCP_DISK) {
            enum mscpd_mscp_target_status status;
            uint8_t opcode = action->bytes.size > 8U
                ? action->bytes.data[8] & UINT8_C(0x3f) : 0U;

            ++active_peer->mscp_commands;
            (void)printf("time_ms=%" PRIu64
                " layer=mscp peer=%zu action=command opcode=%s bytes=%zu\n",
                runtime->now_ms, active_peer->index,
                mscpd_mscp_opcode_name(opcode),
                action->bytes.size);
            active_peer->current_mscp_connection = action->handle;
            active_peer->current_mscp_connection_valid = true;
            status = mscpd_mscp_target_receive_host(runtime->mscp,
                active_peer->mscp_host, action->bytes,
                process_mscp_action, runtime);
            if (status != MSCPD_MSCP_TARGET_OK) {
                runtime->failed = true;
            }
        } else if (runtime->options.tmscp_enabled
            && action->service == MSCPD_SCS_SERVICE_TMSCP_TAPE) {
            enum mscpd_tmscp_target_status status;
            uint8_t opcode = action->bytes.size > 8U
                ? action->bytes.data[8] & UINT8_C(0x3f) : 0U;

            ++active_peer->tmscp_commands;
            (void)printf("time_ms=%" PRIu64
                " layer=tmscp peer=%zu action=command opcode=%s bytes=%zu\n",
                runtime->now_ms, active_peer->index,
                mscpd_tmscp_opcode_name(opcode), action->bytes.size);
            active_peer->current_tmscp_connection = action->handle;
            active_peer->current_tmscp_connection_valid = true;
            status = mscpd_tmscp_target_receive(runtime->tmscp,
                scs_system_identity(active_peer->remote_scs_system_id),
                action->bytes, process_tmscp_action, runtime);
            if (status != MSCPD_TMSCP_TARGET_OK) {
                runtime->failed = true;
            }
        } else if (runtime->options.console_enabled
            && action->service == MSCPD_SCS_SERVICE_DUP) {
            process_dup_message(active_peer, action);
        } else if (mscpd_scs_session_release_application(active_peer->scs,
            action->handle, runtime->now_ms, process_scs_action, active_peer)
            != MSCPD_SCS_SESSION_OK) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_SCS_ACTION_DISCONNECTED
        && runtime->options.mscp_enabled
        && action->service == MSCPD_SCS_SERVICE_MSCP_DISK) {
        active_peer->current_mscp_connection_valid = false;
        if (!detach_mscp_host(active_peer)) {
            runtime->failed = true;
        } else if (!runtime->shutting_down && peer_failures_are_local(runtime)
            && !attach_mscp_host(active_peer)) {
            runtime->failed = true;
        } else if (!runtime->shutting_down
            && !peer_failures_are_local(runtime)) {
            /* the single-peer runtime remains fail-closed. */
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_SCS_ACTION_DISCONNECTED
        && action->service == MSCPD_SCS_SERVICE_TMSCP_TAPE) {
        enum mscpd_tmscp_target_status status =
            mscpd_tmscp_target_host_detach(runtime->tmscp,
                scs_system_identity(active_peer->remote_scs_system_id));

        active_peer->current_tmscp_connection_valid = false;
        if (status == MSCPD_TMSCP_TARGET_BUSY) {
            (void)fprintf(stderr,
                "time_ms=%" PRIu64 " layer=tmscp peer=%zu"
                " action=host_detach outstanding=1 restart_required=1\n",
                runtime->now_ms, active_peer->index);
            runtime->failed = true;
        } else if (status != MSCPD_TMSCP_TARGET_OK) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_SCS_ACTION_DISCONNECTED
        && action->service == MSCPD_SCS_SERVICE_DUP) {
        if (dup_same_connection(active_peer, action->handle)) {
            dup_reset(active_peer);
            active_peer->dup.connected = false;
        }
    } else if (action->type == MSCPD_SCS_ACTION_CLOSE_CHANNEL) {
        request_peer_channel_close(active_peer);
    }
}

static bool tick_peer_scs(struct active_peer *active_peer)
{
    struct active_runtime *runtime = active_peer->runtime;
    enum mscpd_scs_session_status status = mscpd_scs_session_tick(
        active_peer->scs, active_peer->vc_generation, runtime->now_ms,
        process_scs_action, active_peer);

    if (status != MSCPD_SCS_SESSION_OK
        && !(peer_failures_are_local(runtime)
            && status == MSCPD_SCS_SESSION_PROTOCOL
            && active_peer->channel_close_requested)) {
        runtime->failed = true;
        return false;
    }
    return service_peer_channel_close(active_peer);
}

static bool receive_connection_generation(
    const struct active_peer *active_peer,
    struct mscpd_span payload,
    uint32_t *generation
)
{
    const struct active_runtime *runtime;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_wire_error error;
    uint32_t selected = 0U;
    bool found = false;
    size_t index;

    if (active_peer == NULL || generation == NULL
        || mscpd_scs_decode_block_descriptor(payload, &descriptor, &error)
            != MSCPD_WIRE_OK) {
        return false;
    }
    runtime = active_peer->runtime;
    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        const struct active_read *read = &runtime->reads[index];
        struct mscpd_scs_connection_info info;

        if (!read->used || read->peer != active_peer
            || (!read->receiving && !read->fetching)
            || !read->transfer_started) {
            continue;
        }
        if (!mscpd_scs_session_connection_info(active_peer->scs,
                read->scs, &info)
            || info.service != MSCPD_SCS_SERVICE_MSCP_DISK) {
            return false;
        }
        if (info.local_connection != descriptor.local_connection) {
            continue;
        }
        if (found && selected != read->scs.generation) {
            return false;
        }
        selected = read->scs.generation;
        found = true;
    }
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        const struct active_tape_io *io = &runtime->tape_ios[index];
        struct mscpd_scs_connection_info info;

        if (!io->used || io->peer != active_peer || !io->receiving
            || !io->transfer_started) {
            continue;
        }
        if (!mscpd_scs_session_connection_info(active_peer->scs,
                io->scs, &info)
            || info.service != MSCPD_SCS_SERVICE_TMSCP_TAPE) {
            return false;
        }
        if (info.local_connection != descriptor.local_connection) {
            continue;
        }
        if (found && selected != io->scs.generation) {
            return false;
        }
        selected = io->scs.generation;
        found = true;
    }
    if (active_peer->dup.transfer_started && active_peer->dup.receiving) {
        struct mscpd_scs_connection_info info;

        if (!mscpd_scs_session_connection_info(active_peer->scs,
                active_peer->dup.connection, &info)
            || info.service != MSCPD_SCS_SERVICE_DUP) {
            return false;
        }
        if (info.local_connection == descriptor.local_connection) {
            if (found && selected != active_peer->dup.connection.generation) {
                return false;
            }
            selected = active_peer->dup.connection.generation;
            found = true;
        }
    }
    if (found) {
        *generation = selected;
    }
    return found;
}

static void ignore_application_packet(struct active_peer *peer, uint8_t opcode)
{
    ++peer->application_packets_ignored;
    (void)opcode;
    FRAME_TRACE("time_ms=%" PRIu64
        " layer=ppd action=hold_without_sysap ppc=%s\n",
        peer->runtime->now_ms, mscpd_ppc_opcode_name(opcode));
}

static void process_ppc(struct active_peer *active_peer, struct mscpd_span bytes)
{
    struct active_runtime *runtime = active_peer->runtime;
    struct mscpd_ppc_view ppc;
    struct mscpd_wire_error error;

    /* NISCA may emit several cached deliveries in one callback batch. After a
     * peer-local SCS failure they must no longer modify state. */
    if (runtime->failed) {
        return;
    }
    if (peer_failures_are_local(runtime)
        && (active_peer->channel_close_requested
            || mscpd_nisca_peer_channel_state(active_peer->peer)
                == MSCPD_NISCA_CHANNEL_CLOSED)) {
        return;
    }
    if (mscpd_ppc_decode(bytes, &ppc, &error) != MSCPD_WIRE_OK) {
        request_peer_channel_close(active_peer);
        return;
    }
    if (ppc.opcode == MSCPD_PPC_SNT_SEQ) {
        enum mscpd_scs_session_status status;

        if ((!runtime->options.scs_probe && !runtime->options.mscp_enabled
                && !runtime->options.tmscp_enabled)
            || !active_peer->ppd_opened) {
            request_peer_channel_close(active_peer);
            return;
        }
        status = mscpd_scs_session_receive(active_peer->scs,
            active_peer->vc_generation, ppc.payload, runtime->now_ms,
            process_scs_action, active_peer);
        if (status != MSCPD_SCS_SESSION_OK) {
            request_peer_channel_close(active_peer);
        } else {
            drain_disk_output(active_peer);
        }
        return;
    }
    if (ppc.opcode == MSCPD_PPC_RET_DAT || ppc.opcode == MSCPD_PPC_RET_DAT_LP) {
        struct mscpd_transfer_completion completion;
        enum mscpd_transfer_status status = MSCPD_TRANSFER_BAD_STATE;
        uint32_t connection_generation;
        bool duplicate = false;

        if (active_peer->ppd_opened && receive_connection_generation(active_peer,
                ppc.payload, &connection_generation)) {
            status = mscpd_transfer_receive_segment(active_peer->transfer,
                connection_generation, ppc.opcode, ppc.payload, runtime->now_ms,
                &duplicate, &completion);
        }
        if (status != MSCPD_TRANSFER_OK) {
            /* A read-only controller can request host data for a compare read.
             * Keep ignoring unsolicited returns when no receive matches. */
            if (status == MSCPD_TRANSFER_BAD_STATE && !runtime->options.mscp_writable
                && !runtime->options.tmscp_writable) {
                ignore_application_packet(active_peer, ppc.opcode);
            } else {
                request_peer_channel_close(active_peer);
            }
            return;
        }
        if (ppc.opcode == MSCPD_PPC_RET_DAT_LP && !duplicate) {
            struct active_read *read = read_from_transfer(active_peer,
                completion.transfer);

            if (active_peer->dup.transfer_started && active_peer->dup.receiving
                && active_peer->dup.transfer.slot == completion.transfer.slot
                && active_peer->dup.transfer.generation
                    == completion.transfer.generation) {
                finish_dup_transfer(active_peer,
                    completion.status == MSCPD_TRANSFER_COMPLETE
                        && completion.transferred
                            == active_peer->dup.receive_size);
                return;
            }
            if (read != NULL && (read->receiving || read->fetching)) {
                finish_transfer(runtime, read,
                    completion.status == MSCPD_TRANSFER_COMPLETE
                        && completion.transferred == read->length);
                return;
            }
            {
                struct active_tape_io *io = tape_io_from_transfer(active_peer,
                    completion.transfer);

                if (io != NULL && io->receiving) {
                    finish_tape_transfer(runtime, io,
                        completion.status == MSCPD_TRANSFER_COMPLETE
                            && completion.transferred == io->length);
                    return;
                }
                request_peer_channel_close(active_peer);
                return;
            }
        }
        return;
    }
    if (ppc.opcode != MSCPD_PPC_SNT_DG) {
        ignore_application_packet(active_peer, ppc.opcode);
        return;
    }
    if (ppc.payload.size == 4U) {
        if (mscpd_ppd_decode_ack(ppc.payload, &error) != MSCPD_WIRE_OK) {
            request_peer_channel_close(active_peer);
            return;
        }
        active_peer->ppd_ack_received = true;
        FRAME_TRACE("time_ms=%" PRIu64 " layer=ppd action=receive type=ACK\n",
            runtime->now_ms);
    } else {
        struct mscpd_ppd_start value;

        if (mscpd_ppd_decode_start(ppc.payload, &value, &error) != MSCPD_WIRE_OK
            || !ppd_identity_accept(active_peer, &value)) {
            request_peer_channel_close(active_peer);
            return;
        }
        remember_node_name(active_peer, value.node_name);
        if (value.type == MSCPD_PPD_START) {
            active_peer->ppd_start_received = true;
            FRAME_TRACE("time_ms=%" PRIu64
                " layer=ppd action=receive type=START\n", runtime->now_ms);
            if (!send_ppd(active_peer, MSCPD_PPD_STACK)) {
                runtime->failed = true;
            }
        } else {
            active_peer->ppd_stack_received = true;
            FRAME_TRACE("time_ms=%" PRIu64
                " layer=ppd action=receive type=STACK\n", runtime->now_ms);
            if (!send_ppd(active_peer, MSCPD_PPD_ACK)) {
                runtime->failed = true;
            }
        }
    }
    update_ppd_open(active_peer);
}

static void process_action(void *context, const struct mscpd_nisca_action *action)
{
    struct active_peer *active_peer = context;
    struct active_runtime *runtime = active_peer->runtime;

#ifdef MSCPD_FRAME_TRACE
    (void)printf("time_ms=%" PRIu64 " layer=nisca peer=%zu"
        " channel_generation=%" PRIu32
        " vc_generation=%" PRIu32 " action=%s",
        runtime->now_ms, active_peer->index, action->channel_generation,
        action->vc_generation,
        mscpd_nisca_action_name(action->type));
    if (action->type == MSCPD_NISCA_ACTION_DROP
        || action->type == MSCPD_NISCA_ACTION_CHANNEL_CLOSED) {
        (void)printf(" reason=%s", mscpd_nisca_drop_reason_name(action->reason));
    }
    if (action->type == MSCPD_NISCA_ACTION_SEND_CC) {
        (void)printf(" type=%s", mscpd_cc_type_name(action->cc_type));
    }
    (void)printf("\n");
#else
    if (action->type == MSCPD_NISCA_ACTION_CHANNEL_CLOSED) {
        (void)printf("time_ms=%" PRIu64 " layer=nisca peer=%zu"
            " action=CHANNEL_CLOSED reason=%s\n",
            runtime->now_ms, active_peer->index,
            mscpd_nisca_drop_reason_name(action->reason));
    }
#endif
    if (action->type == MSCPD_NISCA_ACTION_SEND_CC) {
        if (!send_cc(active_peer, action->cc_type, false)) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_NISCA_ACTION_CHANNEL_OPENED) {
        active_peer->channel_close_requested = false;
        active_peer->channel_opened = true;
        active_peer->vc_generation = action->vc_generation;
        if (active_peer->scs_identity_known && !attach_mscp_host(active_peer)) {
            runtime->failed = true;
            return;
        }
        if ((runtime->options.scs_probe || runtime->options.mscp_enabled
                || runtime->options.tmscp_enabled)
            && !send_ppd(active_peer, MSCPD_PPD_START)) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_NISCA_ACTION_SEND_ACK) {
        if (!send_tr(active_peer, (struct mscpd_span){NULL, 0U},
            ACTIVE_TR_ACK_EXT, action->sequence, 0U,
            mscpd_nisca_peer_receive_last_accepted(active_peer->peer), FRAME_LABEL("ACK"))) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_NISCA_ACTION_TRANSMIT_ACKED) {
        if (data_transfer_enabled(runtime)) {
            process_transfer_ack(active_peer, action->sequence);
            drain_disk_output(active_peer);
        }
    } else if (action->type == MSCPD_NISCA_ACTION_DELIVER_PPC) {
        process_ppc(active_peer, action->bytes);
    } else if (action->type == MSCPD_NISCA_ACTION_RETRANSMIT) {
        struct mscpd_nisca_envelope envelope;
        struct mscpd_nisca_tr15 tr;
        struct mscpd_wire_error error;

        /* A retransmission preserves SEQ/PPC, refreshes ACK, and sets
         * RSVP|REXMT|ACK. The frame is already cached and its SCS credit was charged. */
        if (mscpd_nisca_decode_envelope(action->bytes, &envelope, &error)
                != MSCPD_WIRE_OK
            || envelope.body_kind != MSCPD_NISCA_BODY_TR
            || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK
            || tr.message_sequence != action->sequence
            || !send_tr(active_peer, tr.ppc,
                (uint8_t)(tr.flags | ACTIVE_TR_RETRANSMIT_FLAGS),
                mscpd_nisca_peer_receive_acknowledgement(active_peer->peer),
                action->sequence,
                mscpd_nisca_peer_receive_last_accepted(active_peer->peer),
                FRAME_LABEL("RETRANSMIT"))) {
            runtime->failed = true;
        }
    } else if (action->type == MSCPD_NISCA_ACTION_CHANNEL_CLOSED) {
        active_peer->channel_close_requested = false;
        active_peer->service_discovery_pending = 0U;
        active_peer->service_discovery_deadline_ms = 0U;
        if (runtime->options.scs_probe || runtime->options.mscp_enabled
            || runtime->options.tmscp_enabled) {
            mscpd_scs_session_channel_closed(active_peer->scs,
                active_peer->vc_generation, process_scs_action, active_peer);
        }
        active_peer->channel_opened = false;
        active_peer->negotiating_incarnation = 0U;
        active_peer->ppd_start_received = false;
        active_peer->ppd_stack_received = false;
        active_peer->ppd_ack_received = false;
        active_peer->ppd_opened = false;
        active_peer->current_mscp_connection_valid = false;
        active_peer->current_tmscp_connection_valid = false;
        if (!runtime->shutting_down && !peer_failures_are_local(runtime)) {
            runtime->failed = true;
        }
    }
}

static bool initialise_transport(
    struct active_peer *active_peer,
    const uint8_t remote_ethernet[6],
    const uint8_t remote_system_id[6]
)
{
    struct active_runtime *runtime = active_peer->runtime;
    uint8_t random[8];
    uint16_t channel_sequence;

    if (!random_bytes(random, sizeof(random))) {
        (void)fprintf(stderr, "Random source unavailable\n");
        return false;
    }
    channel_sequence = (uint16_t)((uint16_t)random[0]
        | (uint16_t)((uint16_t)random[1] << 8U));
    if (channel_sequence == 0U) {
        channel_sequence = 1U;
    }
    memset(&active_peer->transport_config, 0,
        sizeof(active_peer->transport_config));
    active_peer->transport_config.group = runtime->options.group;
    memcpy(active_peer->transport_config.local_ethernet,
        runtime->options.local_ethernet, 6U);
    memcpy(active_peer->transport_config.remote_ethernet,
        remote_ethernet, 6U);
    memcpy(active_peer->transport_config.local_system_id,
        runtime->options.local_system_id, 6U);
    memcpy(active_peer->transport_config.remote_system_id,
        remote_system_id, 6U);
    active_peer->transport_config.authorization_required = true;
    memcpy(active_peer->transport_config.authorization,
        runtime->authorization, 8U);
    active_peer->transport_config.local_channel_sequence = channel_sequence;
    active_peer->transport_config.initial_transmit_sequence =
        1U;
    active_peer->transport_config.initial_receive_sequence = 1U;
    active_peer->transport_config.receive_cache = 31U;
    active_peer->transport_config.transmit_cache = 31U;
    active_peer->transport_config.maximum_retransmits = 30U;
    active_peer->transport_config.hello_delay_ms =
        ((uint32_t)random[6] | (uint32_t)random[7] << 8U) % 1000U + 1U;
    active_peer->transport_config.handshake_timeout_ms = 5000U;
    active_peer->transport_config.listen_timeout_ms = 8000U;
    active_peer->transport_config.delayed_ack_ms = 100U;
    active_peer->transport_config.retransmit_initial_ms = 2000U;
    active_peer->transport_config.retransmit_maximum_ms = 3000U;
    active_peer->transport_config.maximum_frame_bytes = ACTIVE_FRAME_BYTES;
    /* All paths advertise the same SCS system incarnation, including paths
     * created by a later discovery or reconnect. */
    if (runtime->ppd_incarnation == 0U) {
        (void)mscpd_wire_read_le64((struct mscpd_span){random, sizeof(random)},
            0U, &runtime->ppd_incarnation);
        if (runtime->ppd_incarnation == 0U) {
            runtime->ppd_incarnation = 1U;
        }
    }
    memset(random, 0, sizeof(random));
    if (!mscpd_nisca_config_valid(&active_peer->transport_config)) {
        (void)fprintf(stderr, "Generated transport configuration invalid\n");
        return false;
    }
    if (mscpd_nisca_peer_create(&active_peer->transport_config,
        &active_peer->peer)
        != MSCPD_NISCA_OK) {
        (void)fprintf(stderr, "Transport peer allocation failed\n");
        return false;
    }
    return true;
}

static struct mscpd_transfer_config active_transfer_config(const struct active_options *options)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    if (options->mscp_enabled || options->tmscp_enabled) {
        /* Reserve the advertised storage windows and one transfer for DUP. */
        const uint8_t slots = (uint8_t)((options->mscp_enabled ? MSCPD_MSCP_TARGET_MAX_COMMANDS : 0U)
            + (options->tmscp_enabled ? MSCPD_TMSCP_TARGET_MAX_COMMANDS : 0U)
            + (options->console_enabled ? 1U : 0U));
        _Static_assert(MSCPD_MSCP_TARGET_MAX_COMMANDS + MSCPD_TMSCP_TARGET_MAX_COMMANDS
            + 1U <= MSCPD_TRANSFER_HARD_MAX, "mixed service transfers must fit");
        config.maximum_transfers = slots;
        config.maximum_buffers = slots;
        config.maximum_total_buffer_bytes = slots * config.maximum_transfer_bytes;
    }
    return config;
}

static bool initialise_transfer_runtime(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        struct mscpd_transfer_config config = active_transfer_config(&runtime->options);

        if (mscpd_transfer_engine_create(&config,
            &runtime->peers[index].transfer) != MSCPD_TRANSFER_OK) {
            return false;
        }
    }
    return true;
}

static void destroy_transfer_runtime(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        mscpd_transfer_engine_destroy(runtime->peers[index].transfer);
        runtime->peers[index].transfer = NULL;
    }
}

static void destroy_mscp_runtime(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->unit_count; ++index) {
        struct active_unit *unit = &runtime->units[index];

        if (unit->worker != NULL) {
            struct mscpd_storage_completion completion;
            enum mscpd_storage_worker_status status;
            int saved_error = 0;

            status = mscpd_storage_worker_stop(unit->worker, &saved_error);
            if (status == MSCPD_STORAGE_WORKER_OK) {
                do {
                    status = mscpd_storage_worker_take_completion(
                        unit->worker, &completion);
                } while (status == MSCPD_STORAGE_WORKER_OK);
            }
            if (status != MSCPD_STORAGE_WORKER_STOPPED
                || mscpd_storage_worker_destroy(&unit->worker)
                    != MSCPD_STORAGE_WORKER_OK) {
                (void)fprintf(stderr,
                    "Unit %u worker cleanup failed: %d\n",
                    (unsigned int)unit->unit_number, saved_error);
                runtime->failed = true;
            }
        }
    }
    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        if (runtime->reads[index].used) {
            release_read(runtime, &runtime->reads[index]);
        }
    }
    mscpd_mscp_target_destroy(runtime->mscp);
    runtime->mscp = NULL;
    for (index = 0U; index < runtime->unit_count; ++index) {
        if (runtime->units[index].storage != NULL
            && runtime->units[index].worker == NULL) {
            (void)mscpd_storage_close(&runtime->units[index].storage);
        }
    }
    runtime->unit_count = 0U;
}

static struct mscpd_scs_session_config active_scs_config(
    const struct active_options *options
)
{
    struct mscpd_scs_session_config config =
        mscpd_scs_target_ro_config(options->local_scs_system_id);

    if (opens_remote_service(options)) {
        config.allow_outbound = true;
        config.disk_enabled = false;
    }
    config.disk.initial_credit = disk_connection_credits(options);
    if (config.maximum_credit < config.disk.initial_credit) {
        config.maximum_credit = config.disk.initial_credit;
    }
    if (options->console_enabled) {
        (void)mscpd_scs_session_config_enable_dup(&config);
    }
    return config;
}

static bool initialise_mscp_runtime(struct active_runtime *runtime)
{
    struct mscpd_mscp_target_config target_config = runtime->options.hsc50
        ? mscpd_mscp_target_config_hsc50(runtime->options.local_scs_system_id,
            runtime->options.allocation_class)
        : mscpd_mscp_target_config_init(runtime->options.local_scs_system_id,
            runtime->options.allocation_class);
    char media[MSCPD_MSCP_TARGET_MAX_UNITS][8];
    int saved_error = 0;

    for (size_t index = 0U; index < runtime->options.unit_count; ++index) {
        const struct active_unit_option *option = &runtime->options.units[index];
        struct active_unit *unit = &runtime->units[index];
        const struct mscpd_storage_config config = {
            .type = option->backend_type,
            .path = option->path,
            .mode = option->writable ? MSCPD_STORAGE_READ_WRITE
                : MSCPD_STORAGE_READ_ONLY,
            .block_size = MSCPD_STORAGE_BLOCK_SIZE
        };
        struct mscpd_storage_result result = mscpd_storage_open_config(
            &config, &unit->storage);

        if (result.status != MSCPD_STORAGE_OK) {
            (void)fprintf(stderr, "Unit %u backend rejected: %s\n",
                (unsigned int)option->unit_number,
                mscpd_storage_status_name(result.status));
            destroy_mscp_runtime(runtime);
            return false;
        }
        runtime->unit_count = index + 1U;
        unit->unit_number = option->unit_number;
        unit->writable = option->writable;
        if (mscpd_storage_info(unit->storage, &unit->info).status != MSCPD_STORAGE_OK) {
            (void)fprintf(stderr, "Unit %u storage inspection failed\n",
                (unsigned int)unit->unit_number);
            destroy_mscp_runtime(runtime);
            return false;
        }
        const struct mscpd_drive_profile *drive =
            resolve_drive_profile(option, unit->info.block_count);

        if (drive == NULL) {
            memcpy(media[index], "DUX00", sizeof("DUX00"));
        } else {
            mscpd_dup_media_name(drive->media_identifier, media[index]);
        }
        if (!mscpd_mscp_target_config_add_profiled_unit(&target_config,
                unit->unit_number, unit->info.maximum_lbn, unit->writable,
                unit->info.media_type == MSCPD_STORAGE_MEDIA_REMOVABLE,
                drive)) {
            (void)fprintf(stderr, "Unit %u configuration rejected\n",
                (unsigned int)unit->unit_number);
            destroy_mscp_runtime(runtime);
            return false;
        }
        for (size_t previous = 0U; previous < index; ++previous) {
            if (mscpd_storage_same_identity(
                    &runtime->units[previous].info, &unit->info)) {
                (void)fprintf(stderr, "Unit %u duplicates another backend\n",
                    (unsigned int)unit->unit_number);
                destroy_mscp_runtime(runtime);
                return false;
            }
        }
    }
    target_config.maximum_hosts = (uint8_t)runtime->peer_limit;
    target_config.credits_per_host = disk_connection_credits(&runtime->options);
    if (mscpd_mscp_target_create(&target_config, &runtime->mscp)
        != MSCPD_MSCP_TARGET_OK) {
        destroy_mscp_runtime(runtime);
        return false;
    }
    for (size_t index = 0U; index < runtime->peer_count; ++index) {
        if (!attach_mscp_host(&runtime->peers[index])) {
            (void)fprintf(stderr, "MSCP peer initialization rejected\n");
            destroy_mscp_runtime(runtime);
            return false;
        }
    }
    for (size_t index = 0U; index < runtime->unit_count; ++index) {
        struct active_unit *unit = &runtime->units[index];

        if (unit->info.block_count == 0U
            && !mscpd_mscp_target_set_removable_media(runtime->mscp,
                mscpd_mscp_target_wire_unit(runtime->mscp, unit->unit_number), 0U)) {
            (void)fprintf(stderr, "Unit %u rejects an empty drive\n",
                (unsigned int)unit->unit_number);
            destroy_mscp_runtime(runtime);
            return false;
        }
        if (mscpd_storage_worker_start(unit->storage,
                MSCPD_STORAGE_WORKER_MAX_JOBS, &unit->worker,
                &saved_error) != MSCPD_STORAGE_WORKER_OK) {
            (void)fprintf(stderr,
                "Unit %u worker initialization rejected: %d\n",
                (unsigned int)unit->unit_number, saved_error);
            destroy_mscp_runtime(runtime);
            return false;
        }
    }
    for (size_t index = 0U; index < runtime->unit_count; ++index) {
        const struct active_unit *unit = &runtime->units[index];

        (void)printf("layer=storage backend=%s media_type=%s mode=%s"
            " action=open blocks=%" PRIu64
            " maximum_lbn=%" PRIu32 " unit=$%u$DUA%u media=%s"
            " capabilities=0x%08" PRIx32
            " lane=per-backend queue_capacity=%u\n",
            mscpd_storage_backend_type_name(unit->info.type),
            mscpd_storage_media_type_name(unit->info.media_type),
            unit->writable ? "write-sync" : "read-only",
            unit->info.block_count, unit->info.maximum_lbn,
            (unsigned int)runtime->options.allocation_class,
            (unsigned int)unit->unit_number, media[index],
            unit->info.capabilities,
            (unsigned int)MSCPD_STORAGE_WORKER_MAX_JOBS);
    }
    return true;
}

static void destroy_tmscp_runtime(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->tape_count; ++index) {
        struct active_tape_unit *unit = &runtime->tapes[index];

        if (unit->worker != NULL) {
            struct mscpd_tape_completion completion;
            enum mscpd_tape_worker_status status;
            int saved_error = 0;

            status = mscpd_tape_worker_stop(unit->worker, &saved_error);
            if (status == MSCPD_TAPE_WORKER_OK) {
                do {
                    status = mscpd_tape_worker_take_completion(
                        unit->worker, &completion);
                } while (status == MSCPD_TAPE_WORKER_OK);
            }
            if (status != MSCPD_TAPE_WORKER_STOPPED
                || mscpd_tape_worker_destroy(&unit->worker)
                    != MSCPD_TAPE_WORKER_OK) {
                (void)fprintf(stderr,
                    "Tape unit %u worker cleanup failed: %d\n",
                    (unsigned int)unit->unit_number, saved_error);
                runtime->failed = true;
            }
        }
    }
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        if (runtime->tape_ios[index].used) {
            release_tape_io(runtime, &runtime->tape_ios[index]);
        }
    }
    mscpd_tmscp_target_destroy(runtime->tmscp);
    runtime->tmscp = NULL;
    for (index = 0U; index < runtime->tape_count; ++index) {
        if (runtime->tapes[index].tape != NULL
            && mscpd_tape_close(&runtime->tapes[index].tape).status
                != MSCPD_TAPE_OK) {
            runtime->failed = true;
        }
    }
    runtime->tape_count = 0U;
}

static bool initialise_tmscp_runtime(struct active_runtime *runtime)
{
    struct mscpd_tmscp_target_config target_config =
        mscpd_tmscp_target_config_init(runtime->options.local_scs_system_id,
            runtime->options.allocation_class);
    size_t index;
    int saved_error = 0;

    for (index = 0U; index < runtime->options.tape_count; ++index) {
        const struct active_tape_option *option = &runtime->options.tapes[index];
        struct active_tape_unit *unit = &runtime->tapes[index];
        const struct mscpd_tape_config config = {
            .path = option->path,
            .mode = option->writable
                ? MSCPD_TAPE_READ_WRITE : MSCPD_TAPE_READ_ONLY
        };
        struct mscpd_tape_result result = mscpd_tape_open(&config, &unit->tape);

        if (result.status != MSCPD_TAPE_OK) {
            (void)fprintf(stderr, "Tape unit %u backend rejected: %s\n",
                (unsigned int)option->unit_number,
                mscpd_tape_status_name(result.status));
            destroy_tmscp_runtime(runtime);
            return false;
        }
        runtime->tape_count = index + 1U;
        unit->unit_number = option->unit_number;
        unit->writable = option->writable;
        result = mscpd_tape_probe(unit->tape, &unit->info);
        if ((result.status != MSCPD_TAPE_OK
                && result.status != MSCPD_TAPE_NO_MEDIA)
            || !mscpd_tmscp_target_config_add_unit(&target_config,
                unit->unit_number, unit->writable,
                result.status == MSCPD_TAPE_OK && unit->info.media_present,
                unit->info.write_protected)) {
            (void)fprintf(stderr, "Tape unit %u configuration rejected: %s\n",
                (unsigned int)unit->unit_number,
                mscpd_tape_status_name(result.status));
            destroy_tmscp_runtime(runtime);
            return false;
        }
        for (size_t previous = 0U; previous < index; ++previous) {
            if (runtime->tapes[previous].info.device == unit->info.device) {
                (void)fprintf(stderr,
                    "Tape unit %u duplicates another backend\n",
                    (unsigned int)unit->unit_number);
                destroy_tmscp_runtime(runtime);
                return false;
            }
        }
    }
    if (mscpd_tmscp_target_create(&target_config, &runtime->tmscp)
        != MSCPD_TMSCP_TARGET_OK) {
        destroy_tmscp_runtime(runtime);
        return false;
    }
    for (index = 0U; index < runtime->tape_count; ++index) {
        struct active_tape_unit *unit = &runtime->tapes[index];

        if (mscpd_tape_worker_start(unit->tape,
            MSCPD_TAPE_WORKER_MAX_JOBS, &unit->worker, &saved_error)
            != MSCPD_TAPE_WORKER_OK) {
            (void)fprintf(stderr,
                "Tape unit %u worker initialization rejected: %d\n",
                (unsigned int)unit->unit_number, saved_error);
            destroy_tmscp_runtime(runtime);
            return false;
        }
    }
    for (index = 0U; index < runtime->tape_count; ++index) {
        const struct active_tape_unit *unit = &runtime->tapes[index];

        (void)printf("layer=tape backend=tape-device mode=%s action=open"
            " unit=$%u$MUA%u media_present=%u write_protected=%u"
            " device=%" PRIu64 " lane=per-backend queue_capacity=%u\n",
            unit->writable ? "read-write" : "read-only",
            (unsigned int)runtime->options.allocation_class,
            (unsigned int)unit->unit_number,
            unit->info.media_present ? 1U : 0U,
            unit->info.write_protected ? 1U : 0U,
            unit->info.device,
            (unsigned int)MSCPD_TAPE_WORKER_MAX_JOBS);
    }
    return true;
}

static void system_id_bytes(uint32_t low, uint16_t high, uint8_t output[6])
{
    output[0] = (uint8_t)low;
    output[1] = (uint8_t)(low >> 8U);
    output[2] = (uint8_t)(low >> 16U);
    output[3] = (uint8_t)(low >> 24U);
    output[4] = (uint8_t)high;
    output[5] = (uint8_t)(high >> 8U);
}

static bool address_is_zero(const uint8_t value[6])
{
    static const uint8_t zero[6];

    return memcmp(value, zero, sizeof(zero)) == 0;
}

static bool discovery_destination_valid(
    const struct active_runtime *runtime,
    const struct mscpd_nisca_envelope *envelope
)
{
    uint8_t group_address[6];
    uint8_t destination_system[6];

    system_id_bytes(envelope->dx.destination_low,
        envelope->dx.destination_high, destination_system);
    mscpd_nisca_group_address(runtime->options.group, group_address);
    return (memcmp(envelope->destination_mac, group_address, 6U) == 0
            && memcmp(destination_system, group_address, 6U) == 0)
        || (memcmp(envelope->destination_mac,
                runtime->options.local_ethernet, 6U) == 0
            && memcmp(destination_system,
                runtime->options.local_system_id, 6U) == 0);
}

static struct active_peer *discover_peer(
    struct active_runtime *runtime,
    const struct mscpd_nisca_envelope *envelope
)
{
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_transfer_config transfer_config;
    struct active_peer *active_peer;
    uint8_t remote_system_id[6];
    size_t index;

    if (!runtime->options.discover_peers
        || envelope->dx.group != runtime->options.group
        || envelope->body_kind != MSCPD_NISCA_BODY_CC
        || !discovery_destination_valid(runtime, envelope)
        || address_is_zero(envelope->source_mac)
        || (envelope->source_mac[0] & UINT8_C(1)) != 0U
        || memcmp(envelope->source_mac, runtime->options.local_ethernet, 6U) == 0
        || mscpd_nisca_decode_cc15(envelope->body, &cc, &error) != MSCPD_WIRE_OK
        || (cc.type != MSCPD_CC_HELLO && cc.type != MSCPD_CC_START)
        || cc.major != 1U || (cc.minor != 5U && cc.minor != 6U)
        || cc.eco != 0U) {
        return NULL;
    }
    system_id_bytes(envelope->dx.source_low, envelope->dx.source_high,
        remote_system_id);
    if (address_is_zero(remote_system_id)
        || memcmp(remote_system_id, runtime->options.local_system_id, 6U) == 0
        || runtime->peer_count >= runtime->peer_limit) {
        return NULL;
    }
    for (index = 0U; index < runtime->peer_count; ++index) {
        const struct active_peer *other = &runtime->peers[index];

        if (memcmp(other->transport_config.remote_ethernet,
                envelope->source_mac, 6U) == 0
            || memcmp(other->transport_config.remote_system_id,
                remote_system_id, 6U) == 0) {
            return NULL;
        }
    }
    if (mscpd_packet_allow_remote(runtime->packet, envelope->source_mac)
        != MSCPD_PACKET_OK) {
        return NULL;
    }
    active_peer = &runtime->peers[runtime->peer_count];
    memset(active_peer, 0, sizeof(*active_peer));
    active_peer->runtime = runtime;
    active_peer->index = runtime->peer_count;
    active_peer->used = true;
    if (!initialise_transport(active_peer, envelope->source_mac,
            remote_system_id)) {
        active_peer->used = false;
        runtime->failed = true;
        return NULL;
    }
    scs_config = active_scs_config(&runtime->options);
    if (!runtime->options.mscp_enabled
        && (runtime->options.tmscp_probe || runtime->options.tmscp_enabled)
        && !mscpd_scs_session_config_disable_disk(&scs_config)) {
        mscpd_nisca_peer_destroy(active_peer->peer);
        active_peer->peer = NULL;
        active_peer->used = false;
        runtime->failed = true;
        return NULL;
    }
    if ((runtime->options.tmscp_probe || runtime->options.tmscp_enabled)
        && !mscpd_scs_session_config_enable_tape(&scs_config)) {
        mscpd_nisca_peer_destroy(active_peer->peer);
        active_peer->peer = NULL;
        active_peer->used = false;
        runtime->failed = true;
        return NULL;
    }
    if ((runtime->options.cluster_probe == CLUSTER_JOIN && !enable_member_listener(&scs_config, active_peer))
        || mscpd_scs_session_create(&scs_config, &active_peer->scs) != MSCPD_SCS_SESSION_OK) {
        mscpd_nisca_peer_destroy(active_peer->peer);
        active_peer->peer = NULL;
        active_peer->used = false;
        runtime->failed = true;
        return NULL;
    }
    transfer_config = active_transfer_config(&runtime->options);
    if ((runtime->options.mscp_enabled || runtime->options.tmscp_enabled)
        && mscpd_transfer_engine_create(&transfer_config,
            &active_peer->transfer) != MSCPD_TRANSFER_OK) {
        mscpd_scs_session_destroy(active_peer->scs);
        active_peer->scs = NULL;
        mscpd_nisca_peer_destroy(active_peer->peer);
        active_peer->peer = NULL;
        active_peer->used = false;
        runtime->failed = true;
        return NULL;
    }
    ++runtime->peer_count;
    (void)printf("time_ms=%" PRIu64
        " layer=nisca action=peer_discovered peer=%zu active_peers=%zu"
        " peer_limit=%zu\n",
        runtime->now_ms, active_peer->index, runtime->peer_count,
        runtime->peer_limit);
    return active_peer;
}

static bool dynamic_link_update_allowed(
    const struct active_runtime *runtime,
    const struct active_peer *active_peer,
    const struct mscpd_nisca_envelope *envelope
)
{
    struct mscpd_nisca_cc15 cc;
    struct mscpd_wire_error error;

    if (!runtime->options.discover_peers
        || envelope->body_kind != MSCPD_NISCA_BODY_CC
        || !discovery_destination_valid(runtime, envelope)
        || address_is_zero(envelope->source_mac)
        || (envelope->source_mac[0] & UINT8_C(1)) != 0U
        || memcmp(envelope->source_mac, runtime->options.local_ethernet, 6U) == 0
        || mscpd_nisca_decode_cc15(envelope->body, &cc, &error) != MSCPD_WIRE_OK
        || cc.major != 1U || (cc.minor != 5U && cc.minor != 6U)
        || cc.eco != 0U) {
        return false;
    }
    if (cc.type == MSCPD_CC_HELLO) {
        /* OpenVMS may begin boot with the adapter's hardware address and then
         * switch the Ethernet source to its NI address. Its HELLO retains the
         * hardware address in LAN_ADDRESS, linking the two L2 locators to the
         * already discovered DX system identity. */
        return memcmp(cc.lan_address,
            active_peer->transport_config.remote_ethernet, 6U) == 0;
    }
    return (cc.type == MSCPD_CC_START || cc.type == MSCPD_CC_VERF)
        && (cc.flags & MSCPD_NISCA_CC_FLAG_AUTHORIZE) != 0U
        && memcmp(cc.authorization, runtime->authorization,
            sizeof(runtime->authorization)) == 0;
}

static bool update_dynamic_link_address(
    struct active_runtime *runtime,
    struct active_peer *active_peer,
    const struct mscpd_nisca_envelope *envelope
)
{
    uint8_t previous[6];
    bool restart_channel;
    size_t index;

    if (memcmp(envelope->source_mac,
            active_peer->transport_config.remote_ethernet, 6U) == 0) {
        return true;
    }
    if (!dynamic_link_update_allowed(runtime, active_peer, envelope)) {
        return false;
    }
    for (index = 0U; index < runtime->peer_count; ++index) {
        if (&runtime->peers[index] != active_peer
            && memcmp(runtime->peers[index].transport_config.remote_ethernet,
                envelope->source_mac, 6U) == 0) {
            return false;
        }
    }
    memcpy(previous, active_peer->transport_config.remote_ethernet,
        sizeof(previous));
    restart_channel = mscpd_nisca_peer_channel_state(active_peer->peer)
        != MSCPD_NISCA_CHANNEL_CLOSED;
    if (mscpd_packet_rebind_remote(runtime->packet, previous,
            envelope->source_mac) != MSCPD_PACKET_OK) {
        return false;
    }
    if (!mscpd_nisca_peer_rebind_remote_ethernet(active_peer->peer,
            envelope->source_mac)) {
        (void)mscpd_packet_rebind_remote(runtime->packet,
            envelope->source_mac, previous);
        return false;
    }
    memcpy(active_peer->transport_config.remote_ethernet,
        envelope->source_mac, 6U);
    ++active_peer->link_address_updates;
    if (restart_channel) {
        ++active_peer->link_address_restarts;
        if (mscpd_nisca_peer_close(active_peer->peer,
                process_action, active_peer) != MSCPD_NISCA_OK) {
            runtime->failed = true;
            return false;
        }
    }
    (void)printf("time_ms=%" PRIu64
        " layer=nisca action=link_address_updated peer=%zu count=%" PRIu64
        " channel_restarted=%u restart_count=%" PRIu64 "\n",
        runtime->now_ms, active_peer->index,
        active_peer->link_address_updates, restart_channel ? 1U : 0U,
        active_peer->link_address_restarts);
    return true;
}

static struct active_peer *route_frame(
    struct active_runtime *runtime,
    struct mscpd_span frame
)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_wire_error error;
    size_t index;

    if (mscpd_nisca_decode_envelope(frame, &envelope, &error) == MSCPD_WIRE_OK) {
        for (index = 0U; index < runtime->peer_count; ++index) {
            const uint8_t *system_id =
                runtime->peers[index].transport_config.remote_system_id;

            if (envelope.dx.source_low == id_low(system_id)
                && envelope.dx.source_high == id_high(system_id)) {
                (void)update_dynamic_link_address(runtime,
                    &runtime->peers[index], &envelope);
                return &runtime->peers[index];
            }
        }
        if (runtime->options.discover_peers) {
            return discover_peer(runtime, &envelope);
        }
    }
    /* A malformed frame is still routed to a known MAC so its transport
     * context records the exact drop reason. A malformed frame from an
     * unknown source never creates a dynamic peer slot. */
    if (frame.data != NULL && frame.size >= MSCPD_ETHERNET_HEADER_SIZE) {
        for (index = 0U; index < runtime->peer_count; ++index) {
            if (memcmp(frame.data + 6U,
                runtime->peers[index].transport_config.remote_ethernet,
                6U) == 0) {
                return &runtime->peers[index];
            }
        }
    }
    return NULL;
}

static bool peer_transport_busy(const struct active_peer *peer)
{
    return peer->waiting_outputs != 0U
        || mscpd_nisca_peer_tx_cached(peer->peer) != 0U
        || (peer->transfer != NULL && mscpd_transfer_active(peer->transfer) != 0U);
}

/* A cancelled request may still own a worker buffer. Shutdown checks all
 * buffers, whereas discovery only waits for the channel being restarted. */
static bool io_buffers_busy(
    const struct active_runtime *runtime,
    const struct active_peer *peer
)
{
    size_t index;

    for (index = 0U; index < ACTIVE_IO_SLOTS; ++index) {
        if (runtime->reads[index].used
            && (peer == NULL || runtime->reads[index].peer == peer)) {
            return true;
        }
    }
    for (index = 0U; index < MSCPD_TMSCP_TARGET_MAX_COMMANDS; ++index) {
        if (runtime->tape_ios[index].used
            && (peer == NULL || runtime->tape_ios[index].peer == peer)) {
            return true;
        }
    }
    return false;
}

static bool peer_busy(const struct active_peer *peer)
{
    const struct active_runtime *runtime = peer->runtime;

    return peer_transport_busy(peer)
        || mscpd_nisca_peer_ack_pending(peer->peer)
        || (peer->dup.connected && peer->dup.server.active
            && peer->dup.server.console.refresh_id != 0U)
        || (peer->mscp_host_attached
            && mscpd_mscp_target_host_busy(runtime->mscp, peer->mscp_host))
        || (runtime->options.tmscp_enabled && peer->scs_identity_known
            && mscpd_tmscp_target_host_busy(runtime->tmscp,
                scs_system_identity(peer->remote_scs_system_id)))
        || io_buffers_busy(runtime, peer);
}

static bool runtime_busy(const struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        if (peer_transport_busy(&runtime->peers[index])) {
            return true;
        }
    }
    for (index = 0U; index < runtime->unit_count; ++index) {
        if (runtime->units[index].refresh_id != 0U) {
            return true;
        }
    }
    if (runtime->options.mscp_enabled
        && mscpd_mscp_target_outstanding(runtime->mscp) != 0U) {
        return true;
    }
    if (runtime->options.tmscp_enabled
        && mscpd_tmscp_target_outstanding(runtime->tmscp) != 0U) {
        return true;
    }
    return io_buffers_busy(runtime, NULL);
}

static bool all_probe_peers_done(const struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        bool done = opens_remote_service(&runtime->options)
            ? runtime->peers[index].outbound_closed : runtime->peers[index].scs_applications != 0U;
        if (!done || mscpd_nisca_peer_tx_cached(runtime->peers[index].peer) != 0U) {
            return false;
        }
    }
    return true;
}

static bool all_channel_peers_done(
    const struct active_runtime *runtime,
    uint64_t elapsed
)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        if (!runtime->peers[index].channel_opened) {
            return elapsed >= runtime->options.duration_ms;
        }
    }
    return true;
}

static bool peer_acceptance_satisfied(
    const struct active_runtime *runtime,
    const struct active_peer *active_peer
)
{
    if (runtime->options.mscp_enabled) {
        return active_peer->ppd_opened
            && active_peer->scs_directory_connections != 0U
            && active_peer->scs_disk_connections != 0U
            && active_peer->mscp_reads_completed != 0U
            && (!runtime->options.mscp_writable
                || active_peer->mscp_writes_completed != 0U)
            && (!runtime->options.tmscp_enabled
                || (active_peer->scs_tape_connections != 0U
                    && active_peer->tmscp_commands != 0U))
            && mscpd_nisca_peer_tx_cached(active_peer->peer) == 0U;
    }
    if (runtime->options.tmscp_enabled) {
        return active_peer->ppd_opened
            && active_peer->scs_directory_connections != 0U
            && active_peer->scs_tape_connections != 0U
            && active_peer->tmscp_commands != 0U
            && mscpd_nisca_peer_tx_cached(active_peer->peer) == 0U;
    }
    if (runtime->options.lock_name != NULL && runtime->lock_phase != LOCK_DONE) {
        return false;
    }
    if (runtime->options.cluster_probe == CLUSTER_JOIN
        && !mscpd_join_recovered(runtime->admission)) {
        return false;
    }
    if (opens_remote_service(&runtime->options)) {
        return active_peer->outbound_closed && mscpd_nisca_peer_tx_cached(active_peer->peer) == 0U;
    }
    if (runtime->options.scs_probe) {
        return active_peer->ppd_opened
            && active_peer->scs_directory_connections != 0U
            && (runtime->options.tmscp_probe
                ? active_peer->scs_tape_connections != 0U
                : active_peer->scs_disk_connections != 0U)
            && active_peer->scs_applications != 0U
            && mscpd_nisca_peer_tx_cached(active_peer->peer) == 0U;
    }
    return active_peer->channel_opened;
}

static void destroy_peer_protocols(struct active_runtime *runtime)
{
    size_t index;

    for (index = 0U; index < runtime->peer_count; ++index) {
        discard_disk_output(&runtime->peers[index]);
        mscpd_cm_stream_clear(&runtime->peers[index].cm_stream);
        mscpd_scs_session_destroy(runtime->peers[index].scs);
        runtime->peers[index].scs = NULL;
        mscpd_nisca_peer_destroy(runtime->peers[index].peer);
        runtime->peers[index].peer = NULL;
    }
}

int main(int argc, char **argv)
{
    struct active_runtime runtime;
    struct mscpd_scs_session_config scs_config;
    struct mscpd_packet_config packet_config;
    struct mscpd_packet_counters packet_counters;
    uint8_t frame[ACTIVE_FRAME_BYTES];
    uint8_t group_address[6];
    uint8_t interface_mac[6];
    uint64_t start_ms = 0U;
    uint64_t next_hello_ms = 0U;
    size_t outstanding_before_cleanup = 0U;
    size_t tape_outstanding_before_cleanup = 0U;
    size_t waiting_disk_outputs = 0U;
    size_t online_hosts_before_cleanup = 0U;
    struct mscpd_shutdown shutdown = {0};
    bool success = false;
    size_t index;

    active_start_seconds = time(NULL);
    memset(&runtime, 0, sizeof(runtime));
    (void)setvbuf(stdout, NULL, _IOLBF, 0U);
    if (!parse_options(argc, argv, &runtime.options)) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (runtime.options.validate_config_only) {
        (void)printf("config_valid=1 peer_mode=%s peers=%zu peer_limit=%zu"
            " disk_units=%zu tape_units=%zu network_opened=0 image_opened=0\n",
            runtime.options.discover_peers ? "cluster" : "static",
            runtime.options.remote_count, runtime.options.maximum_peers,
            runtime.options.unit_count, runtime.options.tape_count);
        return EXIT_SUCCESS;
    }
    if (runtime.options.preflight_config) {
        if (!preflight_runtime_backends(&runtime.options)) {
            return EXIT_FAILURE;
        }
        (void)printf("config_valid=1 files_valid=1 peer_mode=%s peers=%zu"
            " peer_limit=%zu disk_units=%zu tape_units=%zu"
            " network_opened=0 image_checked=1 image_opened=0\n",
            runtime.options.discover_peers ? "cluster" : "static",
            runtime.options.remote_count, runtime.options.maximum_peers,
            runtime.options.unit_count, runtime.options.tape_count);
        return EXIT_SUCCESS;
    }
    runtime.peer_count = runtime.options.remote_count;
    runtime.peer_limit = runtime.options.maximum_peers;
    for (index = 0U; index < runtime.peer_count; ++index) {
        runtime.peers[index].runtime = &runtime;
        runtime.peers[index].index = index;
        runtime.peers[index].used = true;
        memcpy(runtime.peers[index].remote_scs_system_id,
            runtime.options.remote_scs_system_id[index], 6U);
        runtime.peers[index].scs_identity_known = true;
    }
    if (!read_cluster_password(runtime.options.cluster_password_path,
        runtime.authorization)) {
        goto cleanup;
    }
    memset(&packet_config, 0, sizeof(packet_config));
    packet_config.mode = MSCPD_PACKET_ACTIVE;
    packet_config.interface_name = runtime.options.interface_name;
    mscpd_nisca_group_address(runtime.options.group, group_address);
    memcpy(packet_config.multicast_address, group_address, 6U);
    packet_config.dynamic_remote_registration = runtime.options.discover_peers;
    if (!runtime.options.discover_peers) {
        packet_config.allowed_remote_count = runtime.peer_count;
        for (index = 0U; index < runtime.peer_count; ++index) {
            memcpy(packet_config.allowed_remote_addresses[index],
                runtime.options.remote_ethernet[index], 6U);
        }
    }
    packet_config.receive_buffer_bytes = UINT32_C(1024) * UINT32_C(1024);
    packet_config.active_identity_complete = true;
    packet_config.active_confirmed = runtime.options.active_confirmed;
    if (mscpd_packet_open(&packet_config, &runtime.packet) != MSCPD_PACKET_OK) {
        (void)fprintf(stderr, "Failed to open %s for active Ethernet I/O: %s\n",
            runtime.options.interface_name, strerror(errno));
        goto cleanup;
    }
    if (!mscpd_packet_local_address(runtime.packet, interface_mac)
        || !resolve_local_identity(&runtime.options, interface_mac)) {
        (void)fprintf(stderr, "Local interface identity rejected\n");
        goto cleanup;
    }
    scs_config = active_scs_config(&runtime.options);
    if (!runtime.options.mscp_enabled
        && (runtime.options.tmscp_probe || runtime.options.tmscp_enabled)
        && !mscpd_scs_session_config_disable_disk(&scs_config)) {
        (void)fprintf(stderr, "MSCP listener configuration rejected\n");
        goto cleanup;
    }
    if ((runtime.options.tmscp_probe || runtime.options.tmscp_enabled)
        && !mscpd_scs_session_config_enable_tape(&scs_config)) {
        (void)fprintf(stderr, "TMSCP listener configuration rejected\n");
        goto cleanup;
    }
    for (index = 0U; index < runtime.peer_count; ++index) {
        if ((runtime.options.cluster_probe == CLUSTER_JOIN && !enable_member_listener(&scs_config, &runtime.peers[index]))
            || !initialise_transport(&runtime.peers[index],
                runtime.options.remote_ethernet[index],
                runtime.options.remote_system_id[index])
            || ((runtime.options.scs_probe || runtime.options.mscp_enabled
                    || runtime.options.tmscp_enabled)
                && mscpd_scs_session_create(&scs_config,
                    &runtime.peers[index].scs) != MSCPD_SCS_SESSION_OK)) {
            (void)fprintf(stderr, "Peer %zu initialization rejected\n", index);
            goto cleanup;
        }
    }
    if ((runtime.options.mscp_enabled || runtime.options.tmscp_enabled)
        && !initialise_transfer_runtime(&runtime)) {
        (void)fprintf(stderr, "Transfer runtime initialization rejected\n");
        goto cleanup;
    }
    if (runtime.options.mscp_enabled && !initialise_mscp_runtime(&runtime)) {
        goto cleanup;
    }
    if (runtime.options.tmscp_enabled && !initialise_tmscp_runtime(&runtime)) {
        goto cleanup;
    }
    if (!monotonic_ms(&start_ms)) {
        (void)fprintf(stderr, "Monotonic clock unavailable\n");
        goto cleanup;
    }
    runtime.now_ms = start_ms;
    if (runtime.options.cluster_probe >= CLUSTER_PREPARE) {
        if (!absolute_vms_time(&runtime.admission_reference_time)) {
            (void)fprintf(stderr, "Cannot timestamp cluster start\n");
            goto cleanup;
        }
        runtime.admission_start_ms = start_ms;
        runtime.admission = calloc(1U, sizeof(*runtime.admission));
        if (runtime.options.cluster_probe == CLUSTER_JOIN) {
            runtime.addition = calloc(1U, sizeof(*runtime.addition));
        }
        if (runtime.admission == NULL || (runtime.options.cluster_probe == CLUSTER_JOIN && runtime.addition == NULL)) {
            goto cleanup;
        }
    }
    (void)printf("time_ms=%" PRIu64 " layer=packet mode=active action=start"
        " profile=%s node=%s group=%u peer_mode=%s peers=%zu"
        " peer_limit=%zu duration_ms=%" PRIu32
        " run_forever=%u\n",
        start_ms, runtime.options.unix_node ? "unix-x86-64"
            : (runtime.options.hsc50 ? "hsc50" : "cmdnas-hsc"),
        runtime.options.node_name, (unsigned int)runtime.options.group,
        runtime.options.discover_peers ? "cluster" : "static",
        runtime.peer_count, runtime.peer_limit, runtime.options.duration_ms,
        runtime.options.run_forever ? 1U : 0U);
    for (index = 0U; index < runtime.peer_count; ++index) {
        (void)printf("time_ms=%" PRIu64 " layer=nisca action=peer_ready"
            " peer=%zu channel=%u\n", start_ms, index,
            (unsigned int)runtime.peers[index].transport_config
                .local_channel_sequence);
    }
    if (signal(SIGINT, request_stop) == SIG_ERR
        || signal(SIGTERM, request_stop) == SIG_ERR
        || !send_group_hello(&runtime)) {
        runtime.failed = true;
    }
    next_hello_ms = deadline_after_ms(start_ms, UINT32_C(3000));
    while (!runtime.failed) {
        struct pollfd descriptors[ACTIVE_POLL_DESCRIPTORS];
        nfds_t descriptor_count = 1U;
        uint64_t elapsed = runtime.now_ms - start_ms;
        int ready;
        bool packet_pending;

        if (runtime.options.mscp_enabled || runtime.options.tmscp_enabled
            || stop_requested) {
            bool requested = stop_requested
                || (!runtime.options.run_forever
                    && elapsed >= runtime.options.duration_ms);
            bool busy = runtime_busy(&runtime);
            if (stop_requested && runtime.options.cluster_probe == CLUSTER_JOIN && !runtime.options.lock_name) {
                if (!disconnect_members(&runtime)) {
                    runtime.failed = true;
                    break;
                }
                for (size_t i = 0U; i < runtime.peer_count; ++i) {
                    busy |= runtime.peers[i].cluster_link.connected;
                }
            }
            bool was_requested = shutdown.requested;
            enum mscpd_shutdown_action shutdown_action = mscpd_shutdown_step(
                &shutdown, requested, runtime.now_ms, busy);

            if (!was_requested && shutdown.requested) {
                (void)printf("time_ms=%" PRIu64 " layer=shutdown action=drain"
                    " timeout_ms=%" PRIu32 " busy=%u\n", runtime.now_ms,
                    MSCPD_SHUTDOWN_DRAIN_MS, busy ? 1U : 0U);
            }
            if (shutdown_action == MSCPD_SHUTDOWN_TIMEOUT
                || shutdown_action == MSCPD_SHUTDOWN_INVALID) {
                runtime.failed = true;
                break;
            }
            if (shutdown_action == MSCPD_SHUTDOWN_DONE) {
                break;
            }
        } else if (runtime.options.scs_probe) {
            if ((!runtime.options.run_forever && elapsed >= runtime.options.duration_ms)
                || (runtime.peer_count && all_probe_peers_done(&runtime))) {
                break;
            }
        } else if (all_channel_peers_done(&runtime, elapsed)) {
            break;
        }

        descriptors[0].fd = mscpd_packet_fd(runtime.packet);
        descriptors[0].events = POLLIN;
        descriptors[0].revents = 0;
        if (runtime.options.mscp_enabled) {
            for (size_t unit_index = 0U;
                unit_index < runtime.unit_count; ++unit_index) {
                descriptors[descriptor_count].fd =
                    mscpd_storage_worker_notification_fd(
                        runtime.units[unit_index].worker);
                descriptors[descriptor_count].events = POLLIN;
                descriptors[descriptor_count].revents = 0;
                ++descriptor_count;
            }
        }
        if (runtime.options.tmscp_enabled) {
            for (size_t tape_index = 0U;
                tape_index < runtime.tape_count; ++tape_index) {
                descriptors[descriptor_count].fd =
                    mscpd_tape_worker_notification_fd(
                        runtime.tapes[tape_index].worker);
                descriptors[descriptor_count].events = POLLIN;
                descriptors[descriptor_count].revents = 0;
                ++descriptor_count;
            }
        }
        /* Storage and membership are mutually exclusive. Slot one is free
         * on the membership path. Waiting for the caller must not block SCS. */
        bool wait_for_release = (runtime.lock_phase == LOCK_HELD || runtime.lock_phase == LOCK_MASTER_HELD) && runtime.options.release_on_input
            && !runtime.release_deferred && !runtime.reconfig.phase && !pending_removal(&runtime)
            && mscpd_join_recovered(runtime.admission);
        if (wait_for_release) {
            descriptors[descriptor_count++] = (struct pollfd){.fd = STDIN_FILENO, .events = POLLIN};
        }
        packet_pending = mscpd_packet_pending(runtime.packet);
        ready = poll(descriptors, descriptor_count, packet_pending ? 0 : 50);
        if (ready < 0 && errno != EINTR) {
            runtime.failed = true;
        }
        if (ready > 0
            && (descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            runtime.failed = true;
        }
        if (wait_for_release && ready > 0) {
            short events = descriptors[descriptor_count - 1U].revents;
            if ((events & (POLLERR | POLLNVAL)) != 0
                || ((events & (POLLIN | POLLHUP)) != 0 && (!lock_input(&runtime)
                    || (runtime.admission_released && !disconnect_members(&runtime))))) {
                runtime.failed = true;
                break;
            }
        }
        if (!tick_quorum_disk(&runtime)) {
            runtime.failed = true;
            break;
        }
        if (packet_pending || (ready > 0 && (descriptors[0].revents & POLLIN) != 0)) {
            for (size_t received = 0U; received < 64U; ++received) {
                struct mscpd_packet_rx rx;
                enum mscpd_packet_status packet_status = mscpd_packet_receive(
                    runtime.packet, frame, sizeof(frame), &rx);

                if (packet_status == MSCPD_PACKET_AGAIN) {
                    break;
                }
                if (packet_status == MSCPD_PACKET_OK) {
                    struct active_peer *active_peer = route_frame(&runtime,
                        (struct mscpd_span){frame, rx.length});

                    if (active_peer == NULL) {
                        ++runtime.unrouted_frames;
                        continue;
                    }
                    (void)mscpd_nisca_peer_receive_frame(active_peer->peer,
                        (struct mscpd_span){frame, rx.length}, false,
                        runtime.now_ms, process_action, active_peer);
                    if (runtime.failed
                        || !service_peer_channel_close(active_peer)) {
                        break;
                    }
                } else if (packet_status != MSCPD_PACKET_OWN_OUTGOING
                    && packet_status != MSCPD_PACKET_TRUNCATED) {
                    runtime.failed = true;
                    break;
                }
            }
        }
        if (ready > 0 && runtime.options.mscp_enabled) {
            for (size_t unit_index = 0U;
                unit_index < runtime.unit_count; ++unit_index) {
                struct pollfd *descriptor = &descriptors[unit_index + 1U];

                if ((descriptor->revents
                    & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    runtime.failed = true;
                    break;
                }
                if ((descriptor->revents & POLLIN) != 0) {
                    process_storage_completions(&runtime,
                        &runtime.units[unit_index]);
                    if (runtime.failed) {
                        break;
                    }
                }
            }
        }
        if (ready > 0 && runtime.options.tmscp_enabled) {
            size_t descriptor_offset = 1U + runtime.unit_count;

            for (size_t tape_index = 0U;
                tape_index < runtime.tape_count; ++tape_index) {
                struct pollfd *descriptor =
                    &descriptors[descriptor_offset + tape_index];

                if ((descriptor->revents
                    & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    runtime.failed = true;
                    break;
                }
                if ((descriptor->revents & POLLIN) != 0) {
                    process_tape_completions(&runtime,
                        &runtime.tapes[tape_index]);
                    if (runtime.failed) {
                        break;
                    }
                }
            }
        }
        if (runtime.failed || !monotonic_ms(&runtime.now_ms)) {
            runtime.failed = true;
            break;
        }
        for (index = 0U; index < runtime.peer_count; ++index) {
            struct active_peer *active_peer = &runtime.peers[index];
            enum mscpd_nisca_status nisca_status;

            nisca_status = mscpd_nisca_peer_tick(active_peer->peer, runtime.now_ms,
                process_action, active_peer);
            if (nisca_status != MSCPD_NISCA_OK) {
                runtime.failed = true;
                break;
            }
            if ((runtime.options.scs_probe || runtime.options.mscp_enabled
                    || runtime.options.tmscp_enabled)
                && active_peer->ppd_opened && !tick_peer_scs(active_peer)) {
                break;
            }
            if (runtime.options.cluster_probe == CLUSTER_JOIN && !tick_member(active_peer)) {
                runtime.failed = true;
                break;
            }
            if (runtime.options.mscp_enabled || runtime.options.tmscp_enabled) {
                (void)mscpd_transfer_tick(active_peer->transfer, runtime.now_ms,
                    process_transfer_timeout, active_peer);
            }
            if (runtime.failed || !tick_service_discovery(active_peer)) {
                break;
            }
            if (runtime.failed || !service_peer_channel_close(active_peer)) {
                break;
            }
        }
        if (!runtime.failed && runtime.admission_retry_at_ms && runtime.now_ms >= runtime.admission_retry_at_ms
            && !request_admission(&runtime)) {
            runtime.failed = true;
        }
        if (!runtime.failed && runtime.options.mscp_enabled
            && mscpd_mscp_target_outstanding(runtime.mscp) != 0U
            && mscpd_mscp_target_pump(runtime.mscp,
                process_mscp_action, &runtime) != MSCPD_MSCP_TARGET_OK) {
            runtime.failed = true;
        }
        if (runtime.now_ms >= next_hello_ms) {
            if (!send_group_hello(&runtime)) {
                runtime.failed = true;
            }
            next_hello_ms = deadline_after_ms(runtime.now_ms, UINT32_C(3000));
        }
    }

    if (runtime.options.mscp_enabled) {
        outstanding_before_cleanup =
            mscpd_mscp_target_outstanding(runtime.mscp);
        for (index = 0U; index < runtime.peer_count; ++index) {
            waiting_disk_outputs += runtime.peers[index].waiting_outputs;
            if (runtime.peers[index].mscp_host_attached
                && mscpd_mscp_target_host_online(runtime.mscp,
                    runtime.peers[index].mscp_host)) {
                ++online_hosts_before_cleanup;
            }
        }
    }
    if (runtime.options.tmscp_enabled) {
        tape_outstanding_before_cleanup =
            mscpd_tmscp_target_outstanding(runtime.tmscp);
    }
    runtime.shutting_down = true;
    for (index = 0U; index < runtime.peer_count; ++index) {
        struct active_peer *active_peer = &runtime.peers[index];

        if (active_peer->channel_opened) {
            if (runtime.options.scs_probe || runtime.options.mscp_enabled
                || runtime.options.tmscp_enabled) {
                mscpd_scs_session_channel_closed(active_peer->scs,
                    active_peer->vc_generation, process_scs_action, active_peer);
            }
            (void)send_cc(active_peer, MSCPD_CC_BYE, false);
        }
    }
    memset(&packet_counters, 0, sizeof(packet_counters));
    mscpd_packet_get_counters(runtime.packet, &packet_counters);
    (void)printf("time_ms=%" PRIu64 " layer=packet mode=active action=stop"
        " peers=%zu failed=%u received=%" PRIu64 " own_outgoing=%" PRIu64
        " sent=%" PRIu64 " unrouted=%" PRIu64 "\n", runtime.now_ms,
        runtime.peer_count, runtime.failed ? 1U : 0U, packet_counters.received,
        packet_counters.own_outgoing, packet_counters.sent,
        runtime.unrouted_frames);
    success = !runtime.failed && waiting_disk_outputs == 0U && outstanding_before_cleanup == 0U
        && tape_outstanding_before_cleanup == 0U;
    for (index = 0U; index < runtime.peer_count; ++index) {
        struct active_peer *active_peer = &runtime.peers[index];
        struct mscpd_nisca_counters nisca_counters;

        memset(&nisca_counters, 0, sizeof(nisca_counters));
        mscpd_nisca_peer_get_counters(active_peer->peer, &nisca_counters);
        (void)printf("time_ms=%" PRIu64 " layer=peer action=stop peer=%zu"
            " channel_opened=%u ppd_opened=%u sent_cc=%" PRIu64
            " sent_tr=%" PRIu64 " ignored_sysap=%" PRIu64
            " directory_connections=%" PRIu64 " disk_connections=%" PRIu64
            " tape_connections=%" PRIu64
            " applications=%" PRIu64 " commands=%" PRIu64
            " tape_commands=%" PRIu64
            " reads=%" PRIu64 " reads_completed=%" PRIu64
            " writes=%" PRIu64 " writes_completed=%" PRIu64
            " write_refusals=%" PRIu64 " link_address_updates=%" PRIu64
            " link_address_restarts=%" PRIu64
            " service_discovery_restarts=%" PRIu64
            " tx_cached=%zu tx_window=%zu tx_window_max=%zu"
            " tx_window_high=%" PRIu64 " retransmits=%" PRIu64
            " drops=%" PRIu64 "\n",
            runtime.now_ms, index, active_peer->channel_opened ? 1U : 0U,
            active_peer->ppd_opened ? 1U : 0U, active_peer->sent_cc,
            active_peer->sent_tr, active_peer->application_packets_ignored,
            active_peer->scs_directory_connections,
            active_peer->scs_disk_connections,
            active_peer->scs_tape_connections, active_peer->scs_applications,
            active_peer->mscp_commands, active_peer->tmscp_commands,
            active_peer->mscp_reads,
            active_peer->mscp_reads_completed, active_peer->mscp_writes,
            active_peer->mscp_writes_completed,
            active_peer->mscp_write_refusals,
            active_peer->link_address_updates,
            active_peer->link_address_restarts,
            active_peer->service_discovery_restarts,
            mscpd_nisca_peer_tx_cached(active_peer->peer),
            mscpd_nisca_peer_transmit_window(active_peer->peer),
            mscpd_nisca_peer_maximum_transmit_window(active_peer->peer),
            nisca_counters.transmit_window_high_water,
            nisca_counters.retransmitted,
            nisca_counters.frames_invalid + nisca_counters.frames_wrong_group
                + nisca_counters.frames_wrong_source
                + nisca_counters.frames_wrong_destination);
        if (!runtime.options.run_forever) {
            success = success && peer_acceptance_satisfied(&runtime, active_peer);
        }
    }
    if (runtime.options.mscp_enabled) {
        for (index = 0U; index < runtime.unit_count; ++index) {
            const struct active_unit *unit = &runtime.units[index];
            struct mscpd_storage_worker_info info;

            if (mscpd_storage_worker_get_info(unit->worker, &info)
                != MSCPD_STORAGE_WORKER_OK) {
                success = false;
                continue;
            }
            (void)printf("time_ms=%" PRIu64 " layer=storage action=lane_stop"
                " unit=%u capacity=%u outstanding=%u queued=%u"
                " queue_high_water=%u running=%u accepting=%u\n",
                runtime.now_ms, (unsigned int)unit->unit_number,
                (unsigned int)info.capacity,
                (unsigned int)info.outstanding,
                (unsigned int)info.queued,
                (unsigned int)info.queue_high_water,
                info.running ? 1U : 0U, info.accepting ? 1U : 0U);
            success = success && info.outstanding == 0U && info.queued == 0U
                && !info.running;
        }
        (void)printf("time_ms=%" PRIu64 " layer=mscp action=stop"
            " outstanding=%zu outstanding_before_cleanup=%zu"
            " online_hosts_before_cleanup=%zu waiting_outputs_before_cleanup=%zu\n",
            runtime.now_ms, mscpd_mscp_target_outstanding(runtime.mscp),
            outstanding_before_cleanup, online_hosts_before_cleanup, waiting_disk_outputs);
    }
    if (runtime.options.tmscp_enabled) {
        for (index = 0U; index < runtime.tape_count; ++index) {
            const struct active_tape_unit *unit = &runtime.tapes[index];
            struct mscpd_tape_worker_info info;

            if (mscpd_tape_worker_get_info(unit->worker, &info)
                != MSCPD_TAPE_WORKER_OK) {
                success = false;
                continue;
            }
            (void)printf("time_ms=%" PRIu64 " layer=tape action=lane_stop"
                " unit=%u capacity=%u outstanding=%u queued=%u"
                " queue_high_water=%u running=%u accepting=%u\n",
                runtime.now_ms, (unsigned int)unit->unit_number,
                (unsigned int)info.capacity,
                (unsigned int)info.outstanding,
                (unsigned int)info.queued,
                (unsigned int)info.queue_high_water,
                info.running ? 1U : 0U, info.accepting ? 1U : 0U);
            success = success && info.outstanding == 0U && info.queued == 0U
                && !info.running;
        }
        (void)printf("time_ms=%" PRIu64 " layer=tmscp action=stop"
            " outstanding=%zu outstanding_before_cleanup=%zu\n",
            runtime.now_ms, mscpd_tmscp_target_outstanding(runtime.tmscp),
            tape_outstanding_before_cleanup);
    }

cleanup:
    if (mscpd_quorum_io_stop(&runtime.disk_io)) {
        (void)fprintf(stderr, "Failed to join quorum disk worker\n");
        runtime.failed = true;
    }
    mscpd_master_destroy(&runtime.master);
    mscpd_directory_store_destroy(runtime.directory_store);
    free(runtime.addition);
    free(runtime.admission);
    mscpd_packet_close(runtime.packet);
    runtime.packet = NULL;
    if (runtime.options.tmscp_enabled) {
        destroy_tmscp_runtime(&runtime);
    }
    if (runtime.options.mscp_enabled) {
        destroy_mscp_runtime(&runtime);
    }
    if (runtime.options.mscp_enabled || runtime.options.tmscp_enabled) {
        destroy_transfer_runtime(&runtime);
    }
    destroy_peer_protocols(&runtime);
    clear_secret(runtime.authorization, sizeof(runtime.authorization));
    if (runtime.fatal_cm_restart) {
        /* Cleanup is complete. A stop arriving during exec must still take
         * effect, including the interval before the next image sets handlers. */
        if (signal(SIGTERM, SIG_DFL) == SIG_ERR || signal(SIGINT, SIG_DFL) == SIG_ERR) {
            perror("Restoring stop signal dispositions");
            return EXIT_FAILURE;
        }
        if (stop_requested) {
            return EXIT_SUCCESS;
        }
        (void)mscpd_restart_process(argv);
        perror("Restarting the cluster member");
        return EXIT_FAILURE;
    }
    return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
