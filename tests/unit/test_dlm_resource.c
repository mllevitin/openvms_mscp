/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/resource.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return false; } } while (0)

static bool mode_pairs(void)
{
    static const char *const allowed[] = {"YYYYYY", "YYYYYN", "YYYNNN", "YYNYNN", "YYNNNN", "YNNNNN"};
    for (unsigned int held = 0; held < 6U; ++held) {
        for (unsigned int wanted = 0; wanted < 6U; ++wanted) {
            struct mscpd_dlm_resource r = {0};
            struct mscpd_dlm_lock first = {0}, second = {0};
            CHECK(mscpd_dlm_request(&r, &first, (enum mscpd_lock_mode)held, true, false)
                == MSCPD_LOCK_SUCCESS);
            bool ok = allowed[wanted][held] == 'Y';
            CHECK(mscpd_dlm_request(&r, &second, (enum mscpd_lock_mode)wanted, true, false)
                == (ok ? MSCPD_LOCK_SUCCESS : MSCPD_LOCK_NOT_QUEUED));
            if (!ok) {
                CHECK(mscpd_dlm_request(&r, &second, (enum mscpd_lock_mode)wanted, false, false)
                    == MSCPD_LOCK_PENDING);
            }
            CHECK(mscpd_dlm_release(&first, NULL));
            CHECK(mscpd_dlm_next_grant(&r) == (ok ? NULL : &second));
            CHECK(second.state == MSCPD_LOCK_GRANTED && second.held == (enum mscpd_lock_mode)wanted);
            CHECK(mscpd_dlm_release(&second, NULL));
            CHECK(mscpd_dlm_next_grant(&r) == NULL);
        }
    }
    return true;
}

