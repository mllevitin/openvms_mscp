/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/cluster.h"
#include "mscpd/wire/quorum_file.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

static int test_membership_enter(void)
{
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U] = {0};
    uint8_t *p = bytes + 1U;
    struct mscpd_span input = {p, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    struct mscpd_cluster_enter enter = {.generation = 0x13U};
    p[8] = 1U; p[9] = 2U; p[17] = 2U;
    p[20] = 1U; p[22] = 0x91; p[27] = 0x83;
    p[28] = 0xab; p[35] = 0x85;
    p[36] = 0x7d; p[39] = 0x81;
    for (size_t n = 0U; n < input.size; ++n) {
        CHECK(mscpd_cluster_decode_enter((struct mscpd_span){p, n}, &enter) == MSCPD_WIRE_TRUNCATED);
        CHECK(enter.generation == 0x13U);
    }
    CHECK(mscpd_cluster_decode_enter(input, &enter) == MSCPD_WIRE_OK && enter.generation_valid);
    CHECK(enter.formation_time == UINT64_C(0x85000000000000ab) && enter.generation == UINT32_C(0x8100007d));
    CHECK(!memcmp(enter.founder, p + 22U, 6U));
    p[20] = 2U;
    CHECK(mscpd_cluster_decode_enter(input, &enter) == MSCPD_WIRE_OK && !enter.generation_valid);
    CHECK(mscpd_cluster_decode_enter((struct mscpd_span){p, input.size + 1U}, &enter) == MSCPD_WIRE_INVALID);
    p[4] = 1U;
    CHECK(mscpd_cluster_decode_enter(input, &enter) == MSCPD_WIRE_INVALID);
    p[8] |= 0x80U;
    CHECK(mscpd_cluster_decode_enter(input, &enter) == MSCPD_WIRE_UNSUPPORTED);
    return 0;
}

