/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */
#include "mscpd/wire/cluster.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

int main(void)
{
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
    p[87]=3; p[90]=7; p[92]=8; p[95]=9; p[96]=2; p[98]=3; p[100]=4; p[102]=5;
    for (size_t size = 0; size < 114; ++size) {
        CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,size},&j) == MSCPD_WIRE_TRUNCATED);
    }
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_OK);
    CHECK(j.transaction == 0x54000076U && j.next_csid == 128 && j.quorum == 2);
    CHECK(j.quorum_disk_votes == 65535 && j.rebuild_type == 3 && j.flags == 2);
    CHECK(j.formation_time == UINT64_C(0x7600000000000089) && j.founder[0] == 6);
    CHECK(j.member_map[0] == 10 && j.member_map[31] == 1 && j.generation == 0x07000003U);
    CHECK(j.membership_sequence == 0x09000008U && j.expected_votes == 2);
    CHECK(j.rebuild_sequence == 3 && j.directory_sequence == 4 && j.partial_sequence == 5);
    p[8]=0x81;
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_UNSUPPORTED);
    p[8]=1; p[16]=0x60;
    CHECK(mscpd_cluster_decode_join((struct mscpd_span){p,114},&j) == MSCPD_WIRE_INVALID);
    puts("Cluster connect and join tests passed");
    return 0;
}
