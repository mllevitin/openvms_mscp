/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/resource.h"
#include <string.h>

/* Bits correspond to NL, CR, CW, PR, PW and EX, in that order. */
static const unsigned int compatible_modes[] = {0x3fU, 0x1fU, 0x07U, 0x0bU, 0x03U, 0x01U};

static bool valid_mode(enum mscpd_lock_mode mode)
{
    return (unsigned int)mode <= (unsigned int)MSCPD_LOCK_EX;
}

bool mscpd_dlm_modes_compatible(enum mscpd_lock_mode first, enum mscpd_lock_mode second)
{
    return valid_mode(first) && valid_mode(second) && (compatible_modes[first] & (1U << (unsigned int)second)) != 0;
}

bool mscpd_dlm_is_down_conversion(enum mscpd_lock_mode from, enum mscpd_lock_mode to)
{
    return valid_mode(from) && valid_mode(to) && (compatible_modes[from] & ~compatible_modes[to]) == 0;
}

static bool compatible(const struct mscpd_dlm_resource *resource, enum mscpd_lock_mode mode,
    const struct mscpd_dlm_lock *converting)
{
    for (unsigned int i = 0; i < 6U; ++i) {
        size_t self = converting != NULL && (unsigned int)converting->held == i ? 1U : 0U;
        if (resource->held_count[i] > self && (compatible_modes[mode] & (1U << i)) == 0U) {
            return false;
        }
    }
    return true;
}

static void append(struct mscpd_dlm_queue *queue, struct mscpd_dlm_lock *lock)
{
    lock->previous = queue->last;
    lock->next = NULL;
    if (queue->last != NULL) {
        queue->last->next = lock;
    } else {
        queue->first = lock;
    }
    queue->last = lock;
}

static void unlink_lock(struct mscpd_dlm_queue *queue, struct mscpd_dlm_lock *lock)
{
    if (lock->previous != NULL) {
        lock->previous->next = lock->next;
    } else {
        queue->first = lock->next;
    }
    if (lock->next != NULL) {
        lock->next->previous = lock->previous;
    } else {
        queue->last = lock->previous;
    }
    lock->previous = NULL;
    lock->next = NULL;
}

static enum mscpd_lock_result grant(struct mscpd_dlm_lock *lock, bool conversion)
{
    struct mscpd_dlm_resource *resource = lock->resource;
    lock->value_invalid = false;
    if (lock->use_value) {
        if (conversion && lock->held >= MSCPD_LOCK_PW && lock->requested <= lock->held) {
            memcpy(resource->value, lock->value, sizeof(resource->value));
            resource->value_invalid = false;
        } else if (!conversion || lock->requested >= lock->held) {
            memcpy(lock->value, resource->value, sizeof(lock->value));
            lock->value_invalid = resource->value_invalid;
        }
    }
    if (conversion) {
        --resource->held_count[lock->held];
    }
    lock->held = lock->requested;
    ++resource->held_count[lock->held];
    lock->state = MSCPD_LOCK_GRANTED;
    return lock->value_invalid ? MSCPD_LOCK_VALUE_INVALID : MSCPD_LOCK_SUCCESS;
}

enum mscpd_lock_result mscpd_dlm_request(struct mscpd_dlm_resource *resource,
    struct mscpd_dlm_lock *lock, enum mscpd_lock_mode mode, bool no_queue, bool use_value)
{
    if (resource == NULL || lock == NULL || lock->state != MSCPD_LOCK_FREE || !valid_mode(mode)) {
        return MSCPD_LOCK_BAD_REQUEST;
    }
    bool ready = resource->waiting.first == NULL && resource->converting.first == NULL
        && compatible(resource, mode, NULL);
    if (!ready && no_queue) {
        return MSCPD_LOCK_NOT_QUEUED;
    }
    lock->resource = resource;
    lock->requested = mode;
    lock->use_value = use_value;
    if (ready) {
        return grant(lock, false);
    }
    lock->state = MSCPD_LOCK_WAITING;
    lock->request_sequence = resource->next_sequence++;
    append(&resource->waiting, lock);
    return MSCPD_LOCK_PENDING;
}

enum mscpd_lock_result mscpd_dlm_convert(struct mscpd_dlm_lock *lock,
    enum mscpd_lock_mode mode, bool no_queue, bool use_value)
{
    if (lock == NULL || lock->state != MSCPD_LOCK_GRANTED || !valid_mode(mode)) {
        return MSCPD_LOCK_BAD_REQUEST;
    }
    bool ready = compatible(lock->resource, mode, lock);
    if (!ready && no_queue) {
        return MSCPD_LOCK_NOT_QUEUED;
    }
    lock->requested = mode;
    lock->use_value = use_value;
    if (ready) {
        return grant(lock, true);
    }
    lock->state = MSCPD_LOCK_CONVERTING;
    lock->request_sequence = lock->resource->next_sequence++;
    append(&lock->resource->converting, lock);
    return MSCPD_LOCK_PENDING;
}