static int test_reconfiguration(void)
{
    uint8_t storage[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U] = {0};
    uint8_t *p = storage + 1U;
    struct mscpd_span input = {p, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    struct mscpd_cluster_reconfig proposal;
    p[4] = 0x41; p[8] = 1; p[9] = 8; p[12] = 0xab; p[15] = 0xcd;
    p[16] = 0x40; p[17] = 3; p[22] = 2; p[24] = 3; p[28] = 0x11;
    p[55] = 5; p[86] = 0x80; p[87] = 0x43; p[90] = 0x65;
    p[91] = 0x09; p[92] = 0x01; p[96] = 0x24; p[97] = 0x01;
    for (size_t n = 0; n < input.size; ++n) {
        CHECK(mscpd_cluster_decode_reconfig((struct mscpd_span){p,n}, &proposal) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_cluster_decode_reconfig(input, &proposal) == MSCPD_WIRE_OK);
    CHECK(proposal.transaction == 0xcd0000ab && proposal.membership_sequence == 0x65000043);
    CHECK(proposal.expected_votes == 0x109 && proposal.next_node == 0x124 && proposal.quorum == 2);
    CHECK(proposal.rebuild_type == 3 && proposal.figure_of_merit == 0x11);
    CHECK(proposal.member_map[0] == 5 && proposal.member_map[31] == 0x80);
    p[17] = 2;
    CHECK(mscpd_cluster_decode_reconfig(input, &proposal) == MSCPD_WIRE_INVALID);
    p[9] = 15; p[16] = 0x30; p[17] = 3; p[20] = 7; p[51] = 0x40;
    struct mscpd_cluster_topology request, reply;
    CHECK(mscpd_cluster_decode_topology(input, &request) == MSCPD_WIRE_OK);
    CHECK(request.reachable[0] == 7 && request.reachable[31] == 0x40);
    const uint8_t reachable[MSCPD_CLUSTER_VECTOR_BYTES] = {[0] = 3, [31] = 0x40};
    for (size_t n = 0; n < input.size; ++n) {
        CHECK(mscpd_cluster_topology_reply(&request, reachable, 9, 8,
            (struct mscpd_mut_span){p,n}) == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(mscpd_cluster_topology_reply(&request, reachable, 9, 8,
        (struct mscpd_mut_span){p,input.size}) == MSCPD_WIRE_OK);
    CHECK(mscpd_cluster_decode_topology(input, &reply) == MSCPD_WIRE_OK);
    CHECK(reply.header.response && reply.header.sequence == 9 && reply.header.acknowledged == 8);
    CHECK(reply.header.response_id == request.header.response_id && reply.transaction == request.transaction);
    CHECK(memcmp(reply.reachable, reachable, sizeof(reachable)) == 0 && p[18] == 0 && p[55] == 0);
    CHECK(mscpd_cluster_topology_reply(&reply, reachable, 9, 8,
        (struct mscpd_mut_span){p,input.size}) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_p27_status(void)
{
    uint8_t bytes[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U] = {0};
    uint8_t *p = bytes + 1U;
    struct mscpd_cluster_status report = {0};
    struct mscpd_span input = {p, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    p[0] = 2U;
    p[8] = 1U;
    p[9] = 1U;
    p[12] = 0x21U;
    p[14] = 0xffU;
    p[16] = 0xffU;
    p[18] = 3U;
    p[20] = 0x23U;
    p[21] = 0x01U;
    p[22] = 2U;
    p[26] = 0x42U;
    p[27] = 0x01U;
    p[28] = 0xefU;
    p[35] = 0xabU;
    p[72] = 0x04U; p[73] = 0x03U; p[74] = 0x02U; p[75] = 0x01U;
    p[76] = 0x34U;
    p[77] = 0x12U;
    memcpy(p + 88U, "V7.3    ", 8U);
    for (size_t size = 0U; size < input.size; ++size) {
        CHECK(mscpd_cluster_decode_p27_status((struct mscpd_span){p, size}, &report) == MSCPD_WIRE_TRUNCATED);
        CHECK(!report.member && report.node_quorum == 0U);
    }
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK);
    CHECK(report.header.sequence == 2U && report.member && report.members == 3U);
    CHECK(report.node_quorum == 0x123U && report.node_votes == 2U && report.expected_votes == 0x1234U);
    CHECK(report.max_vc_timeout_seconds == UINT32_C(0x01020304));
    CHECK(report.lock_directory_weight == 0x142U && report.formation_time == UINT64_C(0xab000000000000ef));
    CHECK(memcmp(report.software_version, "V7.3    ", 8U) == 0);
    p[24] = 2U;
    p[25] = 1U;
    p[48] = 15U;
    memcpy(p + 49U, "ABCDEFGHIJKLMNO", 15U);
    for (unsigned int flags = 0; flags < 64U; ++flags) {
        p[12] = (uint8_t)flags;
        CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK);
        CHECK(report.quorum_disk_votes == 258U && !memcmp(report.quorum_disk_name, p + 48U, 16U));
        CHECK(report.member == ((flags & 1U) != 0U));
        CHECK(report.quorum_file_active == ((flags & 2U) != 0U));
        CHECK(report.shutting_down == ((flags & 4U) != 0U));
        CHECK(report.quorum_file_watcher == ((flags & 8U) != 0U));
        CHECK(report.quorum_file_noaccess == ((flags & 16U) != 0U));
        CHECK(report.dynamic_quorum == ((flags & 32U) != 0U));
    }
    for (unsigned int length = 16U; length <= UINT8_MAX; ++length) {
        p[48] = (uint8_t)length;
        CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_INVALID);
        CHECK(report.quorum_disk_name[0] == 15U);
    }
    p[48] = 0U;
    p[12] = 0x20U;
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_OK && !report.member);
    CHECK(mscpd_cluster_decode_p27_status((struct mscpd_span){p, input.size + 1U}, &report) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(mscpd_cluster_decode_p27_status(input, NULL) == MSCPD_WIRE_INVALID);
    p[8] = 0x81U;
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 1U;
    p[9] = 20U;
    CHECK(mscpd_cluster_decode_p27_status(input, &report) == MSCPD_WIRE_UNSUPPORTED);
    return 0;
}

static int test_csp(void)
{
    static const uint8_t expected[MSCPD_CLUSTER_P27_MESSAGE_SIZE] = {
        [0] = 4, 3, 6, 5, 0x44, 0x33, 0x22, 0x11, 0x86, [24] = 3
    };
    uint8_t space[sizeof(expected) + 2U];
    uint8_t *p = space + 1U;
    struct mscpd_span input = {p, sizeof(expected)};
    struct mscpd_mut_span output = {p, sizeof(expected)};
    struct mscpd_cluster_csp csp;
    memset(space, 0xa5, sizeof(space));
    memcpy(p + 4U, expected + 4U, 4U);
    p[8] = 6; p[9] = 0; p[26] = 10; p[27] = 0;
    p[28] = 0x88; p[29] = 0x04; p[30] = 0; p[31] = 0;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_OK);
    CHECK(csp.client == 10 && csp.server == 0 && csp.descriptor_size == 1160 && csp.result == 0);
    for (size_t size = 0; size < sizeof(expected); ++size) {
        CHECK(mscpd_cluster_decode_csp((struct mscpd_span){p, size}, &csp) == MSCPD_WIRE_TRUNCATED);
        CHECK(mscpd_cluster_no_csp(input, 0, 0, (struct mscpd_mut_span){p, size}) == MSCPD_WIRE_NO_SPACE);
    }
    CHECK(mscpd_cluster_no_csp(input, 0x0304, 0x0506, output) == MSCPD_WIRE_OK);
    CHECK(memcmp(p, expected, sizeof(expected)) == 0 && space[0] == 0xa5 && space[sizeof(space)-1U] == 0xa5);
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_OK && csp.result == MSCPD_CSP_NO_SERVER);
    CHECK(mscpd_cluster_no_csp(input, 0, 0, output) == MSCPD_WIRE_INVALID);
    p[24] = 5;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_OK && csp.result == 5);
    p[24] = 9;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_UNSUPPORTED);
    p[24] = 0;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 1;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_UNSUPPORTED);
    p[9] = 0; p[8] = 2;
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_UNSUPPORTED);
    p[8] = 6; memset(p + 4U, 0, 4U);
    CHECK(mscpd_cluster_decode_csp(input, &csp) == MSCPD_WIRE_INVALID);
    return 0;
}

