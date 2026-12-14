/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_WIRE_DLM_H
#define MSCPD_WIRE_DLM_H

#include "mscpd/wire/base.h"

/* SCS application payload on an established cluster connection. */
struct mscpd_cluster_header {
    uint16_t sequence;
    uint16_t acknowledged;
    uint32_t response_id;
    uint8_t facility;
    uint8_t function;
    bool response;
};

#define MSCPD_CLUSTER_LOCK_MANAGER 2U
#define MSCPD_CLUSTER_LOCK_INFO 5U

enum mscpd_dlm_function {
    MSCPD_DLM_NEW_LOCK = 1,
    MSCPD_DLM_GRANTED = 2,
    MSCPD_DLM_DEQUEUE = 3,
    MSCPD_DLM_REMOVE_DIR = 4,
    MSCPD_DLM_BLOCKING = 5,
    MSCPD_DLM_CONVERT = 6,
    MSCPD_DLM_CONVERT_REQUEST = 7,
    MSCPD_DLM_REBLDLOCK = 8,
    MSCPD_DLM_TIMESTAMP_REQUEST = 9,
    MSCPD_DLM_SEARCH_DEADLOCK = 10,
    MSCPD_DLM_DEADLOCK_FOUND = 11,
    MSCPD_DLM_REDO_SEARCH = 12,
    MSCPD_DLM_ENTER_DIR = 13,
    MSCPD_DLM_RM_REQ = 14,
    MSCPD_DLM_RM_SHUTDOWN = 15,
    MSCPD_DLM_RM_PREPARE = 16,
    MSCPD_DLM_RM_RBLD_START = 17,
    MSCPD_DLM_RM_RBLD_LOCK = 18,
    MSCPD_DLM_RM_RBLD_DONE = 19,
    MSCPD_DLM_RM_COMPLETE = 20,
    MSCPD_DLM_RM_RESP = 21,
    MSCPD_DLM_RM_WRTVALBLK = 26
};

/* A one-way search follows a dependency to a lock on the receiving member. */
struct mscpd_dlm_search {
    uint16_t rebuild_sequence, directory_sequence;
    uint8_t lifetime;
    uint64_t expiration;
    uint32_t origin_pid, origin_lock, origin_csid;
    uint32_t victim_priority, victim_lock, victim_csid;
    uint32_t next_lock, task_pid;
};

/* The victim LKID is local to the process member. If origin_csid is zero,
 * the detecting master started a local search and needs no remote retry. */
struct mscpd_dlm_deadlock_found {
    uint16_t rebuild_sequence, directory_sequence;
    uint8_t lifetime;
    uint32_t origin_lock, origin_csid;
    uint32_t victim_lock, victim_csid;
};
enum mscpd_wire_status mscpd_dlm_decode_deadlock_found(struct mscpd_span input,
    struct mscpd_dlm_deadlock_found *notice);

