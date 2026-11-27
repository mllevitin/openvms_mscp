/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/net/packet.h"

#include "mscpd/wire/nisca.h"

#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/if.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#elif defined(__NetBSD__)
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/bpf.h>
#include <net/if.h>
#include <net/if_dl.h>
#else
#define IFNAMSIZ MSCPD_PACKET_INTERFACE_MAX
#endif

struct mscpd_packet {
    int descriptor;
#ifdef __NetBSD__
    /* One BPF read() returns several frames; they are handed out one by one. */
    uint8_t *bpf_buffer;
    size_t bpf_size;
    size_t bpf_used;
    size_t bpf_offset;
    bool multicast_joined;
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

static bool address_is_zero(const uint8_t address[MSCPD_PACKET_ADDRESS_SIZE])
{
    static const uint8_t zero[MSCPD_PACKET_ADDRESS_SIZE];
    return memcmp(address, zero, sizeof(zero)) == 0;
}

static size_t configured_remote_count(const struct mscpd_packet_config *config)
{
    return config->dynamic_remote_registration ? 0U
        : config->allowed_remote_count;
}

static bool remote_addresses_valid(const struct mscpd_packet_config *config)
{
    size_t count = configured_remote_count(config);
    size_t index;

    if (count == 0U || count > MSCPD_PACKET_MAX_REMOTE_ADDRESSES) {
        return false;
    }
    for (index = 0U; index < count; ++index) {
        const uint8_t *address = config->allowed_remote_addresses[index];
        size_t previous;

        if (address_is_zero(address)
            || (address[0] & UINT8_C(1)) != 0U) {
            return false;
        }
        for (previous = 0U; previous < index; ++previous) {
            if (memcmp(config->allowed_remote_addresses[previous], address,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
                return false;
            }
        }
    }
    return true;
}

static bool dynamic_remote_configuration_valid(
    const struct mscpd_packet_config *config
)
{
    return config->allowed_remote_count == 0U;
}

static bool destination_allowed(
    const struct mscpd_packet *packet,
    const uint8_t destination[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    size_t index;

    if (memcmp(destination, packet->multicast_address,
        MSCPD_PACKET_ADDRESS_SIZE) == 0) {
        return true;
    }
    for (index = 0U; index < packet->remote_count; ++index) {
        if (memcmp(destination, packet->remote_addresses[index],
            MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            return true;
        }
    }
    return false;
}

bool mscpd_packet_config_valid(const struct mscpd_packet_config *config)
{
    size_t length;

    if (config == NULL || config->mode > MSCPD_PACKET_ACTIVE) {
        return false;
    }
    if (config->mode == MSCPD_PACKET_OFFLINE) {
        return true;
    }
    if (config->interface_name == NULL) {
        return false;
    }
    length = strlen(config->interface_name);
    if (length == 0U || length >= IFNAMSIZ || length >= MSCPD_PACKET_INTERFACE_MAX) {
        return false;
    }
    if ((config->multicast_address[0] & UINT8_C(1)) == 0U
        || address_is_zero(config->multicast_address)) {
        return false;
    }
    if (config->receive_buffer_bytes < UINT32_C(65536)
        || config->receive_buffer_bytes > UINT32_C(8) * UINT32_C(1024) * UINT32_C(1024)) {
        return false;
    }
    if (config->mode == MSCPD_PACKET_ACTIVE
        && (!config->active_identity_complete || !config->active_confirmed
            || config->allowed_remote_count > MSCPD_PACKET_MAX_REMOTE_ADDRESSES
            || (config->dynamic_remote_registration
                ? !dynamic_remote_configuration_valid(config)
                : !remote_addresses_valid(config)))) {
        return false;
    }
    return true;
}

static enum mscpd_packet_status close_with_errno(
    struct mscpd_packet *packet,
    int saved_errno,
    enum mscpd_packet_status status
)
{
    mscpd_packet_close(packet);
    errno = saved_errno;
    return status;
}

void mscpd_nisca_group_address(uint16_t group, uint8_t result[MSCPD_PACKET_ADDRESS_SIZE])
{
    uint16_t high = (uint16_t)(UINT16_C(0x0100) + group);

    if (result == NULL) {
        return;
    }
    result[0] = 0xabU;
    result[1] = 0x00U;
    result[2] = 0x04U;
    result[3] = 0x01U;
    result[4] = (uint8_t)high;
    result[5] = (uint8_t)(high >> 8U);
}

bool mscpd_packet_type_is_outgoing(unsigned short packet_type)
{
#ifdef __linux__
    return packet_type == (unsigned short)PACKET_OUTGOING;
#else
    (void)packet_type;
    return false;
#endif
}

#ifdef __NetBSD__
static bool interface_link_address(
    const char *name,
    uint8_t result[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    struct ifaddrs *addresses;
    bool found = false;

    if (getifaddrs(&addresses) != 0) {
        return false;
    }
    for (struct ifaddrs *entry = addresses; entry != NULL; entry = entry->ifa_next) {
        const struct sockaddr_dl *link;

        if (entry->ifa_addr == NULL || entry->ifa_addr->sa_family != AF_LINK
            || strcmp(entry->ifa_name, name) != 0) {
            continue;
        }
        link = (const struct sockaddr_dl *)(const void *)entry->ifa_addr;
        if (link->sdl_alen == MSCPD_PACKET_ADDRESS_SIZE) {
            memcpy(result, CLLADDR(link), MSCPD_PACKET_ADDRESS_SIZE);
            found = true;
        }
        break;
    }
    freeifaddrs(addresses);
    return found;
}

static void multicast_request(struct ifreq *request, const struct mscpd_packet *packet)
{
    memset(request, 0, sizeof(*request));
    memcpy(request->ifr_name, packet->interface_name, sizeof(request->ifr_name));
    request->ifr_addr.sa_family = AF_UNSPEC;
    request->ifr_addr.sa_len = (uint8_t)sizeof(request->ifr_addr);
    memcpy(request->ifr_addr.sa_data, packet->multicast_address,
        MSCPD_PACKET_ADDRESS_SIZE);
}
#endif

enum mscpd_packet_status mscpd_packet_open(
    const struct mscpd_packet_config *config,
    struct mscpd_packet **result
)
{
    struct mscpd_packet *packet;

    if (result == NULL || !mscpd_packet_config_valid(config)) {
        errno = EINVAL;
        return MSCPD_PACKET_BAD_CONFIG;
    }
    *result = NULL;
    packet = calloc(1U, sizeof(*packet));
    if (packet == NULL) {
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    packet->descriptor = -1;
    packet->mode = config->mode;
    memcpy(packet->multicast_address, config->multicast_address,
        sizeof(packet->multicast_address));
    packet->remote_count = configured_remote_count(config);
    packet->dynamic_remote_registration = config->dynamic_remote_registration;
    for (size_t index = 0U; index < packet->remote_count; ++index) {
        memcpy(packet->remote_addresses[index],
            config->allowed_remote_addresses[index], MSCPD_PACKET_ADDRESS_SIZE);
    }
    if (config->mode == MSCPD_PACKET_OFFLINE) {
        *result = packet;
        return MSCPD_PACKET_OK;
    }
#ifdef __linux__
    {
        struct sockaddr_ll binding;
        struct packet_mreq membership;
        struct ifreq request;
        int receive_bytes;

        packet->descriptor = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC,
            (int)htons(MSCPD_NISCA_ETHERTYPE));
        if (packet->descriptor < 0) {
            free(packet);
            return MSCPD_PACKET_SYSTEM_ERROR;
        }
        memset(&request, 0, sizeof(request));
        memcpy(request.ifr_name, config->interface_name, strlen(config->interface_name) + 1U);
        if (ioctl(packet->descriptor, SIOCGIFINDEX, &request) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        if (request.ifr_ifindex <= 0) {
            return close_with_errno(packet, ENODEV, MSCPD_PACKET_SYSTEM_ERROR);
        }
        packet->interface_index = (unsigned int)request.ifr_ifindex;
        if (ioctl(packet->descriptor, SIOCGIFHWADDR, &request) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        memcpy(packet->local_address, request.ifr_hwaddr.sa_data,
            sizeof(packet->local_address));
        if (address_is_zero(packet->local_address)
            || (packet->local_address[0] & UINT8_C(1)) != 0U) {
            return close_with_errno(packet, EADDRNOTAVAIL, MSCPD_PACKET_BAD_CONFIG);
        }
        if (config->mode == MSCPD_PACKET_ACTIVE) {
            for (size_t index = 0U; index < packet->remote_count; ++index) {
                if (memcmp(packet->local_address, packet->remote_addresses[index],
                    sizeof(packet->local_address)) == 0) {
                    return close_with_errno(packet, EADDRNOTAVAIL,
                        MSCPD_PACKET_BAD_CONFIG);
                }
            }
        }
        memset(&binding, 0, sizeof(binding));
        binding.sll_family = AF_PACKET;
        binding.sll_protocol = htons(MSCPD_NISCA_ETHERTYPE);
        binding.sll_ifindex = (int)packet->interface_index;
        if (bind(packet->descriptor, (const struct sockaddr *)&binding, sizeof(binding)) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        memset(&membership, 0, sizeof(membership));
        membership.mr_ifindex = (int)packet->interface_index;
        membership.mr_type = PACKET_MR_MULTICAST;
        membership.mr_alen = MSCPD_PACKET_ADDRESS_SIZE;
        memcpy(membership.mr_address, packet->multicast_address,
            sizeof(packet->multicast_address));
        if (setsockopt(packet->descriptor, SOL_PACKET, PACKET_ADD_MEMBERSHIP,
            &membership, sizeof(membership)) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        if (config->receive_buffer_bytes > (uint32_t)INT_MAX) {
            return close_with_errno(packet, EINVAL, MSCPD_PACKET_BAD_CONFIG);
        }
        receive_bytes = (int)config->receive_buffer_bytes;
        if (setsockopt(packet->descriptor, SOL_SOCKET, SO_RCVBUF,
            &receive_bytes, sizeof(receive_bytes)) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
    }
#elif defined(__NetBSD__)
    {
        struct bpf_insn filter[] = {
            BPF_STMT(BPF_LD + BPF_H + BPF_ABS, 12),
            BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, MSCPD_NISCA_ETHERTYPE, 0, 1),
            BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
            BPF_STMT(BPF_RET + BPF_K, 0),
        };
        struct bpf_program program = {
            (u_int)(sizeof(filter) / sizeof(filter[0])), filter
        };
        struct ifreq request;
        u_int buffer_bytes = config->receive_buffer_bytes;
        u_int enable = 1U;
        u_int disable = 0U;
        int membership_socket;

        memcpy(packet->interface_name, config->interface_name,
            strlen(config->interface_name) + 1U);
        packet->interface_index = if_nametoindex(config->interface_name);
        if (packet->interface_index == 0U) {
            return close_with_errno(packet, ENODEV, MSCPD_PACKET_SYSTEM_ERROR);
        }
        if (!interface_link_address(config->interface_name, packet->local_address)
            || address_is_zero(packet->local_address)
            || (packet->local_address[0] & UINT8_C(1)) != 0U) {
            return close_with_errno(packet, EADDRNOTAVAIL, MSCPD_PACKET_BAD_CONFIG);
        }
        if (config->mode == MSCPD_PACKET_ACTIVE) {
            for (size_t index = 0U; index < packet->remote_count; ++index) {
                if (memcmp(packet->local_address, packet->remote_addresses[index],
                    sizeof(packet->local_address)) == 0) {
                    return close_with_errno(packet, EADDRNOTAVAIL,
                        MSCPD_PACKET_BAD_CONFIG);
                }
            }
        }
        packet->descriptor = open("/dev/bpf", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (packet->descriptor < 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        /* The buffer size must be set before the interface is attached. */
        if (ioctl(packet->descriptor, BIOCSBLEN, &buffer_bytes) != 0
            || ioctl(packet->descriptor, BIOCGBLEN, &buffer_bytes) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        packet->bpf_size = buffer_bytes;
        packet->bpf_buffer = malloc(packet->bpf_size);
        if (packet->bpf_buffer == NULL) {
            return close_with_errno(packet, ENOMEM, MSCPD_PACKET_SYSTEM_ERROR);
        }
        memset(&request, 0, sizeof(request));
        memcpy(request.ifr_name, config->interface_name,
            strlen(config->interface_name) + 1U);
        if (ioctl(packet->descriptor, BIOCSETIF, &request) != 0
            || ioctl(packet->descriptor, BIOCIMMEDIATE, &enable) != 0
            || ioctl(packet->descriptor, BIOCSHDRCMPLT, &enable) != 0
            || ioctl(packet->descriptor, BIOCSSEESENT, &disable) != 0
            || ioctl(packet->descriptor, BIOCSETF, &program) != 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        /* The interface multicast list is not tied to this socket, so
         * mscpd_packet_close() removes the address again. */
        membership_socket = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (membership_socket < 0) {
            return close_with_errno(packet, errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        multicast_request(&request, packet);
        if (ioctl(membership_socket, SIOCADDMULTI, &request) != 0) {
            int saved_errno = errno;

            (void)close(membership_socket);
            return close_with_errno(packet, saved_errno, MSCPD_PACKET_SYSTEM_ERROR);
        }
        (void)close(membership_socket);
        packet->multicast_joined = true;
    }
#else
    free(packet);
    return MSCPD_PACKET_SYSTEM_ERROR;
#endif
    *result = packet;
    return MSCPD_PACKET_OK;
}

void mscpd_packet_close(struct mscpd_packet *packet)
{
    if (packet == NULL) {
        return;
    }
#ifdef __NetBSD__
    if (packet->multicast_joined) {
        int membership_socket = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

        if (membership_socket >= 0) {
            struct ifreq request;

            multicast_request(&request, packet);
            (void)ioctl(membership_socket, SIOCDELMULTI, &request);
            (void)close(membership_socket);
        }
    }
    free(packet->bpf_buffer);
#endif
    if (packet->descriptor >= 0) {
        (void)close(packet->descriptor);
    }
    memset(packet, 0, sizeof(*packet));
    free(packet);
}

bool mscpd_packet_pending(const struct mscpd_packet *packet)
{
#ifdef __NetBSD__
    return packet != NULL && packet->bpf_offset < packet->bpf_used;
#else
    (void)packet;
    return false;
#endif
}

int mscpd_packet_fd(const struct mscpd_packet *packet)
{
    return packet == NULL ? -1 : packet->descriptor;
}

bool mscpd_packet_local_address(
    const struct mscpd_packet *packet,
    uint8_t result[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    if (packet == NULL || result == NULL || packet->descriptor < 0
        || address_is_zero(packet->local_address)) {
        return false;
    }
    memcpy(result, packet->local_address, MSCPD_PACKET_ADDRESS_SIZE);
    return true;
}

enum mscpd_packet_status mscpd_packet_allow_remote(
    struct mscpd_packet *packet,
    const uint8_t address[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    size_t index;

    if (packet == NULL || address == NULL
        || packet->mode != MSCPD_PACKET_ACTIVE
        || !packet->dynamic_remote_registration
        || address_is_zero(address) || (address[0] & UINT8_C(1)) != 0U
        || memcmp(address, packet->local_address,
            MSCPD_PACKET_ADDRESS_SIZE) == 0) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    for (index = 0U; index < packet->remote_count; ++index) {
        if (memcmp(packet->remote_addresses[index], address,
            MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            return MSCPD_PACKET_OK;
        }
    }
    if (packet->remote_count >= MSCPD_PACKET_MAX_REMOTE_ADDRESSES) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memcpy(packet->remote_addresses[packet->remote_count], address,
        MSCPD_PACKET_ADDRESS_SIZE);
    ++packet->remote_count;
    return MSCPD_PACKET_OK;
}

enum mscpd_packet_status mscpd_packet_rebind_remote(
    struct mscpd_packet *packet,
    const uint8_t previous[MSCPD_PACKET_ADDRESS_SIZE],
    const uint8_t replacement[MSCPD_PACKET_ADDRESS_SIZE]
)
{
    size_t previous_index = MSCPD_PACKET_MAX_REMOTE_ADDRESSES;
    size_t index;

    if (packet == NULL || previous == NULL || replacement == NULL
        || packet->mode != MSCPD_PACKET_ACTIVE
        || !packet->dynamic_remote_registration
        || address_is_zero(previous) || address_is_zero(replacement)
        || (replacement[0] & UINT8_C(1)) != 0U
        || memcmp(replacement, packet->local_address,
            MSCPD_PACKET_ADDRESS_SIZE) == 0) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    for (index = 0U; index < packet->remote_count; ++index) {
        if (memcmp(packet->remote_addresses[index], previous,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            previous_index = index;
        }
        if (memcmp(packet->remote_addresses[index], replacement,
                MSCPD_PACKET_ADDRESS_SIZE) == 0) {
            return index == previous_index
                ? MSCPD_PACKET_OK : MSCPD_PACKET_BAD_CONFIG;
        }
    }
    if (previous_index == MSCPD_PACKET_MAX_REMOTE_ADDRESSES) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memcpy(packet->remote_addresses[previous_index], replacement,
        MSCPD_PACKET_ADDRESS_SIZE);
    return MSCPD_PACKET_OK;
}

enum mscpd_packet_status mscpd_packet_receive(
    struct mscpd_packet *packet,
    uint8_t *buffer,
    size_t capacity,
    struct mscpd_packet_rx *result
)
{
#ifdef __linux__
    struct sockaddr_ll source;
    struct iovec vector;
    struct msghdr message;
    ssize_t received;

    if (packet == NULL || result == NULL || (buffer == NULL && capacity != 0U)
        || capacity == 0U || packet->mode == MSCPD_PACKET_OFFLINE
        || packet->descriptor < 0) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memset(&source, 0, sizeof(source));
    vector.iov_base = buffer;
    vector.iov_len = capacity;
    memset(&message, 0, sizeof(message));
    message.msg_name = &source;
    message.msg_namelen = sizeof(source);
    message.msg_iov = &vector;
    message.msg_iovlen = 1U;
    received = recvmsg(packet->descriptor, &message, MSG_TRUNC);
    if (received < 0) {
        if (errno == EAGAIN || errno == EINTR
#if EWOULDBLOCK != EAGAIN
            || errno == EWOULDBLOCK
#endif
        ) {
            return MSCPD_PACKET_AGAIN;
        }
        ++packet->counters.system_errors;
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    ++packet->counters.received;
    result->interface_index = (unsigned int)source.sll_ifindex;
    result->length = (size_t)received;
    if (source.sll_ifindex != (int)packet->interface_index
        || source.sll_protocol != htons(MSCPD_NISCA_ETHERTYPE)) {
        ++packet->counters.rejected;
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (mscpd_packet_type_is_outgoing(source.sll_pkttype)) {
        ++packet->counters.own_outgoing;
        return MSCPD_PACKET_OWN_OUTGOING;
    }
    if ((size_t)received > capacity || (message.msg_flags & MSG_TRUNC) != 0) {
        ++packet->counters.truncated;
        return MSCPD_PACKET_TRUNCATED;
    }
    ++packet->counters.delivered;
    return MSCPD_PACKET_OK;
#elif defined(__NetBSD__)
    struct bpf_hdr header;
    const uint8_t *frame;

    if (packet == NULL || result == NULL || (buffer == NULL && capacity != 0U)
        || capacity == 0U || packet->mode == MSCPD_PACKET_OFFLINE
        || packet->descriptor < 0) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (packet->bpf_offset >= packet->bpf_used) {
        ssize_t received = read(packet->descriptor, packet->bpf_buffer,
            packet->bpf_size);

        packet->bpf_used = 0U;
        packet->bpf_offset = 0U;
        if (received < 0) {
            if (errno == EAGAIN || errno == EINTR
#if EWOULDBLOCK != EAGAIN
                || errno == EWOULDBLOCK
#endif
            ) {
                return MSCPD_PACKET_AGAIN;
            }
            ++packet->counters.system_errors;
            return MSCPD_PACKET_SYSTEM_ERROR;
        }
        if (received == 0) {
            return MSCPD_PACKET_AGAIN;
        }
        packet->bpf_used = (size_t)received;
    }
    if (packet->bpf_used - packet->bpf_offset < sizeof(header)) {
        packet->bpf_offset = packet->bpf_used;
        ++packet->counters.system_errors;
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    memcpy(&header, packet->bpf_buffer + packet->bpf_offset, sizeof(header));
    if ((size_t)header.bh_hdrlen + header.bh_caplen
        > packet->bpf_used - packet->bpf_offset) {
        packet->bpf_offset = packet->bpf_used;
        ++packet->counters.system_errors;
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    frame = packet->bpf_buffer + packet->bpf_offset + header.bh_hdrlen;
    packet->bpf_offset += BPF_WORDALIGN((size_t)header.bh_hdrlen + header.bh_caplen);
    ++packet->counters.received;
    result->interface_index = packet->interface_index;
    result->length = header.bh_datalen;
    if (header.bh_caplen < MSCPD_ETHERNET_HEADER_SIZE
        || frame[12] != 0x60U || frame[13] != 0x07U) {
        ++packet->counters.rejected;
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (memcmp(frame + 6U, packet->local_address, MSCPD_PACKET_ADDRESS_SIZE) == 0) {
        ++packet->counters.own_outgoing;
        return MSCPD_PACKET_OWN_OUTGOING;
    }
    if (header.bh_caplen > capacity || header.bh_caplen != header.bh_datalen) {
        memcpy(buffer, frame, header.bh_caplen < capacity ? header.bh_caplen : capacity);
        ++packet->counters.truncated;
        return MSCPD_PACKET_TRUNCATED;
    }
    memcpy(buffer, frame, header.bh_caplen);
    ++packet->counters.delivered;
    return MSCPD_PACKET_OK;
#else
    (void)packet;
    (void)buffer;
    (void)capacity;
    (void)result;
    return MSCPD_PACKET_SYSTEM_ERROR;
#endif
}

enum mscpd_packet_status mscpd_packet_send(
    struct mscpd_packet *packet,
    const uint8_t *frame,
    size_t length
)
{
#ifdef __linux__
    struct sockaddr_ll destination;
    ssize_t sent;

    if (packet == NULL || (frame == NULL && length != 0U)) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (packet->mode != MSCPD_PACKET_ACTIVE) {
        ++packet->counters.send_blocked;
        return MSCPD_PACKET_DISABLED;
    }
    if (packet->descriptor < 0 || length < MSCPD_ETHERNET_HEADER_SIZE
        || length > MSCPD_PACKET_ACTIVE_FRAME_MAX
        || frame[12] != 0x60U || frame[13] != 0x07U
        || memcmp(frame + 6U, packet->local_address, MSCPD_PACKET_ADDRESS_SIZE) != 0
        || !destination_allowed(packet, frame)) {
        ++packet->counters.rejected;
        return MSCPD_PACKET_BAD_CONFIG;
    }
    memset(&destination, 0, sizeof(destination));
    destination.sll_family = AF_PACKET;
    destination.sll_protocol = htons(MSCPD_NISCA_ETHERTYPE);
    destination.sll_ifindex = (int)packet->interface_index;
    destination.sll_halen = MSCPD_PACKET_ADDRESS_SIZE;
    memcpy(destination.sll_addr, frame, MSCPD_PACKET_ADDRESS_SIZE);
    sent = sendto(packet->descriptor, frame, length, 0,
        (const struct sockaddr *)&destination, sizeof(destination));
    if (sent < 0 || (size_t)sent != length) {
        ++packet->counters.system_errors;
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    ++packet->counters.sent;
    return MSCPD_PACKET_OK;
#elif defined(__NetBSD__)
    ssize_t sent;

    if (packet == NULL || (frame == NULL && length != 0U)) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (packet->mode != MSCPD_PACKET_ACTIVE) {
        ++packet->counters.send_blocked;
        return MSCPD_PACKET_DISABLED;
    }
    if (packet->descriptor < 0 || length < MSCPD_ETHERNET_HEADER_SIZE
        || length > MSCPD_PACKET_ACTIVE_FRAME_MAX
        || frame[12] != 0x60U || frame[13] != 0x07U
        || memcmp(frame + 6U, packet->local_address, MSCPD_PACKET_ADDRESS_SIZE) != 0
        || !destination_allowed(packet, frame)) {
        ++packet->counters.rejected;
        return MSCPD_PACKET_BAD_CONFIG;
    }
    sent = write(packet->descriptor, frame, length);
    if (sent < 0 || (size_t)sent != length) {
        ++packet->counters.system_errors;
        return MSCPD_PACKET_SYSTEM_ERROR;
    }
    ++packet->counters.sent;
    return MSCPD_PACKET_OK;
#else
    (void)packet;
    (void)frame;
    (void)length;
    return MSCPD_PACKET_SYSTEM_ERROR;
#endif
}

void mscpd_packet_get_counters(
    const struct mscpd_packet *packet,
    struct mscpd_packet_counters *result
)
{
    if (packet != NULL && result != NULL) {
        *result = packet->counters;
    }
}

const char *mscpd_packet_status_name(enum mscpd_packet_status status)
{
    static const char *const names[] = {
        "OK", "AGAIN", "OWN_OUTGOING", "TRUNCATED", "DISABLED",
        "BAD_CONFIG", "SYSTEM_ERROR"
    };

    if ((unsigned int)status >= sizeof(names) / sizeof(names[0])) {
        return "UNKNOWN";
    }
    return names[status];
}
