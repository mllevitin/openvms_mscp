/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/cluster/directory.h"
#include "mscpd/cluster/quorum.h"
#include "mscpd/cluster/initial.h"
#include "mscpd/cluster/admission.h"
#include "mscpd/cluster/join.h"
#include "mscpd/cluster/reconfig.h"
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

static int test_barriers(struct mscpd_join *view)
{
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U];
    uint8_t *p = bytes + 1U;
    struct mscpd_mut_span out = {p, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    struct mscpd_span msg = {p, out.size};
    const uint32_t tx = view->transaction;
    const uint32_t id = UINT32_C(0x76543210);
    struct mscpd_cluster_step event;
    memset(bytes, 0xbe, sizeof(bytes));
    CHECK(mscpd_join_ready(view, tx + 1U, 1U, 4U, 3U, id, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_join_ready(view, tx, 2U, 4U, 3U, id, out) == MSCPD_WIRE_INVALID);
    for (size_t n = 0U; n < out.size; ++n) {
        CHECK(mscpd_join_ready(view, tx, 1U, 4U, 3U, id,
            (struct mscpd_mut_span){p, n}) == MSCPD_WIRE_NO_SPACE);
        CHECK(p[n] == 0xbeU && view->barrier == MSCPD_JOIN_LOCAL_WORK);
    }
    CHECK(mscpd_join_ready(view, tx, 1U, 4U, 3U, id, out) == MSCPD_WIRE_OK);
    CHECK(bytes[0] == 0xbeU && bytes[sizeof(bytes) - 1U] == 0xbeU);
    CHECK(p[10] == 0U && p[11] == 0U);
    for (size_t n = 20U; n < out.size; ++n) {
        CHECK(p[n] == 0U);
    }
    CHECK(mscpd_join_ready(view, tx, 1U, 4U, 3U, id, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cluster_decode_step(msg, &event) == MSCPD_WIRE_OK);
    CHECK(event.kind == MSCPD_CLUSTER_READY && event.transaction == tx && event.step == 1U
        && event.header.response_id == id && event.header.sequence == 4U && event.header.acknowledged == 3U);
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 12U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    p[8] = 0x81U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 11U;
    for (size_t n = 0U; n < 19U; ++n) {
        CHECK(mscpd_join_receive_step(view, (struct mscpd_span){p, n}) == MSCPD_WIRE_TRUNCATED);
    }
    p[18] = 2U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    p[18] = 1U; ++p[12];
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    p[18] = 0U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_OK);
    CHECK(view->barrier == MSCPD_JOIN_LOCAL_WORK && view->released_step == 0U);
    CHECK(mscpd_join_ready(view, tx, 1U, 5U, 4U, id + 1U, out) == MSCPD_WIRE_OK);
    p[8] = 0x81U; p[18] = 1U; --p[4];
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    ++p[4];
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_OK);
    CHECK(view->barrier == MSCPD_JOIN_WAIT_DOSTEP && view->released_step == 0U);
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_join_ready(view, tx, 2U, 6U, 5U, id + 2U, out) == MSCPD_WIRE_INVALID);
    p[8] = 1U; p[9] = 12U; p[18] = 0U;
    for (size_t n = 0U; n < 20U; ++n) {
        CHECK(mscpd_join_receive_step(view, (struct mscpd_span){p, n}) == MSCPD_WIRE_TRUNCATED);
    }
    ++p[12];
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    --p[12]; p[16] = 2U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    p[16] = 1U;
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_OK);
    CHECK(mscpd_join_receive_step(view, msg) == MSCPD_WIRE_INVALID);
    CHECK(view->released_step == 1U && view->barrier == MSCPD_JOIN_LOCAL_WORK);
    CHECK(mscpd_join_ready(view, tx, 1U, 6U, 5U, id + 2U, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_join_ready(view, tx, 2U, 6U, 5U, id + 2U, out) == MSCPD_WIRE_OK);
    return 0;
}

static bool accept_message(void *context, struct mscpd_span message)
{
    (void)context;
    return message.size == MSCPD_CLUSTER_P27_MESSAGE_SIZE;
}

struct cm_capture {
    uint32_t first_id;
    uint16_t sequence, ack;
    unsigned int budget;
};

static bool check_retransmission(void *context, struct mscpd_span input)
{
    struct cm_capture *capture = context;
    struct mscpd_cluster_header header;
    if (capture->budget == 0U || mscpd_cluster_decode_header(input, &header) != MSCPD_WIRE_OK
        || header.sequence != capture->sequence || header.acknowledged != capture->ack
        || header.response_id != capture->first_id || input.data[24] != (uint8_t)header.response_id) {
        return false;
    }
    --capture->budget;
    capture->sequence = mscpd_cm_next(capture->sequence);
    ++capture->first_id;
    return true;
}

static bool send_numbered(struct mscpd_cm_stream *stream, uint32_t id)
{
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    if (mscpd_cm_ack(stream, output) != MSCPD_WIRE_OK) {
        return false;
    }
    (void)mscpd_wire_write_le32(output, 4U, id);
    bytes[8] = MSCPD_CLUSTER_LOCK_MANAGER;
    bytes[24] = (uint8_t)id;
    return mscpd_cm_send(stream, (struct mscpd_span){bytes, sizeof(bytes)}, accept_message, NULL);
}

static int test_replay(void)
{
    struct mscpd_cm_stream stream = {.sent = 65529U, .peer_ack = 65529U, .received = 140U};
    struct mscpd_cluster_header header = {.sequence = 141U, .acknowledged = 65532U};
    struct cm_capture capture = {UINT32_C(0xac000007), 2U, 141U, 1U};
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE];
    struct mscpd_mut_span output = {bytes, sizeof(bytes)};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    CHECK(mscpd_cm_ack(&stream, output) == MSCPD_WIRE_OK);
    struct cm_capture reject = {0};
    CHECK(!mscpd_cm_send(&stream, input, check_retransmission, &reject));
    CHECK(stream.count == 0U && stream.sent == 65529U);
    for (uint32_t i = 0U; i < 4U; ++i) {
        CHECK(send_numbered(&stream, UINT32_C(0xac000000) + i));
    }
    CHECK(mscpd_cm_received(&stream, &header) && stream.count == 1U);
    /* Grow a wrapped FIFO: the surviving entry is at the old final slot. */
    for (uint32_t i = 4U; i < 11U; ++i) {
        CHECK(send_numbered(&stream, UINT32_C(0xac000000) + i));
    }
    CHECK(stream.sent == 5U && stream.count == 8U);
    CHECK(!mscpd_cm_resume(&stream, 0U) && !mscpd_cm_resume(&stream, 6U));
    CHECK(!mscpd_cm_resume(&stream, 65531U) && stream.count == 8U);
    CHECK(mscpd_cm_resume(&stream, 1U) && stream.count == 4U);
    CHECK(!send_numbered(&stream, 123U));
    CHECK(!mscpd_cm_replay(&stream, check_retransmission, &capture));
    CHECK(stream.sent == 5U && stream.replay_remaining == 3U);
    header.sequence = 142U;
    header.acknowledged = 3U;
    CHECK(!mscpd_cm_received(&stream, &header));
    CHECK(!mscpd_cm_resume(&stream, 3U));
    header.acknowledged = 2U;
    CHECK(mscpd_cm_received(&stream, &header) && stream.count == 3U);
    CHECK(mscpd_cm_resume(&stream, 2U));
    capture.ack = 142U;
    capture.budget = 3U;
    CHECK(mscpd_cm_replay(&stream, check_retransmission, &capture));
    CHECK(capture.budget == 0U && stream.last_ack_sent == 142U && stream.replay_remaining == 0U);
    CHECK(mscpd_cm_replay(&stream, check_retransmission, &capture));
    CHECK(mscpd_cm_resume(&stream, 5U) && stream.count == 0U && stream.sent == 5U);
    CHECK(send_numbered(&stream, 123U) && stream.sent == 6U);
    mscpd_cm_stream_clear(&stream);
    CHECK(stream.saved == NULL && stream.sent == 0U && stream.count == 0U);
    CHECK(mscpd_cm_ack(&stream, output) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_queue(&stream, input));
    CHECK(!mscpd_cm_can_resume(&stream, 1U) && !mscpd_cm_resume(&stream, 1U));
    CHECK(mscpd_cm_can_resume(&stream, 0U) && mscpd_cm_resume(&stream, 0U));
    CHECK(mscpd_cm_replay_one(&stream, accept_message, NULL));
    CHECK(!mscpd_cm_replay_one(&stream, accept_message, NULL));
    CHECK(mscpd_cm_can_resume(&stream, 1U) && mscpd_cm_resume(&stream, 1U));
    CHECK(stream.count == 0U);
    mscpd_cm_stream_clear(&stream);
    /* Signed word comparisons must remain unambiguous across zero. */
    stream.sent = stream.peer_ack = 65534U;
    for (uint32_t i = 0U; i < INT16_MAX - 1U; ++i) {
        CHECK(send_numbered(&stream, i));
    }
    CHECK(!send_numbered(&stream, 0U));
    CHECK(mscpd_cm_resume(&stream, stream.sent) && stream.count == 0U);
    CHECK(send_numbered(&stream, 0U));
    mscpd_cm_stream_clear(&stream);
    return 0;
}

