/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/master.h"

#include <stdlib.h>
#include <string.h>

enum {
    FLAG_VALUE = 1, FLAG_CONVERT = 2, FLAG_NOQUEUE = 4, FLAG_SYSTEM = 16, FLAG_PROTECT = 0x100,
    DEQ_CANCEL = 2, DEQ_INVALIDATE = 4, MASTER_COPY = 16, RSP_NOT_QUEUED = 0xfc, SS_NOTQUEUED = 0x09b8, SS_NOLOCKID = 0x0e12
};

/* LKB status low byte, rebuild status byte and the two status words have
 * different bit assignments. LSTAT2 is the upper word of LKB status. */
enum {
    COPY_ASYNC = 4U, COPY_BLKAST_QUEUED = 8U, VALUE_INVALID = 2U,
    REBUILD_BLOCKING_AST = 1U, REBUILD_OLD_BLOCKING_AST = 2U, REBUILD_VALUE_CURRENT = 4U,
    REQUEST_BYPASS = 1U << 13,
    HIGH_BYTE_RANGE = 1U, HIGH_NEW_RANGE = 2U, HIGH_CONVERT_RANGE = 4U,
    HIGH_TWO_PHASE_ACTIVE = 16U, HIGH_TWO_PHASE_PENDING = 32U, HIGH_GRANTED_RANGE = 128U
};

enum ast_state { AST_DISABLED, AST_ARMED, AST_PENDING, AST_DELIVERED };

struct mscpd_master_copy {
    struct mscpd_dlm_lock lock; /* First member, also returned by the resource grant queue. */
    struct mscpd_master_copy *next, *previous, *indexed_next;
    struct mscpd_master_copy *resource_next, **resource_link, *parent;
    struct mscpd_master_resource *node;
    uint32_t children;
    uint32_t member, process_lock, epid, id;
    enum ast_state ast, prior_ast;
    enum mscpd_lock_mode prior_mode;
    bool has_prior_grant;
};

/* Lookup chains are independent of creation, grant and conversion order.
 * Grow both tables in one allocation before changing the lock queues. */
struct mscpd_master_bucket {
    struct mscpd_master_copy *copies;
    struct mscpd_master_resource *children;
};

static size_t copy_bucket(uint32_t member, uint32_t process, size_t buckets)
{
    uint32_t h = member * UINT32_C(0x9e3779b1) ^ process;
    h ^= h >> 16;
    h *= UINT32_C(0x85ebca6b);
    h ^= h >> 13;
    return h & (buckets - 1U);
}

static void index_copy(struct mscpd_dlm_master *master, struct mscpd_master_copy *copy)
{
    size_t slot = copy_bucket(copy->member, copy->process_lock, master->buckets);
    copy->indexed_next = master->index[slot].copies;
    master->index[slot].copies = copy;
}

static void index_child(struct mscpd_dlm_master *master, struct mscpd_master_resource *node)
{
    size_t slot = node->name_hash & (master->buckets - 1U);
    node->indexed_next = master->index[slot].children;
    master->index[slot].children = node;
}

#define LKID_INDEX_MAX UINT32_C(0x00ffffff)
#define LKID_GENERATION_STEP UINT32_C(0x01000000)

/* Reserve room for every live copy to return its next LKID without
 * allocation. Growth only happens with an empty FIFO. */
static bool reserve_id(struct mscpd_dlm_master *master)
{
    if (master->free_count)
        return true;
    if (master->next_id > LKID_INDEX_MAX)
        return false;
    if (master->copy_count < master->free_capacity)
        return true;

    size_t capacity = master->free_capacity ? master->free_capacity * 2U : 16U;
    if (capacity > LKID_INDEX_MAX)
        capacity = LKID_INDEX_MAX;
    uint32_t *ids = calloc(capacity, sizeof(*ids));
    if (!ids)
        return false;
    free(master->free_ids);
    master->free_ids = ids;
    master->free_capacity = capacity;
    master->free_head = 0U;
    return true;
}

/* Commit only once the lock has entered a queue. Failed requests and
 * NOQUEUE conflicts do not consume a generation. */
static uint32_t take_id(struct mscpd_dlm_master *master)
{
    if (!master->free_count)
        return LKID_GENERATION_STEP | master->next_id++;

    uint32_t id = master->free_ids[master->free_head];
    if (++master->free_head == master->free_capacity)
        master->free_head = 0U;
    --master->free_count;
    return id;
}

