/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/master.h"

#include <stdlib.h>
#include <string.h>

enum {
    FLAG_VALUE = 1, FLAG_CONVERT = 2, FLAG_NOQUEUE = 4, FLAG_SYSTEM = 16,
    DEQ_CANCEL = 2, DEQ_INVALIDATE = 4, MASTER_COPY = 16, RSP_NOT_QUEUED = 0xfc, SS_NOTQUEUED = 0x09b8, SS_NOLOCKID = 0x0e12
};

enum ast_state { AST_DISABLED, AST_ARMED, AST_PENDING, AST_DELIVERED };

struct mscpd_master_copy {
    struct mscpd_dlm_lock lock; /* First member, also returned by the resource grant queue. */
    struct mscpd_master_copy *next;
    uint32_t member, process_lock, epid, id;
    enum ast_state ast, prior_ast;
    enum mscpd_lock_mode prior_mode;
    bool has_prior_grant;
};

bool mscpd_master_start(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory)
{
    if (master->next_id || master->local.resource != NULL)
        return false;
    master->rebuild = rebuild;
    master->directory = directory;
    master->next_id = 1;
    return mscpd_dlm_request(&master->resource, &master->local, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_SUCCESS;
}

bool mscpd_master_release(struct mscpd_dlm_master *master, const uint8_t value[16])
{
    if (!mscpd_dlm_release(&master->local, value))
        return false;
    if (value)
        ++master->value_sequence;
    return true;
}

void mscpd_master_destroy(struct mscpd_dlm_master *master)
{
    while (master->copies) {
        struct mscpd_master_copy *copy = master->copies;
        master->copies = copy->next;
        free(copy);
    }
    *master = (struct mscpd_dlm_master){0};
}

static struct mscpd_master_copy **find_copy(struct mscpd_dlm_master *master, uint32_t member, uint32_t process)
{
    struct mscpd_master_copy **link = &master->copies;
    while (*link && ((*link)->member != member || (*link)->process_lock != process))
        link = &(*link)->next;
    return link;
}

static void notify_blocker(struct mscpd_dlm_master *master, struct mscpd_master_copy *holder,
    const struct mscpd_master_copy *waiter)
{
    if (holder->ast != AST_ARMED || holder->lock.state != MSCPD_LOCK_GRANTED
        || mscpd_dlm_modes_compatible(holder->lock.held, waiter->lock.requested))
        return;
    /* The process node delivers conflicts between its own locks locally. */
    if (holder->member == waiter->member) {
        holder->ast = AST_DELIVERED;
    } else {
        holder->ast = AST_PENDING;
        master->pending_notifications = true;
    }
}

static void check_waiters(struct mscpd_dlm_master *master, struct mscpd_master_copy *holder)
{
    if (holder->ast != AST_ARMED)
        return;
    const struct mscpd_dlm_queue *queues[] = {&master->resource.converting, &master->resource.waiting};
    for (size_t i = 0; i < 2; ++i) {
        for (const struct mscpd_dlm_lock *lock = queues[i]->first; lock && holder->ast == AST_ARMED; lock = lock->next)
            notify_blocker(master, holder, (const struct mscpd_master_copy *)lock);
    }
}

bool mscpd_master_notify(struct mscpd_dlm_master *master, mscpd_master_notify_fn send, void *context)
{
    if (!master->pending_notifications)
        return true;
    for (struct mscpd_master_copy *copy = master->copies; copy; copy = copy->next) {
        if (copy->ast != AST_PENDING)
            continue;
        struct mscpd_dlm_blocking notice = {.rebuild_sequence = master->rebuild, .directory_sequence = master->directory,
            .master_lock = copy->id, .process_lock = copy->process_lock, .granted_mode = (uint8_t)copy->lock.held,
            .granted_end = UINT32_MAX};
        if (!send(context, copy->member, &notice))
            return false;
        copy->ast = AST_DELIVERED;
    }
    master->pending_notifications = false;
    return true;
}

bool mscpd_master_next(struct mscpd_dlm_master *master, uint32_t *recipient, struct mscpd_dlm_grant *grant)
{
    struct mscpd_master_copy *copy = (struct mscpd_master_copy *)mscpd_dlm_next_grant(&master->resource);
    if (!copy)
        return false;
    check_waiters(master, copy);
    *recipient = copy->member;
    *grant = (struct mscpd_dlm_grant){
        .master_lock = copy->id, .process_lock = copy->process_lock, .lock_status = MASTER_COPY,
        .rebuild_sequence = master->rebuild, .directory_sequence = master->directory,
        .granted_mode = (uint8_t)copy->lock.held, .requested_mode = (uint8_t)copy->lock.requested,
        .granted_end = UINT32_MAX, .requested_end = UINT32_MAX,
        .value_sequence = master->value_sequence, .value_invalid = master->resource.value_invalid
    };
    memcpy(grant->value, master->resource.value, sizeof(grant->value));
    return true;
}

/* A process can cancel while our asynchronous grant is in flight. In both
 * orderings the process keeps its previous grant and the same lock ID. */
static bool cancel_conversion(struct mscpd_dlm_master *master, struct mscpd_master_copy *copy,
    struct mscpd_span input)
{
    uint32_t start, end;
    (void)mscpd_wire_read_le32(input, 112, &start);
    (void)mscpd_wire_read_le32(input, 116, &end);
    if (!copy->has_prior_grant || input.data[31] != (uint8_t)copy->prior_mode || start || end != UINT32_MAX)
        return false;
    if (copy->lock.state == MSCPD_LOCK_CONVERTING) {
        if (!mscpd_dlm_cancel_conversion(&copy->lock))
            return false;
    } else if (copy->lock.state != MSCPD_LOCK_GRANTED
        || !mscpd_dlm_is_down_conversion(copy->lock.held, copy->prior_mode)
        || mscpd_dlm_convert(&copy->lock, copy->prior_mode, true, false) != MSCPD_LOCK_SUCCESS) {
        return false;
    }
    copy->ast = copy->prior_ast;
    copy->has_prior_grant = false;
    check_waiters(master, copy);
    return true;
}

bool mscpd_master_receive(struct mscpd_dlm_master *master, uint32_t sender, struct mscpd_span input,
    uint16_t sequence, uint16_t ack, struct mscpd_mut_span output, bool *reply)
{
    struct mscpd_cluster_header h;
    uint16_t rebuild, directory, flags;
    uint32_t id, process, start, end, value_present;
    if (!master->next_id || !sender || !reply || input.size != MSCPD_DLM_P27_SIZE
        || !output.data || output.size < MSCPD_DLM_P27_SIZE
        || mscpd_cluster_decode_header(input, &h) != MSCPD_WIRE_OK || h.response
        || h.facility != MSCPD_CLUSTER_LOCK_MANAGER)
        return false;
    (void)mscpd_wire_read_le16(input, 12, &rebuild);
    (void)mscpd_wire_read_le16(input, 14, &directory);
    (void)mscpd_wire_read_le32(input, 20, &id);
    (void)mscpd_wire_read_le32(input, 24, &process);
    (void)mscpd_wire_read_le16(input, 28, &flags);
    if (!process || rebuild != master->rebuild || directory != master->directory)
        return false;
    struct mscpd_master_copy **link = find_copy(master, sender, process);
    struct mscpd_master_copy *copy = *link;
    bool fresh = h.function == MSCPD_DLM_NEW_LOCK;
    if (h.function == MSCPD_DLM_DEQUEUE) {
        (void)mscpd_wire_read_le32(input, 32, &value_present);
        if (h.response_id || !copy || copy->id != id || value_present > 1)
            return false;
        /* DEQUEUE shares bit 1 (CANCEL) with ENQUEUE's CONVERT. A canceled
         * fresh request arrives as ordinary DEQUEUE, even if already granted. */
        if (flags == DEQ_CANCEL && !value_present) {
            *reply = false;
            return cancel_conversion(master, copy, input);
        }
        if (flags & ~DEQ_INVALIDATE)
            return false;
        bool invalidate = (flags & DEQ_INVALIDATE) && copy->lock.state != MSCPD_LOCK_WAITING
            && copy->lock.held >= MSCPD_LOCK_PW;
        if (value_present && copy->lock.held >= MSCPD_LOCK_PW) {
            ++master->value_sequence;
            if (invalidate)
                memcpy(master->resource.value, input.data + 36, sizeof(master->resource.value));
        }
        if (invalidate)
            ++master->value_sequence;
        if (!(invalidate ? mscpd_dlm_rundown(&copy->lock)
                         : mscpd_dlm_release(&copy->lock, value_present ? input.data + 36 : NULL)))
            return false;
        *link = copy->next;
        free(copy);
        *reply = false;
        return true;
    }
    (void)mscpd_wire_read_le32(input, 120, &start);
    (void)mscpd_wire_read_le32(input, 124, &end);
    const enum mscpd_lock_mode mode = (enum mscpd_lock_mode)input.data[30];
    bool one_way = h.function == MSCPD_DLM_CONVERT;
    if (one_way != (h.response_id == 0U) || mode > MSCPD_LOCK_EX || start || end != UINT32_MAX
        || (input.data[111] & ~1U) != 0U)
        return false;
    bool noqueue = (flags & FLAG_NOQUEUE) != 0;
    enum mscpd_lock_result result;
    uint16_t condition = 1;
    if (fresh) {
        mscpd_dlm_directory_record record;
        if (copy || (flags & ~(FLAG_NOQUEUE | FLAG_SYSTEM | FLAG_VALUE)) || !(flags & FLAG_SYSTEM)
            || mscpd_dlm_decode_root_lookup(input, &record) != MSCPD_WIRE_OK)
            return false;
        /* LKIDs have a 16-bit index. Do not recycle an identifier in this view. */
        copy = master->next_id <= UINT16_MAX ? calloc(1, sizeof(*copy)) : NULL;
        if (!copy) {
            result = MSCPD_LOCK_NOT_QUEUED;
            condition = SS_NOLOCKID;
        } else {
            result = mscpd_dlm_request(&master->resource, &copy->lock, mode, noqueue, false);
            if (result == MSCPD_LOCK_NOT_QUEUED) {
                free(copy);
                copy = NULL;
            } else {
                copy->member = sender;
                copy->process_lock = process;
                copy->epid = id;
                copy->id = UINT32_C(0x10000) | master->next_id++;
                *link = copy;
            }
        }
    } else {
        if ((!one_way && h.function != MSCPD_DLM_CONVERT_REQUEST) || !copy || copy->id != id
            || !(flags & FLAG_CONVERT) || (flags & ~(FLAG_CONVERT | FLAG_NOQUEUE | FLAG_VALUE))
            || copy->lock.state != MSCPD_LOCK_GRANTED
            || (one_way && !mscpd_dlm_is_down_conversion(copy->lock.held, mode)))
            return false;
        bool publish = (flags & FLAG_VALUE) && copy->lock.held >= MSCPD_LOCK_PW && mode <= copy->lock.held;
        if (publish)
            memcpy(copy->lock.value, input.data + 36, sizeof(copy->lock.value));
        enum mscpd_lock_mode previous = copy->lock.held;
        result = mscpd_dlm_convert(&copy->lock, mode, noqueue, publish);
        if (result != MSCPD_LOCK_NOT_QUEUED && result != MSCPD_LOCK_BAD_REQUEST) {
            copy->has_prior_grant = !one_way && previous != mode;
            copy->prior_mode = previous;
            copy->prior_ast = copy->ast;
        }
        if (publish && result == MSCPD_LOCK_SUCCESS)
            ++master->value_sequence;
    }
    if (result == MSCPD_LOCK_BAD_REQUEST)
        return false;
    if (copy && result != MSCPD_LOCK_NOT_QUEUED) {
        copy->ast = input.data[111] & 1U ? AST_ARMED : AST_DISABLED;
        if (result == MSCPD_LOCK_PENDING) {
            for (struct mscpd_master_copy *holder = master->copies; holder; holder = holder->next)
                notify_blocker(master, holder, copy);
        } else {
            check_waiters(master, copy);
        }
    }
    if (one_way) {
        *reply = false;
        return result == MSCPD_LOCK_SUCCESS;
    }
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0, sequence);
    (void)mscpd_wire_write_le16(output, 2, ack);
    (void)mscpd_wire_write_le32(output, 4, h.response_id);
    output.data[8] = 0x80 | MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = h.function;
    (void)mscpd_wire_write_le16(output, 12, rebuild);
    (void)mscpd_wire_write_le16(output, 14, directory);
    if (copy) {
        (void)mscpd_wire_write_le32(output, 20, copy->id);
        (void)mscpd_wire_write_le32(output, 24, process);
        (void)mscpd_wire_write_le16(output, 28, MASTER_COPY);
    }
    if (result == MSCPD_LOCK_PENDING) {
        output.data[34] = MSCPD_DLM_REPLY_QUEUED;
        (void)mscpd_wire_write_le16(output, 52, ++master->request_sequence);
    } else if (result == MSCPD_LOCK_NOT_QUEUED) {
        output.data[34] = RSP_NOT_QUEUED;
        (void)mscpd_wire_write_le16(output, 32, condition == SS_NOLOCKID ? condition : SS_NOTQUEUED);
    } else {
        output.data[34] = MSCPD_DLM_REPLY_GRANTED;
        (void)mscpd_wire_write_le16(output, 32, condition);
        output.data[30] = master->resource.value_invalid ? 2U : 0U;
        memcpy(output.data + 36, master->resource.value, sizeof(master->resource.value));
        (void)mscpd_wire_write_le32(output, 52, master->value_sequence);
    }
    *reply = true;
    return true;
}

