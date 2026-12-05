/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/initial.h"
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

static int test_initial_connect(void)
{
    struct mscpd_cluster_initial link = {
        .local_system = {2, 1}, .remote_system = {1, 0xff},
        .local_max_message = 216U, .remote_max_message = 216U,
        .local = {.eco = 1U, .version = 27U, .kind = 1U, .ack_limit = 3U, .cluster_version = 6U}
    };
    static const uint8_t name[16] = "VMS$VAXcluster  ";
    uint8_t p27[16] = {1, 27, 1, 3, 2, 0, 1, 0, 1, 0, 1, 8, 0, 0, 6, 0};
    uint8_t p30[16] = {0, 30, 1, 25, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0, 6, 0};
    uint8_t reply[16] = {0};
    struct mscpd_cluster_connect peer = {0};
    CHECK(mscpd_cluster_initial_accept(&link, name, p27, reply) == 0U);
    CHECK(reply[1] == 27U && reply[4] == 0U && reply[10] == 0U);
    CHECK(mscpd_cluster_initial_accept(&link, name, p30, reply) == 0x8004U);
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    link.outbound_pending = true;
    CHECK(mscpd_cluster_initial_accept(&link, name, p27, reply) == 0U);
    link.remote_system[0] = 3;
    CHECK(mscpd_cluster_initial_accept(&link, name, p27, reply) == 0x8004U);
    CHECK(mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    CHECK(peer.version == 30U && peer.ack_limit == 25U);
    link.connected = true;
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    link.connected = false;
    p30[2] = 2U;
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    p30[2] = 1U; p30[14] = 4U;
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    p30[14] = 5U;
    CHECK(mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    link.remote_max_message = 131U;
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    link.remote_max_message = 132U;
    CHECK(mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    memcpy(link.remote_system, link.local_system, sizeof(link.remote_system));
    CHECK(!mscpd_cluster_initial_confirm(&link, (struct mscpd_span){p30, 16}, &peer));
    return 0;
}

int main(void)
{
    CHECK(test_initial_connect() == 0);
    const struct mscpd_cluster_identity local = {{2, 1}, UINT64_C(0x100000002)};
    const struct mscpd_cluster_identity peer = {{3, 1}, UINT64_C(0x200000003)};
    struct mscpd_cluster_identity stale = local;
    struct mscpd_join view = {0};
    uint8_t bytes[133] = {0};
    uint8_t *p = bytes + 1U;
    struct mscpd_span msg = {p, 132U};

    uint32_t highest_seen = 0U;
    bool accepted = false;
    p[8] = 1U; p[9] = 3U; p[16] = 0x20U; p[17] = 2U;
    highest_seen = UINT32_MAX;
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, false, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && !accepted && highest_seen == 0U);
    highest_seen = UINT32_C(0x80000000);
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, false, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && !accepted && highest_seen == 0U);
    p[12] = 8U;
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, false, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && !accepted && highest_seen == 8U);
    for (size_t size = 0U; size < 28U; ++size) {
        CHECK(mscpd_join_receive_lock(&view, &highest_seen, true, &local, &peer,
            (struct mscpd_span){p, size}, &accepted) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, true, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && !accepted && view.phase == MSCPD_JOIN_IDLE);
    p[9] = 4U;
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, true, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 3U; p[12] = 9U; p[20] = 32U;
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, true, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && accepted && view.timestamp == 32U);
    p[12] = 10U;
    CHECK(mscpd_join_receive_lock(&view, &highest_seen, true, &local, &peer, msg, &accepted)
        == MSCPD_WIRE_OK && !accepted && highest_seen == 10U && view.transaction == 9U);
    p[12] = 9U;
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
