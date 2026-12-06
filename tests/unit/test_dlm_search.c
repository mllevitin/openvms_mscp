/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/search.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #x); return 1; } } while (0)

struct emitted {
    uint32_t destination;
    bool redo;
    struct mscpd_dlm_search message;
};

struct output_log {
    size_t count;
    struct emitted rows[8];
};

static bool emit(void *context, uint32_t destination, bool redo, const struct mscpd_dlm_search *message)
{
    struct output_log *log = context;
    if (log->count == sizeof(log->rows) / sizeof(log->rows[0])) return false;
    log->rows[log->count++] = (struct emitted){destination, redo, *message};
    return true;
}

static int test_process_search(void)
{
    struct mscpd_dlm_search_owner owner = {.priority = 17};
    struct mscpd_dlm_process_copy granted = {0}, waiting = {0}, converting = {0}, ignored = {0};
    CHECK(mscpd_dlm_attach_copy(&owner, &granted, 101));
    CHECK(mscpd_dlm_attach_copy(&owner, &waiting, 102));
    CHECK(mscpd_dlm_attach_copy(&owner, &converting, 103));
    CHECK(mscpd_dlm_attach_copy(&owner, &ignored, 104));
    granted.state = MSCPD_LOCK_GRANTED;
    waiting.state = MSCPD_LOCK_WAITING;
    converting.state = MSCPD_LOCK_CONVERTING;
    waiting.master_csid = 21;
    converting.master_csid = 22;
    waiting.grant.master_lock = converting.grant.master_lock = 11;
    ignored.state = MSCPD_LOCK_WAITING;
    ignored.request.flags = MSCPD_LOCK_FLAG_NO_DEADLOCK_WAIT;
    struct mscpd_dlm_search search = {.next_lock=101, .origin_lock=301, .origin_csid=9, .origin_pid=41,
        .task_pid=42, .expiration=900, .victim_priority=17, .victim_lock=401, .victim_csid=12};
    uint64_t latest = 0;
    struct output_log log = {0};

    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log));
    CHECK(latest==900 && owner.visited_expiration==900 && log.count==2);
    CHECK(log.rows[0].destination==22 && log.rows[1].destination==21);
    for (size_t i=0; i<log.count; ++i) {
        const struct mscpd_dlm_search *next = &log.rows[i].message;
        CHECK(!log.rows[i].redo && next->next_lock==11 && next->victim_csid==15);
        CHECK(next->victim_lock==(i==0 ? 103U : 102U) && next->victim_priority==17);
        CHECK(next->origin_lock==301 && next->origin_csid==9 && next->origin_pid==41 && next->task_pid==42);
        CHECK(next->expiration==900);
    }
    search.next_lock=102;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log) && log.count==2);
    search.expiration=901;
    search.victim_priority=0;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log));
    CHECK(log.count==3 && log.rows[2].message.victim_csid==12 && log.rows[2].message.victim_lock==401);
    search.next_lock=101;
    search.expiration=902;
    converting.remastering=true;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log));
    CHECK(log.count==5 && !log.rows[3].redo && log.rows[3].destination==21);
    CHECK(log.rows[4].redo && log.rows[4].destination==9 && log.rows[4].message.lifetime==0);
    search.expiration=800;
    search.lifetime=2;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log));
    CHECK(log.count==6 && log.rows[5].redo && log.rows[5].destination==9 && log.rows[5].message.lifetime==3);
    CHECK(latest==902 && owner.visited_expiration==902);
    granted.remastering=true;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log));
    CHECK(log.count==7 && log.rows[6].redo && log.rows[6].message.lifetime==2);
    search.next_lock=999;
    CHECK(mscpd_dlm_search_process(&latest,&owner,15,&search,emit,&log) && log.count==7);
    CHECK(search.victim_lock==401 && search.origin_lock==301 && search.lifetime==2);
    struct mscpd_dlm_search_owner other = {0};
    struct mscpd_dlm_process_copy spare = {0};
    CHECK(!mscpd_dlm_attach_copy(&other, &waiting, 201));
    CHECK(!mscpd_dlm_attach_copy(&owner, &spare, 102));
    CHECK(mscpd_dlm_find_copy(&owner, 102) == &waiting && !mscpd_dlm_find_copy(&other, 102));
    CHECK(mscpd_dlm_detach_copy(&waiting) && !mscpd_dlm_find_copy(&owner, 102));
    CHECK(converting.next == &granted && !mscpd_dlm_detach_copy(&waiting));
    CHECK(mscpd_dlm_attach_copy(&other, &waiting, 201) && !waiting.grant.master_lock);
    CHECK(mscpd_dlm_detach_copy(&waiting) && !other.copies);
    CHECK(mscpd_dlm_detach_copy(&ignored) && mscpd_dlm_detach_copy(&granted));
    CHECK(mscpd_dlm_detach_copy(&converting) && !owner.copies);
    return 0;
}

