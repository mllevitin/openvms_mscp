/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#ifndef MSCPD_DLM_MASTER_H
#define MSCPD_DLM_MASTER_H

#include "mscpd/dlm/process.h"
#include "mscpd/wire/dlm.h"

/* A tree of full-range resources under one named root in a committed membership view. The caller
 * routes NEWLOCK by key and dispatches all messages on authenticated SCS paths.
 * The local EX and remote master copies have stable addresses until release. */
struct mscpd_master_copy;
struct mscpd_master_bucket;
struct mscpd_master_resource {
    struct mscpd_dlm_resource locks;
    struct mscpd_master_resource *parent, *first_child, *sibling, *next_ready;
    struct mscpd_master_resource *indexed_next, **sibling_link;
    struct mscpd_master_copy *copies;
    uint32_t children, value_sequence, name_hash;
    uint8_t length, name[31];
    bool scheduled, rebuilt_value_current;
};
struct mscpd_dlm_master {
    struct mscpd_master_resource root, *ready;
    struct mscpd_dlm_lock local;
    struct mscpd_master_copy *copies, *last_copy;
    struct mscpd_master_bucket *index;
    size_t buckets, copy_count, child_count;
    uint32_t next_id; /* Next unused index. Zero means no active master. */
    uint32_t *free_ids;
    size_t free_head, free_count, free_capacity;
    uint16_t rebuild, directory;
    bool pending_notifications;
};

bool mscpd_master_has_member(const struct mscpd_dlm_master *master, uint32_t csid);
/* Run after committed removal. The caller resumes grants at the recovery barrier. */
bool mscpd_master_rundown_member(struct mscpd_dlm_master *master, uint32_t csid);
bool mscpd_master_start(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory);
/* A newly elected master keeps the existing full-range process lock and
 * resource value. The process LKID remains owned by its original caller. */
bool mscpd_master_restore_local(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory,
    const struct mscpd_dlm_grant *held);
/* Restore a local process lock, including its place in a conversion or wait
 * queue. Grant arbitration resumes only after finish_remaster. */
bool mscpd_master_restore_process(struct mscpd_dlm_master *master, uint16_t rebuild, uint16_t directory,
    const struct mscpd_dlm_process_copy *copy);
bool mscpd_dlm_update_remaster_value(struct mscpd_dlm_grant *held, const struct mscpd_dlm_remaster_value *update);
/* Rebuild a received process copy at the elected master. The caller checks
 * tree identity and both generations before entering this path. */
bool mscpd_master_restore_remote(struct mscpd_dlm_master *master, uint32_t sender,
    const struct mscpd_dlm_rebuild_lock *request, uint16_t sequence, uint16_t ack,
    uint32_t response_id, uint16_t reply_generation, struct mscpd_mut_span output);
/* Run tree fixup after all copies have arrived, before resuming peers. */
void mscpd_master_finish_remaster(struct mscpd_dlm_master *master, bool local_value_current);
bool mscpd_master_release(struct mscpd_dlm_master *master, const uint8_t value[16]);
void mscpd_master_destroy(struct mscpd_dlm_master *master);

/* A successful one-way dequeue produces no reply. Drain asynchronous grants
 * after delivering the reply and before accepting further requests. */
bool mscpd_master_receive(struct mscpd_dlm_master *master, uint32_t sender, struct mscpd_span input,
    uint16_t sequence, uint16_t ack, struct mscpd_mut_span output, bool *reply);
bool mscpd_master_next(struct mscpd_dlm_master *master, uint32_t *recipient, struct mscpd_dlm_grant *grant);
/* Early recovery leaves protected queue heads in place. */
bool mscpd_master_next_unprotected(struct mscpd_dlm_master *master, uint32_t *recipient, struct mscpd_dlm_grant *grant);

/* Drain notifications after sending the immediate response and asynchronous grants. */
typedef bool (*mscpd_master_notify_fn)(void *context, uint32_t member, const struct mscpd_dlm_blocking *notice);
bool mscpd_master_notify(struct mscpd_dlm_master *master, mscpd_master_notify_fn send, void *context);

/* Distributed GETLKI standard information, including queue counts and the master CSID. */
bool mscpd_master_info(struct mscpd_dlm_master *master, uint32_t local, uint32_t sender,
    struct mscpd_span input, uint16_t sequence, uint16_t ack, struct mscpd_mut_span output);

#endif