static void return_id(struct mscpd_dlm_master *master, uint32_t id)
{
    /* Never wrap a generation within this master, even when the requesting
     * member reuses exactly the same process lock ID. */
    if (id > UINT32_MAX - LKID_GENERATION_STEP)
        return;
    size_t tail = master->free_head + master->free_count;
    if (tail >= master->free_capacity)
        tail -= master->free_capacity;
    master->free_ids[tail] = id + LKID_GENERATION_STEP;
    ++master->free_count;
}

static bool reserve_index(struct mscpd_dlm_master *master)
{
    size_t previous = master->buckets;
    if (master->copy_count / 2U < previous && master->child_count / 2U < previous)
        return true;
    if (previous > SIZE_MAX / 2U / sizeof(*master->index))
        return false;
    size_t count = previous ? previous * 2U : 8U;
    struct mscpd_master_bucket *old = master->index;
    struct mscpd_master_bucket *buckets = calloc(count, sizeof(*buckets));
    if (!buckets)
        return false;
    master->index = buckets;
    master->buckets = count;
    for (struct mscpd_master_copy *copy = master->copies; copy; copy = copy->next)
        index_copy(master, copy);
    for (size_t i = 0U; i < previous; ++i) {
        struct mscpd_master_resource *node = old[i].children;
        while (node) {
            struct mscpd_master_resource *next = node->indexed_next;
            index_child(master, node);
            node = next;
        }
    }
    free(old);
    return true;
}

bool mscpd_master_has_member(const struct mscpd_dlm_master *master, uint32_t csid)
{
    for (const struct mscpd_master_copy *copy = master->copies; copy; copy = copy->next)
        if (copy->member == csid) return true;
    return false;
}

static void schedule_grants(struct mscpd_dlm_master *master, struct mscpd_master_resource *node)
{
    if (!node->scheduled && (node->locks.waiting.first || node->locks.converting.first)) {
        node->next_ready = master->ready;
        master->ready = node;
        node->scheduled = true;
    }
}

/* Every child lock holds its specific parent lock, so a resource with no
 * remaining copies cannot have descendants. An undrained ready entry keeps
 * the node allocated until the caller drains the grant queue. */
static void discard_empty_resource(struct mscpd_dlm_master *master, struct mscpd_master_resource *node)
{
    while (node->parent && !node->copies && !node->scheduled && !node->first_child) {
        struct mscpd_master_resource *parent = node->parent;
        size_t slot = node->name_hash & (master->buckets - 1U);
        struct mscpd_master_resource **link = &master->index[slot].children;
        while (*link != node)
            link = &(*link)->indexed_next;
        *link = node->indexed_next;
        *node->sibling_link = node->sibling;
        if (node->sibling)
            node->sibling->sibling_link = node->sibling_link;
        --master->child_count;
        --parent->children;
        free(node);
        node = parent;
    }
    if (!master->child_count && !master->copy_count) {
        free(master->index);
        master->index = NULL;
        master->buckets = 0U;
    }
}

static struct mscpd_master_resource *child_resource(struct mscpd_dlm_master *master,
    struct mscpd_master_resource *parent, struct mscpd_span name)
{
    /* FNV-1a over binary names. A hash match never establishes identity. */
    uint32_t hash = UINT32_C(2166136261) ^ parent->name_hash;
    for (size_t i = 0U; i < name.size; ++i)
        hash = (hash ^ name.data[i]) * UINT32_C(16777619);
    size_t slot = hash & (master->buckets - 1U);
    for (struct mscpd_master_resource *n = master->index[slot].children; n; n = n->indexed_next) {
        if (n->name_hash == hash && n->parent == parent && n->length == name.size
            && !memcmp(n->name, name.data, name.size))
            return n;
    }
    struct mscpd_master_resource *n = calloc(1, sizeof(*n));
    if (n) {
        n->parent = parent;
        n->sibling = parent->first_child;
        n->sibling_link = &parent->first_child;
        if (n->sibling)
            n->sibling->sibling_link = &n->sibling;
        parent->first_child = n;
        ++parent->children;
        n->length = (uint8_t)name.size;
        memcpy(n->name, name.data, name.size);
        n->name_hash = hash;
        index_child(master, n);
        ++master->child_count;
    }
    return n;
}

