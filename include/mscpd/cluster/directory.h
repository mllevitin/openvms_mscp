/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_CLUSTER_DIRECTORY_H
#define MSCPD_CLUSTER_DIRECTORY_H

#include "mscpd/cluster/join.h"

struct mscpd_directory_range {
    uint32_t csid;
    uint32_t end; /* Exclusive upper bound of this member's directory slots. */
};

struct mscpd_dlm_directory {
    size_t count;
    struct mscpd_directory_range ranges[MSCPD_CLUSTER_SLOTS];
};

/* Build from the prepared or committed membership and each occupied CSID
 * slot's STATUS weight. A directory built from a proposal is provisional. */
bool mscpd_directory_build(const struct mscpd_join *view,
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], struct mscpd_dlm_directory *directory);

/* Preview ownership before committing removal of unreachable members. */
bool mscpd_directory_project(const struct mscpd_join *view, const uint8_t members[MSCPD_CLUSTER_VECTOR_BYTES],
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], struct mscpd_dlm_directory *directory);

/* Return a full CSID for the resource's 16-bit directory hash, including
 * local destinations. An empty directory has no owner and returns zero. */
uint32_t mscpd_directory_lookup(const struct mscpd_dlm_directory *directory, uint16_t hash);

/* Directory for an initially empty member during one committed recovery.
 * Create at DOSTEP 4 of a directory rebuild, or on first admission by merge.
 * The caller serializes access and supplies the sender CSID from its SCS path. */
struct mscpd_directory_store;
struct mscpd_directory_store *mscpd_directory_store_create(const struct mscpd_join *view,
    const uint16_t weights[MSCPD_CLUSTER_SLOTS], size_t capacity);
/* A merge admits a member without changing directory ownership or generations.
 * Preparation only checks the new view. Commit updates the accepted senders. */
bool mscpd_directory_merge(struct mscpd_directory_store *store, const struct mscpd_join *view,
    const struct mscpd_dlm_directory *directory);
/* A partial rebuild retains ranges and the registrations of surviving masters. */
bool mscpd_directory_partial(struct mscpd_directory_store *store, const struct mscpd_join *view,
    const struct mscpd_dlm_directory *directory);
void mscpd_directory_store_destroy(struct mscpd_directory_store *store);
/* A valid registration returns DO_LOCAL or RETRY. An unknown sender or wrong
 * destination is a routing error and leaves the store unchanged. */
bool mscpd_directory_enter(struct mscpd_directory_store *store, uint32_t sender,
    const struct mscpd_dlm_enter_dir *entry, enum mscpd_dlm_dir_result *result);
/* Local CSID and hash directory in this committed membership view. */
uint32_t mscpd_directory_local(const struct mscpd_directory_store *store);
uint32_t mscpd_directory_owner(const struct mscpd_directory_store *store, uint32_t root_hash);
uint32_t mscpd_directory_master(const struct mscpd_directory_store *store, uint16_t group,
    uint8_t access_mode, struct mscpd_span name);

/* Use for a root lookup after excluding locally mastered locks and remastering
 * operations. Transport admission, quorum and the requester's lock grant are separate. */
bool mscpd_directory_route_root(struct mscpd_directory_store *store, uint32_t sender,
    const mscpd_dlm_directory_record *request, struct mscpd_directory_route *route);

enum mscpd_directory_removal { MSCPD_DIRECTORY_REMOVED, MSCPD_DIRECTORY_STALE, MSCPD_DIRECTORY_INCONSISTENT };
/* One-way removal of a directory-only entry. A local resource with locks or
 * waiters requires the lock master's own state transition. */
enum mscpd_directory_removal mscpd_directory_remove(struct mscpd_directory_store *store,
    uint32_t sender, const mscpd_dlm_directory_record *request);

/* A participant holding only the directory entry changes the CSID without
 * creating a local lock. A nonzero done_to selects the one-way RBLD_DONE. */
struct mscpd_directory_remaster_action {
    enum mscpd_dlm_remaster_result reply;
    uint32_t done_to;
    uint16_t rebuild, partial;
};
bool mscpd_directory_moving(const struct mscpd_directory_store *store);
bool mscpd_directory_remaster(struct mscpd_directory_store *store, uint32_t sender,
    const struct mscpd_dlm_remaster *request, struct mscpd_directory_remaster_action *action);

#endif