static int test_admission(void)
{
    struct mscpd_cm_stream stream = {0};
    struct mscpd_cluster_header incoming = {.sequence = 1U};
    struct mscpd_candidate_status node = {.software_version = "10.1    ",
        .reference_time = UINT64_C(0x10aabbccddeeff11), .vc_timeout_seconds = 8U, .uptime_seconds = 19U};
    struct mscpd_cluster_header h;
    struct mscpd_cluster_status report;
    struct mscpd_join join = {0};
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U];
    struct mscpd_mut_span out = {bytes + 1U, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    struct mscpd_span input = {out.data, out.size};
    memset(bytes, 0xee, sizeof(bytes));
    CHECK(mscpd_cm_received(&stream, &incoming));
    CHECK(!mscpd_cm_received(&stream, &incoming));
    incoming.sequence = 2U;
    incoming.acknowledged = 1U;
    CHECK(!mscpd_cm_received(&stream, &incoming) && stream.received == 1U);
    for (size_t size = 0U; size < out.size; ++size) {
        struct mscpd_mut_span small = {out.data, size};
        CHECK(mscpd_cm_candidate_status(&node, &stream, small) == MSCPD_WIRE_NO_SPACE);
        CHECK(mscpd_cm_first_enter(&stream, small) == MSCPD_WIRE_NO_SPACE);
        CHECK(mscpd_cm_ack(&stream, small) == MSCPD_WIRE_NO_SPACE);
        CHECK(out.data[0] == 0xeeU);
    }
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK);
    CHECK(!report.member && report.members == 0U && report.node_votes == 0U && report.lock_directory_weight == 0U);
    for (uint16_t expected = 1U; expected <= 127U; ++expected) {
        node.node_votes = (uint16_t)(128U - expected);
        node.expected_votes = expected;
        CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK);
        CHECK(!report.member && report.node_votes == node.node_votes && report.expected_votes == expected);
        CHECK(report.node_quorum == (uint16_t)(expected / 2U + 1U));
    }
    node.node_votes = 0;
    node.expected_votes = 1;
    node.lock_directory_weight = UINT8_MAX;
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK && report.lock_directory_weight == UINT8_MAX);
    CHECK(report.node_quorum == 1U && report.expected_votes == 1U && report.formation_time == 0U);
    CHECK(report.header.sequence == 1U && report.header.acknowledged == 1U);
    CHECK(memcmp(report.software_version, node.software_version, 8U) == 0);
    uint64_t reference;
    CHECK(mscpd_wire_read_le64(input, 64U, &reference) == MSCPD_WIRE_OK && reference == node.reference_time);
    node.members = 3U;
    node.node_votes = 2U;
    node.expected_votes = 4U;
    node.formation_time = UINT64_C(0x198234989067124);
    node.last_transition = UINT64_C(0x19a987654321123);
    node.highest_transaction = 0x106deU;
    for (unsigned int i = 0; i < 2; ++i) {
        node.quorate = i != 0U;
        CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK);
        CHECK(report.member && report.members == node.members && report.formation_time == node.formation_time);
        CHECK(report.highest_transaction == node.highest_transaction && report.node_votes == 2U);
        CHECK(report.node_quorum == 3U && report.expected_votes == 4U);
        CHECK(report.lock_directory_weight == node.lock_directory_weight);
        CHECK(((input.data[12] & 0x20U) != 0U) == node.quorate);
        CHECK(mscpd_wire_read_le64(input, 36U, &reference) == MSCPD_WIRE_OK && reference == node.last_transition);
    }
    CHECK(mscpd_cm_send(&stream, input, accept_message, NULL));
    CHECK(mscpd_cm_received(&stream, &incoming));
    CHECK(mscpd_cm_first_enter(&stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_header(input, &h) == MSCPD_WIRE_OK);
    CHECK(h.sequence == 2U && h.acknowledged == 2U && h.facility == 1U && h.function == 2U && !h.response);
    CHECK(h.response_id == 0U && out.data[17] == 2U);
    for (size_t i = 12U; i < input.size; ++i) {
        CHECK(i == 17U || input.data[i] == 0U);
    }
    join.transaction = 17U;
    join.phase = MSCPD_JOIN_COLLECTING;
    h.function = 3U;
    h.response_id = UINT32_C(0xadca1234);
    CHECK(mscpd_cm_join_response(&join, &stream, &h, true, out) == MSCPD_WIRE_OK);
    CHECK(out.data[8] == 0x81U && out.data[9] == 3U && out.data[12] == 17U);
    CHECK(out.data[16] == 0x20U && out.data[17] == 2U && out.data[18] == 1U);
    CHECK(!mscpd_cm_slots_complete(&join));
    memset(join.vector_received, 0xff, sizeof(join.vector_received));
    join.vector_received[31] &= 0x7fU;
    CHECK(!mscpd_cm_slots_complete(&join));
    join.members[255].csid = UINT32_C(0x000100ff);
    CHECK(mscpd_cm_slots_complete(&join));
    h.function = 9U;
    CHECK(mscpd_cm_join_response(&join, &stream, &h, true, out) == MSCPD_WIRE_INVALID);
    join.phase = MSCPD_JOIN_PREPARED;
    CHECK(mscpd_cm_join_response(&join, &stream, &h, false, out) == MSCPD_WIRE_OK);
    CHECK(out.data[16] == 0x40U && out.data[18] == 0U && out.data[4] == 0x34U && out.data[7] == 0xadU);
    CHECK(bytes[0] == 0xeeU && bytes[sizeof(bytes)-1U] == 0xeeU);
    CHECK(mscpd_cm_ack(&stream, out) == MSCPD_WIRE_OK && out.data[8] == 4U && out.data[4] == 0U);
    CHECK(!mscpd_cm_ack_due(&stream, 3U));
    CHECK(mscpd_cm_ack_covers(0U, 1U, 1U));
    CHECK(!mscpd_cm_ack_covers(7U, 7U, 7U));
    CHECK(!mscpd_cm_ack_covers(7U, 10U, 11U));
    CHECK(mscpd_cm_ack_covers(UINT16_MAX - 1U, 1U, UINT16_MAX));
    CHECK(mscpd_cm_ack_covers(UINT16_MAX, 2U, 1U));
    CHECK(!mscpd_cm_ack_covers(UINT16_MAX, 2U, 0U));
    stream.received = UINT16_MAX;
    stream.sent = UINT16_MAX;
    stream.peer_ack = UINT16_MAX;
    CHECK(mscpd_cm_ack(&stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_send(&stream, input, accept_message, NULL));
    stream.last_ack_sent = UINT16_MAX;
    incoming.sequence = 1U;
    incoming.acknowledged = 0U;
    CHECK(!mscpd_cm_received(&stream, &incoming));
    incoming.acknowledged = 1U;
    CHECK(mscpd_cm_received(&stream, &incoming) && mscpd_cm_ack_due(&stream, 1U));
    mscpd_cm_stream_clear(&stream);
    return 0;
}

static int test_directory(void)
{
    struct mscpd_join view = {0};
    struct mscpd_dlm_directory directory = {0};
    uint16_t weights[MSCPD_CLUSTER_SLOTS] = {0};
    const uint32_t a = UINT32_C(0x70004), b = UINT32_C(0x30018), c = UINT32_C(0x100ff);
    view.phase = MSCPD_JOIN_PREPARED;
    CHECK(mscpd_directory_lookup(&directory, 0U) == 0U);
    CHECK(!mscpd_directory_build(&view, weights, &directory));
    view.members[4].csid = a;
    view.members[24].csid = b;
    view.members[255].csid = c;
    weights[1] = UINT16_MAX; /* Stale weight for an empty slot. */
    CHECK(mscpd_directory_build(&view, weights, &directory) && directory.count == 3U);
    const uint32_t equal[] = {a, b, c};
    for (uint32_t h = 0U; h <= UINT16_MAX; ++h) {
        CHECK(mscpd_directory_lookup(&directory, (uint16_t)h) == equal[h % 3U]);
    }
    weights[4] = 2U;
    weights[255] = 3U;
    view.phase = MSCPD_JOIN_REBUILD;
    CHECK(mscpd_directory_build(&view, weights, &directory) && directory.count == 2U);
    for (uint32_t h = 0U; h <= UINT16_MAX; ++h) {
        CHECK(mscpd_directory_lookup(&directory, (uint16_t)h) == (h % 5U < 2U ? a : c));
    }
    uint8_t remaining[MSCPD_CLUSTER_VECTOR_BYTES] = {0};
    CHECK(!mscpd_directory_project(&view, remaining, weights, &directory));
    remaining[3] = 1U;
    CHECK(mscpd_directory_project(&view, remaining, weights, &directory) && directory.count == 1U);
    CHECK(mscpd_directory_lookup(&directory, UINT16_MAX) == b);
    remaining[0] = 16U;
    CHECK(mscpd_directory_project(&view, remaining, weights, &directory) && directory.count == 1U);
    CHECK(mscpd_directory_lookup(&directory, UINT16_MAX) == a);
    weights[4] = UINT16_MAX;
    weights[255] = UINT16_MAX;
    CHECK(mscpd_directory_build(&view, weights, &directory));
    CHECK(directory.ranges[1].end == UINT32_C(131070));
    CHECK(mscpd_directory_lookup(&directory, UINT16_MAX) == c);
    view.members[4].csid = c;
    CHECK(!mscpd_directory_build(&view, weights, &directory));
    CHECK(mscpd_directory_lookup(&directory, UINT16_MAX) == c);
    view.phase = MSCPD_JOIN_COLLECTING;
    CHECK(!mscpd_directory_build(&view, weights, &directory));
    return 0;
}

static int test_directory_store(void)
{
    struct mscpd_join view = {0};
    uint16_t weights[MSCPD_CLUSTER_SLOTS] = {0};
    uint8_t name[] = {'A', 0U, 'B'};
    const uint32_t local = UINT32_C(0x70004), remote = UINT32_C(0x30018);
    view.local.incarnation = 42U;
    view.local.system_id[0] = 8U;
    view.members[4].identity = view.local;
    view.members[4].csid = local;
    view.members[24].csid = remote;
    view.directory_sequence = UINT16_C(0x1534);
    view.phase = MSCPD_JOIN_PREPARED;
    CHECK(mscpd_directory_store_create(&view, weights, 3U) == NULL);
    view.phase = MSCPD_JOIN_REBUILD;
    CHECK(mscpd_directory_store_create(&view, weights, 3U) == NULL);
    view.released_step = 4U;
    CHECK(mscpd_directory_store_create(&view, weights, SIZE_MAX) == NULL);
    struct mscpd_directory_store *store = mscpd_directory_store_create(&view, weights, 3U);
    CHECK(store != NULL);
    struct mscpd_dlm_enter_dir e = {.directory_sequence = 0x1533U, .name = {name, sizeof(name)}};
    enum mscpd_dlm_dir_result result;
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_RETRY);
    CHECK(mscpd_directory_master(store, 0U, 0U, e.name) == 0U);
    ++e.directory_sequence;
    CHECK(!mscpd_directory_enter(store, local, &e, &result));
    CHECK(!mscpd_directory_enter(store, remote + UINT32_C(0x10000), &e, &result));
    e.hash = UINT32_C(0x12350000);
    CHECK(!mscpd_directory_enter(store, remote, &e, &result));
    e.hash = UINT32_C(0x1234ffff);
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_DO_LOCAL);
    CHECK(mscpd_directory_master(store, 0U, 0U, e.name) == remote);
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_RETRY);
    ++e.group;
    CHECK(mscpd_directory_master(store, e.group, 0U, e.name) == 0U);
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_DO_LOCAL);
    ++e.access_mode;
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_DO_LOCAL);
    ++name[2];
    CHECK(mscpd_directory_enter(store, remote, &e, &result) && result == MSCPD_DIR_RETRY);
    CHECK(mscpd_directory_master(store, e.group, e.access_mode, e.name) == 0U);
    --name[2];
    CHECK(mscpd_directory_master(store, e.group, e.access_mode, e.name) == remote);
    mscpd_directory_store_destroy(store);
    return 0;
}