/* Compare 16-bit queue sequence numbers with the sign bit of their
 * difference, including at wrap, without signed overflow. */
static bool sequence_before(uint16_t left, uint16_t right)
{
    return (uint16_t)(left - right) >= UINT16_C(0x8000);
}

bool mscpd_dlm_restore(struct mscpd_dlm_resource *resource, struct mscpd_dlm_lock *lock,
    enum mscpd_lock_state state, enum mscpd_lock_mode held, enum mscpd_lock_mode requested,
    uint16_t priority, uint16_t sequence, bool bypass, bool use_value)
{
    if (!resource || !lock || lock->resource || lock->state != MSCPD_LOCK_FREE || !valid_mode(requested)
        || (state != MSCPD_LOCK_GRANTED && state != MSCPD_LOCK_WAITING && state != MSCPD_LOCK_CONVERTING))
        return false;
    if (state != MSCPD_LOCK_WAITING) {
        if (!valid_mode(held) || !compatible(resource, held, NULL) || resource->held_count[held] == SIZE_MAX)
            return false;
        ++resource->held_count[held];
        lock->held = held;
    }
    lock->resource = resource;
    lock->state = state;
    lock->requested = requested;
    lock->priority = priority;
    lock->request_sequence = sequence;
    lock->use_value = use_value;
    if (state == MSCPD_LOCK_GRANTED)
        return true;

    struct mscpd_dlm_queue *queue = state == MSCPD_LOCK_WAITING ? &resource->waiting : &resource->converting;
    struct mscpd_dlm_lock *prior = queue->last;
    while (prior && (prior->priority < priority ||
        (prior->priority == priority && (bypass || !sequence_before(prior->request_sequence, sequence)))))
        prior = prior->previous;
    lock->previous = prior;
    lock->next = prior ? prior->next : queue->first;
    if (prior)
        prior->next = lock;
    else
        queue->first = lock;
    if (lock->next)
        lock->next->previous = lock;
    else
        queue->last = lock;
    if (!bypass && sequence_before(resource->next_sequence, sequence))
        resource->next_sequence = (uint16_t)(sequence + 1U);
    return true;
}

bool mscpd_dlm_cancel_conversion(struct mscpd_dlm_lock *lock)
{
    if (lock == NULL || lock->state != MSCPD_LOCK_CONVERTING) {
        return false;
    }
    unlink_lock(&lock->resource->converting, lock);
    lock->requested = lock->held;
    lock->state = MSCPD_LOCK_GRANTED;
    return true;
}

static bool dequeue(struct mscpd_dlm_lock *lock, const uint8_t value[16], bool rundown)
{
    if (lock == NULL || lock->state == MSCPD_LOCK_FREE) {
        return false;
    }
    struct mscpd_dlm_resource *resource = lock->resource;
    if (lock->state == MSCPD_LOCK_WAITING) {
        unlink_lock(&resource->waiting, lock);
    } else {
        if (lock->state == MSCPD_LOCK_CONVERTING) {
            unlink_lock(&resource->converting, lock);
        }
        if (lock->held >= MSCPD_LOCK_PW) {
            if (rundown) {
                resource->value_invalid = true;
            } else if (value != NULL) {
                memcpy(resource->value, value, sizeof(resource->value));
                resource->value_invalid = false;
            }
        }
        --resource->held_count[lock->held];
    }
    *lock = (struct mscpd_dlm_lock){0};
    if (resource->waiting.first == NULL && resource->converting.first == NULL) {
        for (size_t i = 0; i < 6U; ++i) {
            if (resource->held_count[i] != 0U) {
                return true;
            }
        }
        memset(resource->value, 0, sizeof(resource->value));
        resource->value_invalid = false;
    }
    return true;
}

bool mscpd_dlm_release(struct mscpd_dlm_lock *lock, const uint8_t value[16])
{
    return dequeue(lock, value, false);
}

bool mscpd_dlm_rundown(struct mscpd_dlm_lock *lock)
{
    return dequeue(lock, NULL, true);
}

struct mscpd_dlm_lock *mscpd_dlm_next_grant(struct mscpd_dlm_resource *resource)
{
    if (resource == NULL) {
        return NULL;
    }
    bool conversion = resource->converting.first != NULL;
    struct mscpd_dlm_queue *queue = conversion ? &resource->converting : &resource->waiting;
    struct mscpd_dlm_lock *lock = queue->first;
    if (lock == NULL || !compatible(resource, lock->requested, conversion ? lock : NULL)) {
        return NULL;
    }
    unlink_lock(queue, lock);
    (void)grant(lock, conversion);
    return lock;
}