static int test_quorum_file(void)
{
    uint8_t bytes[MSCPD_QUORUM_FILE_SIZE + 1U] = {0};
    uint8_t *p = bytes + 1U;
    const struct mscpd_span input = {p, MSCPD_QUORUM_FILE_SIZE};
    struct mscpd_quorum_record record = {.activity = 73U};
    memcpy(p, "QUORUM  FILE", 12U);
    p[12] = 2U;
    p[68] = 0x40; p[69] = 0x51; p[70] = 0x23; p[71] = 0x37;
    p[72] = 1U;
    for (size_t n = 0; n < input.size; ++n) {
        if (n != MSCPD_QUORUM_RECORD_SIZE)
            CHECK(mscpd_quorum_decode_record((struct mscpd_span){p,n}, &record) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(record.activity == 73U);
    CHECK(mscpd_quorum_decode_record(input, &record) == MSCPD_WIRE_OK);
    CHECK(record.ignore_owner && !record.activity && !record.owner_csid);
    /* Change paired bytes in different longwords to preserve an independently
     * specified checksum; use distinct bytes at both ends of each time. */
    p[72] = 0;
    for (size_t i = 16U; i < 68U; ++i) {
        p[i] = (uint8_t)i;
        p[68U + i % 4U] ^= (uint8_t)i;
    }
    p[14] = 1U; p[70] ^= 1U;
    p[512] = 0xef; p[515] = 0xa2;
    CHECK(mscpd_quorum_decode_record(input, &record) == MSCPD_WIRE_OK);
    CHECK(!record.ignore_owner && record.flags == 1U && record.activity == UINT32_C(0xa20000ef));
    CHECK(mscpd_quorum_decode_record((struct mscpd_span){p, MSCPD_QUORUM_RECORD_SIZE}, &record) == MSCPD_WIRE_OK);
    CHECK(!record.ignore_owner && record.flags == 1U && record.activity == UINT32_C(0xa20000ef));
    CHECK(record.formation_time == UINT64_C(0x1716151413121110) &&
        record.last_transition_time == UINT64_C(0x1f1e1d1c1b1a1918));
    CHECK(record.write_time == UINT64_C(0x2726252423222120) &&
        record.software_incarnation == UINT64_C(0x2f2e2d2c2b2a2928));
    CHECK(record.owner_csid == UINT32_C(0x33323130) && record.quorum == 0x3534U && record.votes == 0x3736U);
    CHECK(!memcmp(record.owner_system_id, p + 56U, 6U) && !memcmp(record.founder_system_id, p + 62U, 6U));
    struct mscpd_quorum_record expected = record;
    uint8_t updated[MSCPD_QUORUM_FILE_SIZE + 2U];
    memset(updated, 0x5a, sizeof(updated));
    struct mscpd_mut_span output = {updated + 1U, MSCPD_QUORUM_RECORD_SIZE};
    for (size_t size = 0; size < MSCPD_QUORUM_RECORD_SIZE; ++size) {
        CHECK(mscpd_quorum_build_owner(&expected, (struct mscpd_mut_span){output.data, size}) == MSCPD_WIRE_NO_SPACE);
    }
    for (size_t i = 0; i < sizeof(updated); ++i) CHECK(updated[i] == 0x5aU);
    expected.ignore_owner = true;
    CHECK(mscpd_quorum_build_owner(&expected, output) == MSCPD_WIRE_OK);
    CHECK(!memcmp(output.data, p, 73U));
    CHECK(output.data[512] == 0xf0 && !memcmp(output.data + 513U, p + 513U, 3U));
    CHECK(updated[0] == 0x5aU);
    for (size_t i = 73U; i < 512U; ++i) CHECK(output.data[i] == 0x5aU);
    for (size_t i = 517U; i < sizeof(updated); ++i) CHECK(updated[i] == 0x5aU);
    expected.activity = UINT32_MAX;
    expected.flags = 0U;
    CHECK(mscpd_quorum_build_owner(&expected, output) == MSCPD_WIRE_OK);
    CHECK(mscpd_quorum_decode_record((struct mscpd_span){output.data, output.size}, &expected) == MSCPD_WIRE_OK);
    CHECK(!expected.activity && !expected.flags && !expected.ignore_owner);
    for (size_t i = 0; i < 72U; ++i) {
        p[i] ^= 1U;
        CHECK(mscpd_quorum_decode_record(input, &record) == MSCPD_WIRE_INVALID);
        p[i] ^= 1U;
    }
    p[0] ^= 1U; p[68] ^= 1U;
    CHECK(mscpd_quorum_decode_record(input, &record) == MSCPD_WIRE_INVALID);
    p[0] ^= 1U; p[68] ^= 1U;
    p[12] = 3U; p[68] ^= 1U;
    CHECK(mscpd_quorum_decode_record(input, &record) == MSCPD_WIRE_UNSUPPORTED);
    CHECK(record.activity == UINT32_C(0xa20000ef));
    return 0;
}

int main(void)
{
    CHECK(test_quorum_file() == 0);
    CHECK(test_csp() == 0);
    uint8_t bytes[116] = {0};
    uint8_t *p = bytes + 1U;
    struct mscpd_cluster_connect c = {0};
    struct mscpd_cluster_join j;
    static const uint8_t example[16] = {1,27,1,7,0x21,0x43,0x65,0x87,
                                        0x34,0x12,1,8,0x45,0x67,6,0};
    memcpy(p, example, 16);
    CHECK(mscpd_cluster_decode_connect((struct mscpd_span){p,16}, &c) == MSCPD_WIRE_OK);
    CHECK(c.eco == 1 && c.version == 27 && c.kind == 1 && c.ack_limit == 7);
    CHECK(c.quorum == 0x4321 && c.votes == 0x8765 && c.members == 0x1234);
    CHECK(c.cluster_flags == 1 && c.connection_flags == 8 && c.last_received == 0x6745);
    CHECK(c.cluster_version == 6);
    memset(p, 0xee, 17);
    for (size_t size = 0; size < 16; ++size) {
        CHECK(mscpd_cluster_encode_connect(&c,(struct mscpd_mut_span){p,size}) == MSCPD_WIRE_NO_SPACE);
        CHECK(p[0] == 0xee);
        CHECK(mscpd_cluster_decode_connect((struct mscpd_span){p,size}, &c) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_cluster_encode_connect(&c,(struct mscpd_mut_span){p,17}) == MSCPD_WIRE_OK);
    CHECK(memcmp(p,example,16) == 0 && p[16] == 0xee);
    CHECK(mscpd_cluster_decode_connect((struct mscpd_span){p,17}, &c) == MSCPD_WIRE_INVALID);
    memset(p,0,114);
    p[8]=1; p[9]=9; p[12]=0x76; p[15]=0x54; p[16]=0x40; p[17]=2;
    p[20]=0x80; p[22]=2; p[24]=3; p[26]=0xff; p[27]=0xff;
    p[32]=0x89; p[39]=0x76; p[48]=2; p[49]=6; p[55]=10; p[86]=1;
    p[0]=0x90; p[1]=0x12; p[2]=0x8a; p[3]=0x65; p[4]=0x86; p[7]=0xaf;
    p[28]=0xa6; p[31]=0x81; p[40]=0x8b; p[47]=0xf2;
    p[104]=0x76; p[105]=0x98; p[106]=0x89; p[113]=0xff;
    p[87]=3; p[90]=7; p[92]=8; p[95]=9; p[96]=2; p[98]=3; p[100]=4; p[102]=5;
    for (size_t size = 0; size < 114; ++size) {
        CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,size},&j) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_OK);
    CHECK(j.transaction == 0x54000076U && j.next_csid == 128 && j.next_node == 0x9876U && j.quorum == 2);
    CHECK(j.quorum_disk_votes == 65535 && j.rebuild_type == 3 && j.flags == 2);
    CHECK(j.formation_time == UINT64_C(0x7600000000000089) && j.founder[0] == 6);
    CHECK(j.member_map[0] == 10 && j.member_map[31] == 1 && j.generation == 0x07000003U);
    CHECK(j.membership_sequence == 0x09000008U && j.expected_votes == 2);
    CHECK(j.rebuild_sequence == 3 && j.directory_sequence == 4 && j.partial_sequence == 5);
    CHECK(j.figure_of_merit == UINT32_C(0x810000a6) && j.current_time == UINT64_C(0xf20000000000008b));
    CHECK(j.time_differential == UINT64_C(0xff00000000000089));
    uint8_t encoded[MSCPD_CLUSTER_P27_MESSAGE_SIZE + 2U];
    memset(encoded, 0xee, sizeof(encoded));
    struct mscpd_mut_span out = {encoded + 1U, MSCPD_CLUSTER_P27_MESSAGE_SIZE};
    for (size_t n = 0U; n < out.size; ++n) {
        CHECK(mscpd_cluster_encode_join(&j, 0x1290U, 0x658aU, UINT32_C(0xaf000086),
            (struct mscpd_mut_span){out.data, n}) == MSCPD_WIRE_NO_SPACE);
        CHECK(encoded[1] == 0xee);
    }
    CHECK(mscpd_cluster_encode_join(&j, 1U, 0U, 0U, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cluster_encode_join(&j, 0U, 0U, 1U, out) == MSCPD_WIRE_INVALID);
    CHECK(mscpd_cluster_encode_join(&j, j.header.sequence, j.header.acknowledged, j.header.response_id, out) == MSCPD_WIRE_OK);
    CHECK(!memcmp(out.data, p, 114U));
    for (size_t n = 114U; n < out.size; ++n) CHECK(out.data[n] == 0U);
    CHECK(encoded[0] == 0xee && encoded[sizeof(encoded)-1U] == 0xee);
    p[8]=0x81;
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_UNSUPPORTED);
    p[8]=1; p[16]=0x60;
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_INVALID);
    CHECK(test_membership_enter() == 0);
    CHECK(test_reconfiguration() == 0);
    CHECK(test_p27_status() == 0);
    puts("Cluster connect, status and join tests passed");
    return 0;
}
