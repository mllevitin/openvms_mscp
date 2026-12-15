/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/master.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

/* Only the master test binary wraps these calls. Count lookups without
 * relying on wall-clock thresholds, and fail one selected allocation. */
static size_t comparisons, fail_allocation;
int __real_memcmp(const void *, const void *, size_t);
int __wrap_memcmp(const void *, const void *, size_t);
void *__real_calloc(size_t, size_t);
void *__wrap_calloc(size_t, size_t);

int __wrap_memcmp(const void *a, const void *b, size_t size)
{
    ++comparisons;
    return __real_memcmp(a, b, size);
}

void *__wrap_calloc(size_t count, size_t size)
{
    if (fail_allocation && --fail_allocation == 0U)
        return NULL;
    return __real_calloc(count, size);
}

struct sent_notice {
    unsigned int calls;
    uint32_t member;
    struct mscpd_dlm_blocking message;
    bool ready;
};

static bool record_notice(void *context, uint32_t member, const struct mscpd_dlm_blocking *notice)
{
    struct sent_notice *sent = context;
    if (!sent->ready)
        return false;
    ++sent->calls;
    sent->member = member;
    sent->message = *notice;
    return true;
}

struct tree_test {
    struct mscpd_dlm_master master;
    uint8_t rx[MSCPD_DLM_P27_SIZE], tx[MSCPD_DLM_P27_SIZE];
};

static bool tree_request(struct tree_test *t, uint32_t member, uint32_t process, uint32_t parent_process,
    uint32_t parent_master, struct mscpd_span name, enum mscpd_lock_mode mode, unsigned int *state, uint32_t *id)
{
    struct mscpd_dlm_root_request r = {.rebuild_sequence = 1, .directory_sequence = 2, .access_mode = 3,
        .process_id = 88, .process_lock = process, .requested_mode = (uint8_t)mode, .requested_end = UINT32_MAX,
        .flags = parent_process ? 0U : 16U, .name = name};
    struct mscpd_mut_span rx = {t->rx, sizeof(t->rx)}, tx = {t->tx, sizeof(t->tx)};
    bool reply;
    if (mscpd_dlm_encode_root_request(1, 1, 77, &r, rx) != MSCPD_WIRE_OK)
        return false;
    (void)mscpd_wire_write_le32(rx, 36, parent_process);
    (void)mscpd_wire_write_le32(rx, 40, parent_master);
    if (!mscpd_master_receive(&t->master, member, (struct mscpd_span){rx.data, rx.size}, 1, 1, tx, &reply) || !reply)
        return false;
    *state = tx.data[34];
    return mscpd_wire_read_le32((struct mscpd_span){tx.data, tx.size}, 20, id) == MSCPD_WIRE_OK;
}

static bool tree_release(struct tree_test *t, uint32_t member, uint32_t process, uint32_t id)
{
    struct mscpd_dlm_grant g = {.rebuild_sequence = 1, .directory_sequence = 2, .master_lock = id,
        .process_lock = process, .granted_end = UINT32_MAX};
    bool reply;
    return mscpd_dlm_encode_dequeue(2, 2, &g, (struct mscpd_mut_span){t->rx, sizeof(t->rx)}) == MSCPD_WIRE_OK
        && mscpd_master_receive(&t->master, member, (struct mscpd_span){t->rx, sizeof(t->rx)},
                2, 2, (struct mscpd_mut_span){t->tx, sizeof(t->tx)}, &reply) && !reply;
}

static bool tree_counts(struct tree_test *t, uint32_t member, uint32_t process, uint32_t id,
    uint32_t locks, uint32_t resources)
{
    struct mscpd_mut_span rx = {t->rx, sizeof(t->rx)}, tx = {t->tx, sizeof(t->tx)};
    struct mscpd_span info = {tx.data, tx.size};
    uint32_t l, r;
    memset(t->rx, 0, sizeof(t->rx));
    rx.data[8] = MSCPD_CLUSTER_LOCK_INFO;
    rx.data[9] = 1;
    (void)mscpd_wire_write_le32(rx, 4, 31);
    (void)mscpd_wire_write_le32(rx, 24, id);
    (void)mscpd_wire_write_le32(rx, 28, process);
    (void)mscpd_wire_write_le16(rx, 80, 1);
    return mscpd_master_info(&t->master, 3, member, (struct mscpd_span){rx.data, rx.size}, 3, 3, tx)
        && tx.data[32] == 1 && mscpd_wire_read_le32(info, 40, &r) == MSCPD_WIRE_OK
        && mscpd_wire_read_le32(info, 120, &l) == MSCPD_WIRE_OK && l == locks && r == resources;
}

