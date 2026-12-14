/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/directory.h"

#include <stdlib.h>
#include <string.h>

struct directory_entry {
    struct directory_entry *next;
    uint32_t master, new_master;
    uint16_t original_rebuild, original_partial;
    uint16_t group;
    uint8_t access_mode, length, name[31];
};

struct mscpd_directory_store {
    struct mscpd_dlm_directory directory;
    uint32_t local, members[MSCPD_CLUSTER_SLOTS];
    uint16_t rebuild_sequence, directory_sequence, partial_sequence;
    size_t size, capacity, moving;
    struct directory_entry *buckets[];
};

struct mscpd_directory_store *mscpd_directory_store_create(const struct mscpd_join *view,
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], size_t capacity)
{
    const size_t max_capacity = (SIZE_MAX - sizeof(struct mscpd_directory_store)) / sizeof(struct directory_entry *);
    if (view == NULL || view->phase != MSCPD_JOIN_REBUILD || (view->rebuild_type != 1U && view->released_step < 4U)
        || capacity == 0U || capacity > max_capacity) {
        return NULL;
    }
    struct mscpd_directory_store *store = calloc(1U, sizeof(*store) + capacity * sizeof(store->buckets[0]));
    if (store == NULL) {
        return NULL;
    }
    if (!mscpd_directory_build(view, weights, &store->directory)) {
        free(store);
        return NULL;
    }
    for (size_t i = 0U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        const struct mscpd_cluster_member *m = &view->members[i];
        store->members[i] = m->csid;
        if (m->csid != 0U && m->identity.incarnation == view->local.incarnation
            && memcmp(m->identity.system_id, view->local.system_id, sizeof(view->local.system_id)) == 0) {
            store->local = m->csid;
        }
    }
    if (store->local == 0U) {
        free(store);
        return NULL;
    }
    store->capacity = capacity;
    store->rebuild_sequence = view->rebuild_sequence;
    store->directory_sequence = view->directory_sequence;
    store->partial_sequence = view->partial_sequence;
    return store;
}

static bool same_ranges(const struct mscpd_dlm_directory *a, const struct mscpd_dlm_directory *b)
{
    if (a->count != b->count) return false;
    for (size_t i = 0U; i < a->count; ++i) {
        if (a->ranges[i].csid != b->ranges[i].csid || a->ranges[i].end != b->ranges[i].end) return false;
    }
    return true;
}

bool mscpd_directory_partial(struct mscpd_directory_store *store, const struct mscpd_join *view,
    const struct mscpd_dlm_directory *directory)
{
    if (!store || !view || !directory || store->moving || view->phase != MSCPD_JOIN_REBUILD
        || view->rebuild_type != 2U || view->released_step != 4U
        || store->rebuild_sequence != view->rebuild_sequence
        || store->directory_sequence != view->directory_sequence
        || (uint16_t)(store->partial_sequence + 1U) != view->partial_sequence
        || !same_ranges(&store->directory, directory)) return false;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        uint32_t id = view->members[i].csid;
        if (id != store->members[i] && (id || store->members[i] == store->local)) return false;
    }
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) store->members[i] = view->members[i].csid;
    for (size_t i = 0U; i < store->capacity && store->size; ++i) {
        struct directory_entry **link = &store->buckets[i];
        while (*link) {
            struct directory_entry *entry = *link;
            size_t slot = entry->master & UINT16_MAX;
            if (slot < MSCPD_CLUSTER_SLOTS && store->members[slot] == entry->master) {
                link = &entry->next;
            } else {
                *link = entry->next;
                free(entry);
                --store->size;
            }
        }
    }
    store->partial_sequence = view->partial_sequence;
    return true;
}

bool mscpd_directory_merge(struct mscpd_directory_store *store, const struct mscpd_join *view,
    const struct mscpd_dlm_directory *directory)
{
    if (!store || !view || !directory || view->proposal.rebuild_type != 1U
        || (view->phase != MSCPD_JOIN_PREPARED && view->phase != MSCPD_JOIN_REBUILD)
        || store->rebuild_sequence != view->proposal.rebuild_sequence
        || store->directory_sequence != view->proposal.directory_sequence
        || store->partial_sequence != view->proposal.partial_sequence
        || !same_ranges(&store->directory, directory)) return false;
    size_t added = 0U;
    for (size_t i = 1U; i < MSCPD_CLUSTER_SLOTS; ++i) {
        if (store->members[i] == view->members[i].csid) continue;
        if (store->members[i] || added || (view->members[i].csid & UINT16_MAX) != i) return false;
        added = i;
    }
    if (!added) return false;
    if (view->phase == MSCPD_JOIN_REBUILD) store->members[added] = view->members[added].csid;
    return true;
}