static int test_directory_merge(void)
{
    const uint32_t local = 0x10001U, master = 0x20002U, entrant = 0x30003U;
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U,
        .directory_sequence = 9U, .rebuild_type = 3U, .local = {{1U}, 12U}};
    view.members[1].csid = local;
    view.members[1].identity = view.local;
    view.members[2].csid = master;
    const uint16_t weights[MSCPD_CLUSTER_SLOTS] = {[1] = 3U};
    struct mscpd_directory_store *store = mscpd_directory_store_create(&view, weights, 8U);
    CHECK(store != NULL);
    uint8_t name[] = "held";
    struct mscpd_dlm_enter_dir key = {.directory_sequence = 9U, .name = {name, sizeof(name) - 1U}};
    enum mscpd_dlm_dir_result result;
    CHECK(mscpd_directory_enter(store, master, &key, &result) && result == MSCPD_DIR_DO_LOCAL);
    struct mscpd_dlm_directory directory;
    view.members[3].csid = entrant;
    view.phase = MSCPD_JOIN_PREPARED;
    view.proposal.rebuild_type = 1U;
    view.proposal.directory_sequence = 9U;
    CHECK(mscpd_directory_build(&view, weights, &directory));
    CHECK(mscpd_directory_merge(store, &view, &directory));
    CHECK(!mscpd_directory_enter(store, entrant, &key, &result));
    view.phase = MSCPD_JOIN_REBUILD;
    view.rebuild_type = 1U;
    view.released_step = 0U;
    ++directory.ranges[0].end;
    CHECK(!mscpd_directory_merge(store, &view, &directory));
    --directory.ranges[0].end;
    ++view.proposal.directory_sequence;
    CHECK(!mscpd_directory_merge(store, &view, &directory));
    --view.proposal.directory_sequence;
    view.members[2].csid += 0x10000U;
    CHECK(!mscpd_directory_merge(store, &view, &directory));
    view.members[2].csid = master;
    CHECK(!mscpd_directory_enter(store, entrant, &key, &result));
    CHECK(mscpd_directory_merge(store, &view, &directory));
    CHECK(mscpd_directory_master(store, key.group, key.access_mode, key.name) == master);
    CHECK(mscpd_directory_enter(store, entrant, &key, &result) && result == MSCPD_DIR_RETRY);
    CHECK(!mscpd_join_recovered(&view));
    view.barrier = MSCPD_JOIN_MERGE_COMPLETE;
    CHECK(mscpd_join_recovered(&view) && view.released_step == 0U);

    uint8_t other_name[] = "other";
    struct mscpd_dlm_enter_dir other = {.directory_sequence = 9U, .name = {other_name, sizeof(other_name) - 1U}};
    CHECK(mscpd_directory_enter(store, entrant, &other, &result) && result == MSCPD_DIR_DO_LOCAL);
    view.rebuild_type = 2U;
    view.released_step = 4U;
    view.members[3].csid = 0U;
    CHECK(!mscpd_directory_partial(store, &view, &directory));
    ++view.partial_sequence;
    ++directory.ranges[0].end;
    CHECK(!mscpd_directory_partial(store, &view, &directory));
    --directory.ranges[0].end;
    view.members[2].csid += 0x10000U;
    CHECK(!mscpd_directory_partial(store, &view, &directory));
    view.members[2].csid = master;
    CHECK(mscpd_directory_master(store, other.group, other.access_mode, other.name) == entrant);
    CHECK(mscpd_directory_partial(store, &view, &directory));
    CHECK(!mscpd_directory_master(store, other.group, other.access_mode, other.name));
    CHECK(mscpd_directory_master(store, key.group, key.access_mode, key.name) == master);
    CHECK(!mscpd_directory_enter(store, entrant, &other, &result));
    CHECK(mscpd_directory_enter(store, master, &other, &result) && result == MSCPD_DIR_DO_LOCAL);
    CHECK(!mscpd_directory_partial(store, &view, &directory));
    mscpd_directory_store_destroy(store);
    return 0;
}

static int test_directory_routing(void)
{
    struct mscpd_join view = {0};
    uint16_t weights[MSCPD_CLUSTER_SLOTS] = {0};
    uint8_t bytes[] = {'R', 0U, 'A'};
    mscpd_dlm_directory_record key = {.directory_sequence = 18U, .name = {bytes, sizeof(bytes)}};
    struct mscpd_directory_route route;
    const uint32_t local = UINT32_C(0x20001), a = UINT32_C(0x30004), b = UINT32_C(0x10009);
    view.phase = MSCPD_JOIN_REBUILD;
    view.released_step = 4U;
    view.directory_sequence = 18U;
    view.local.incarnation = 8U;
    view.local.system_id[0] = 4U;
    view.members[1].csid = local;
    view.members[1].identity = view.local;
    view.members[4].csid = a;
    view.members[9].csid = b;
    struct mscpd_directory_store *store = mscpd_directory_store_create(&view, weights, 1U);
    CHECK(store != NULL);
    CHECK(mscpd_directory_route_root(store, a, &key, &route) && route.kind == MSCPD_ROUTE_DO_LOCAL);
    CHECK(mscpd_directory_route_root(store, a, &key, &route) && route.kind == MSCPD_ROUTE_DO_LOCAL);
    CHECK(mscpd_directory_route_root(store, b, &key, &route) && route.kind == MSCPD_ROUTE_RESEND
        && route.destination == a);
    CHECK(mscpd_directory_remove(store, b, &key) == MSCPD_DIRECTORY_INCONSISTENT);
    CHECK(mscpd_directory_remove(store, UINT32_C(0x40004), &key) == MSCPD_DIRECTORY_INCONSISTENT);
    --key.directory_sequence;
    CHECK(mscpd_directory_remove(store, a, &key) == MSCPD_DIRECTORY_STALE);
    CHECK(mscpd_directory_route_root(store, b, &key, &route) && route.kind == MSCPD_ROUTE_RETRY);
    CHECK(mscpd_directory_master(store, key.group, key.access_mode, key.name) == a);
    ++key.directory_sequence;
    ++key.group;
    CHECK(!mscpd_directory_route_root(store, b, &key, &route));
    --key.group;
    CHECK(mscpd_directory_remove(store, a, &key) == MSCPD_DIRECTORY_REMOVED);
    CHECK(mscpd_directory_master(store, key.group, key.access_mode, key.name) == 0U);
    CHECK(mscpd_directory_remove(store, a, &key) == MSCPD_DIRECTORY_INCONSISTENT);
    CHECK(mscpd_directory_route_root(store, b, &key, &route) && route.kind == MSCPD_ROUTE_DO_LOCAL);
    CHECK(mscpd_directory_master(store, key.group, key.access_mode, key.name) == b);
    key.hash = UINT32_C(1) << 16U;
    CHECK(mscpd_directory_route_root(store, b, &key, &route) && route.kind == MSCPD_ROUTE_RESEND
        && route.destination == a);
    CHECK(mscpd_directory_route_root(store, a, &key, &route) && route.kind == MSCPD_ROUTE_DO_LOCAL);
    CHECK(mscpd_directory_remove(store, b, &key) == MSCPD_DIRECTORY_INCONSISTENT);
    mscpd_directory_store_destroy(store);
    return 0;
}