static int tree_test(void)
{
    const struct mscpd_span root = {(const uint8_t *)"root",4}, left = {(const uint8_t *)"LEFT",4},
        right = {(const uint8_t *)"RIGHT",5}, leaf = {(const uint8_t *)"X\0Z",3};
    uint32_t ar, br, al, bl, b_right, a_leaf, b_leaf, b_other, ignored, recipient;
    unsigned int state;
    struct tree_test t = {0};
    struct mscpd_dlm_grant grant;
    CHECK(mscpd_master_start(&t.master,1,2));
    CHECK(tree_request(&t,1,10,0,0,root,MSCPD_LOCK_NL,&state,&ar));
    CHECK(tree_request(&t,2,10,0,0,root,MSCPD_LOCK_NL,&state,&br));
    CHECK(!tree_request(&t,2,11,10,ar,left,MSCPD_LOCK_NL,&state,&ignored));
    CHECK(tree_request(&t,1,11,10,ar,left,MSCPD_LOCK_NL,&state,&al));
    CHECK(tree_request(&t,2,11,10,br,left,MSCPD_LOCK_NL,&state,&bl));
    CHECK(tree_request(&t,2,12,10,br,right,MSCPD_LOCK_NL,&state,&b_right) && t.master.root.children == 2);
    CHECK(tree_request(&t,1,13,11,al,leaf,MSCPD_LOCK_EX,&state,&a_leaf) && state == 0xfa);
    CHECK(tree_request(&t,2,13,12,b_right,leaf,MSCPD_LOCK_EX,&state,&b_other) && state == 0xfa);
    CHECK(tree_request(&t,2,14,11,bl,leaf,MSCPD_LOCK_EX,&state,&b_leaf) && state == 0xfb);
    CHECK(tree_counts(&t,1,10,ar,1,2) && tree_counts(&t,2,10,br,2,2));
    CHECK(tree_counts(&t,1,11,al,1,1) && tree_counts(&t,2,11,bl,1,1));
    CHECK(!tree_release(&t,1,11,al) && !tree_release(&t,2,10,br));
    CHECK(!mscpd_master_next(&t.master,&recipient,&grant));
    CHECK(tree_release(&t,1,13,a_leaf));
    CHECK(mscpd_master_next(&t.master,&recipient,&grant) && recipient == 2 && grant.master_lock == b_leaf);
    CHECK(tree_release(&t,2,14,b_leaf));
    CHECK(!mscpd_master_next(&t.master,&recipient,&grant));
    CHECK(tree_release(&t,2,13,b_other) && tree_release(&t,1,11,al) && tree_release(&t,2,11,bl));
    CHECK(t.master.root.children == 1 && tree_release(&t,2,12,b_right) && !t.master.root.first_child);
    CHECK(mscpd_master_has_member(&t.master, 1U) && mscpd_master_has_member(&t.master, 2U));
    CHECK(!mscpd_master_has_member(&t.master, 0x10001U));
    CHECK(tree_release(&t,1,10,ar) && tree_release(&t,2,10,br) && !t.master.copies);
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_index_failure_and_collisions(void)
{
    /* Equal 32-bit FNV-1a hashes under the root, distinct binary names. */
    const uint8_t a[] = {0xea, 0x98, 0x28, 0x3c, 0x21};
    const uint8_t b[] = {0xc4, 0xac, 0x67, 0xb8, 0x78};
    const struct mscpd_span root = {(const uint8_t *)"root", 4U};
    const struct mscpd_span names[] = {
        {a, sizeof(a)}, {b, sizeof(b)}, {a, sizeof(a) - 1U}
    };
    struct tree_test t = {0};
    uint32_t parent, ids[16], id;
    unsigned state;

    CHECK(mscpd_master_start(&t.master, 1, 2));
    fail_allocation = 1U;
    CHECK(tree_request(&t, 1, 10, 0, 0, root, MSCPD_LOCK_NL, &state, &parent));
    CHECK(state == 0xfcU && !t.master.copies && !t.master.index);
    CHECK(tree_request(&t, 1, 10, 0, 0, root, MSCPD_LOCK_NL, &state, &parent));
    CHECK(state == MSCPD_DLM_REPLY_GRANTED);
    for (size_t fail = 1U; fail <= 2U; ++fail) {
        fail_allocation = fail;
        CHECK(tree_request(&t, 1, 20, 10, parent, names[0], MSCPD_LOCK_EX, &state, &id));
        CHECK(state == 0xfcU && tree_counts(&t, 1, 10, parent, 0, 0));
    }
    for (uint32_t i = 0U; i < 15U; ++i) {
        uint8_t byte = (uint8_t)i;
        struct mscpd_span name = i < 3U ? names[i] : (struct mscpd_span){&byte, 1U};
        CHECK(tree_request(&t, 1, 20U + i, 10, parent, name, MSCPD_LOCK_EX, &state, &ids[i]));
        CHECK(state == MSCPD_DLM_REPLY_GRANTED);
    }
    CHECK(t.master.buckets == 8U && tree_counts(&t, 1, 10, parent, 15, 15));
    /* The FIFO and the hash index both grow before the seventeenth copy.
     * Fail each allocation in turn. A retry must get the same fresh ID. */
    for (unsigned attempt = 0U; attempt < 2U; ++attempt) {
        fail_allocation = 1U;
        CHECK(tree_request(&t, 1, 35, 10, parent, root, MSCPD_LOCK_NL, &state, &id));
        CHECK(state == 0xfcU && t.master.buckets == 8U && tree_counts(&t, 1, 10, parent, 15, 15));
        CHECK(t.master.next_id == 17U && t.master.free_count == 0U);
    }
    CHECK(tree_request(&t, 1, 35, 10, parent, root, MSCPD_LOCK_NL, &state, &ids[15]));
    CHECK(state == MSCPD_DLM_REPLY_GRANTED && t.master.buckets > 8U);
    for (uint32_t i = 0U; i < 16U; ++i)
        CHECK(tree_release(&t, 1, 20U + i, ids[i]));
    CHECK(tree_release(&t, 1, 10, parent));
    CHECK(!t.master.copies && !t.master.last_copy && !t.master.index && !t.master.buckets);
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_master_id_churn(void)
{
    struct tree_test t = {0};
    const struct mscpd_span name = {(const uint8_t *)"root", 4};
    const struct mscpd_span child = {(const uint8_t *)"record", 6};
    uint32_t parent, id, first = 0;
    unsigned state;
    CHECK(mscpd_master_start(&t.master, 1, 2));
    CHECK(tree_request(&t, 1, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &parent));
    for (unsigned i = 0; i < 100000U; ++i) {
        CHECK(tree_request(&t, 1, 11, 10, parent, child, MSCPD_LOCK_NL, &state, &id));
        CHECK(state == MSCPD_DLM_REPLY_GRANTED && id != 0U && id != parent && id != first);
        if (i == 0U) first = id;
        CHECK((id & UINT32_C(0x00ffffff)) == 2U + i / 255U);
        CHECK((id >> 24) == 1U + i % 255U);
        if (i == 1U || i == 254U || i == 255U || i == 65535U || i == 99999U) {
            /* Same member and process ID, but an old master ID. */
            struct mscpd_mut_span request = {t.rx, sizeof(t.rx)};
            bool reply;
            t.rx[9] = MSCPD_DLM_CONVERT_REQUEST;
            t.rx[30] = MSCPD_LOCK_EX;
            CHECK(mscpd_wire_write_le32(request, 20, first) == MSCPD_WIRE_OK);
            CHECK(mscpd_wire_write_le16(request, 28, 2U) == MSCPD_WIRE_OK);
            CHECK(!mscpd_master_receive(&t.master, 1, (struct mscpd_span){t.rx, sizeof(t.rx)}, 2, 2,
                (struct mscpd_mut_span){t.tx, sizeof(t.tx)}, &reply));
            CHECK(t.master.root.first_child != NULL);
            CHECK(t.master.root.first_child->locks.held_count[MSCPD_LOCK_NL] == 1U);
            /* With only the master ID corrected, this same request succeeds. */
            CHECK(mscpd_wire_write_le32(request, 20, id) == MSCPD_WIRE_OK);
            CHECK(mscpd_master_receive(&t.master, 1, (struct mscpd_span){t.rx, sizeof(t.rx)}, 2, 2,
                (struct mscpd_mut_span){t.tx, sizeof(t.tx)}, &reply) && reply);
            CHECK(t.master.root.first_child->locks.held_count[MSCPD_LOCK_EX] == 1U);
            CHECK(!tree_release(&t, 1, 11, first));
            CHECK(t.master.root.first_child->locks.held_count[MSCPD_LOCK_EX] == 1U);
        }
        CHECK(tree_release(&t, 1, 11, id));
        CHECK(t.master.root.children == 0U);
    }
    CHECK(tree_release(&t, 1, 10, parent));
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_master_id_capacity(void)
{
    const struct mscpd_span name = {(const uint8_t *)"root", 4U};
    struct tree_test t = {0};
    uint32_t id, ignored;
    unsigned state;

    CHECK(mscpd_master_start(&t.master, 1, 2));
    /* Exercise the last usable index without allocating a 16M-entry table. */
    t.master.next_id = UINT32_C(0x00ffffff);
    for (uint32_t generation = 1U; generation <= 255U; ++generation) {
        CHECK(tree_request(&t, 1, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &id));
        CHECK(state == MSCPD_DLM_REPLY_GRANTED);
        CHECK(id == ((generation << 24) | UINT32_C(0x00ffffff)));
        CHECK(tree_request(&t, 2, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &ignored));
        CHECK(state == 0xfcU && t.tx[32] == 0x12U && t.tx[33] == 0x0eU);
        CHECK(tree_release(&t, 1, 10, id));
    }
    CHECK(tree_request(&t, 1, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &id));
    CHECK(state == 0xfcU && !t.master.copies && t.master.next_id == UINT32_C(0x01000000));
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_master_id_rebuild(void)
{
    const struct mscpd_span name = {(const uint8_t *)"root", 4U};
    struct tree_test t = {0};
    uint32_t first, second, other, id;
    unsigned state;
    struct mscpd_dlm_rebuild_lock restored = {
        .request = {.name = name, .process_lock = 10U, .access_mode = 3U,
            .requested_mode = MSCPD_LOCK_NL, .requested_end = UINT32_MAX},
        .state = MSCPD_REBUILT_GRANTED, .granted_mode = MSCPD_LOCK_NL,
        .granted_end = UINT32_MAX
    };
    struct mscpd_dlm_rebuild_reply grant;
    struct mscpd_mut_span out = {t.tx, sizeof(t.tx)};
    struct mscpd_span in = {t.tx, sizeof(t.tx)};

    CHECK(mscpd_master_start(&t.master, 1, 2));
    CHECK(tree_request(&t, 1, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &first));
    CHECK(tree_request(&t, 1, 11, 0, 0, name, MSCPD_LOCK_NL, &state, &second));
    CHECK(tree_request(&t, 2, 10, 0, 0, name, MSCPD_LOCK_NL, &state, &other));
    CHECK(mscpd_master_rundown_member(&t.master, 1U));
    /* Rundown frees in reverse creation order. Both admission paths use
     * the same FIFO, while the other member retains its original LKID. */
    CHECK(mscpd_master_restore_remote(&t.master, 1, &restored, 1, 0, 5, 3, out));
    CHECK(mscpd_dlm_decode_rebuilt_grant(in, 5, 10, &grant) == MSCPD_WIRE_OK);
    CHECK(grant.master_lock == second + UINT32_C(0x01000000));
    CHECK(!tree_release(&t, 1, 10, first));
    CHECK(tree_request(&t, 1, 11, 0, 0, name, MSCPD_LOCK_NL, &state, &id));
    CHECK(id == first + UINT32_C(0x01000000));
    CHECK(!tree_release(&t, 1, 11, second));
    CHECK(tree_release(&t, 2, 10, other));
    CHECK(tree_release(&t, 1, 10, grant.master_lock));
    CHECK(tree_release(&t, 1, 11, id));
    mscpd_master_destroy(&t.master);

    /* A new master may reuse a number. A prior view's messages still
     * fail the rebuild/directory sequence checks. */
    CHECK(mscpd_master_start(&t.master, 2, 3));
    CHECK(mscpd_master_restore_remote(&t.master, 1, &restored, 1, 0, 5, 3, out));
    CHECK(mscpd_dlm_decode_rebuilt_grant(in, 5, 10, &grant) == MSCPD_WIRE_OK);
    CHECK(grant.master_lock == first && !tree_release(&t, 1, 10, first));
    CHECK(mscpd_master_has_member(&t.master, 1U));
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_many_children(void)
{
    enum { COUNT = 4096 };
    const struct mscpd_span root = {(const uint8_t *)"root", 4};
    struct tree_test t = {0};
    uint32_t ids[COUNT], parent, other, id;
    unsigned state;

    CHECK(mscpd_master_start(&t.master, 1, 2));
    CHECK(tree_request(&t, 1, 10, 0, 0, root, MSCPD_LOCK_NL, &state, &parent));
    CHECK(tree_request(&t, 2, 10, 0, 0, root, MSCPD_LOCK_NL, &state, &other));
    comparisons = 0U;
    for (uint32_t i = 0U; i < COUNT; ++i) {
        const uint8_t bytes[] = {(uint8_t)i, 0U, (uint8_t)(i >> 8), 0U};
        struct mscpd_span name = {bytes, sizeof(bytes)};
        CHECK(tree_request(&t, 1, 100U + i, 10, parent, name, MSCPD_LOCK_EX, &state, &ids[i]));
        CHECK(state == MSCPD_DLM_REPLY_GRANTED);
        CHECK(tree_request(&t, 2, 100U + i, 10, other, name, MSCPD_LOCK_CR, &state, &id));
        CHECK(state == MSCPD_DLM_REPLY_QUEUED);
        CHECK(tree_release(&t, 2, 100U + i, id));
    }
    CHECK(comparisons >= COUNT && comparisons < 16U * COUNT);
    CHECK(tree_counts(&t, 1, 10, parent, COUNT, COUNT));
    /* Delete out of creation order, crossing bucket chains and siblings. */
    for (uint32_t i = 0U; i < COUNT; ++i) {
        uint32_t index = (i * 997U) % COUNT;
        CHECK(tree_release(&t, 1, 100U + index, ids[index]));
    }
    struct mscpd_dlm_grant grant;
    uint32_t recipient;
    CHECK(!mscpd_master_next(&t.master, &recipient, &grant));
    CHECK(tree_counts(&t, 1, 10, parent, 0, 0) && !t.master.root.first_child);
    CHECK(tree_release(&t, 1, 10, parent) && tree_release(&t, 2, 10, other));
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_member_rundown(void)
{
    const struct mscpd_span root = {(const uint8_t *)"root",4}, child = {(const uint8_t *)"leaf",4};
    const uint32_t a = 0x10002U, b = 0x20001U, c = 0x30003U;
    const uint8_t value[16] = {0x87, 0xa4};
    struct mscpd_dlm_grant grant;
    struct tree_test t = {0};
    unsigned int state;
    uint32_t ar, br, al, bl, cw, recipient;
    CHECK(!mscpd_master_rundown_member(NULL, a));
    CHECK(!mscpd_master_rundown_member(&t.master, 0U));
    CHECK(mscpd_master_start(&t.master, 1, 2));
    CHECK(tree_request(&t,a,10,0,0,root,MSCPD_LOCK_NL,&state,&ar));
    CHECK(tree_request(&t,b,10,0,0,root,MSCPD_LOCK_NL,&state,&br));
    CHECK(tree_request(&t,a,11,10,ar,child,MSCPD_LOCK_PW,&state,&al));
    CHECK(tree_request(&t,b,11,10,br,child,MSCPD_LOCK_EX,&state,&bl));
    CHECK(tree_request(&t,a,12,11,al,child,MSCPD_LOCK_EX,&state,&cw));
    CHECK(tree_request(&t,c,10,0,0,root,MSCPD_LOCK_EX,&state,&cw));
    CHECK(mscpd_master_rundown_member(&t.master, a + 0x10000U));
    CHECK(mscpd_master_has_member(&t.master, a));
    CHECK(mscpd_master_rundown_member(&t.master, a));
    CHECK(!mscpd_master_has_member(&t.master, a));
    CHECK(mscpd_master_has_member(&t.master, b) && mscpd_master_has_member(&t.master, c));
    CHECK(mscpd_master_rundown_member(&t.master, a));
    CHECK(mscpd_master_next(&t.master,&recipient,&grant) && recipient == b && grant.master_lock == bl
        && grant.value_invalid && grant.value_sequence == 1);
    CHECK(!mscpd_master_next(&t.master,&recipient,&grant));
    CHECK(tree_release(&t,b,11,bl) && !t.master.root.children);
    CHECK(mscpd_master_rundown_member(&t.master, c)); /* waiting for EX, never held it */
    CHECK(mscpd_master_release(&t.master,value) && !mscpd_master_next(&t.master,&recipient,&grant));
    CHECK(!t.master.root.locks.value_invalid && t.master.root.value_sequence == 1);
    CHECK(!memcmp(t.master.root.locks.value,value,16));
    CHECK(tree_release(&t,b,10,br) && !t.master.copies);
    mscpd_master_destroy(&t.master);

    /* Only a granted PW or EX invalidates the value. */
    for (unsigned int mode = MSCPD_LOCK_NL; mode <= MSCPD_LOCK_EX; ++mode) {
        CHECK(mscpd_master_start(&t.master,1,2));
        CHECK(tree_request(&t,a,10,0,0,root,(enum mscpd_lock_mode)mode,&state,&ar));
        CHECK(mscpd_master_release(&t.master,value));
        if (mode != MSCPD_LOCK_NL)
            CHECK(mscpd_master_next(&t.master,&recipient,&grant) && recipient == a);
        CHECK(!mscpd_master_next(&t.master,&recipient,&grant));
        CHECK(tree_request(&t,b,10,0,0,root,MSCPD_LOCK_NL,&state,&br));
        CHECK(tree_request(&t,c,10,0,0,root,MSCPD_LOCK_EX,&state,&cw));
        CHECK(mscpd_master_rundown_member(&t.master, a));
        if (mode != MSCPD_LOCK_NL) {
            CHECK(mscpd_master_next(&t.master,&recipient,&grant) && recipient == c);
            CHECK(grant.value_invalid == (mode >= MSCPD_LOCK_PW));
            CHECK(grant.value_sequence == (mode >= MSCPD_LOCK_PW ? 2U : 1U));
            CHECK(!memcmp(grant.value, value, 16));
        }
        CHECK(!mscpd_master_next(&t.master,&recipient,&grant));
        CHECK(tree_release(&t,c,10,cw) && tree_release(&t,b,10,br));
        mscpd_master_destroy(&t.master);
    }
    return 0;
}

static int test_conversion_rundown(void)
{
    const uint8_t root[] = "root";
    const struct mscpd_dlm_grant held = {.master_lock = 1, .process_lock = 1,
        .granted_mode = MSCPD_LOCK_CR, .granted_end = UINT32_MAX, .value_sequence = 7};
    struct mscpd_dlm_rebuild_lock remote = {
        .request = {.name = {root, sizeof(root)-1U}, .access_mode = 3, .process_lock = 2,
            .requested_mode = MSCPD_LOCK_EX, .requested_end = UINT32_MAX},
        .state = MSCPD_REBUILT_CONVERTING, .request_sequence = 1, .granted_end = UINT32_MAX
    };
    /* An outstanding EX conversion retains its old mode until granted. */
    for (unsigned int mode = MSCPD_LOCK_PR; mode <= MSCPD_LOCK_PW; ++mode) {
        struct tree_test t = {0};
        remote.granted_mode = (uint8_t)mode;
        CHECK(mscpd_master_restore_local(&t.master, 1, 2, &held));
        CHECK(mscpd_master_restore_remote(&t.master, 17, &remote, 1, 0, 5, 3,
            (struct mscpd_mut_span){t.tx, sizeof(t.tx)}));
        CHECK(t.master.root.locks.converting.first);
        CHECK(mscpd_master_rundown_member(&t.master, 17));
        CHECK(!t.master.root.locks.converting.first && !t.master.root.locks.held_count[mode]);
        CHECK(t.master.root.locks.value_invalid == (mode == MSCPD_LOCK_PW));
        CHECK(t.master.root.value_sequence == (mode == MSCPD_LOCK_PW ? 8U : 7U));
        CHECK(mscpd_master_release(&t.master, NULL));
        mscpd_master_destroy(&t.master);
    }
    return 0;
}

static int test_restore_local(void)
{
    struct mscpd_dlm_grant held = {.master_lock = 91U, .process_lock = 31U,
        .granted_mode = MSCPD_LOCK_EX, .granted_end = UINT32_MAX, .value_invalid = true,
        .value_sequence = UINT32_MAX - 1U};
    struct mscpd_dlm_remaster_value value = {.master_lock = 91U, .process_lock = 32U,
        .value_sequence = 1U};
    memset(value.value, 0xa5, sizeof(value.value));
    CHECK(!mscpd_dlm_update_remaster_value(&held, &value) && held.value_invalid);
    value.process_lock = held.process_lock;
    CHECK(mscpd_dlm_update_remaster_value(&held, &value) && !held.value_invalid);
    CHECK(held.value_sequence == 1U && !memcmp(value.value, held.value, sizeof(held.value)));
    value.invalid = true;
    memset(value.value, 0xbc, sizeof(value.value));
    CHECK(mscpd_dlm_update_remaster_value(&held, &value) && !held.value_invalid);
    value.value_sequence = UINT32_MAX;
    CHECK(mscpd_dlm_update_remaster_value(&held, &value) && held.value[0] == 0xa5U);
    value.value_sequence = UINT32_C(0x80000001);
    CHECK(mscpd_dlm_update_remaster_value(&held, &value) && !held.value_invalid);
    value.value_sequence = 2U;
    CHECK(mscpd_dlm_update_remaster_value(&held, &value) && held.value_invalid);
    for (unsigned int mode = MSCPD_LOCK_NL; mode <= MSCPD_LOCK_EX; ++mode) {
        struct mscpd_dlm_master master = {0};
        held.granted_mode = (uint8_t)mode;
        held.granted_start = 1U;
        CHECK(!mscpd_master_restore_local(&master, 7U, 9U, &held) && !master.next_id);
        held.granted_start = 0U;
        CHECK(mscpd_master_restore_local(&master, 7U, 9U, &held));
        CHECK(!mscpd_master_restore_local(&master, 7U, 9U, &held));
        CHECK(master.local.held == mode && master.local.state == MSCPD_LOCK_GRANTED);
        CHECK(master.root.locks.held_count[mode] == 1U && master.root.value_sequence == 2U);
        CHECK(master.local.value_invalid && !memcmp(master.local.value, value.value, sizeof(value.value)));
        struct mscpd_dlm_lock observer = {0};
        CHECK(mscpd_dlm_request(&master.root.locks, &observer, MSCPD_LOCK_NL, true, false) == MSCPD_LOCK_SUCCESS);
        CHECK(mscpd_master_release(&master, NULL) && master.root.locks.held_count[mode] == (mode == MSCPD_LOCK_NL ? 1U : 0U));
        CHECK(master.root.value_sequence == 2U && master.root.locks.value_invalid);
        CHECK(mscpd_dlm_release(&observer, NULL));
        mscpd_master_destroy(&master);
    }
    return 0;
}

static int test_owner_conversion_rebuild(void)
{
    struct tree_test t = {0};
    struct mscpd_mut_span tx = {t.tx, sizeof(t.tx)};
    const struct mscpd_span input = {t.tx, sizeof(t.tx)};
    const uint8_t name[] = "shared";
    struct mscpd_dlm_process_copy local = {
        .state = MSCPD_LOCK_CONVERTING, .request_sequence = 43,
        .grant = {.process_lock = 24, .master_lock = 91, .granted_mode = MSCPD_LOCK_PR, .granted_end = UINT32_MAX},
        .request = {.process_lock = 24, .flags = MSCPD_DLM_ENQ_CONVERT, .requested_mode = MSCPD_LOCK_EX,
            .requested_end = UINT32_MAX}
    };
    struct mscpd_dlm_rebuild_lock remote = {
        .request = {.name = {name, sizeof(name)-1U}, .access_mode = 3, .process_lock = 38,
            .requested_mode = MSCPD_LOCK_EX, .requested_end = UINT32_MAX},
        .state = MSCPD_REBUILT_CONVERTING, .request_sequence = 41,
        .granted_mode = MSCPD_LOCK_NL, .granted_end = UINT32_MAX
    };
    struct mscpd_dlm_rebuild_reply reply;
    struct mscpd_dlm_grant grant;
    uint32_t recipient = 0;
    CHECK(mscpd_master_restore_process(&t.master, 1, 2, &local));
    CHECK(mscpd_master_restore_remote(&t.master, 101, &remote, 1, 0, 5, 3, tx));
    CHECK(mscpd_dlm_decode_rebuilt_grant(input, 5, 38, &reply) == MSCPD_WIRE_OK);
    CHECK(t.master.root.locks.converting.first != &t.master.local);
    CHECK(t.master.local.previous == t.master.root.locks.converting.first && t.master.local.held == MSCPD_LOCK_PR);
    CHECK(t.master.local.state == MSCPD_LOCK_CONVERTING && !mscpd_master_next(&t.master, &recipient, &grant));
    mscpd_master_finish_remaster(&t.master, false);
    CHECK(!mscpd_master_next(&t.master, &recipient, &grant) && t.master.local.state == MSCPD_LOCK_CONVERTING);
    CHECK(tree_release(&t, 101, 38, reply.master_lock));
    CHECK(!mscpd_master_next(&t.master, &recipient, &grant) && !recipient);
    CHECK(t.master.local.state == MSCPD_LOCK_GRANTED && t.master.local.held == MSCPD_LOCK_EX);
    CHECK(!t.master.root.locks.converting.first && !t.master.root.locks.held_count[MSCPD_LOCK_PR]);
    CHECK(t.master.root.locks.held_count[MSCPD_LOCK_EX] == 1 && mscpd_master_release(&t.master, NULL));
    mscpd_master_destroy(&t.master);
    return 0;
}

static int test_remote_rebuild(void)
{
    struct mscpd_dlm_master master = {0};
    const uint8_t name[] = "copy";
    struct mscpd_dlm_rebuild_lock copy = {
        .request = {.name = {name, sizeof(name)-1}, .access_mode = 3, .process_id = 75,
            .process_lock = 12, .requested_mode = MSCPD_LOCK_EX, .requested_end = UINT32_MAX},
        .state = MSCPD_REBUILT_GRANTED, .granted_mode = MSCPD_LOCK_NL,
        .granted_end = UINT32_MAX, .value_sequence = 17, .value = {0xf1}, .rebuild_flags = 4
    };
    uint8_t bytes[MSCPD_DLM_P27_SIZE+1];
    struct mscpd_mut_span out = {bytes+1, sizeof(bytes)-1};
    struct mscpd_span in = {out.data, out.size};
    struct mscpd_dlm_rebuild_reply reply;
    CHECK(mscpd_master_start(&master, 8, 2));
    CHECK(mscpd_master_restore_remote(&master, 101, &copy, 1, 0, 9, 3, out));
    CHECK(mscpd_dlm_decode_rebuilt_grant(in, 9, 12, &reply) == MSCPD_WIRE_OK);
    CHECK(reply.rebuild_sequence == 8 && reply.partial_sequence == 3 && reply.master_lock);
    CHECK(master.root.value_sequence == 17 && master.root.locks.value[0] == 0xf1);
    CHECK(!mscpd_master_restore_remote(&master, 101, &copy, 2, 0, 10, 3, out));
    copy.parent_process_lock = 12;
    copy.parent_master_lock = reply.master_lock;
    copy.request.process_lock = 13;
    copy.granted_mode = MSCPD_LOCK_CR;
    copy.rebuild_flags = 0;
    CHECK(!mscpd_master_restore_remote(&master, 102, &copy, 2, 0, 10, 3, out));
    CHECK(mscpd_master_restore_remote(&master, 101, &copy, 2, 0, 10, 3, out));
    CHECK(master.root.children == 1 && master.root.first_child->value_sequence == 17);
    copy.parent_process_lock = 0;
    copy.parent_master_lock = 0;
    copy.state = MSCPD_REBUILT_WAITING;
    copy.request.flags |= 0x100U; /* PROTECT survives rebuilding the remote copy. */
    copy.value_sequence = 200;
    copy.value[0] = 0;
    CHECK(mscpd_master_restore_remote(&master, 102, &copy, 3, 0, 11, 3, out));
    CHECK(master.root.value_sequence == 17 && master.root.locks.value[0] == 0xf1);
    uint32_t recipient;
    struct mscpd_dlm_grant grant;
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    mscpd_master_finish_remaster(&master, false);
    CHECK(!master.root.locks.value_invalid && master.root.value_sequence == 17);
    CHECK(master.root.first_child->locks.value_invalid && master.root.first_child->value_sequence == 18);
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    CHECK(mscpd_master_release(&master, NULL));
    CHECK(!mscpd_master_next_unprotected(&master, &recipient, &grant));
    CHECK(mscpd_master_next(&master, &recipient, &grant) && recipient == 102 && grant.process_lock == 13);
    CHECK(grant.value_sequence == 17 && !grant.value_invalid && grant.value[0] == 0xf1);
    mscpd_master_destroy(&master);
    return 0;
}

int main(void)
{
    if (test_member_rundown() || test_conversion_rundown() || test_restore_local() || test_owner_conversion_rebuild() || test_remote_rebuild()) return 1;
    const uint32_t a = 0x10001, b = 0x10002, local = 0x20003, process = 0xaabbccdd;
    const uint8_t value[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t rx[MSCPD_DLM_P27_SIZE + 1] = {0}, tx[MSCPD_DLM_P27_SIZE + 1] = {0};
    struct mscpd_mut_span message = {rx + 1, sizeof(rx) - 1}, output = {tx + 1, sizeof(tx) - 1};
    struct mscpd_span input = {message.data, message.size}, result = {output.data, output.size};
    struct mscpd_dlm_root_request request = {.rebuild_sequence = 3, .directory_sequence = 9,
        .process_id = 123, .process_lock = process, .requested_mode = MSCPD_LOCK_NL,
        .flags = 16, .access_mode = 3, .name = {(const uint8_t *)"root", 4}, .requested_end = UINT32_MAX};
    struct mscpd_dlm_master master = {0};
    struct mscpd_dlm_grant grant;
    uint32_t aid, bid, count, recipient;
    bool reply = false;
    CHECK(mscpd_master_start(&master, 3, 9));
    CHECK(!mscpd_master_start(&master, 3, 9));
    CHECK(mscpd_dlm_encode_root_request(1, 0, 111, &request, message) == MSCPD_WIRE_OK);
    CHECK(!mscpd_master_receive(&master, a, (struct mscpd_span){input.data, 131}, 1, 1, output, &reply));
    message.data[28] = 20; /* A failed new NOQUEUE request must allocate no copy. */
    message.data[30] = MSCPD_LOCK_EX;
    CHECK(mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && reply && output.data[34] == 0xfc);
    uint16_t condition;
    CHECK(mscpd_wire_read_le16(result, 32, &condition) == MSCPD_WIRE_OK && condition == 0x09b8);
    CHECK(!master.copies && master.next_id == 1U && !master.free_count);
    message.data[28] = 16;
    message.data[30] = MSCPD_LOCK_NL;
    message.data[111] = 2;
    CHECK(!mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && !master.copies);
    message.data[111] = 0;
    CHECK(mscpd_master_receive(&master, a, input, 1, 1, output, &reply) && reply && output.data[34] == 0xfa);
    CHECK(mscpd_wire_read_le32(result, 20, &aid) == MSCPD_WIRE_OK && aid);
    CHECK(!mscpd_master_receive(&master, a, input, 2, 1, output, &reply));
    CHECK(mscpd_master_receive(&master, b, input, 1, 1, output, &reply));
    CHECK(mscpd_wire_read_le32(result, 20, &bid) == MSCPD_WIRE_OK && bid && bid != aid);
    message.data[9] = MSCPD_DLM_CONVERT_REQUEST;
    message.data[30] = MSCPD_LOCK_EX;
    (void)mscpd_wire_write_le32(message, 20, aid);
    (void)mscpd_wire_write_le16(message, 28, 6);
    CHECK(!mscpd_master_receive(&master, b, input, 2, 2, output, &reply));
    CHECK(!mscpd_master_receive(&master, 0x20001, input, 2, 2, output, &reply));
    CHECK(mscpd_master_receive(&master, a, input, 2, 2, output, &reply) && output.data[34] == 0xfc);
    message.data[111] = 1; /* Install a blocking AST on the queued EX conversion. */
    (void)mscpd_wire_write_le16(message, 28, 3);
    CHECK(mscpd_master_receive(&master, a, input, 3, 3, output, &reply) && output.data[34] == 0xfb);
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    message.data[8] = MSCPD_CLUSTER_LOCK_INFO;
    message.data[9] = 1;
    (void)mscpd_wire_write_le32(message, 24, aid);
    (void)mscpd_wire_write_le32(message, 28, process);
    (void)mscpd_wire_write_le16(message, 80, 2);
    CHECK(mscpd_master_info(&master, local, a, input, 4, 4, output) && output.data[32] == 4);
    (void)mscpd_wire_write_le16(message, 80, 3);
    CHECK(mscpd_master_info(&master, local, b, input, 4, 4, output) && output.data[32] == 2);
    CHECK(mscpd_master_info(&master, local, a, input, 4, 4, output) && output.data[32] == 1);
    CHECK(mscpd_wire_read_le32(result, 44, &count) == MSCPD_WIRE_OK && count == 2);
    CHECK(mscpd_wire_read_le32(result, 68, &count) == MSCPD_WIRE_OK && count == 1);
    CHECK(mscpd_wire_read_le32(result, 72, &count) == MSCPD_WIRE_OK && count == local);
    CHECK(mscpd_master_release(&master, value));
    CHECK(!mscpd_master_release(&master, value));
    CHECK(mscpd_master_next(&master, &recipient, &grant) && recipient == a && grant.master_lock == aid
        && grant.granted_mode == MSCPD_LOCK_EX && grant.value_sequence == 1 && !memcmp(grant.value, value, 16));
    CHECK(!mscpd_master_next(&master, &recipient, &grant));
    /* Another member converts its NL while the EX holder has an AST registered. */
    CHECK(mscpd_dlm_encode_root_request(5, 4, 222, &request, message) == MSCPD_WIRE_OK);
    message.data[9] = MSCPD_DLM_CONVERT_REQUEST;
    message.data[30] = MSCPD_LOCK_EX;
    (void)mscpd_wire_write_le32(message, 20, bid);
    (void)mscpd_wire_write_le16(message, 28, 6);
    struct sent_notice sent = {0};
    CHECK(mscpd_master_receive(&master, b, input, 6, 5, output, &reply) && output.data[34] == 0xfc);
    CHECK(mscpd_master_notify(&master, record_notice, &sent) && !sent.calls);
    (void)mscpd_wire_write_le16(message, 28, 2);
    CHECK(mscpd_master_receive(&master, b, input, 6, 5, output, &reply) && output.data[34] == 0xfb);
    CHECK(!mscpd_master_notify(&master, record_notice, &sent));
    sent.ready = true;
    CHECK(mscpd_master_notify(&master, record_notice, &sent));
    CHECK(mscpd_master_notify(&master, record_notice, &sent) && sent.calls == 1 && sent.member == a);
    CHECK(sent.message.master_lock == aid && sent.message.process_lock == process
        && sent.message.granted_mode == MSCPD_LOCK_EX && sent.message.granted_end == UINT32_MAX);
    CHECK(mscpd_dlm_encode_blocking(7, 6, &sent.message, output) == MSCPD_WIRE_OK);
    CHECK(output.data[8] == 2 && output.data[9] == 5 && output.data[31] == MSCPD_LOCK_EX);
    CHECK(mscpd_wire_read_le32(result, 4, &count) == MSCPD_WIRE_OK && !count);
    CHECK(mscpd_wire_read_le32(result, 20, &count) == MSCPD_WIRE_OK && count == aid);
    CHECK(mscpd_wire_read_le32(result, 116, &count) == MSCPD_WIRE_OK && count == UINT32_MAX);
    message.data[9] = MSCPD_DLM_CONVERT;
    message.data[30] = MSCPD_LOCK_NL;
    (void)mscpd_wire_write_le32(message, 20, aid);
    (void)mscpd_wire_write_le16(message, 28, 3);
    memset(message.data + 36, 0xa5, 16);
    CHECK(!mscpd_master_receive(&master, a, input, 7, 6, output, &reply)); /* One-way form has no RSPID. */
    (void)mscpd_wire_write_le32(message, 4, 0);
    CHECK(mscpd_master_receive(&master, a, input, 7, 6, output, &reply) && !reply);
    CHECK(mscpd_master_next(&master, &recipient, &grant) && recipient == b && grant.master_lock == bid
        && grant.granted_mode == MSCPD_LOCK_EX && grant.value_sequence == 2 && !memcmp(grant.value, input.data + 36, 16));
    /* The process canceled its NL -> EX while our GRANTED was on the wire. */
    CHECK(mscpd_dlm_encode_dequeue(8, 7, &grant, message) == MSCPD_WIRE_OK);
    message.data[28] = 2;
    message.data[31] = MSCPD_LOCK_PR;
    CHECK(!mscpd_master_receive(&master, b, input, 8, 7, output, &reply));
    message.data[31] = MSCPD_LOCK_NL;
    CHECK(!mscpd_master_receive(&master, a, input, 8, 7, output, &reply));
    CHECK(mscpd_master_receive(&master, b, input, 8, 7, output, &reply) && !reply);
    CHECK(!mscpd_master_receive(&master, b, input, 8, 7, output, &reply));
    CHECK(master.root.locks.held_count[MSCPD_LOCK_NL] == 2 && !master.root.locks.held_count[MSCPD_LOCK_EX]);
    CHECK(master.root.value_sequence == 2 && master.root.locks.value[0] == 0xa5);
    /* Cancel another conversion before it is granted. The holder keeps its ID. */
    CHECK(mscpd_dlm_encode_root_request(9, 8, 333, &request, message) == MSCPD_WIRE_OK);
    message.data[9] = MSCPD_DLM_CONVERT_REQUEST;
    message.data[28] = 2;
    message.data[30] = MSCPD_LOCK_EX;
    (void)mscpd_wire_write_le32(message, 20, aid);
    CHECK(mscpd_master_receive(&master, a, input, 9, 8, output, &reply) && reply && output.data[34] == 0xfa);
    (void)mscpd_wire_write_le32(message, 20, bid);
    CHECK(mscpd_master_receive(&master, b, input, 9, 8, output, &reply) && reply && output.data[34] == 0xfb);
    CHECK(mscpd_dlm_encode_dequeue(10, 9, &grant, message) == MSCPD_WIRE_OK);
    message.data[28] = 2;
    message.data[31] = MSCPD_LOCK_NL;
    CHECK(mscpd_master_receive(&master, b, input, 10, 9, output, &reply) && !reply);
    CHECK(!master.root.locks.converting.first && master.root.locks.held_count[MSCPD_LOCK_NL] == 1);
    CHECK(!mscpd_dlm_is_down_conversion(MSCPD_LOCK_PR, MSCPD_LOCK_CW));
    CHECK(!mscpd_dlm_is_down_conversion(MSCPD_LOCK_CW, MSCPD_LOCK_PR));
    grant.master_lock = aid;
    grant.granted_mode = MSCPD_LOCK_EX;
    CHECK(mscpd_dlm_encode_dequeue(5, 5, &grant, message) == MSCPD_WIRE_OK);
    (void)mscpd_wire_write_le16(message, 14, 8);
    CHECK(!mscpd_master_receive(&master, a, input, 5, 5, output, &reply));
    (void)mscpd_wire_write_le16(message, 14, 9);
    message.data[28] = 4; /* Process rundown of EX invalidates the value. */
    CHECK(mscpd_master_receive(&master, a, input, 5, 5, output, &reply) && !reply);
    CHECK(master.root.locks.value_invalid && master.root.value_sequence == 3);
    CHECK(!mscpd_master_receive(&master, a, input, 5, 5, output, &reply));
    (void)mscpd_wire_write_le32(message, 20, bid);
    CHECK(mscpd_master_receive(&master, b, input, 5, 5, output, &reply) && !reply && !master.copies);
    mscpd_master_destroy(&master);
    CHECK(test_index_failure_and_collisions() == 0);
    CHECK(test_many_children() == 0);
    CHECK(test_master_id_churn() == 0);
    CHECK(test_master_id_capacity() == 0);
    CHECK(test_master_id_rebuild() == 0);
    CHECK(tree_test() == 0);
    puts("Root master arbitration, LKID reuse and distributed lock information passed");
    return 0;
}