enum mscpd_wire_status mscpd_dlm_decode_search(struct mscpd_span input, struct mscpd_dlm_search *search);
enum mscpd_wire_status mscpd_dlm_decode_timestamp_request(struct mscpd_span input, struct mscpd_dlm_search *search);
enum mscpd_wire_status mscpd_dlm_encode_search(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_search *search, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_dlm_encode_redo_search(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_search *search, struct mscpd_mut_span output);

struct mscpd_dlm_new_lock {
    uint32_t process_id;
    uint32_t process_lock;
    uint32_t parent_process_lock;
    uint32_t parent_master_lock;
    uint16_t flags;
    uint16_t group;
    uint8_t mode;
    uint8_t access_mode;
    struct mscpd_span name;
};

/* The high 16 bits select the directory node in the current cluster view. */
enum mscpd_wire_status mscpd_dlm_root_hash(uint16_t group, uint8_t access_mode,
    struct mscpd_span name, uint32_t *hash);

/* A fresh process-owned root lock starts in NL and has no parent.
 * The caller supplies negotiated generations and process/lock identifiers. */
struct mscpd_dlm_root_request {
    uint16_t rebuild_sequence, directory_sequence, activity, priority;
    uint32_t process_id, process_lock, task_pid, deadlock_priority;
    uint16_t flags, lock_status_high, group;
    uint8_t requested_mode, access_mode;
    bool blocking_ast;
    uint32_t requested_start, requested_end;
    struct mscpd_span name;
};
enum mscpd_wire_status mscpd_dlm_encode_root_request(
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_root_request *request, struct mscpd_mut_span output);

/* Full P27 lock messages exchanged with P27 and P30 peers. */
#define MSCPD_DLM_P27_SIZE 132U
#define MSCPD_DLM_GRANT_SIZE MSCPD_DLM_P27_SIZE
struct mscpd_dlm_grant {
    uint16_t rebuild_sequence, directory_sequence;
    uint32_t master_lock, process_lock;
    uint16_t lock_status, lock_status_high;
    uint8_t requested_mode, granted_mode;
    uint8_t value[16];
    uint32_t value_sequence;
    bool value_invalid;
    uint32_t granted_start, granted_end;
    uint32_t requested_start, requested_end;
};

/* These readers consume only the indicated fields. Transport framing,
 * negotiated protocol version and membership are checked by the caller.
 * A resource name is counted binary data borrowed from the input. */
enum mscpd_wire_status mscpd_cluster_decode_header(
    struct mscpd_span message, struct mscpd_cluster_header *result);
enum mscpd_wire_status mscpd_dlm_decode_new_lock(
    struct mscpd_span message, struct mscpd_dlm_new_lock *result);

enum mscpd_wire_status mscpd_dlm_decode_grant(
    struct mscpd_span message, struct mscpd_dlm_grant *result);

/* Writes one complete asynchronous grant including the common header. */
enum mscpd_wire_status mscpd_dlm_encode_grant(
    uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_grant *grant, struct mscpd_mut_span output);

/* One-way notification to the process copy that is blocking another lock. */
struct mscpd_dlm_blocking {
    uint16_t rebuild_sequence, directory_sequence;
    uint32_t master_lock, process_lock;
    uint8_t granted_mode;
    uint32_t granted_start, granted_end;
};
enum mscpd_wire_status mscpd_dlm_encode_blocking(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_blocking *notice, struct mscpd_mut_span output);

/* A master's NEWLOCK reply identifies the remote copy even when queued.
 * Value bytes are defined only for an immediate grant. */
enum mscpd_dlm_lock_result { MSCPD_DLM_REPLY_GRANTED = 0xfa, MSCPD_DLM_REPLY_QUEUED = 0xfb };
struct mscpd_dlm_lock_reply {
    enum mscpd_dlm_lock_result result;
    uint16_t rebuild_sequence, directory_sequence, lock_status_high;
    uint16_t request_sequence; /* Relative queue order, valid for a queued reply. */
    uint32_t master_lock, process_lock, value_sequence;
    bool value_invalid;
    uint8_t value[16];
};
enum mscpd_wire_status mscpd_dlm_decode_lock_reply(struct mscpd_span input,
    struct mscpd_dlm_lock_reply *reply);

#define MSCPD_DLM_ENQ_VALBLK UINT16_C(0x0001)
#define MSCPD_DLM_ENQ_CONVERT UINT16_C(0x0002)
#define MSCPD_DLM_DEQ_CANCEL UINT16_C(0x0002)

/* A conversion of an existing lock that needs a master response (CVTLCKR).
 * request contains the conversion flags, new mode, range and process identity.
 * held supplies the master LKID and old range. The caller supplies exactly
 * 16 new value bytes when VALBLK is set and an empty span otherwise. */
enum mscpd_wire_status mscpd_dlm_encode_conversion(uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    const struct mscpd_dlm_root_request *request, const struct mscpd_dlm_grant *held,
    struct mscpd_span value, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_dlm_decode_conversion_reply(struct mscpd_span input, struct mscpd_dlm_lock_reply *reply);
enum mscpd_wire_status mscpd_dlm_encode_cancel_conversion(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_grant *held, struct mscpd_mut_span output);

/* Release a granted remote lock without updating or invalidating its value. */
enum mscpd_wire_status mscpd_dlm_encode_dequeue(uint16_t sequence, uint16_t acknowledged,
    const struct mscpd_dlm_grant *lock, struct mscpd_mut_span output);

/* A root resource is keyed by its group, access mode and counted binary name.
 * The sending cluster member supplies its identity through the SCS path. */
struct mscpd_dlm_enter_dir {
    struct mscpd_cluster_header header;
    uint16_t rebuild_sequence, directory_sequence, group;
    uint8_t access_mode;
    uint32_t hash;
    struct mscpd_span name;
};

/* Root NEWLOCK and RMVDIR carry the same directory key and generation
 * fields as ENTER_DIR. Each decoder applies its own parent and response-ID rules. */
typedef struct mscpd_dlm_enter_dir mscpd_dlm_directory_record;
/* Register a mastered root in the new directory generation. */
enum mscpd_wire_status mscpd_dlm_encode_enter_dir(uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t directory_sequence, uint16_t group,
    uint8_t access_mode, struct mscpd_span name, struct mscpd_mut_span output);
/* Relinquish a remote directory entry when its master has no local locks. */
enum mscpd_wire_status mscpd_dlm_encode_remove_dir(uint16_t sequence, uint16_t acknowledged,
    uint16_t rebuild_sequence, uint16_t directory_sequence, uint16_t group, uint8_t access_mode,
    struct mscpd_span name, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_dlm_decode_remove_dir(struct mscpd_span input, mscpd_dlm_directory_record *record);
enum mscpd_wire_status mscpd_dlm_decode_root_lookup(struct mscpd_span input, mscpd_dlm_directory_record *record);

enum mscpd_dlm_dir_result { MSCPD_DIR_DO_LOCAL = 0xf9, MSCPD_DIR_RETRY = 0xfe };

struct mscpd_dlm_enter_dir_reply {
    struct mscpd_cluster_header header;
    uint16_t rebuild_sequence, directory_sequence;
    enum mscpd_dlm_dir_result result;
};

enum mscpd_wire_status mscpd_dlm_decode_enter_dir(struct mscpd_span input, struct mscpd_dlm_enter_dir *entry);
enum mscpd_wire_status mscpd_dlm_decode_enter_dir_reply(struct mscpd_span input,
    struct mscpd_dlm_enter_dir_reply *reply);
enum mscpd_wire_status mscpd_dlm_encode_enter_dir_reply(uint16_t sequence, uint16_t acknowledged,
    uint32_t response_id, uint16_t rebuild_sequence, uint16_t directory_sequence,
    enum mscpd_dlm_dir_result result, struct mscpd_mut_span output);

/* Short NEWLOCK directory decisions do not create or grant a lock. */
enum mscpd_directory_route_kind { MSCPD_ROUTE_RESEND = 0xf8, MSCPD_ROUTE_DO_LOCAL = 0xf9, MSCPD_ROUTE_RETRY = 0xfe };
struct mscpd_directory_route {
    enum mscpd_directory_route_kind kind;
    uint32_t destination; /* RESEND only */
};
struct mscpd_dlm_root_reply {
    struct mscpd_cluster_header header;
    uint16_t rebuild_sequence, directory_sequence;
    struct mscpd_directory_route route;
};
enum mscpd_wire_status mscpd_dlm_decode_root_reply(struct mscpd_span input, struct mscpd_dlm_root_reply *reply);
enum mscpd_wire_status mscpd_dlm_encode_root_reply(uint16_t sequence, uint16_t acknowledged, uint32_t response_id,
    uint16_t rebuild_sequence, uint16_t directory_sequence, const struct mscpd_directory_route *route,
    struct mscpd_mut_span output);

/* A process copy rebuilt at a different master. Rebuild progress and wire
 * queue states have different numbering from the local scheduler states. */
enum mscpd_rebuilt_state {
    MSCPD_REBUILT_CONVERTING = 0, MSCPD_REBUILT_GRANTED = 1, MSCPD_REBUILT_WAITING = 0xff
};
struct mscpd_dlm_rebuild_lock {
    struct mscpd_dlm_root_request request; /* common request fields, including the name */
    uint16_t partial_sequence, request_sequence;
    uint32_t parent_process_lock, parent_master_lock, hash;
    uint32_t granted_start, granted_end, value_sequence;
    uint8_t granted_mode, lock_status, resource_status, value[16];
    uint8_t rebuild_flags; /* Full wire flags byte, including the blocking AST flag. */
    enum mscpd_rebuilt_state state;
};
enum mscpd_wire_status mscpd_dlm_decode_failover_lock(struct mscpd_span input, struct mscpd_dlm_rebuild_lock *lock);
enum mscpd_wire_status mscpd_dlm_decode_remaster_lock(struct mscpd_span input, struct mscpd_dlm_rebuild_lock *lock);
enum mscpd_wire_status mscpd_dlm_encode_failover_lock(uint16_t sequence, uint16_t ack, uint32_t response_id,
    const struct mscpd_dlm_rebuild_lock *lock, struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_dlm_encode_remaster_lock(uint16_t sequence, uint16_t ack, uint32_t response_id,
    const struct mscpd_dlm_rebuild_lock *lock, struct mscpd_mut_span output);

struct mscpd_dlm_rebuild_reply {
    uint16_t rebuild_sequence, partial_sequence;
    uint32_t response_id, master_lock, process_lock;
};
enum mscpd_wire_status mscpd_dlm_decode_rebuilt_grant(struct mscpd_span input, uint32_t response_id,
    uint32_t process_lock, struct mscpd_dlm_rebuild_reply *reply);

/* A conflicting lookup waits on this move's original rebuild generations. */
enum mscpd_wire_status mscpd_dlm_encode_remaster_wait(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t directory, uint16_t original_rebuild, uint16_t original_partial, struct mscpd_mut_span output);

/* Normal P27 resource remastering uses the partial rebuild generation.
 * The resource name is binary and borrowed from the input message. */
struct mscpd_dlm_remaster {
    struct mscpd_cluster_header header;
    uint16_t rebuild_sequence, partial_sequence, group;
    uint8_t access_mode;
    struct mscpd_span name;
    uint32_t hash;
    uint32_t new_master;                /* SHUTDOWN */
    uint16_t original_rebuild, original_partial; /* SHUTDOWN */
    uint16_t expected_done;             /* RBLD_DONE */
};

struct mscpd_dlm_remaster_value {
    uint16_t rebuild_sequence, partial_sequence;
    uint32_t master_lock, process_lock, value_sequence;
    uint8_t value[16];
    bool invalid;
};

enum mscpd_dlm_remaster_result {
    MSCPD_RM_ACK = 0xfa, MSCPD_RM_NAK = 0xfb, MSCPD_RM_RETRY = 0xfe, MSCPD_RM_FATAL = 0xf5
};

struct mscpd_dlm_remaster_reply {
    struct mscpd_cluster_header header;
    uint16_t rebuild_sequence, partial_sequence;
    enum mscpd_dlm_remaster_result result;
};

enum mscpd_wire_status mscpd_dlm_decode_remaster(struct mscpd_span input, struct mscpd_dlm_remaster *event);
enum mscpd_wire_status mscpd_dlm_decode_remaster_value(struct mscpd_span input, struct mscpd_dlm_remaster_value *value);
enum mscpd_wire_status mscpd_dlm_decode_remaster_reply(struct mscpd_span input, struct mscpd_dlm_remaster_reply *reply);
enum mscpd_wire_status mscpd_dlm_encode_remaster_reply(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t partial, enum mscpd_dlm_remaster_result result, struct mscpd_mut_span output);
/* A participant other than the old master supplies zero for expected_done. */
enum mscpd_wire_status mscpd_dlm_encode_remaster_done(uint16_t sequence, uint16_t ack, uint16_t rebuild,
    uint16_t partial, uint16_t expected_done, uint16_t group, uint8_t access_mode, struct mscpd_span name,
    struct mscpd_mut_span output);
enum mscpd_wire_status mscpd_dlm_encode_remaster_complete(uint16_t sequence, uint16_t ack, uint32_t response_id,
    uint16_t rebuild, uint16_t partial, uint16_t group, uint8_t access_mode, struct mscpd_span name,
    struct mscpd_mut_span output);

#endif