static bool named_conversion(void)
{
    struct mscpd_dlm_resource r = {0};
    struct mscpd_dlm_lock holder = {0}, contender = {0}, late = {0};
    uint8_t bytes[16] = {0x00,0x21,0x43,0x65,0x87,0xa9,0xcb,0xed,0xff,0xde,0xbc,0x9a,0x78,0x56,0x34,0x12};
    CHECK(mscpd_dlm_request(&r, &holder, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_request(&r, &contender, MSCPD_LOCK_NL, false, false) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_convert(&contender, MSCPD_LOCK_EX, true, true) == MSCPD_LOCK_NOT_QUEUED);
    CHECK(contender.state == MSCPD_LOCK_GRANTED && contender.held == MSCPD_LOCK_NL);
    CHECK(mscpd_dlm_convert(&contender, MSCPD_LOCK_EX, false, true) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_request(&r, &late, MSCPD_LOCK_PR, false, true) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_next_grant(&r) == NULL);
    CHECK(mscpd_dlm_release(&holder, bytes));
    CHECK(mscpd_dlm_next_grant(&r) == &contender && contender.held == MSCPD_LOCK_EX);
    CHECK(memcmp(contender.value, bytes, 16) == 0 && mscpd_dlm_next_grant(&r) == NULL);
    contender.value[5] ^= 0x80U;
    CHECK(mscpd_dlm_convert(&contender, MSCPD_LOCK_CR, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_next_grant(&r) == &late);
    CHECK(memcmp(late.value, contender.value, 16) == 0);
    CHECK(mscpd_dlm_release(&contender, NULL) && mscpd_dlm_release(&late, NULL));
    CHECK(mscpd_dlm_request(&r, &holder, MSCPD_LOCK_PR, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(memcmp(holder.value, (uint8_t[16]){0}, 16) == 0);
    return mscpd_dlm_release(&holder, NULL);
}

static bool queue_order(void)
{
    struct mscpd_dlm_resource r = {0};
    struct mscpd_dlm_lock a = {0}, b = {0}, writer = {0}, reader = {0};
    CHECK(mscpd_dlm_request(&r, &a, MSCPD_LOCK_PR, false, false) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_request(&r, &b, MSCPD_LOCK_PR, false, false) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_request(&r, &writer, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_request(&r, &reader, MSCPD_LOCK_PR, true, false) == MSCPD_LOCK_NOT_QUEUED);
    CHECK(mscpd_dlm_request(&r, &reader, MSCPD_LOCK_PR, false, false) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_convert(&b, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_convert(&a, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_next_grant(&r) == NULL);
    CHECK(mscpd_dlm_cancel_conversion(&b) && b.held == MSCPD_LOCK_PR);
    CHECK(mscpd_dlm_next_grant(&r) == NULL);
    CHECK(mscpd_dlm_release(&b, NULL));
    CHECK(mscpd_dlm_next_grant(&r) == &a && a.held == MSCPD_LOCK_EX);
    CHECK(mscpd_dlm_next_grant(&r) == NULL);
    CHECK(mscpd_dlm_release(&a, NULL));
    CHECK(mscpd_dlm_next_grant(&r) == &writer);
    CHECK(mscpd_dlm_next_grant(&r) == NULL && mscpd_dlm_release(&writer, NULL));
    CHECK(mscpd_dlm_next_grant(&r) == &reader);
    return mscpd_dlm_release(&reader, NULL);
}

static bool lost_writer_value(void)
{
    struct mscpd_dlm_resource resource = {0};
    struct mscpd_dlm_lock writer = {0}, reader = {0}, late = {0};
    CHECK(mscpd_dlm_request(&resource, &writer, MSCPD_LOCK_EX, false, false) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_request(&resource, &reader, MSCPD_LOCK_NL, false, false) == MSCPD_LOCK_SUCCESS);
    memset(writer.value, 0x71, sizeof(writer.value));
    CHECK(mscpd_dlm_convert(&writer, MSCPD_LOCK_EX, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(mscpd_dlm_convert(&reader, MSCPD_LOCK_EX, false, true) == MSCPD_LOCK_PENDING);
    CHECK(mscpd_dlm_rundown(&writer));
    CHECK(mscpd_dlm_next_grant(&resource) == &reader);
    CHECK(reader.state == MSCPD_LOCK_GRANTED && reader.value_invalid && reader.held == MSCPD_LOCK_EX);
    CHECK(mscpd_dlm_request(&resource, &late, MSCPD_LOCK_NL, false, true) == MSCPD_LOCK_VALUE_INVALID);
    CHECK(late.state == MSCPD_LOCK_GRANTED && late.value_invalid);
    CHECK(mscpd_dlm_rundown(&late));
    memset(reader.value, 0x86, sizeof(reader.value));
    CHECK(mscpd_dlm_convert(&reader, MSCPD_LOCK_NL, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(!reader.value_invalid);
    memset(reader.value, 0, sizeof(reader.value));
    CHECK(mscpd_dlm_convert(&reader, MSCPD_LOCK_EX, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(!reader.value_invalid && reader.value[0] == 0x86U && reader.value[15] == 0x86U);
    CHECK(mscpd_dlm_rundown(&reader));
    CHECK(mscpd_dlm_request(&resource, &writer, MSCPD_LOCK_PW, false, true) == MSCPD_LOCK_SUCCESS);
    CHECK(!writer.value_invalid && writer.value[0] == 0U);
    return mscpd_dlm_release(&writer, NULL);
}

static bool restored_queue_order(void)
{
    struct mscpd_dlm_resource r = {0};
    struct mscpd_dlm_lock writer = {0}, converting = {0}, older = {0}, newer = {0}, high = {0}, bypass = {0};
    /* Rebuild in an order different from grant, conversion and request order. */
    CHECK(mscpd_dlm_restore(&r, &newer, MSCPD_LOCK_WAITING, MSCPD_LOCK_NL, MSCPD_LOCK_EX, 4, 1, false, false));
    CHECK(mscpd_dlm_restore(&r, &older, MSCPD_LOCK_WAITING, MSCPD_LOCK_NL, MSCPD_LOCK_EX, 4, 65534, false, false));
    CHECK(mscpd_dlm_restore(&r, &high, MSCPD_LOCK_WAITING, MSCPD_LOCK_NL, MSCPD_LOCK_EX, 9, 2, false, false));
    CHECK(mscpd_dlm_restore(&r, &bypass, MSCPD_LOCK_WAITING, MSCPD_LOCK_NL, MSCPD_LOCK_EX, 4, 200, true, false));
    CHECK(r.next_sequence == 2); /* BYPASS does not advance the queue sequence. */
    CHECK(mscpd_dlm_restore(&r, &writer, MSCPD_LOCK_GRANTED, MSCPD_LOCK_EX, MSCPD_LOCK_NL, 0, 0, false, false));
    CHECK(writer.held == MSCPD_LOCK_EX && writer.requested == MSCPD_LOCK_NL);
    CHECK(!mscpd_dlm_restore(&r, &converting, MSCPD_LOCK_CONVERTING, MSCPD_LOCK_PR, MSCPD_LOCK_EX, 1, 2, false, false));
    CHECK(!converting.resource && !r.held_count[MSCPD_LOCK_PR]);
    CHECK(mscpd_dlm_restore(&r, &converting, MSCPD_LOCK_CONVERTING, MSCPD_LOCK_NL, MSCPD_LOCK_EX, 1, 2, false, false));
    CHECK(!mscpd_dlm_next_grant(&r) && mscpd_dlm_release(&writer, NULL));
    struct mscpd_dlm_lock *order[] = {&converting, &high, &bypass, &older, &newer};
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
        CHECK(mscpd_dlm_next_grant(&r) == order[i]);
        CHECK(order[i]->held == MSCPD_LOCK_EX && !mscpd_dlm_next_grant(&r));
        CHECK(mscpd_dlm_release(order[i], NULL));
    }
    return true;
}

int main(void)
{
    if (!mode_pairs() || !named_conversion() || !queue_order() || !lost_writer_value() || !restored_queue_order()) {
        return 1;
    }
    puts("DLM resource tests passed");
    return 0;
}
