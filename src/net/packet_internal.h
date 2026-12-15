/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_PACKET_INTERNAL_H
#define MSCPD_PACKET_INTERNAL_H

#include "mscpd/net/packet.h"

#ifdef __NetBSD__
#include <sys/types.h>
#include <sys/socket.h>
#include <net/if.h>
#endif

struct mscpd_packet {
    int descriptor;
#ifdef __NetBSD__
    /* One BPF read() returns several frames; they are handed out one by one. */
    uint8_t *bpf_buffer;
    size_t bpf_size;
    size_t bpf_used;
    size_t bpf_offset;
    char interface_name[IFNAMSIZ];
#endif
    enum mscpd_packet_mode mode;
    unsigned int interface_index;
    uint8_t local_address[MSCPD_PACKET_ADDRESS_SIZE];
    uint8_t multicast_address[MSCPD_PACKET_ADDRESS_SIZE];
    uint8_t remote_addresses[MSCPD_PACKET_MAX_REMOTE_ADDRESSES]
        [MSCPD_PACKET_ADDRESS_SIZE];
    size_t remote_count;
    bool dynamic_remote_registration;
    struct mscpd_packet_counters counters;
};

#endif