bool mscpd_master_start(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory)
{
    if (master->next_id || master->local.resource != NULL)
        return false;
    master->rebuild = rebuild;
    master->directory = directory;
    master->next_id = 1;
    return mscpd_dlm_request(&master->root.locks, &master->local, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_SUCCESS;
}

bool mscpd_master_restore_local(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory,
    const struct mscpd_dlm_grant *held)
{
    if (!held) return false;
    struct mscpd_dlm_process_copy copy = {.grant = *held, .state = MSCPD_LOCK_GRANTED,
        .request = {.process_lock = held->process_lock, .requested_mode = held->granted_mode,
            .flags = FLAG_VALUE, .requested_end = UINT32_MAX}};
    return mscpd_master_restore_process(master, rebuild, directory, &copy);
}

bool mscpd_master_restore_process(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory,
    const struct mscpd_dlm_process_copy *copy)
{
    if (!master || master->next_id || master->local.resource || !copy) return false;
    const struct mscpd_dlm_grant *held = &copy->grant;
    const struct mscpd_dlm_root_request *request = &copy->request;
    if (!held->master_lock || !held->process_lock || held->process_lock != request->process_lock
        || request->requested_start || request->requested_end != UINT32_MAX
        || (copy->state != MSCPD_LOCK_WAITING && (held->granted_start || held->granted_end != UINT32_MAX)))
        return false;
    struct mscpd_master_resource *root = &master->root;
    if (!mscpd_dlm_restore(&root->locks, &master->local, copy->state, (enum mscpd_lock_mode)held->granted_mode,
            (enum mscpd_lock_mode)request->requested_mode, request->priority, copy->request_sequence,
            (request->flags & REQUEST_BYPASS) != 0, (request->flags & FLAG_VALUE) != 0)) return false;
    master->local.protected_request = (request->flags & FLAG_PROTECT) != 0U;
    root->value_sequence = held->value_sequence;
    root->locks.value_invalid = held->value_invalid;
    memcpy(root->locks.value, held->value, sizeof(root->locks.value));
    master->local.value_invalid = held->value_invalid;
    memcpy(master->local.value, held->value, sizeof(master->local.value));
    master->next_id = 1U;
    master->rebuild = rebuild;
    master->directory = directory;
    return true;
}

/* A positive signed longword difference; valid across sequence wrap. */
static bool newer_value(uint32_t candidate, uint32_t current)
{
    uint32_t ahead = candidate - current;
    return ahead != 0U && ahead <= INT32_MAX;
}

bool mscpd_dlm_update_remaster_value(struct mscpd_dlm_grant *held, const struct mscpd_dlm_remaster_value *update)
{
    if (!held || !update || !held->master_lock || !held->process_lock
        || held->master_lock != update->master_lock || held->process_lock != update->process_lock) {
        return false;
    }
    if (newer_value(update->value_sequence, held->value_sequence)) {
        memcpy(held->value, update->value, sizeof(held->value));
        held->value_invalid = update->invalid;
        held->value_sequence = update->value_sequence;
    }
    return true;
}

bool mscpd_master_release(struct mscpd_dlm_master *master, const uint8_t value[16])
{
    if (!mscpd_dlm_release(&master->local, value))
        return false;
    if (value)
        ++master->root.value_sequence;
    schedule_grants(master, &master->root);
    return true;
}

void mscpd_master_destroy(struct mscpd_dlm_master *master)
{
    while (master->copies) {
        struct mscpd_master_copy *copy = master->copies;
        master->copies = copy->next;
        free(copy);
    }
    struct mscpd_master_resource *node = &master->root;
    while (node->parent || node->first_child) {
        if (node->first_child) {
            node = node->first_child;
        } else {
            struct mscpd_master_resource *parent = node->parent;
            parent->first_child = node->sibling;
            free(node);
            node = parent;
        }
    }
    free(master->index);
    free(master->free_ids);
    *master = (struct mscpd_dlm_master){0};
}

static struct mscpd_master_copy *find_copy(const struct mscpd_dlm_master *master,
    uint32_t member, uint32_t process)
{
    if (!master->buckets)
        return NULL;
    size_t slot = copy_bucket(member, process, master->buckets);
    for (struct mscpd_master_copy *c = master->index[slot].copies; c; c = c->indexed_next) {
        if (c->member == member && c->process_lock == process)
            return c;
    }
    return NULL;
}

static struct mscpd_master_copy *allocate_copy(struct mscpd_dlm_master *master)
{
    if (!reserve_id(master) || !reserve_index(master))
        return NULL;
    return calloc(1, sizeof(struct mscpd_master_copy));
}

static void register_copy(struct mscpd_dlm_master *master,
    struct mscpd_master_copy *copy, struct mscpd_master_copy *parent, struct mscpd_master_resource *node,
    uint32_t sender, uint32_t process, uint32_t epid)
{
    copy->node = node;
    copy->parent = parent;
    if (parent)
        ++parent->children;
    copy->resource_next = node->copies;
    copy->resource_link = &node->copies;
    if (node->copies)
        node->copies->resource_link = &copy->resource_next;
    node->copies = copy;
    copy->member = sender;
    copy->process_lock = process;
    copy->epid = epid;
    copy->id = take_id(master);
    copy->previous = master->last_copy;
    if (master->last_copy)
        master->last_copy->next = copy;
    else
        master->copies = copy;
    master->last_copy = copy;
    index_copy(master, copy);
    ++master->copy_count;
}

bool mscpd_master_restore_remote(struct mscpd_dlm_master *master, uint32_t sender,
    const struct mscpd_dlm_rebuild_lock *r, uint16_t sequence, uint16_t ack,
    uint32_t response_id, uint16_t reply_generation, struct mscpd_mut_span output)
{
    const unsigned int supported_flags = REBUILD_BLOCKING_AST | REBUILD_OLD_BLOCKING_AST | REBUILD_VALUE_CURRENT;
    const unsigned int unsupported_status = HIGH_BYTE_RANGE | HIGH_NEW_RANGE | HIGH_CONVERT_RANGE
        | HIGH_GRANTED_RANGE | HIGH_TWO_PHASE_ACTIVE | HIGH_TWO_PHASE_PENDING;
    if (!master || !master->next_id || !r || !sender || !response_id
        || !sequence || !output.data || output.size < MSCPD_DLM_P27_SIZE || !r->request.process_lock
        || !r->request.name.data || !r->request.name.size || r->request.name.size > 31U
        || r->request.group || r->request.access_mode != 3U || r->request.requested_start
        || r->request.requested_end != UINT32_MAX || (r->rebuild_flags & ~supported_flags)
        || (r->request.lock_status_high & unsupported_status))
        return false;
    enum mscpd_lock_state state;
    switch (r->state) {
    case MSCPD_REBUILT_GRANTED: state = MSCPD_LOCK_GRANTED; break;
    case MSCPD_REBUILT_CONVERTING: state = MSCPD_LOCK_CONVERTING; break;
    case MSCPD_REBUILT_WAITING: state = MSCPD_LOCK_WAITING; break;
    default: return false;
    }
    if (state != MSCPD_LOCK_WAITING && (r->granted_start || r->granted_end != UINT32_MAX))
        return false;
    if (find_copy(master, sender, r->request.process_lock)) return false;
    struct mscpd_master_copy *parent = NULL;
    if (r->parent_process_lock || r->parent_master_lock) {
        parent = find_copy(master, sender, r->parent_process_lock);
        if (!parent || parent->id != r->parent_master_lock || parent->lock.state == MSCPD_LOCK_WAITING)
            return false;
    }
    struct mscpd_master_copy *copy = allocate_copy(master);
    if (!copy) return false;
    struct mscpd_master_resource *node = parent ? child_resource(master, parent->node, r->request.name) : &master->root;
    if (!node || !mscpd_dlm_restore(&node->locks, &copy->lock, state,
            (enum mscpd_lock_mode)r->granted_mode, (enum mscpd_lock_mode)r->request.requested_mode,
            r->request.priority, r->request_sequence, (r->request.flags & REQUEST_BYPASS) != 0U, false)) {
        free(copy);
        if (node) discard_empty_resource(master, node);
        return false;
    }
    register_copy(master, copy, parent, node, sender, r->request.process_lock, r->request.process_id);
    copy->lock.protected_request = (r->request.flags & FLAG_PROTECT) != 0U;
    if (r->request.blocking_ast)
        copy->ast = (r->lock_status & COPY_BLKAST_QUEUED) ? AST_DELIVERED : AST_ARMED;
    if (state == MSCPD_LOCK_CONVERTING) {
        copy->has_prior_grant = true;
        copy->prior_mode = copy->lock.held;
        copy->prior_ast = (r->rebuild_flags & REBUILD_OLD_BLOCKING_AST) ? AST_ARMED : AST_DISABLED;
    }
    /* Hold notifications and grants until the old master and every other
     * participant have finished rebuilding. A waiter's value is unused. */
    if (r->rebuild_flags & REBUILD_VALUE_CURRENT) node->rebuilt_value_current = true;
    if (state != MSCPD_LOCK_WAITING && newer_value(r->value_sequence, node->value_sequence)) {
        node->value_sequence = r->value_sequence;
        node->locks.value_invalid = (r->resource_status & VALUE_INVALID) != 0U;
        memcpy(node->locks.value, r->value, sizeof(node->locks.value));
    }
    memset(output.data, 0, MSCPD_DLM_P27_SIZE);
    (void)mscpd_wire_write_le16(output, 0U, sequence);
    (void)mscpd_wire_write_le16(output, 2U, ack);
    (void)mscpd_wire_write_le32(output, 4U, response_id);
    output.data[8] = 0x80U | MSCPD_CLUSTER_LOCK_MANAGER;
    output.data[9] = MSCPD_DLM_NEW_LOCK;
    (void)mscpd_wire_write_le16(output, 12U, master->rebuild);
    (void)mscpd_wire_write_le16(output, 14U, reply_generation);
    (void)mscpd_wire_write_le32(output, 20U, copy->id);
    (void)mscpd_wire_write_le32(output, 24U, copy->process_lock);
    (void)mscpd_wire_write_le16(output, 28U, (uint16_t)(MASTER_COPY | (r->lock_status & (COPY_ASYNC | COPY_BLKAST_QUEUED))));
    output.data[34] = MSCPD_DLM_REPLY_GRANTED;
    if (state == MSCPD_LOCK_GRANTED) {
        output.data[30] = node->locks.value_invalid ? 2U : 0U;
        memcpy(output.data + 36U, node->locks.value, sizeof(node->locks.value));
        (void)mscpd_wire_write_le32(output, 52U, node->value_sequence);
    } else {
        (void)mscpd_wire_write_le16(output, 52U, copy->lock.request_sequence);
    }
    return true;
}

void mscpd_master_finish_remaster(struct mscpd_dlm_master *master, bool local_value_current)
{
    struct mscpd_master_resource *node = &master->root;
    node->rebuilt_value_current |= local_value_current;
    for (;;) {
        if (!node->rebuilt_value_current && !node->locks.held_count[MSCPD_LOCK_CW]
            && !node->locks.held_count[MSCPD_LOCK_PR] && !node->locks.held_count[MSCPD_LOCK_PW]
            && !node->locks.held_count[MSCPD_LOCK_EX]) {
            node->locks.value_invalid = true;
            ++node->value_sequence;
        }
        node->rebuilt_value_current = false;
        schedule_grants(master, node);
        if (node->first_child) {
            node = node->first_child;
            continue;
        }
        while (!node->sibling) {
            if (!node->parent) return;
            node = node->parent;
        }
        node = node->sibling;
    }
}

static void notify_blocker(struct mscpd_dlm_master *master, struct mscpd_master_copy *holder,
    const struct mscpd_dlm_lock *waiter, uint32_t waiting_member)
{
    if (holder->ast != AST_ARMED || holder->lock.state != MSCPD_LOCK_GRANTED
        || mscpd_dlm_modes_compatible(holder->lock.held, waiter->requested))
        return;
    /* The process node delivers conflicts between its own locks locally. */
    if (holder->member == waiting_member) {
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
    const struct mscpd_dlm_queue *queues[] = {&holder->node->locks.converting, &holder->node->locks.waiting};
    for (size_t i = 0; i < 2; ++i) {
        for (const struct mscpd_dlm_lock *lock = queues[i]->first; lock && holder->ast == AST_ARMED; lock = lock->next)
            notify_blocker(master, holder, lock, lock == &master->local ? 0U : ((const struct mscpd_master_copy *)lock)->member);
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

static bool next_grant(struct mscpd_dlm_master *master, uint32_t *recipient,
    struct mscpd_dlm_grant *grant, bool unprotected_only)
{
    struct mscpd_master_copy *copy = NULL;
    struct mscpd_master_resource **link = &master->ready;
    while (*link) {
        struct mscpd_master_resource *node = *link;
        if (unprotected_only) {
            const struct mscpd_dlm_lock *head = node->locks.converting.first;
            if (!head) head = node->locks.waiting.first;
            if (head && head->protected_request) {
                link = &node->next_ready;
                continue;
            }
        }
        struct mscpd_dlm_lock *lock = mscpd_dlm_next_grant(&node->locks);
        /* A local grant completes in the process on this member. Only remote
         * master copies belong in the outgoing GRANTED stream. */
        if (lock == &master->local) continue;
        copy = (struct mscpd_master_copy *)lock;
        if (copy)
            break;
        *link = node->next_ready;
        node->scheduled = false;
        discard_empty_resource(master, node);
    }
    if (!copy)
        return false;
    check_waiters(master, copy);
    *recipient = copy->member;
    *grant = (struct mscpd_dlm_grant){
        .master_lock = copy->id, .process_lock = copy->process_lock, .lock_status = MASTER_COPY,
        .rebuild_sequence = master->rebuild, .directory_sequence = master->directory,
        .granted_mode = (uint8_t)copy->lock.held, .requested_mode = (uint8_t)copy->lock.requested,
        .granted_end = UINT32_MAX, .requested_end = UINT32_MAX,
        .value_sequence = copy->node->value_sequence, .value_invalid = copy->node->locks.value_invalid
    };
    memcpy(grant->value, copy->node->locks.value, sizeof(grant->value));
    return true;
}

bool mscpd_master_next(struct mscpd_dlm_master *master, uint32_t *recipient, struct mscpd_dlm_grant *grant)
{
    return next_grant(master, recipient, grant, false);
}

bool mscpd_master_next_unprotected(struct mscpd_dlm_master *master, uint32_t *recipient, struct mscpd_dlm_grant *grant)
{
    return next_grant(master, recipient, grant, true);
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
    schedule_grants(master, copy->node);
    return true;
}

static void unlink_copy(struct mscpd_dlm_master *master, struct mscpd_master_copy *copy)
{
    struct mscpd_master_resource *node = copy->node;
    size_t slot = copy_bucket(copy->member, copy->process_lock, master->buckets);
    struct mscpd_master_copy **link = &master->index[slot].copies;
    while (*link != copy)
        link = &(*link)->indexed_next;
    *link = copy->indexed_next;
    --master->copy_count;
    return_id(master, copy->id);
    if (copy->parent)
        --copy->parent->children;
    *copy->resource_link = copy->resource_next;
    if (copy->resource_next)
        copy->resource_next->resource_link = copy->resource_link;
    if (copy->previous)
        copy->previous->next = copy->next;
    else
        master->copies = copy->next;
    if (copy->next)
        copy->next->previous = copy->previous;
    else
        master->last_copy = copy->previous;
    free(copy);
    schedule_grants(master, node);
    discard_empty_resource(master, node);
}

/* Reverse creation order visits children before parents without changing
 * the relative order of surviving copies or allocating scratch storage. */
bool mscpd_master_rundown_member(struct mscpd_dlm_master *master, uint32_t csid)
{
    if (!master || !csid) return false;
    struct mscpd_master_copy *copy = master->last_copy;
    while (copy) {
        struct mscpd_master_copy *previous = copy->previous;
        if (copy->member == csid) {
            bool writer = copy->lock.state != MSCPD_LOCK_WAITING && copy->lock.held >= MSCPD_LOCK_PW;
            if (copy->children || !mscpd_dlm_rundown(&copy->lock)) return false;
            if (writer) ++copy->node->value_sequence;
            unlink_copy(master, copy);
        }
        copy = previous;
    }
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
    struct mscpd_master_copy *copy = find_copy(master, sender, process);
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
        if ((flags & ~DEQ_INVALIDATE) || copy->children)
            return false;
        bool invalidate = (flags & DEQ_INVALIDATE) && copy->lock.state != MSCPD_LOCK_WAITING
            && copy->lock.held >= MSCPD_LOCK_PW;
        if (value_present && copy->lock.held >= MSCPD_LOCK_PW) {
            ++copy->node->value_sequence;
            if (invalidate)
                memcpy(copy->node->locks.value, input.data + 36, sizeof(copy->node->locks.value));
        }
        if (invalidate)
            ++copy->node->value_sequence;
        if (!(invalidate ? mscpd_dlm_rundown(&copy->lock)
                         : mscpd_dlm_release(&copy->lock, value_present ? input.data + 36 : NULL)))
            return false;
        unlink_copy(master, copy);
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
        struct mscpd_dlm_new_lock request;
        if (copy || (flags & ~(FLAG_NOQUEUE | FLAG_SYSTEM | FLAG_VALUE | FLAG_PROTECT))
            || mscpd_dlm_decode_new_lock(input, &request) != MSCPD_WIRE_OK || request.group || request.access_mode != 3)
            return false;
        struct mscpd_master_copy *parent = NULL;
        if (request.parent_master_lock || request.parent_process_lock) {
            parent = find_copy(master, sender, request.parent_process_lock);
            if (!parent || parent->id != request.parent_master_lock || parent->lock.state == MSCPD_LOCK_WAITING)
                return false;
        } else if (!(flags & FLAG_SYSTEM)) {
            return false;
        }
        copy = allocate_copy(master);
        struct mscpd_master_resource *node = copy && parent ? child_resource(master, parent->node, request.name) : &master->root;
        if (!copy || !node) {
            free(copy);
            copy = NULL;
            result = MSCPD_LOCK_NOT_QUEUED;
            condition = SS_NOLOCKID;
        } else {
            result = mscpd_dlm_request(&node->locks, &copy->lock, mode, noqueue, false);
            if (result == MSCPD_LOCK_NOT_QUEUED || result == MSCPD_LOCK_BAD_REQUEST) {
                free(copy);
                copy = NULL;
                discard_empty_resource(master, node);
            } else {
                copy->lock.protected_request = (flags & FLAG_PROTECT) != 0U;
                register_copy(master, copy, parent, node, sender, process, id);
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
            ++copy->node->value_sequence;
    }
    if (result == MSCPD_LOCK_BAD_REQUEST)
        return false;
    if (copy && result != MSCPD_LOCK_NOT_QUEUED) {
        copy->ast = input.data[111] & 1U ? AST_ARMED : AST_DISABLED;
        if (result == MSCPD_LOCK_PENDING) {
            for (struct mscpd_master_copy *holder = copy->node->copies; holder; holder = holder->resource_next)
                notify_blocker(master, holder, &copy->lock, copy->member);
        } else {
            check_waiters(master, copy);
            schedule_grants(master, copy->node);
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
        (void)mscpd_wire_write_le16(output, 52, copy->lock.request_sequence);
    } else if (result == MSCPD_LOCK_NOT_QUEUED) {
        output.data[34] = RSP_NOT_QUEUED;
        (void)mscpd_wire_write_le16(output, 32, condition == SS_NOLOCKID ? condition : SS_NOTQUEUED);
    } else {
        output.data[34] = MSCPD_DLM_REPLY_GRANTED;
        (void)mscpd_wire_write_le16(output, 32, condition);
        output.data[30] = copy->node->locks.value_invalid ? 2U : 0U;
        memcpy(output.data + 36, copy->node->locks.value, sizeof(copy->node->locks.value));
        (void)mscpd_wire_write_le32(output, 52, copy->node->value_sequence);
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
    struct mscpd_master_copy *copy = find_copy(master, sender, process);
    if (!copy || copy->id != id) {
        output.data[32] = 2U; /* RSPIVLKID */
        return true;
    }
    enum mscpd_lock_state local_state = copy->node == &master->root ? master->local.state : MSCPD_LOCK_FREE;
    uint32_t granted = local_state == MSCPD_LOCK_GRANTED;
    uint32_t converting = local_state == MSCPD_LOCK_CONVERTING;
    uint32_t waiting = local_state == MSCPD_LOCK_WAITING;
    for (struct mscpd_master_copy *entry = copy->node->copies; entry; entry = entry->resource_next) {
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
    (void)mscpd_wire_write_le32(output, 40, copy->node->children);
    (void)mscpd_wire_write_le32(output, 120, copy->children);
    (void)mscpd_wire_write_le32(output, 44, granted);
    memcpy(output.data + 48, copy->node->locks.value, sizeof(copy->node->locks.value));
    (void)mscpd_wire_write_le32(output, 64, waiting);
    (void)mscpd_wire_write_le32(output, 68, converting);
    (void)mscpd_wire_write_le32(output, 72, local);
    (void)mscpd_wire_write_le32(output, 76, copy->epid);
    output.data[82] = copy->node->locks.value_invalid ? (uint8_t)0 : (uint8_t)1;
    return true;
}
