/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_NET_PACKET_H
#define MSCPD_NET_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_PACKET_ADDRESS_SIZE 6U
#define MSCPD_PACKET_INTERFACE_MAX 64U
#define MSCPD_PACKET_ACTIVE_FRAME_MAX 1514U
#define MSCPD_PACKET_MAX_REMOTE_ADDRESSES 8U

enum mscpd_packet_mode {
    MSCPD_PACKET_OFFLINE = 0,
    MSCPD_PACKET_PASSIVE,
    MSCPD_PACKET_ACTIVE
};

enum mscpd_packet_status {
    MSCPD_PACKET_OK = 0,
    MSCPD_PACKET_AGAIN,
    MSCPD_PACKET_OWN_OUTGOING,
    MSCPD_PACKET_TRUNCATED,
    MSCPD_PACKET_DISABLED,
    MSCPD_PACKET_BAD_CONFIG,
    MSCPD_PACKET_SYSTEM_ERROR
};

struct mscpd_packet_config {
    enum mscpd_packet_mode mode;
    const char *interface_name;
    uint8_t multicast_address[MSCPD_PACKET_ADDRESS_SIZE];
    uint8_t allowed_remote_addresses[MSCPD_PACKET_MAX_REMOTE_ADDRESSES]
        [MSCPD_PACKET_ADDRESS_SIZE];
    size_t allowed_remote_count;
    /* Service mode starts without a static node list. The reactor may add an
     * address only after bounded NISCA discovery. */
    bool dynamic_remote_registration;
    uint32_t receive_buffer_bytes;
    bool active_identity_complete;
    bool active_confirmed;
};

struct mscpd_packet_rx {
    size_t length;
    unsigned int interface_index;
};

struct mscpd_packet_counters {
    uint64_t received;
    uint64_t delivered;
    uint64_t own_outgoing;
    uint64_t truncated;
    uint64_t rejected;
    uint64_t sent;
    uint64_t send_blocked;
    uint64_t system_errors;
};

struct mscpd_packet;

bool mscpd_packet_config_valid(const struct mscpd_packet_config *config);
enum mscpd_packet_status mscpd_packet_open(
    const struct mscpd_packet_config *config,
    struct mscpd_packet **result
);
void mscpd_packet_close(struct mscpd_packet *packet);
int mscpd_packet_fd(const struct mscpd_packet *packet);
/* True when frames already read from the kernel are waiting. BPF returns
 * several frames per read(), so poll() alone does not show them. */
bool mscpd_packet_pending(const struct mscpd_packet *packet);
bool mscpd_packet_local_address(
    const struct mscpd_packet *packet,
    uint8_t result[MSCPD_PACKET_ADDRESS_SIZE]
);
enum mscpd_packet_status mscpd_packet_receive(
    struct mscpd_packet *packet,
    uint8_t *buffer,
    size_t capacity,
    struct mscpd_packet_rx *result
);
/* AGAIN means no bytes were submitted. A short write is a system error. */
enum mscpd_packet_status mscpd_packet_send(
    struct mscpd_packet *packet,
    const uint8_t *frame,
    size_t length
);
enum mscpd_packet_status mscpd_packet_allow_remote(
    struct mscpd_packet *packet,
    const uint8_t address[MSCPD_PACKET_ADDRESS_SIZE]
);
/* Replace one entry in the bounded dynamic allow-set without consuming a slot. */
enum mscpd_packet_status mscpd_packet_rebind_remote(
    struct mscpd_packet *packet,
    const uint8_t previous[MSCPD_PACKET_ADDRESS_SIZE],
    const uint8_t replacement[MSCPD_PACKET_ADDRESS_SIZE]
);
void mscpd_packet_get_counters(
    const struct mscpd_packet *packet,
    struct mscpd_packet_counters *result
);
void mscpd_nisca_group_address(uint16_t group, uint8_t result[MSCPD_PACKET_ADDRESS_SIZE]);
bool mscpd_packet_type_is_outgoing(unsigned short packet_type);
const char *mscpd_packet_status_name(enum mscpd_packet_status status);

#endif