void mscpd_directory_store_destroy(struct mscpd_directory_store *store)
{
    if (store != NULL) {
        for (size_t i = 0U; i < store->capacity; ++i) {
            struct directory_entry *e = store->buckets[i];
            while (e != NULL) {
                struct directory_entry *next = e->next;
                free(e);
                e = next;
            }
        }
        free(store);
    }
}

/* The local index is over the resource key. Its value has no wire meaning. */
static size_t bucket(const struct mscpd_directory_store *store, uint16_t group,
    uint8_t access_mode, struct mscpd_span name)
{
    uint32_t h = (uint32_t)group << 8U | access_mode;
    for (size_t i = 0U; i < name.size; ++i) {
        h = (h ^ name.data[i]) * UINT32_C(16777619);
    }
    return h % store->capacity;
}

static bool matches(const struct directory_entry *e, uint16_t group, uint8_t access_mode, struct mscpd_span name)
{
    return e->group == group && e->access_mode == access_mode && e->length == name.size
        && memcmp(e->name, name.data, name.size) == 0;
}

uint32_t mscpd_directory_local(const struct mscpd_directory_store *store)
{
    return store ? store->local : 0U;
}

uint32_t mscpd_directory_owner(const struct mscpd_directory_store *store, uint32_t root_hash)
{
    return store == NULL ? 0U : mscpd_directory_lookup(&store->directory, (uint16_t)(root_hash >> 16U));
}

static struct directory_entry *find_entry(const struct mscpd_directory_store *store, uint16_t group,
    uint8_t access_mode, struct mscpd_span name)
{
    for (struct directory_entry *e = store->buckets[bucket(store, group, access_mode, name)];
            e != NULL; e = e->next) {
        if (matches(e, group, access_mode, name)) {
            return e;
        }
    }
    return NULL;
}

uint32_t mscpd_directory_master(const struct mscpd_directory_store *store, uint16_t group,
    uint8_t access_mode, struct mscpd_span name)
{
    if (store == NULL || name.data == NULL || name.size == 0U || name.size > 31U) {
        return 0U;
    }
    const struct directory_entry *e = find_entry(store, group, access_mode, name);
    return e ? e->master : 0U;
}

static bool remote_member(const struct mscpd_directory_store *store, uint32_t csid)
{
    size_t slot = csid & UINT16_MAX;
    return csid && csid != store->local && slot < MSCPD_CLUSTER_SLOTS && store->members[slot] == csid;
}

static bool valid_sender(const struct mscpd_directory_store *store, uint32_t sender,
    const mscpd_dlm_directory_record *entry)
{
    return store != NULL && remote_member(store, sender) && entry != NULL && entry->name.data != NULL
        && entry->name.size != 0U && entry->name.size <= 31U;
}

static bool insert(struct mscpd_directory_store *store, uint32_t sender, const mscpd_dlm_directory_record *entry)
{
    if (store->size == store->capacity) {
        return false;
    }
    struct directory_entry *e = malloc(sizeof(*e));
    if (e == NULL) {
        return false;
    }
    size_t slot = bucket(store, entry->group, entry->access_mode, entry->name);
    e->next = store->buckets[slot];
    e->master = sender;
    e->new_master = 0U;
    e->group = entry->group;
    e->access_mode = entry->access_mode;
    e->length = (uint8_t)entry->name.size;
    memcpy(e->name, entry->name.data, entry->name.size);
    store->buckets[slot] = e;
    ++store->size;
    return true;
}

bool mscpd_directory_enter(struct mscpd_directory_store *store, uint32_t sender,
    const struct mscpd_dlm_enter_dir *entry, enum mscpd_dlm_dir_result *result)
{
    if (result == NULL || !valid_sender(store, sender, entry)) {
        return false;
    }
    *result = MSCPD_DIR_RETRY;
    if (entry->directory_sequence != store->directory_sequence) {
        return true;
    }
    if (mscpd_directory_owner(store, entry->hash) != store->local) {
        return false;
    }
    if (mscpd_directory_master(store, entry->group, entry->access_mode, entry->name) == 0U
        && insert(store, sender, entry)) {
        *result = MSCPD_DIR_DO_LOCAL;
    }
    return true;
}

