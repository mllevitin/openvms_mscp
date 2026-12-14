/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_DLM_RESOURCE_H
#define MSCPD_DLM_RESOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum mscpd_lock_mode {
    MSCPD_LOCK_NL, MSCPD_LOCK_CR, MSCPD_LOCK_CW, MSCPD_LOCK_PR, MSCPD_LOCK_PW, MSCPD_LOCK_EX
};
enum mscpd_lock_state {
    MSCPD_LOCK_FREE, MSCPD_LOCK_GRANTED, MSCPD_LOCK_WAITING, MSCPD_LOCK_CONVERTING
};
enum mscpd_lock_result {
    MSCPD_LOCK_SUCCESS, MSCPD_LOCK_PENDING, MSCPD_LOCK_NOT_QUEUED, MSCPD_LOCK_BAD_REQUEST,
    /* The lock was granted, but the returned value is invalid. */
    MSCPD_LOCK_VALUE_INVALID
};

struct mscpd_dlm_resource;
struct mscpd_dlm_lock {
    struct mscpd_dlm_resource *resource;
    struct mscpd_dlm_lock *next, *previous;
    enum mscpd_lock_state state;
    enum mscpd_lock_mode held, requested;
    uint16_t priority, request_sequence;
    bool use_value;
    bool protected_request;
    bool value_invalid;
    uint8_t value[16];
};
struct mscpd_dlm_queue {
    struct mscpd_dlm_lock *first, *last;
};
struct mscpd_dlm_resource {
    size_t held_count[6];
    uint16_t next_sequence;
    struct mscpd_dlm_queue waiting, converting;
    bool value_invalid;
    uint8_t value[16];
};

/* Local arbitration of a resource already assigned to this master. The caller
 * serializes operations and owns zero-initialized, stable-address objects.
 * After releasing, canceling or converting, drain next_grant before processing
 * new work. It returns each newly granted request exactly once to its caller.
 * Neither membership decisions nor wire status values are part of this API. */
bool mscpd_dlm_modes_compatible(enum mscpd_lock_mode first, enum mscpd_lock_mode second);
/* A one-way conversion must preserve compatibility with every current holder. */
bool mscpd_dlm_is_down_conversion(enum mscpd_lock_mode from, enum mscpd_lock_mode to);
enum mscpd_lock_result mscpd_dlm_request(struct mscpd_dlm_resource *resource,
    struct mscpd_dlm_lock *lock, enum mscpd_lock_mode mode, bool no_queue, bool use_value);
enum mscpd_lock_result mscpd_dlm_convert(struct mscpd_dlm_lock *lock,
    enum mscpd_lock_mode mode, bool no_queue, bool use_value);
/* Reinsert a process copy during a rebuild. Incoming copies may arrive in
 * any order. Defer next_grant until all participants finish the tree. */
bool mscpd_dlm_restore(struct mscpd_dlm_resource *resource, struct mscpd_dlm_lock *lock,
    enum mscpd_lock_state state, enum mscpd_lock_mode held, enum mscpd_lock_mode requested,
    uint16_t priority, uint16_t sequence, bool bypass, bool use_value);
bool mscpd_dlm_cancel_conversion(struct mscpd_dlm_lock *lock);
bool mscpd_dlm_release(struct mscpd_dlm_lock *lock, const uint8_t value[16]);
/* Run down one owner lock. Losing PW or EX invalidates the resource value. */
bool mscpd_dlm_rundown(struct mscpd_dlm_lock *lock);
/* A queued grant reports the value warning in lock->value_invalid. */
struct mscpd_dlm_lock *mscpd_dlm_next_grant(struct mscpd_dlm_resource *resource);
#endif