int main(void)
{
    uint8_t input[MSCPD_DLM_P27_SIZE + 1U] = {0}, output[MSCPD_DLM_P27_SIZE + 1U] = {0};
    struct mscpd_mut_span request = {input + 1, sizeof(input) - 1U}, out = {output + 1, sizeof(output) - 1U};
    struct mscpd_span msg = {request.data, request.size};
    const uint32_t csid = 0x30004U;
    uint64_t expiration = 0U, stamp = 0U;
    request.data[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    request.data[9] = MSCPD_DLM_TIMESTAMP_REQUEST;
    (void)mscpd_wire_write_le16(request, 12, 3U);
    (void)mscpd_wire_write_le16(request, 14, 5U);
    for (size_t i = 20U; i < 60U; ++i) request.data[i] = (uint8_t)(2U * i + 1U);
    (void)mscpd_wire_write_le32(request, 28, csid);
    request.data[18] = 2U;
    const uint64_t now = UINT64_C(0xb9000012340000);
    for (size_t len = 0; len < msg.size; ++len) {
        CHECK(!mscpd_dlm_timestamp_request(&expiration, now, csid, 3, 5, (struct mscpd_span){msg.data,len}, 9, 6, out));
        CHECK(!mscpd_dlm_timestamp_request(&expiration, now, csid, 3, 5, msg, 9, 6, (struct mscpd_mut_span){out.data,len}));
    }
    CHECK(!mscpd_dlm_timestamp_request(&expiration, now, csid+1U, 3, 5, msg, 9, 6, out));
    CHECK(!mscpd_dlm_timestamp_request(&expiration, now, csid, 3, 6, msg, 9, 6, out));
    CHECK(!mscpd_dlm_timestamp_request(&expiration, UINT64_MAX, csid, 3, 5, msg, 9, 6, out));
    request.data[18] = UINT8_MAX;
    CHECK(!mscpd_dlm_timestamp_request(&expiration, now, csid, 3, 5, msg, 9, 6, out));
    CHECK(expiration == 0U);
    request.data[18] = 2U;
    CHECK(mscpd_dlm_timestamp_request(&expiration, now, csid, 3, 5, msg, 9, 6, out));
    CHECK(expiration == now + 2000000U && out.data[9] == MSCPD_DLM_SEARCH_DEADLOCK);
    CHECK(!memcmp(out.data+20, msg.data+20, 12) && !memcmp(out.data+40, msg.data+40, 20));
    CHECK(mscpd_wire_read_le64((struct mscpd_span){out.data,out.size}, 32, &stamp) == MSCPD_WIRE_OK && stamp == expiration);
    CHECK(mscpd_dlm_timestamp_request(&expiration, stamp-1U, csid, 3, 5, msg, 10, 7, out));
    CHECK(expiration == stamp && out.data[9] == MSCPD_DLM_REDO_SEARCH && out.data[18] == 2U);
    CHECK(!memcmp(out.data+24, msg.data+24, 4));
    for (size_t i = 28; i < out.size; ++i) CHECK(out.data[i] == 0U);
    request.data[18] = 0U;
    CHECK(mscpd_dlm_timestamp_request(&expiration, stamp, csid, 3, 5, msg, 11, 8, request));
    CHECK(expiration == stamp + 500000U && request.data[9] == MSCPD_DLM_SEARCH_DEADLOCK);
    return test_process_search();
}
