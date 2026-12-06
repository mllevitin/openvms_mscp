/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/directory.h"

#include <stdlib.h>
#include <string.h>

struct directory_entry {
    struct directory_entry *next;
    uint32_t master;
    uint16_t group;
    uint8_t access_mode, length, name[31];
};

struct mscpd_directory_store {
    struct mscpd_dlm_directory directory;
    uint32_t local, members[MSCPD_CLUSTER_SLOTS];
    uint16_t directory_sequence;
    size_t size, capacity;
    struct directory_entry *buckets[];
};

struct mscpd_directory_store *mscpd_directory_store_create(const struct mscpd_join *view,
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], size_t capacity)
{
    const size_t max_capacity = (SIZE_MAX - sizeof(struct mscpd_directory_store)) / sizeof(struct directory_entry *);
    if (view == NULL || view->phase != MSCPD_JOIN_REBUILD || view->released_step < 4U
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
    store->directory_sequence = view->directory_sequence;
    return store;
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

uint32_t mscpd_directory_master(const struct mscpd_directory_store *store, uint16_t group,
    uint8_t access_mode, struct mscpd_span name)
{
    if (store == NULL || name.data == NULL || name.size == 0U || name.size > 31U) {
        return 0U;
    }
    for (const struct directory_entry *e = store->buckets[bucket(store, group, access_mode, name)];
            e != NULL; e = e->next) {
        if (matches(e, group, access_mode, name)) {
            return e->master;
        }
    }
    return 0U;
}

static bool valid_sender(const struct mscpd_directory_store *store, uint32_t sender,
    const mscpd_dlm_directory_record *entry)
{
    size_t index = sender & UINT16_MAX;
    return store != NULL && sender != 0U && sender != store->local && index < MSCPD_CLUSTER_SLOTS
        && store->members[index] == sender && entry != NULL && entry->name.data != NULL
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
        owner = mscpd_directory_master(store, request->group, request->access_mode, request->name);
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
            if (e->master != sender) {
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