bool mscpd_directory_route_root(struct mscpd_directory_store *store, uint32_t sender,
    const mscpd_dlm_directory_record *request, struct mscpd_directory_route *route)
{
    if (route == NULL || !valid_sender(store, sender, request)) {
        return false;
    }
    *route = (struct mscpd_directory_route){.kind = MSCPD_ROUTE_RETRY};
    if (request->directory_sequence != store->directory_sequence) {
        return true;
    }
    uint32_t owner = mscpd_directory_owner(store, request->hash);
    if (owner == store->local) {
        const struct directory_entry *entry = find_entry(store, request->group, request->access_mode, request->name);
        if (entry && entry->new_master && entry->master != entry->new_master) {
            /* A directory lookup during SHUTDOWN is redirected to the
             * future master. That master retries its own lookup. */
            if (entry->new_master != sender) {
                route->kind = MSCPD_ROUTE_RESEND;
                route->destination = entry->new_master;
            }
            return true;
        }
        owner = entry ? entry->master : 0U;
        if (owner == 0U) {
            if (!insert(store, sender, request)) {
                return false;
            }
            owner = sender;
        }
    }
    if (owner == sender) {
        route->kind = MSCPD_ROUTE_DO_LOCAL;
    } else {
        route->kind = MSCPD_ROUTE_RESEND;
        route->destination = owner;
    }
    return true;
}

enum mscpd_directory_removal mscpd_directory_remove(struct mscpd_directory_store *store,
    uint32_t sender, const mscpd_dlm_directory_record *request)
{
    if (!valid_sender(store, sender, request)) {
        return MSCPD_DIRECTORY_INCONSISTENT;
    }
    if (request->directory_sequence != store->directory_sequence) {
        return MSCPD_DIRECTORY_STALE;
    }
    if (mscpd_directory_owner(store, request->hash) != store->local) {
        return MSCPD_DIRECTORY_INCONSISTENT;
    }
    size_t slot = bucket(store, request->group, request->access_mode, request->name);
    struct directory_entry **link = &store->buckets[slot];
    while (*link != NULL) {
        struct directory_entry *e = *link;
        if (matches(e, request->group, request->access_mode, request->name)) {
            if (e->master != sender || e->new_master) {
                return MSCPD_DIRECTORY_INCONSISTENT;
            }
            *link = e->next;
            free(e);
            --store->size;
            return MSCPD_DIRECTORY_REMOVED;
        }
        link = &e->next;
    }
    return MSCPD_DIRECTORY_INCONSISTENT;
}

bool mscpd_directory_moving(const struct mscpd_directory_store *store)
{
    return store && store->moving != 0U;
}

bool mscpd_directory_remaster(struct mscpd_directory_store *store, uint32_t sender,
    const struct mscpd_dlm_remaster *request, struct mscpd_directory_remaster_action *action)
{
    if (!store || !request || !action || !remote_member(store, sender)
        || request->rebuild_sequence != store->rebuild_sequence) {
        return false;
    }
    uint32_t hash;
    if (mscpd_dlm_root_hash(request->group, request->access_mode, request->name, &hash) != MSCPD_WIRE_OK
        || request->hash != hash) {
        return false;
    }
    struct directory_entry *entry = find_entry(store, request->group, request->access_mode, request->name);
    *action = (struct mscpd_directory_remaster_action){.reply = MSCPD_RM_ACK};
    switch (request->header.function) {
    case MSCPD_DLM_RM_REQ:
    case MSCPD_DLM_RM_SHUTDOWN:
        if (request->partial_sequence != store->partial_sequence) {
            action->reply = MSCPD_RM_RETRY;
            return true;
        }
        /* A directory-only participant has no local process or master
         * copies. A request to become the master needs the owner path. */
        if (!entry) {
            if (request->header.function == MSCPD_DLM_RM_SHUTDOWN && request->new_master == store->local)
                return false;
            action->reply = MSCPD_RM_NAK;
            return true;
        }
        if (request->header.function != MSCPD_DLM_RM_SHUTDOWN || sender != entry->master
            || entry->new_master || sender == request->new_master || !remote_member(store, request->new_master)) {
            return false;
        }
        entry->new_master = request->new_master;
        entry->original_rebuild = request->original_rebuild;
        entry->original_partial = request->original_partial;
        ++store->moving;
        return true;
    case MSCPD_DLM_RM_RBLD_START:
        /* SHUTDOWN inhibits partial rebuilds until START. The full
         * generation was checked at dispatch, and DONE echoes SHUTDOWN. */
        if (!entry || !entry->new_master || sender != entry->master || entry->master == entry->new_master) {
            return false;
        }
        /* INIT_TREE replaces the directory CSID. A directory-only node
         * has zero process locks to rebuild and sends DONE immediately. */
        entry->master = entry->new_master;
        action->done_to = entry->master;
        action->rebuild = entry->original_rebuild;
        action->partial = entry->original_partial;
        return true;
    case MSCPD_DLM_RM_COMPLETE:
        if (request->partial_sequence != store->partial_sequence) {
            action->reply = MSCPD_RM_RETRY;
            return true;
        }
        if (!entry || sender != entry->new_master || sender != entry->master) {
            return false;
        }
        entry->new_master = 0U;
        --store->moving;
        return true;
    default:
        return false;
    }
}