static int test_reconfig(uint8_t rebuild, bool abort)
{
    const uint32_t local = 0x10003U, remote = 0x20001U;
    struct mscpd_join view = {
        .phase = MSCPD_JOIN_REBUILD, .released_step = 12, .transaction = 7, .membership_sequence = 3,
        .rebuild_sequence = UINT16_MAX, .directory_sequence = 8, .partial_sequence = UINT16_MAX,
        .local = {.system_id = {1}, .incarnation = 1}, .proposal = {.formation_time = 23}
    };
    view.next_csid = 16U;
    view.next_node = 0xff10U;
    view.members[3] = (struct mscpd_cluster_member){.csid = local, .identity = view.local};
    view.members[1] = (struct mscpd_cluster_member){.csid = remote, .identity = {{2},2}};
    view.members[2] = (struct mscpd_cluster_member){.csid = 0x80002, .identity = {{3},3}};
    struct mscpd_reconfig change = {0};
    uint32_t highest = UINT32_MAX;
    uint8_t msg[132] = {[4] = 1, [8] = 1, [9] = 3, [16] = 0x20, [17] = 3, [20] = 8};
    uint8_t reply[132];
    uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES] = {10};
    struct mscpd_span input = {msg, sizeof(msg)};
    struct mscpd_mut_span output = {reply, sizeof(reply)};
    bool accepted;
    CHECK(mscpd_reconfig_begin(&change, &view, 0x10001, &highest, input, &accepted) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_reconfig_begin(&change, &view, remote, &highest, input, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(highest == 0 && change.timestamp == 8 && change.coordinator == remote);
    CHECK(mscpd_reconfig_begin(&change, &view, remote, &highest, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    msg[9] = 15; msg[16] = 0x30; msg[20] = 14;
    CHECK(mscpd_reconfig_topology(&change, remote, reachable, input, 3, 2,
        (struct mscpd_mut_span){reply,131}) == MSCPD_WIRE_NO_SPACE);
    CHECK(change.phase == MSCPD_RECONFIG_LOCKED);
    CHECK(mscpd_reconfig_topology(&change, remote, reachable, input, 3, 2, output) == MSCPD_WIRE_OK);
    CHECK(reply[20] == 10 && change.remote_map[0] == 14);
    msg[20] = 2; msg[96] = 9; /* A reconfiguration advances only the slot cursor. */
    msg[9] = 8; msg[16] = 0x40; msg[22] = 2; msg[24] = rebuild; msg[32] = 23; msg[87] = 3;
    struct mscpd_reconfig_node nodes[MSCPD_CLUSTER_SLOTS] = {0};
    nodes[3] = (struct mscpd_reconfig_node){.csid = local, .votes = 1, .reachable = {10}};
    nodes[1] = (struct mscpd_reconfig_node){.csid = remote, .votes = 1};
    msg[26] = 3; msg[28] = 2; msg[29] = 2; /* Two nodes with one vote each. */
    if (rebuild == 3U) {
        struct mscpd_reconfig dir = change;
        const uint8_t all[MSCPD_CLUSTER_VECTOR_BYTES] = {14};
        msg[55] = 14;
        msg[28] = 3;
        msg[29] = 3;
        CHECK(mscpd_reconfig_reachable(&dir, &view, remote, reachable, 3U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        msg[55] = 10;
        CHECK(mscpd_reconfig_reachable(&dir, &view, remote, all, 3U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        msg[55] = 14;
        msg[48] = MSCPD_CM_PROPOSE_DISK_VOTE;
        msg[26] = 1;
        view.disk_vote_limit = 1;
        CHECK(mscpd_reconfig_reachable(&dir, &view, remote, all, 3U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        view.members[1].quorum_file_active = true;
        CHECK(mscpd_reconfig_reachable(&dir, &view, remote, all, 3U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        msg[29] = 4;
        CHECK(mscpd_reconfig_reachable(&dir, &view, remote, all, 3U, input, &accepted)
            == MSCPD_WIRE_OK && accepted && dir.phase == MSCPD_RECONFIG_PREPARED);
        CHECK(view.transaction == 7U && view.released_step == 12U);
        msg[26] = 3; msg[28] = 2; msg[29] = 2; msg[48] = 0;
        view.members[1].quorum_file_active = false;
        view.disk_vote_limit = 0;
    }
    {
        struct mscpd_reconfig subset = change;
        const uint8_t without_local[MSCPD_CLUSTER_VECTOR_BYTES] = {2};
        const uint8_t without_sender[MSCPD_CLUSTER_VECTOR_BYTES] = {8};
        msg[55] = 2;
        CHECK(mscpd_reconfig_reachable(&subset, &view, remote, without_local, 2U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        msg[55] = 8;
        CHECK(mscpd_reconfig_reachable(&subset, &view, remote, without_sender, 2U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        msg[55] = 10;
        view.members[2].quorum_file_active = true;
        view.disk_vote_limit = 3;
        msg[48] = MSCPD_CM_PROPOSE_DISK_VOTE;
        msg[29] = 5;
        CHECK(mscpd_reconfig_reachable(&subset, &view, remote, reachable, 2U, input, &accepted)
            == MSCPD_WIRE_OK && !accepted);
        view.members[2].quorum_file_active = false;
        view.disk_vote_limit = 0;
        msg[48] = 0; msg[29] = 2;
        CHECK(mscpd_reconfig_reachable(&subset, &view, remote, reachable, 2U, input, &accepted)
            == MSCPD_WIRE_OK && accepted == (rebuild == 2U || rebuild == 3U));
        CHECK(view.members[2].csid == 0x80002 && view.released_step == 12);
    }
    msg[55] = 14; /* The coordinator proposes a path the receiver has lost. */
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    msg[55] = 2; /* The receiver must be included. */
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    msg[55] = 10; msg[87] = 4;
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    msg[87] = 3;
    nodes[1].csid += UINT32_C(0x10000);
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_INVALID);
    nodes[1].csid = remote;
    msg[28] = 1;
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    msg[28] = 2;
    CHECK(mscpd_reconfig_prepare(&change, &view, remote, nodes, input, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(view.transaction == 7 && view.members[2].csid == 0x80002 && view.released_step == 12);
    msg[4] = 0; msg[9] = abort ? 4 : 10; msg[16] = abort ? 0x50 : 0x60;
    CHECK(mscpd_reconfig_finish(&change, &view, 0x10001, reachable, input) == MSCPD_WIRE_INVALID);
    if (!abort) {
        reachable[0] = 8;
        CHECK(mscpd_reconfig_finish(&change, &view, remote, reachable, input) == MSCPD_WIRE_INVALID);
        reachable[0] = 10;
    }
    CHECK(mscpd_reconfig_finish(&change, &view, remote, reachable, input) == MSCPD_WIRE_OK);
    CHECK(change.phase == MSCPD_RECONFIG_IDLE);
    CHECK(view.next_node == 0xff10U);
    if (abort) {
        CHECK(view.next_csid == 16U && view.previous_sequence[2] == 0U && !(view.vector_received[0] & 4U));
        CHECK(view.transaction == 7 && view.members[2].csid == 0x80002 && view.released_step == 12);
    } else {
        CHECK(view.transaction == 0 && view.coordinator.incarnation == 2 && view.membership_sequence == 4);
        CHECK(view.figure_of_merit == 514U && view.disk_vote_limit == 3U && !view.disk_votes);
        CHECK(view.quorum == 2 && view.rebuild_type == rebuild && view.members[2].csid == 0);
        uint32_t csid;
        uint16_t node;
        CHECK(view.next_csid == 2U && view.previous_sequence[2] == 8U && (view.vector_received[0] & 4U));
        CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_OK);
        CHECK(csid == 0x90002U && node == 0xff10U);
        CHECK(view.released_step == 0 && view.members[3].csid == local && view.members[1].csid == remote);
        CHECK(view.rebuild_sequence == (rebuild == 4 ? 0 : UINT16_MAX));
        CHECK(view.directory_sequence == (rebuild == 4 ? 0 : (rebuild == 3 ? 9 : 8)));
        CHECK(view.partial_sequence == 0);
    }
    return 0;
}

/* Enumerate the possible groups directly, independently of the search used
 * by the receiver. Vary all ten directed edges other than the CM link. */
static int test_partition_merit(void)
{
    enum { count = 4 };
    struct mscpd_join view = {.transaction = 13, .local = {{1},1}};
    struct mscpd_reconfig_node nodes[MSCPD_CLUSTER_SLOTS] = {0};
    uint8_t bytes[132] = {[4] = 1, [8] = 1, [9] = 8, [12] = 14, [16] = 0x40, [17] = 3,
        [22] = 2, [24] = 3, [55] = 6};
    for (unsigned int i = 1; i <= count; ++i) {
        view.members[i].csid = nodes[i].csid = UINT32_C(0x10000) + i;
        view.members[i].identity = (struct mscpd_cluster_identity){{(uint8_t)i}, 1};
        nodes[i].votes = (uint16_t)(i % 3U);
    }
    for (unsigned int edges = 0; edges < 1024U; ++edges) {
        unsigned int next = 0;
        for (unsigned int i = 1; i <= count; ++i) {
            nodes[i].reachable[0] = 0;
            for (unsigned int j = 1; j <= count; ++j) {
                if (i == j || (i <= 2U && j <= 2U) || ((edges >> next++) & 1U)) {
                    nodes[i].reachable[0] |= (uint8_t)(1U << j);
                }
            }
        }
        uint32_t best = 0U;
        for (unsigned int set = 2; set < (1U << (count + 1U)); set += 4U) {
            uint32_t merit = 0U;
            for (unsigned int i = 1; i <= count; ++i) {
                if (!(set & (1U << i))) {
                    continue;
                }
                if ((set & nodes[i].reachable[0]) != set) {
                    merit = 0U;
                    break;
                }
                merit += (uint32_t)nodes[i].votes * 256U + 1U;
            }
            if (merit > best) {
                best = merit;
            }
        }
        for (unsigned int lower = 0; lower <= 1U; ++lower) {
            struct mscpd_reconfig change = {.phase = MSCPD_RECONFIG_TOPOLOGY, .coordinator = nodes[2].csid,
                .transaction = 14U, .previous_transaction = 13U};
            change.remote_map[0] = nodes[2].reachable[0];
            bool accepted = false;
            CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){bytes, sizeof(bytes)}, 28U, best - lower) == MSCPD_WIRE_OK);
            CHECK(mscpd_reconfig_prepare(&change, &view, nodes[2].csid, nodes,
                (struct mscpd_span){bytes, sizeof(bytes)}, &accepted) == MSCPD_WIRE_OK);
            CHECK(accepted == (lower == 0U));
        }
    }
    return 0;
}

static int test_add_member(void)
{
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .transaction = 41U,
        .released_step = 12U, .rebuild_sequence = 2U, .directory_sequence = 5U, .partial_sequence = 7U,
        .local = {.system_id = {4}, .incarnation = 8U}};
    struct mscpd_join_addition change = {0};
    view.members[4] = (struct mscpd_cluster_member){.identity = view.local, .csid = 0x10004U};
    view.members[9] = (struct mscpd_cluster_member){.identity = {.system_id = {9}, .incarnation = 9U}, .csid = 0x20009U};
    view.proposal.formation_time = 123U;
    view.proposal.founder[0] = 9U;
    view.previous_sequence[12] = 1U;
    const struct mscpd_cluster_identity newcomer = {.system_id = {12}, .incarnation = 15U};
    struct mscpd_join before = view;
    uint32_t highest = 41U, sender = view.members[9].csid;
    bool accepted = false;
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {[4]=1, [8]=1, [9]=3, [12]=42, [16]=0x20, [17]=2};
    struct mscpd_span input = {bytes, sizeof(bytes)};
    CHECK(mscpd_addition_lock(&change, &view, 0x10009U, &highest, true, input, &accepted) == MSCPD_WIRE_INVALID);
    CHECK(highest == 41U && !change.coordinator);
    CHECK(mscpd_addition_lock(&change, &view, sender, &highest, true, input, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(mscpd_addition_lock(&change, &view, sender, &highest, true, input, &accepted) == MSCPD_WIRE_OK && !accepted);
    bytes[9] = 5U; bytes[20] = 12U; bytes[28] = 15U; bytes[36] = 12U; bytes[38] = 2U;
    CHECK(mscpd_addition_description(&change, sender, &view.local, input) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_addition_description(&change, sender, &newcomer, input) == MSCPD_WIRE_OK);
    CHECK(mscpd_addition_description(&change, sender, &newcomer, input) == MSCPD_WIRE_OK);
    memset(bytes + 20U, 0, sizeof(bytes)-20U);
    bytes[9] = 9U; bytes[16] = 0x40U; bytes[24] = 3U;
    bytes[55] = 0x10U; bytes[56] = 0x12U;
    bytes[20] = 13U; bytes[104] = 0xa1U; bytes[105] = 0xf3U;
    bytes[98] = 2U; bytes[100] = 5U; bytes[102] = 7U;
    for (size_t i = 98U; i <= 102U; i += 2U) {
        ++bytes[i];
        CHECK(mscpd_addition_prepare(&change, &view, sender, input) == MSCPD_WIRE_INVALID);
        --bytes[i];
    }
    bytes[56] = 0x10U;
    CHECK(mscpd_addition_prepare(&change, &view, sender, input) == MSCPD_WIRE_INVALID);
    bytes[56] = 0x12U;
    CHECK(mscpd_addition_prepare(&change, &view, sender, input) == MSCPD_WIRE_OK);
    CHECK(memcmp(&view, &before, sizeof(view)) == 0);
    struct mscpd_join_addition cancelled = change;
    bytes[9] = 4U; bytes[16] = 0x50U; bytes[4] = 0U;
    CHECK(mscpd_addition_cancel(&cancelled, sender, input) == MSCPD_WIRE_OK && !cancelled.coordinator);
    bytes[9] = 10U; bytes[16] = 0x60U;
    CHECK(mscpd_addition_commit(&change, &view, sender+1U, input) == MSCPD_WIRE_INVALID);
    ++view.transaction;
    CHECK(mscpd_addition_commit(&change, &view, sender, input) == MSCPD_WIRE_INVALID);
    --view.transaction;
    CHECK(mscpd_addition_commit(&change, &view, sender, input) == MSCPD_WIRE_OK);
    CHECK(view.transaction == 42U && view.released_step == 0U && view.barrier == MSCPD_JOIN_LOCAL_WORK);
    CHECK(view.members[12].csid == 0x2000cU && view.members[9].csid == sender && view.members[4].csid == 0x10004U);
    CHECK(view.rebuild_sequence == 2U && view.directory_sequence == 6U && view.partial_sequence == 8U);
    CHECK(view.next_csid == 13U && view.next_node == 0xf3a1U);
    CHECK(view.proposal.formation_time == 123U && view.proposal.founder[0] == 9U);
    CHECK(!change.coordinator && change.staged.phase == MSCPD_JOIN_IDLE);
    CHECK(mscpd_addition_commit(&change, &view, sender, input) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_directory_remaster(void)
{
    const uint32_t here = 0x10001U, old = 0x10002U, next = 0x20003U;
    const uint8_t name[] = {0U, 0xffU, 'Z'};
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12U,
        .rebuild_sequence = 8U, .directory_sequence = 10U, .partial_sequence = 16U};
    view.local.incarnation = 21U;
    view.members[1].identity = view.local;
    view.members[1].csid = here;
    view.members[2].csid = old;
    view.members[3].csid = next;
    uint16_t weights[MSCPD_CLUSTER_SLOTS] = {0};
    weights[1] = 1U;
    struct mscpd_directory_store *store = mscpd_directory_store_create(&view, weights, 16U);
    CHECK(store);
    struct mscpd_dlm_remaster req = {.header = {.function = MSCPD_DLM_RM_SHUTDOWN},
        .rebuild_sequence = 8U, .partial_sequence = 16U, .access_mode = 3U, .new_master = next,
        .original_rebuild = 8U, .original_partial = 12U, .name = {name, sizeof(name)}};
    CHECK(mscpd_dlm_root_hash(req.group, req.access_mode, req.name, &req.hash) == MSCPD_WIRE_OK);
    struct mscpd_directory_remaster_action action;
    mscpd_dlm_directory_record key = {.directory_sequence = 10U, .group = req.group, .access_mode = req.access_mode,
        .hash = req.hash, .name = req.name};
    struct mscpd_directory_route route;
    CHECK(mscpd_directory_remaster(store, old, &req, &action) && action.reply == MSCPD_RM_NAK);
    CHECK(mscpd_directory_route_root(store, old, &key, &route) && route.kind == MSCPD_ROUTE_DO_LOCAL);
    req.partial_sequence = 15U;
    CHECK(mscpd_directory_remaster(store, old, &req, &action) && action.reply == MSCPD_RM_RETRY && !mscpd_directory_moving(store));
    req.partial_sequence = 16U;
    req.new_master += 0x10000U;
    CHECK(!mscpd_directory_remaster(store, old, &req, &action) && !mscpd_directory_moving(store));
    req.new_master = next;
    CHECK(mscpd_directory_remaster(store, old, &req, &action) && action.reply == MSCPD_RM_ACK && !action.done_to);
    CHECK(mscpd_directory_moving(store));
    CHECK(mscpd_directory_master(store, req.group, req.access_mode, req.name) == old);
    CHECK(mscpd_directory_route_root(store, next, &key, &route) && route.kind == MSCPD_ROUTE_RETRY);
    CHECK(mscpd_directory_route_root(store, old, &key, &route) && route.kind == MSCPD_ROUTE_RESEND && route.destination == next);
    CHECK(mscpd_directory_remove(store, old, &key) == MSCPD_DIRECTORY_INCONSISTENT);
    req.header.function = MSCPD_DLM_RM_RBLD_START;
    req.partial_sequence = 11U; /* START does not consult the partial generation. */
    CHECK(!mscpd_directory_remaster(store, next, &req, &action));
    CHECK(mscpd_directory_remaster(store, old, &req, &action) && action.done_to == next && action.partial == 12U);
    CHECK(!mscpd_directory_remaster(store, old, &req, &action));
    CHECK(mscpd_directory_master(store, req.group, req.access_mode, req.name) == next);
    req.header.function = MSCPD_DLM_RM_COMPLETE;
    req.partial_sequence = 16U;
    CHECK(!mscpd_directory_remaster(store, old, &req, &action));
    CHECK(mscpd_directory_remaster(store, next, &req, &action) && !action.done_to && action.reply == MSCPD_RM_ACK);
    CHECK(!mscpd_directory_moving(store) && mscpd_directory_remove(store, next, &key) == MSCPD_DIRECTORY_REMOVED);
    mscpd_directory_store_destroy(store);
    return 0;
}

static int test_cwlnm_inactive_reply(void)
{
    const struct mscpd_cm_stream stream = {.sent = 6U, .received = 0x1234U};
    struct mscpd_cluster_header request = {.facility = MSCPD_CLUSTER_CWLNM,
        .function = MSCPD_CWLNM_ACTIVE, .response_id = UINT32_C(0x44332211)};
    const uint8_t expected[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {
        7, 0, 0x34, 0x12, 0x11, 0x22, 0x33, 0x44, 0x8b, 1
    };
    uint8_t buffer[sizeof(expected) + 2U];
    struct mscpd_mut_span out = {buffer + 1U, sizeof(expected)};
    memset(buffer, 0xa5, sizeof(buffer));
    for (size_t size = 0; size < out.size; ++size) {
        CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request,
            (struct mscpd_mut_span){out.data, size}) == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request, out) == MSCPD_WIRE_OK);
    CHECK(!memcmp(out.data, expected, sizeof(expected)));
    CHECK(buffer[0] == 0xa5 && buffer[sizeof(buffer) - 1U] == 0xa5);
    CHECK(mscpd_cm_cwlnm_inactive_reply(NULL, &request, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, NULL, out) == MSCPD_WIRE_INVALID);
    request.facility = MSCPD_CLUSTER_CSP;
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request, out) == MSCPD_WIRE_INVALID);
    request.facility = MSCPD_CLUSTER_CWLNM;
    request.response = true;
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request, out) == MSCPD_WIRE_INVALID);
    request.response = false;
    request.function = 2U;
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request, out) == MSCPD_WIRE_INVALID);
    request.function = MSCPD_CWLNM_ACTIVE;
    request.response_id = 0U;
    CHECK(mscpd_cm_cwlnm_inactive_reply(&stream, &request, out) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_quorum_messages(void)
{
    struct mscpd_cm_stream stream = {.sent = 6, .received = 8};
    struct mscpd_candidate_status node = {.reference_time = 1, .vc_timeout_seconds = 3,
        .quorum_direct = true, .quorum_disk_votes = 3, .quorum_disk_name = {3, 'D', 'U', '1'}};
    struct mscpd_cluster_status report;
    uint8_t buffer[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2];
    memset(buffer, 0xa6, sizeof(buffer));
    struct mscpd_mut_span out = {buffer + 1U, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    struct mscpd_span in = {out.data, out.size};
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_p27_status(in, &report) == MSCPD_WIRE_OK);
    CHECK(!report.quorum_file_noaccess && !report.quorum_file_active && !report.quorum_file_watcher);
    CHECK(report.quorum_disk_votes == 3U && !memcmp(report.quorum_disk_name, node.quorum_disk_name, 16));
    node.quorum_watcher = true;
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_INVALID);
    node.quorum_active = true;
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_INVALID);
    node.members = 3U;
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_p27_status(in, &report) == MSCPD_WIRE_OK);
    CHECK(report.quorum_file_watcher && report.quorum_file_active && !report.quorum_file_noaccess);
    node.quorum_disk_name[0] = 16U;
    CHECK(mscpd_cm_candidate_status(&node, &stream, out) == MSCPD_WIRE_INVALID);
    struct mscpd_cluster_header request = {.facility = 1U, .function = 16U, .response_id = UINT32_C(0x44332211)};
    for (unsigned trusted = 0; trusted < 2; ++trusted) {
        CHECK(mscpd_cm_quorum_reply(&stream, &request, 0x1234U, trusted != 0U, out) == MSCPD_WIRE_OK);
        CHECK(!memcmp(out.data, "\x07\x00\x08\x00\x11\x22\x33\x44\x81\x10\x00\x00\x34\x12",14));
        CHECK(out.data[14] == trusted && !out.data[15]);
        CHECK(buffer[0] == 0xa6 && buffer[sizeof(buffer)-1] == 0xa6);
    }
    request.response = true;
    CHECK(mscpd_cm_quorum_reply(&stream, &request, 0, true, out) == MSCPD_WIRE_INVALID);
    request.response = false;
    request.response_id = 0U;
    CHECK(mscpd_cm_quorum_reply(&stream, &request, 0, false, out) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_quorum_transition(void)
{
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .released_step = 12, .transaction = 8,
        .quorum = 2, .expected_votes = 3, .membership_sequence = 31, .directory_sequence = 45};
    view.members[1].csid = UINT32_C(0x80001);
    view.members[2].csid = UINT32_C(0x70002);
    struct mscpd_quorum_change change = {0};
    struct mscpd_cm_stream stream = {.sent = 9, .received = 12};
    uint8_t packet[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0}, answer[sizeof(packet)];
    struct mscpd_span input = {packet, sizeof(packet)};
    struct mscpd_mut_span output = {answer, sizeof(answer)};
    uint32_t sender = view.members[1].csid, high = 8;
    bool reply;
    packet[8] = 1; packet[17] = 4;
    for (uint8_t round = 0; round < 3; ++round) {
        packet[9] = 3; packet[16] = 0x20; packet[12] = (uint8_t)(9U + round);
        packet[4] = 11;
        CHECK(mscpd_quorum_change_receive(&change, &view, sender, &high, true, &stream, input, output, &reply) == MSCPD_WIRE_OK);
        CHECK(reply && answer[8] == 0x81 && answer[16] == 0x20 && answer[17] == 4 && answer[18] == 1);
        packet[9] = 13; packet[16] = 0x40; packet[22] = 2; packet[26] = 3; packet[91] = 5;
        packet[48] = round == 2U ? 0 : 1;
        CHECK(mscpd_quorum_change_receive(&change, &view, view.members[2].csid, &high, true, &stream, input, output, &reply) == MSCPD_WIRE_INVALID);
        CHECK(mscpd_quorum_change_receive(&change, &view, sender, &high, true, &stream, input, output, &reply) == MSCPD_WIRE_OK);
        CHECK(reply && answer[18] == (round != 0U));
        packet[4] = 0;
        if (!round) {
            packet[9] = 4; packet[16] = 0x50;
            CHECK(mscpd_quorum_change_receive(&change, &view, sender, &high, true, &stream, input, output, &reply) == MSCPD_WIRE_OK);
            CHECK(!reply && !change.phase && !view.disk_votes && view.expected_votes == 3U);
            view.members[2].quorum_file_active = true;
            continue;
        }
        CHECK(view.disk_votes == (round == 1U ? 0U : 3U));
        packet[9] = 10; packet[16] = 0x60;
        CHECK(mscpd_quorum_change_receive(&change, &view, sender, &high, true, &stream, input, output, &reply) == MSCPD_WIRE_OK);
        CHECK(!reply && !change.phase && view.expected_votes == 5U && view.disk_votes == (round == 1U ? 3U : 0U));
        CHECK(view.disk_vote_limit == 3U);
        CHECK(view.membership_sequence == 31U && view.directory_sequence == 45U);
        view.members[2].quorum_file_active = false;
    }
    return 0;
}

static int test_disk_owner(void)
{
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD};
    struct mscpd_cluster_member *member = &view.members[2];
    struct mscpd_quorum_record record = {.owner_csid = UINT32_C(0xa0000002),
        .formation_time = UINT64_C(0xabcd0123456789ef), .founder_system_id = {8, 7, 6, 5, 4, 3},
        .software_incarnation = UINT64_C(0x1122334455667788)};
    view.proposal.formation_time = record.formation_time;
    memcpy(view.proposal.founder, record.founder_system_id, 6U);
    member->csid = record.owner_csid;
    member->identity.incarnation = record.software_incarnation ^ (UINT64_C(1) << 63);
    CHECK(mscpd_quorum_owner(&view, &record, NULL, 0) == MSCPD_QOWNER_CURRENT);
    struct mscpd_cluster_member old = *member;
    ++member->identity.incarnation;
    CHECK(mscpd_quorum_owner(&view, &record, NULL, 0) == MSCPD_QOWNER_FOREIGN);
    CHECK(mscpd_quorum_owner(&view, &record, &old, 1) == MSCPD_QOWNER_REFRESH_PENDING);
    member->identity = old.identity;
    member->csid ^= UINT32_C(0x10000);
    CHECK(mscpd_quorum_owner(&view, &record, NULL, 0) == MSCPD_QOWNER_FOREIGN);
    CHECK(mscpd_quorum_owner(&view, &record, &old, 1) == MSCPD_QOWNER_REFRESH_PENDING);
    for (size_t i = 0; i < 6U; ++i) {
        record.founder_system_id[i] ^= 1U;
        CHECK(mscpd_quorum_owner(&view, &record, &old, 1) == MSCPD_QOWNER_FOREIGN);
        record.founder_system_id[i] ^= 1U;
    }
    for (unsigned int bit = 0; bit < 64U; ++bit) {
        record.formation_time ^= UINT64_C(1) << bit;
        CHECK(mscpd_quorum_owner(&view, &record, &old, 1) == MSCPD_QOWNER_FOREIGN);
        record.formation_time ^= UINT64_C(1) << bit;
    }
    record.owner_csid = UINT32_MAX;
    CHECK(mscpd_quorum_owner(&view, &record, &old, 1) == MSCPD_QOWNER_FOREIGN);
    record.ignore_owner = true;
    CHECK(mscpd_quorum_owner(&view, &record, NULL, 0) == MSCPD_QOWNER_STALE);
    view.phase = MSCPD_JOIN_PREPARED;
    CHECK(mscpd_quorum_owner(&view, &record, NULL, 0) == MSCPD_QOWNER_FOREIGN);
    return 0;
}

static int test_csid_allocation(void)
{
    struct mscpd_join view = {.phase = MSCPD_JOIN_REBUILD, .next_node = UINT16_MAX};
    uint32_t csid = 17U;
    uint16_t node = 8U;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_INVALID);
    CHECK(csid == 17U && node == 8U);
    memset(view.vector_received, 0xff, sizeof(view.vector_received));
    view.previous_sequence[1] = UINT16_MAX;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_OK);
    CHECK(csid == 1U && node == UINT16_MAX && view.next_csid == 0U);
    view.next_csid = 255U;
    view.previous_sequence[255] = 0x813fU;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_OK);
    CHECK(csid == UINT32_C(0x814000ff) && view.next_csid == 255U);
    view.members[255].csid = csid;
    view.members[1].csid = 1U;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_OK && csid == 0x10002U);
    view.next_csid = 256U;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_OK && csid == 0x10002U);
    for (uint32_t slot = 1U; slot < MSCPD_CLUSTER_SLOTS; ++slot) view.members[slot].csid = slot;
    CHECK(mscpd_join_assign_ids(&view, &csid, &node) == MSCPD_WIRE_NO_SPACE);
    CHECK(csid == 0x10002U && node == UINT16_MAX && view.next_csid == 256U);
    return 0;
}

static int test_transition_reservation(void)
{
    uint8_t request[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {0}, bytes[sizeof(request)];
    struct mscpd_span input = {request, sizeof(request)};
    struct mscpd_mut_span reply = {bytes, sizeof(bytes)};
    struct mscpd_cm_stream stream = {.sent = 11U, .received = 15U};
    struct mscpd_cm_transition current = {39U, MSCPD_CM_IDLE_PHASE, 2U};
    uint64_t expiry = 0U;
    request[4] = 0x4aU;
    request[8] = 1U;
    request[9] = MSCPD_CM_RESLOCK;
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 49U, 8U, &expiry, reply) == MSCPD_WIRE_OK);
    CHECK(expiry == 608U && bytes[0] == 12U && bytes[2] == 15U && bytes[4] == 0x4aU);
    CHECK(bytes[8] == 0x81U && bytes[9] == 18U && bytes[12] == 39U && bytes[16] == 0x10U
        && bytes[17] == 2U && bytes[18] == 1U && bytes[20] == 49U);
    /* A second valid request, even from the holder, may not extend the lease. */
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 50U, 607U, &expiry, reply) == MSCPD_WIRE_OK);
    CHECK(bytes[18] == 0U && bytes[20] == 50U && expiry == 608U);
    current.phase = 0x40U;
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 50U, 608U, &expiry, reply) == MSCPD_WIRE_OK);
    CHECK(bytes[16] == 0x40U && bytes[18] == 0U && expiry == 608U);
    current.phase = MSCPD_CM_IDLE_PHASE;
    struct mscpd_mut_span short_reply = {bytes, sizeof(bytes) - 1U};
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 50U, 608U, &expiry, short_reply) != MSCPD_WIRE_OK);
    CHECK(expiry == 608U);
    request[4] = 0U;
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 50U, 608U, &expiry, reply) != MSCPD_WIRE_OK);
    request[4] = 3U;
    CHECK(mscpd_cm_reserve_transition(&stream, input, &current, 50U, 608U, &expiry, reply) == MSCPD_WIRE_OK);
    CHECK(bytes[18] == 1U && expiry == 1208U);
    return 0;
}

