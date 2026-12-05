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

enum mscpd_dlm_function {
    MSCPD_DLM_NEW_LOCK = 1,
    MSCPD_DLM_GRANTED = 2,
    MSCPD_DLM_DEQUEUE = 3,
    MSCPD_DLM_CONVERT_REQUEST = 7
};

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

/* These readers consume only the indicated fields. Transport framing,
 * negotiated protocol version and membership are checked by the caller.
 * A resource name is counted binary data borrowed from the input. */
enum mscpd_wire_status mscpd_cluster_decode_header(
    struct mscpd_span message, struct mscpd_cluster_header *result);
enum mscpd_wire_status mscpd_dlm_decode_new_lock(
    struct mscpd_span message, struct mscpd_dlm_new_lock *result);

#endif
