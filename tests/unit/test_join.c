/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/join.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

static void node_description(uint8_t *p, const struct mscpd_cluster_identity *node, uint32_t csid)
{
    struct mscpd_mut_span out = {p, 132U};
    p[9] = 5U;
    memcpy(p + 20U, node->system_id, sizeof(node->system_id));
    (void)mscpd_wire_write_le64(out, 28U, node->incarnation);
    (void)mscpd_wire_write_le32(out, 36U, csid);
}

int main(void)
{
    const struct mscpd_cluster_identity local = {{2, 1}, UINT64_C(0x100000002)};
    const struct mscpd_cluster_identity peer = {{3, 1}, UINT64_C(0x200000003)};
    struct mscpd_cluster_identity stale = local;
    struct mscpd_join view = {0};
    uint8_t bytes[133] = {0};
    uint8_t *p = bytes + 1U;
    struct mscpd_span msg = {p, 132U};

    CHECK(mscpd_join_begin(&view, 9U, &local, &peer));
    CHECK(!mscpd_join_begin(&view, 10U, &local, &peer));
    p[8] = 1U; p[12] = 9U; p[16] = 0x20U; p[17] = 2U;
    node_description(p, &local, UINT32_C(0x50006));
    ++stale.incarnation;
    CHECK(mscpd_join_description(&view, msg, &stale) == MSCPD_WIRE_INVALID);
    CHECK(view.members[6].csid == 0U);
    for (size_t n = 0U; n < 42U; ++n) {
        CHECK(mscpd_join_description(&view, (struct mscpd_span){p, n}, &local) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_join_description(&view, msg, &local) == MSCPD_WIRE_OK);
    CHECK(mscpd_join_description(&view, msg, &local) == MSCPD_WIRE_OK);
    node_description(p, &local, UINT32_C(0x50007));
    CHECK(mscpd_join_description(&view, msg, &local) == MSCPD_WIRE_INVALID);
    node_description(p, &peer, UINT32_C(0x40006));
    CHECK(mscpd_join_description(&view, msg, &peer) == MSCPD_WIRE_INVALID);
    node_description(p, &peer, UINT32_C(0x40100));
    CHECK(mscpd_join_description(&view, msg, &peer) == MSCPD_WIRE_INVALID);
    node_description(p, &peer, UINT32_C(0x40007));
    CHECK(mscpd_join_description(&view, msg, &peer) == MSCPD_WIRE_OK);
    p[9] = 6U; p[20] = 255U; p[21] = 0U; p[22] = 31U; p[23] = 0U;
    CHECK(mscpd_join_description(&view, msg, NULL) == MSCPD_WIRE_OK);
    CHECK(view.previous_sequence[255] == 31U);
    ++p[22];
    CHECK(mscpd_join_description(&view, msg, NULL) == MSCPD_WIRE_INVALID);
    p[21] = 1U;
    CHECK(mscpd_join_description(&view, msg, NULL) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_INVALID);

    memset(p + 20, 0, 112);
    p[9] = 9U; p[16] = 0x40U; p[55] = 0xc0U;
    p[56] = 1U; /* An additional proposed member has no matching connection. */
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_INVALID);
    p[56] = 0U; p[55] = 0x80U;
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_INVALID);
    p[55] = 0xc0U; p[48] = 1U;
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_UNSUPPORTED);
    p[48] = 0U; p[12] = 8U;
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_INVALID);
    p[12] = 9U;
    CHECK(view.phase == MSCPD_JOIN_COLLECTING);
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_OK);
    CHECK(view.phase == MSCPD_JOIN_PREPARED);
    p[9] = 10U; p[16] = 0x60U; p[8] = 0x81U;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 1U; p[12] = 8U;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_INVALID);
    p[12] = 9U;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_OK);
    CHECK(view.phase == MSCPD_JOIN_REBUILD);
    puts("Cluster join staging tests passed");
    return 0;
}