static int test_outgoing_reservation(void)
{
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 1U], reply_bytes[sizeof(bytes)];
    const struct mscpd_mut_span out = {bytes + 1U, sizeof(bytes) - 1U};
    const struct mscpd_span sent = {out.data, out.size};
    const struct mscpd_mut_span response = {reply_bytes + 1U, sizeof(reply_bytes) - 1U};
    const struct mscpd_span reply = {response.data, response.size};
    struct mscpd_cm_transition current = {15U, MSCPD_CM_IDLE_PHASE, 3U};
    const struct mscpd_cm_stream stream = {.sent = UINT16_MAX, .received = 92U};
    struct mscpd_cm_reservation pending = {0};
    uint32_t highest = 15U;
    const uint32_t member = UINT32_C(0x10002), id = UINT32_C(0x60301022);
    enum mscpd_cm_reply_result result;
    uint64_t expiry = 0U;

    CHECK(mscpd_cm_request_join_reservation(&pending, member, id, &stream, &current,
        (struct mscpd_mut_span){out.data, out.size - 1U}) == MSCPD_WIRE_NO_SPACE);
    CHECK(!pending.response_id);
    CHECK(mscpd_cm_request_join_reservation(&pending, member, id, &stream, &current, out) == MSCPD_WIRE_OK);
    CHECK(pending.member_csid == member && pending.response_id == id);
    CHECK(mscpd_cm_request_join_reservation(&pending, member, id + 1U, &stream, &current, out) == MSCPD_WIRE_INVALID);
    CHECK(sent.data[0] == 1U && sent.data[2] == 92U && sent.data[8] == 1U && sent.data[9] == 18U);
    CHECK(sent.data[12] == 15U && sent.data[16] == 0x10U && sent.data[17] == 2U && !sent.data[18]);
    CHECK(mscpd_cm_reserve_transition(&stream, sent, &current, 20U, 8U, &expiry, response) == MSCPD_WIRE_OK);
    CHECK(reply.data[17] == 3U && reply.data[18] == 1U);
    CHECK(mscpd_cm_finish_reservation(&pending, member, (struct mscpd_span){reply.data, reply.size - 1U},
        &highest, &result) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_finish_reservation(&pending, member, sent, &highest, &result) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_finish_reservation(&pending, member + UINT32_C(0x10000), reply, &highest, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_STALE && pending.response_id == id && highest == 15U);
    /* A new attempt supersedes an earlier, canceled request to the same member. */
    pending = (struct mscpd_cm_reservation){0};
    CHECK(mscpd_cm_request_join_reservation(&pending, member, id + 1U, &stream, &current, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_finish_reservation(&pending, member, reply, &highest, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_STALE && pending.response_id == id + 1U && highest == 15U);
    /* The original grant is still live at the responder, so the retry is refused. */
    CHECK(mscpd_cm_reserve_transition(&stream, sent, &current, 20U, 9U, &expiry, response) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_finish_reservation(&pending, member, reply, &highest, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_DECLINED && !pending.response_id && highest == 15U);

    uint32_t cases[][3] = {{15U, 20U, 21U}, {20U, 15U, 21U}, {20U, 20U, 21U},
        {0U, UINT32_MAX, 1U}, {UINT32_MAX - 1U, 1U, 2U}, {UINT32_MAX, UINT32_MAX, 1U},
        {0U, UINT32_C(0x80000000), UINT32_C(0x80000001)}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        highest = cases[i][0];
        CHECK(mscpd_cm_request_join_reservation(&pending, member, id, &stream, &current, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cm_reserve_transition(&stream, sent, &current, cases[i][1], expiry, &expiry, response) == MSCPD_WIRE_OK);
        CHECK(mscpd_cm_finish_reservation(&pending, member, reply, &highest, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_GRANTED && !pending.response_id && highest == cases[i][2]);
        CHECK(mscpd_cm_finish_reservation(&pending, member, reply, &highest, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_STALE && highest == cases[i][2]);
    }
    return 0;
}

static int test_coordinator_lock_order(void)
{
    struct mscpd_join view = {0}, receiver = {0};
    struct mscpd_cm_lock_sequence locks = {0};
    struct mscpd_cm_stream stream = {0};
    struct mscpd_cluster_identity local = {{0x12U}, 9U}, a = {{0x7fU}, 1U}, b = {{0x80U}, 2U};
    const uint32_t first = UINT32_C(0x20007), second = UINT32_C(0x30004), self = UINT32_C(0x10003);
    view.local = local;
    view.members[3] = (struct mscpd_cluster_member){.identity = local, .csid = self};
    view.members[4] = (struct mscpd_cluster_member){.identity = a, .csid = second};
    uint8_t absent[MSCPD_CLUSTER_VECTOR_BYTES] = {0};
    CHECK(mscpd_cm_first_reserver(&view, absent) == self);
    view.members[7] = (struct mscpd_cluster_member){.identity = b, .csid = first};
    CHECK(mscpd_cm_first_reserver(&view, absent) == first);
    absent[0] = 0x80U;
    CHECK(mscpd_cm_first_reserver(&view, absent) == self);
    absent[0] |= 8U;
    CHECK(mscpd_cm_first_reserver(&view, absent) == second);
    absent[0] |= 16U;
    CHECK(mscpd_cm_first_reserver(&view, absent) == 0U);

    uint8_t bytes[132], answer[132];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)}, reply_out = {answer, sizeof(answer)};
    struct mscpd_span sent = {bytes, sizeof(bytes)}, reply = {answer, sizeof(answer)};
    const uint64_t stamp = UINT64_C(0x0102070d10203040);
    CHECK(mscpd_cm_begin_locks(&locks, &view, 19U, stamp) == MSCPD_WIRE_OK);
    CHECK(locks.count == 2U && locks.target[0] == first && locks.target[1] == second);
    CHECK(mscpd_cm_request_lock(&locks, second, 13U, &stream, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_request_lock(&locks, first, 13U, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_request_lock(&locks, first, 14U, &stream, out) == MSCPD_WIRE_INVALID);
    struct mscpd_cluster_header h;
    uint32_t highest = 18U;
    bool accepted;
    CHECK(mscpd_join_receive_lock(&receiver, &highest, true, &b, &local, sent, &accepted) == MSCPD_WIRE_OK);
    CHECK(accepted && receiver.timestamp == stamp && receiver.transaction == 19U);
    CHECK(mscpd_cluster_decode_header(sent, &h) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_join_response(&receiver, &stream, &h, accepted, reply_out) == MSCPD_WIRE_OK);
    enum mscpd_cm_reply_result result;
    CHECK(mscpd_cm_finish_lock(&locks, second, reply, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_STALE && !locks.granted && locks.pending_response == 13U);
    CHECK(mscpd_cm_finish_lock(&locks, first, reply, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_GRANTED && locks.granted == 1U && !locks.pending_response);
    CHECK(mscpd_cm_request_lock(&locks, second, 14U, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_finish_lock(&locks, first, reply, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_STALE && locks.pending_response == 14U);
    struct mscpd_cm_lock_sequence interrupted = locks;
    interrupted.canceling = true;
    CHECK(mscpd_cm_unlock(&interrupted, first, &stream, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cluster_decode_header(sent, &h) == MSCPD_WIRE_OK && h.response_id == 14U);
    CHECK(mscpd_cm_join_response(&receiver, &stream, &h, true, reply_out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_finish_lock(&interrupted, second, reply, &result) == MSCPD_WIRE_OK);
    CHECK(interrupted.canceling && interrupted.granted == 2U);
    CHECK(mscpd_cm_join_response(&receiver, &stream, &h, false, reply_out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_finish_lock(&locks, second, reply, &result) == MSCPD_WIRE_OK);
    CHECK(result == MSCPD_CM_REPLY_DECLINED && locks.canceling && locks.granted == 1U);
    CHECK(mscpd_cm_unlock(&locks, second, &stream, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_unlock(&locks, first, &stream, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_header(sent, &h) == MSCPD_WIRE_OK && !h.response && !h.response_id && h.function == 4U);
    CHECK(bytes[12] == 19U && bytes[16] == 0x50U && bytes[17] == 2U);
    ++locks.released;
    CHECK(mscpd_cm_unlock(&locks, first, &stream, out) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_coordinator_descriptions(void)
{
    const uint32_t self = 0x10002U, other = 0x20004U, joining = 0x30007U;
    struct mscpd_join selected = {0}, candidate = {.transaction = 21U, .phase = MSCPD_JOIN_COLLECTING};
    selected.local = (struct mscpd_cluster_identity){{0x12U}, 7U};
    selected.members[2] = (struct mscpd_cluster_member){.csid = self, .identity = selected.local, .node_id = 9U};
    selected.members[4] = (struct mscpd_cluster_member){.csid = other, .identity = {{0x15U}, 11U}, .node_id = 12U};
    selected.members[7] = (struct mscpd_cluster_member){
        .csid = joining, .identity = {{0x80U}, UINT64_C(0x1122334455667788)}, .node_id = 513U
    };
    memset(selected.vector_received, 0xff, sizeof(selected.vector_received));
    selected.vector_received[0] = 0xebU; /* Only slots 2 and 4 have already been committed. */
    selected.previous_sequence[7] = 2U;
    selected.previous_sequence[255] = 0x1234U;
    struct mscpd_cm_lock_sequence locks = {0};
    struct mscpd_cm_descriptions state = {0};
    CHECK(mscpd_cm_begin_locks(&locks, &selected, 21U, 99U) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_begin_descriptions(&state, &locks, &selected, joining) == MSCPD_WIRE_INVALID);
    locks.granted = locks.count;
    CHECK(mscpd_cm_begin_descriptions(&state, &locks, &selected, self) == MSCPD_WIRE_INVALID);
    selected.vector_received[0] &= 0x7fU;
    CHECK(mscpd_cm_begin_descriptions(&state, &locks, &selected, joining) == MSCPD_WIRE_INVALID);
    selected.vector_received[0] |= 0x80U;
    CHECK(mscpd_cm_begin_descriptions(&state, &locks, &selected, joining) == MSCPD_WIRE_OK);

    struct mscpd_cm_stream stream = {.sent = UINT16_MAX, .received = 17U};
    uint8_t bytes[132], answer[132];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)}, reply_out = {answer, sizeof(answer)};
    struct mscpd_span sent = {bytes, sizeof(bytes)}, reply = {answer, sizeof(answer)};
    struct mscpd_cluster_header request[5];
    const size_t subjects[5] = {2U, 4U, 7U, 7U, 7U};
    const uint32_t targets[5] = {joining, joining, joining, other, joining};
    enum mscpd_cm_reply_result result;
    struct mscpd_join_addition incumbent = {.coordinator = self, .staged = candidate};
    CHECK(mscpd_cm_describe(&state, &selected, &stream, 0U, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_describe(&state, &selected, &stream, 1U,
        (struct mscpd_mut_span){bytes, 131U}) == MSCPD_WIRE_NO_SPACE);
    for (size_t i = 0U; i < 5U; ++i) {
        CHECK(state.target == targets[i]);
        if (i == 1U) CHECK(mscpd_cm_describe(&state, &selected, &stream, 1U, out) == MSCPD_WIRE_INVALID);
        CHECK(mscpd_cm_describe(&state, &selected, &stream, (uint32_t)i + 1U, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_header(sent, &request[i]) == MSCPD_WIRE_OK);
        CHECK(request[i].sequence == 1U && request[i].acknowledged == 17U && request[i].function == 5U);
        const struct mscpd_cluster_identity *endpoint = &selected.members[subjects[i]].identity;
        if (targets[i] == joining) {
            CHECK(mscpd_join_description(&candidate, sent, endpoint) == MSCPD_WIRE_OK);
        } else {
            CHECK(mscpd_addition_description(&incumbent, self, endpoint, sent) == MSCPD_WIRE_OK);
        }
        if (i != 2U && i != 4U) continue;
        CHECK(!state.target && state.pending == (i == 2U ? 3U : 2U));
        CHECK(mscpd_cm_describe(&state, &selected, &stream, 6U, out) == MSCPD_WIRE_INVALID);
        struct mscpd_cm_descriptions failed = state;
        CHECK(mscpd_cm_join_response(&candidate, &stream, &request[i], false, reply_out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cm_description_reply(&failed, &selected, targets[i], reply, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_DECLINED && failed.phase == MSCPD_CM_DESC_REJECTED && !failed.target);
        for (size_t j = i + 1U; j > (i == 2U ? 0U : 3U);) {
            --j;
            CHECK(mscpd_cm_join_response(&candidate, &stream, &request[j], true, reply_out) == MSCPD_WIRE_OK);
            CHECK(mscpd_cm_description_reply(&state, &selected, self, reply, &result) == MSCPD_WIRE_OK);
            CHECK(result == MSCPD_CM_REPLY_STALE);
            CHECK(mscpd_cm_description_reply(&state, &selected, targets[j], reply, &result) == MSCPD_WIRE_OK);
            CHECK(result == MSCPD_CM_REPLY_GRANTED);
            CHECK(mscpd_cm_description_reply(&state, &selected, targets[j], reply, &result) == MSCPD_WIRE_OK);
            CHECK(result == MSCPD_CM_REPLY_STALE);
        }
    }
    CHECK(candidate.members[7].node_id == 513U && incumbent.staged.members[7].csid == joining);
    CHECK(state.phase == MSCPD_CM_DESC_VECTOR && state.target == joining && state.slot == 255U);
    CHECK(mscpd_cm_describe(&state, &selected, &stream, 8U, out) == MSCPD_WIRE_INVALID);
    size_t count = 0U;
    for (size_t n = MSCPD_CLUSTER_SLOTS; n > 0U; --n) {
        size_t slot = n - 1U;
        if (slot == 2U || slot == 4U) continue;
        CHECK(state.slot == slot && state.target == joining);
        CHECK(mscpd_cm_describe(&state, &selected, &stream, 0U, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_header(sent, &request[0]) == MSCPD_WIRE_OK);
        CHECK(!request[0].response_id && request[0].function == 6U);
        CHECK(mscpd_join_description(&candidate, sent, NULL) == MSCPD_WIRE_OK);
        ++count;
    }
    CHECK(count == 254U && state.phase == MSCPD_CM_DESC_COMPLETE && !state.target);
    CHECK(mscpd_cm_slots_complete(&candidate) && candidate.previous_sequence[255] == 0x1234U);
    CHECK(candidate.previous_sequence[7] == 2U && (candidate.vector_received[0] & 0x80U));
    CHECK(mscpd_cm_describe(&state, &selected, &stream, 0U, out) == MSCPD_WIRE_INVALID);

    selected.coordinator = selected.local;
    selected.phase = MSCPD_JOIN_COLLECTING;
    selected.transaction = locks.transaction;
    selected.proposal = (struct mscpd_cluster_join){
        .transaction = locks.transaction, .member_map = {0x94U}, .quorum = 2U,
        .membership_sequence = 50U, .rebuild_type = 3U, .next_csid = 8U, .next_node = 514U
    };
    candidate.local = selected.members[7].identity;
    candidate.coordinator = selected.local;
    struct mscpd_join previous = {
        .phase = MSCPD_JOIN_REBUILD, .transaction = 20U, .released_step = 12U,
        .local = selected.members[4].identity
    };
    previous.members[2] = selected.members[2];
    previous.members[4] = selected.members[4];
    incumbent.base_transaction = previous.transaction;
    incumbent.staged.members[2] = previous.members[2];
    incumbent.staged.members[4] = previous.members[4];
    incumbent.staged.local = previous.local;
    incumbent.staged.coordinator = selected.local;
    struct mscpd_cm_commit decision = {0};
    struct mscpd_cm_descriptions unfinished = state;
    unfinished.phase = MSCPD_CM_DESC_VECTOR;
    CHECK(mscpd_cm_begin_commit(&decision, &unfinished, &selected) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_begin_commit(&decision, &state, &selected) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_begin_commit(&decision, &state, &selected) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_commit_local(&decision, &locks, &selected) == MSCPD_WIRE_INVALID);
    for (size_t i = 0U; i < locks.count; ++i) {
        uint32_t target = locks.target[i];
        CHECK(mscpd_cm_propose(&decision, &locks, &selected, target, &stream,
            11U + (uint32_t)i, 123U + i, 9U, out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cluster_decode_header(sent, &request[i]) == MSCPD_WIRE_OK);
        if (target == joining) {
            CHECK(mscpd_join_prepare(&candidate, sent) == MSCPD_WIRE_OK);
            CHECK(candidate.proposal.current_time == 123U + i && candidate.proposal.time_differential == 9U);
        } else {
            CHECK(mscpd_addition_prepare(&incumbent, &previous, self, sent) == MSCPD_WIRE_OK);
        }
    }
    CHECK(decision.pending == 2U && !previous.members[7].csid);
    struct mscpd_cm_commit rejected = decision;
    CHECK(mscpd_cm_phase_two(&decision, &locks, locks.target[0], &stream, out) == MSCPD_WIRE_INVALID);
    for (size_t i = locks.count; i > 0U;) {
        --i;
        uint32_t target = locks.target[i];
        struct mscpd_join *receiver = target == joining ? &candidate : &incumbent.staged;
        CHECK(mscpd_cm_join_response(receiver, &stream, &request[i], i == 0U, reply_out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cm_proposal_reply(&rejected, &locks, target, reply, &result) == MSCPD_WIRE_OK);
        CHECK(result == (i == 0U ? MSCPD_CM_REPLY_GRANTED : MSCPD_CM_REPLY_DECLINED));
        CHECK(mscpd_cm_join_response(receiver, &stream, &request[i], true, reply_out) == MSCPD_WIRE_OK);
        CHECK(mscpd_cm_proposal_reply(&decision, &locks, self, reply, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_STALE);
        CHECK(mscpd_cm_proposal_reply(&decision, &locks, target, reply, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_GRANTED);
        CHECK(mscpd_cm_proposal_reply(&decision, &locks, target, reply, &result) == MSCPD_WIRE_OK);
        CHECK(result == MSCPD_CM_REPLY_STALE && decision.pending == i);
    }
    CHECK(rejected.declined && !rejected.pending);
    CHECK(mscpd_cm_phase_two(&rejected, &locks, locks.target[0], &stream, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cm_commit_local(&rejected, &locks, &selected) == MSCPD_WIRE_INVALID);
    for (size_t i = 0U; i < locks.count; ++i) {
        uint32_t target = locks.target[i];
        CHECK(mscpd_cm_commit_local(&decision, &locks, &selected) == MSCPD_WIRE_INVALID);
        CHECK(mscpd_cm_phase_two(&decision, &locks, target, &stream, out) == MSCPD_WIRE_OK);
        if (target == joining) CHECK(mscpd_join_phase_two(&candidate, sent) == MSCPD_WIRE_OK);
        else CHECK(mscpd_addition_commit(&incumbent, &previous, self, sent) == MSCPD_WIRE_OK);
        ++decision.notified;
    }
    CHECK(mscpd_cm_commit_local(&decision, &locks, &selected) == MSCPD_WIRE_OK);
    CHECK(mscpd_cm_commit_local(&decision, &locks, &selected) == MSCPD_WIRE_INVALID);
    CHECK(selected.membership_sequence == 51U && candidate.membership_sequence == 51U
        && previous.membership_sequence == 51U && previous.members[7].csid == joining);
    CHECK(selected.directory_sequence == 1U && selected.partial_sequence == 1U);
    CHECK(!mscpd_join_recovered(&selected) && !mscpd_join_recovered(&candidate) && !mscpd_join_recovered(&previous));
    return 0;
}

static int test_join_selection(void)
{
    struct mscpd_join view = {
        .phase = MSCPD_JOIN_REBUILD, .released_step = 12U, .transaction = 7U, .membership_sequence = 57U,
        .local = {{1U}, 12U}, .next_csid = 2U, .next_node = UINT16_MAX, .expected_votes = 3U,
        .disk_vote_limit = 1U, .directory_sequence = 8U, .partial_sequence = 9U,
        .proposal = {.formation_time = 23U, .founder = {7U}}, .figure_of_merit = 770U
    };
    view.members[2] = (struct mscpd_cluster_member){.identity = view.local, .csid = 0x10002U};
    view.members[5] = (struct mscpd_cluster_member){.identity = {{2U}, 13U}, .csid = 0x20005U};
    view.previous_sequence[3] = 4U;
    memset(view.vector_received, 0xff, sizeof(view.vector_received));
    struct mscpd_cluster_status local = {
        .node_votes = 1U, .expected_votes = 2U, .lock_directory_weight = 1U,
        .quorum_disk_votes = 3U, .quorum_disk_name = {2U, 'Q', 'D'}
    };
    struct mscpd_cluster_status remote = local, candidate = local;
    candidate.node_votes = 0U;
    candidate.lock_directory_weight = 0U;
    candidate.quorum_file_active = true;
    struct mscpd_join_selection selection = {
        .transaction = 8U, .timestamp = 123U, .quorate = true, .identity = {{3U}, 14U},
        .incumbent = {[2] = &local, [5] = &remote}, .candidate = &candidate,
        .enter = {.generation_valid = true, .formation_time = 23U, .generation = 42U, .founder = {7U}}
    };
    struct mscpd_join stage = {0};
    uint32_t csid;
    bool accepted;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(csid == 0x50003U && stage.members[3].node_id == UINT16_MAX && stage.members[3].quorum_file_active);
    CHECK(!view.members[3].csid && view.next_csid == 2U && !view.disk_votes);
    const struct mscpd_cluster_join *p = &stage.proposal;
    CHECK(p->member_map[0] == 0x2cU && p->next_csid == 4U && p->next_node == 0U);
    CHECK(p->flags == (MSCPD_CM_PROPOSE_GENERATION_VALID | MSCPD_CM_PROPOSE_DISK_VOTE));
    CHECK(p->quorum == 2U && p->quorum_disk_votes == 1U && p->expected_votes == 3U);
    CHECK(p->rebuild_type == 1U && p->membership_sequence == 57U && p->generation == 42U);
    CHECK(p->directory_sequence == 8U && p->partial_sequence == 9U && p->figure_of_merit == 770U);
    uint8_t bytes[132];
    struct mscpd_mut_span out = {bytes, sizeof(bytes)};
    CHECK(mscpd_cluster_encode_join(p, 1U, 0U, 11U, out) == MSCPD_WIRE_OK);
    CHECK(mscpd_join_prepare(&stage, (struct mscpd_span){bytes, sizeof(bytes)}) == MSCPD_WIRE_OK);
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_INVALID);

    stage = (struct mscpd_join){0};
    selection.enter.formation_time++;
    candidate.quorum_disk_name[2] = 'X';
    candidate.lock_directory_weight = 2U;
    candidate.expected_votes = 4U;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OK && !accepted);
    CHECK(stage.phase == MSCPD_JOIN_IDLE && view.membership_sequence == 57U);
    selection.quorate = false;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(!p->flags && p->quorum == 3U && p->expected_votes == 4U && p->rebuild_type == 3U);
    stage = (struct mscpd_join){0};
    local.quorum_file_noaccess = true;
    candidate.quorum_disk_name[2] = 'D';
    remote.quorum_disk_votes = 2U;
    selection.quorate = true;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(p->flags == MSCPD_CM_PROPOSE_DISK_VOTE && p->quorum_disk_votes == 2U);
    stage = (struct mscpd_join){0};
    candidate.quorum_file_active = false;
    local.lock_directory_weight = remote.lock_directory_weight = candidate.lock_directory_weight = 0U;
    candidate.node_votes = 4U;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OK && accepted);
    CHECK(!p->flags && p->quorum_disk_votes == 2U && p->expected_votes == 6U && p->quorum == 4U);
    CHECK(p->rebuild_type == 3U);
    stage = (struct mscpd_join){0};
    candidate.node_votes = UINT16_MAX;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_OVERFLOW);
    selection.incumbent[5] = NULL;
    CHECK(mscpd_join_select(&view, &selection, &stage, &csid, &accepted) == MSCPD_WIRE_INVALID);
    CHECK(stage.phase == MSCPD_JOIN_IDLE);
    return 0;
}

int main(void)
{
    CHECK(test_join_selection() == 0);
    CHECK(test_csid_allocation() == 0);
    CHECK(test_transition_reservation() == 0);
    CHECK(test_outgoing_reservation() == 0);
    CHECK(test_coordinator_lock_order() == 0);
    CHECK(test_coordinator_descriptions() == 0);
    CHECK(test_quorum_transition() == 0);
    CHECK(test_cwlnm_inactive_reply() == 0);
    CHECK(test_quorum_messages() == 0);
    CHECK(test_disk_owner() == 0);
    CHECK(test_partition_merit() == 0);
    CHECK(test_reconfig(2, false) == 0);
    CHECK(test_reconfig(3, false) == 0);
    CHECK(test_reconfig(4, false) == 0);
    CHECK(test_reconfig(3, true) == 0);
    CHECK(test_add_member() == 0);
    CHECK(test_admission() == 0);
    CHECK(test_replay() == 0);
    CHECK(test_directory() == 0);
    CHECK(test_directory_merge() == 0);
    CHECK(test_directory_remaster() == 0);
    CHECK(test_directory_store() == 0);
    CHECK(test_directory_routing() == 0);
    CHECK(test_initial_connect() == 0);
    struct mscpd_cluster_initial link = {.connected = true, .open_incarnation = 1001U};
    CHECK(!mscpd_cluster_incarnation_conflict(&link, 1001U));
    CHECK(!mscpd_cluster_incarnation_conflict(&link, 0U));
    CHECK(mscpd_cluster_incarnation_conflict(&link, 1002U));
    link.connected = false;
    CHECK(!mscpd_cluster_incarnation_conflict(&link, 1002U));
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
    node_description(p, &peer, UINT32_C(0x40000)); /* Slot zero has no member CSID. */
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
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_INVALID);
    /* An active path outside the proposal cannot vouch for the disk. */
    view.members[5].quorum_file_active = true;
    CHECK(mscpd_join_prepare(&view, msg) == MSCPD_WIRE_INVALID);
    struct mscpd_join with_disk = view;
    with_disk.members[6].quorum_file_active = true;
    p[26] = 3U; p[27] = 0U;
    CHECK(mscpd_join_prepare(&with_disk, msg) == MSCPD_WIRE_OK);
    CHECK(with_disk.disk_votes == 0U);
    p[9] = 10U; p[16] = 0x60U; p[4] = 0U;
    with_disk.proposal.rebuild_type = 3U;
    CHECK(mscpd_join_phase_two(&with_disk, msg) == MSCPD_WIRE_OK);
    CHECK(with_disk.disk_votes == 3U);
    p[9] = 9U; p[16] = 0x40U;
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
    p[12] = 9U; p[4] = 1U;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_INVALID);
    p[4] = 0U;
    view.proposal.rebuild_type = 2U;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_UNSUPPORTED);
    view.proposal.rebuild_type = 4U;
    view.proposal.rebuild_sequence = UINT16_MAX;
    struct mscpd_join full = view;
    CHECK(mscpd_join_phase_two(&full, msg) == MSCPD_WIRE_OK);
    CHECK(full.rebuild_sequence == 0U && full.directory_sequence == 0U && full.partial_sequence == 0U);
    view.proposal.rebuild_type = 3U;
    view.proposal.directory_sequence = 17U;
    view.proposal.partial_sequence = UINT16_MAX;
    CHECK(mscpd_join_phase_two(&view, msg) == MSCPD_WIRE_OK);
    CHECK(view.phase == MSCPD_JOIN_REBUILD);
    CHECK(view.rebuild_sequence == UINT16_MAX && view.directory_sequence == 18U && view.partial_sequence == 0U);
    CHECK(view.proposal.directory_sequence == 17U);
    CHECK(test_barriers(&view) == 0);
    puts("Cluster join staging and recovery barrier tests passed");
    return 0;
}