bool mscpd_master_info(struct mscpd_dlm_master *master, uint32_t local, uint32_t sender,
    struct mscpd_span input, uint16_t sequence, uint16_t ack, struct mscpd_mut_span output)
{
    struct mscpd_cluster_header h;
    uint16_t rebuild;
    uint32_t id, process;
    if (!local || !sender || input.size != MSCPD_DLM_P27_SIZE || !output.data || output.size < MSCPD_DLM_P27_SIZE
        || mscpd_cluster_decode_header(input, &h) != MSCPD_WIRE_OK
        || h.response || h.facility != MSCPD_CLUSTER_LOCK_INFO || h.function != 1U || !h.response_id)
        return false;
    (void)mscpd_wire_read_le32(input, 24, &id);
    (void)mscpd_wire_read_le32(input, 28, &process);
    (void)mscpd_wire_read_le16(input, 80, &rebuild);
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0, sequence);
    (void)mscpd_wire_write_le16(output, 2, ack);
    (void)mscpd_wire_write_le32(output, 4, h.response_id);
    output.data[8] = MSCPD_CLUSTER_LOCK_INFO | 0x80U;
    output.data[9] = h.function;
    if (rebuild != master->rebuild) {
        output.data[32] = 4U; /* RSPRETRY */
        return true;
    }
    struct mscpd_master_copy *copy = *find_copy(master, sender, process);
    if (!copy || copy->id != id) {
        output.data[32] = 2U; /* RSPIVLKID */
        return true;
    }
    uint32_t granted = master->local.state == MSCPD_LOCK_GRANTED ? 1U : 0U, converting = 0, waiting = 0;
    for (struct mscpd_master_copy *entry = master->copies; entry; entry = entry->next) {
        switch (entry->lock.state) {
        case MSCPD_LOCK_GRANTED: ++granted; break;
        case MSCPD_LOCK_CONVERTING: ++converting; break;
        case MSCPD_LOCK_WAITING: ++waiting; break;
        default: return false;
        }
    }
    (void)mscpd_wire_write_le32(output, 24, id);
    (void)mscpd_wire_write_le32(output, 28, process);
    output.data[32] = 1U; /* RSPSUCCESS */
    output.data[36] = (uint8_t)copy->lock.requested;
    output.data[37] = (uint8_t)copy->lock.held;
    output.data[38] = copy->lock.state == MSCPD_LOCK_WAITING ? UINT8_MAX :
        (copy->lock.state == MSCPD_LOCK_GRANTED ? 1U : 0U);
    (void)mscpd_wire_write_le32(output, 44, granted);
    memcpy(output.data + 48, master->resource.value, sizeof(master->resource.value));
    (void)mscpd_wire_write_le32(output, 64, waiting);
    (void)mscpd_wire_write_le32(output, 68, converting);
    (void)mscpd_wire_write_le32(output, 72, local);
    (void)mscpd_wire_write_le32(output, 76, copy->epid);
    output.data[82] = master->resource.value_invalid ? (uint8_t)0 : (uint8_t)1;
    return true;
}
