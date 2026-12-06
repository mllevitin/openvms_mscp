/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/dlm/search.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #x); return 1; } } while (0)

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
    return 0;
}
