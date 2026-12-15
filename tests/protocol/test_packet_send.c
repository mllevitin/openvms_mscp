/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include "../../src/net/packet_internal.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

static int errors[2];
static unsigned int attempts;
static bool short_send;

#ifdef __linux__
ssize_t __wrap_sendto(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
ssize_t __wrap_sendto(int fd, const void *buf, size_t length, int flags,
    const struct sockaddr *address, socklen_t address_length)
{
    CHECK(flags == 0 && address != NULL && address_length > 0U);
#else
ssize_t __wrap_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *buf, size_t length)
{
#endif
    CHECK(fd == 42 && buf != NULL && attempts < 2U);
    int error = errors[attempts++];
    if (error != 0) {
        errno = error;
        return -1;
    }
    return (ssize_t)length - (short_send ? 1 : 0);
}

static enum mscpd_packet_status run_send(struct mscpd_packet *packet, int first, int second)
{
    const uint8_t frame[60] = {0x02, 0, 0, 0, 0, 2, 0x02, 0, 0, 0, 0, 1, 0x60, 0x07};
    attempts = 0U;
    errors[0] = first;
    errors[1] = second;
    return mscpd_packet_send(packet, frame, sizeof(frame));
}

int main(void)
{
    struct mscpd_packet packet = {
        .descriptor = 42, .mode = MSCPD_PACKET_ACTIVE, .interface_index = 1,
        .local_address = {2, 0, 0, 0, 0, 1}, .remote_count = 1,
        .remote_addresses = {{2, 0, 0, 0, 0, 2}}
    };
    CHECK(run_send(&packet, EINTR, 0) == MSCPD_PACKET_OK && attempts == 2U);
    CHECK(run_send(&packet, EINTR, EINTR) == MSCPD_PACKET_AGAIN && attempts == 2U);
    CHECK(run_send(&packet, EINTR, EAGAIN) == MSCPD_PACKET_AGAIN && attempts == 2U);
    CHECK(run_send(&packet, EAGAIN, 0) == MSCPD_PACKET_AGAIN && attempts == 1U);
    CHECK(run_send(&packet, EWOULDBLOCK, 0) == MSCPD_PACKET_AGAIN && attempts == 1U);
    CHECK(run_send(&packet, EIO, 0) == MSCPD_PACKET_SYSTEM_ERROR && attempts == 1U);
    short_send = true;
    CHECK(run_send(&packet, 0, 0) == MSCPD_PACKET_SYSTEM_ERROR && attempts == 1U);
    CHECK(packet.counters.sent == 1U && packet.counters.send_blocked == 4U
        && packet.counters.system_errors == 2U);
    return 0;
}
