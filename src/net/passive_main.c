/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/net/packet.h"

#include "mscpd/wire/nisca.h"

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PASSIVE_FRAME_BYTES 2048U

static void usage(const char *program)
{
    (void)fprintf(stderr,
        "Usage: %s --interface IFACE --group 1..65279 "
        "[--duration-ms 1..300000] [--max-frames 1..100000]\n",
        program);
}

static bool parse_u32(const char *text, uint32_t minimum, uint32_t maximum, uint32_t *result)
{
    char *end = NULL;
    unsigned long value;

    errno = 0;
    value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0'
        || value < minimum || value > maximum) {
        return false;
    }
    *result = (uint32_t)value;
    return true;
}

static bool monotonic_ms(uint64_t *result)
{
    struct timespec value;
    uint64_t seconds;
    uint64_t milliseconds;
    uint64_t sample;

    if (result == NULL || clock_gettime(CLOCK_MONOTONIC, &value) != 0
        || value.tv_sec < 0 || value.tv_nsec < 0
        || value.tv_nsec >= 1000000000L) {
        return false;
    }
    seconds = (uint64_t)value.tv_sec;
    milliseconds = (uint64_t)value.tv_nsec / UINT64_C(1000000);
    if (seconds > (UINT64_MAX - milliseconds) / UINT64_C(1000)) {
        return false;
    }
    sample = seconds * UINT64_C(1000) + milliseconds;
    if (sample < *result) {
        return false;
    }
    *result = sample;
    return true;
}

static void print_address(const uint8_t address[6])
{
    (void)printf("%02x:%02x:%02x:%02x:%02x:%02x",
        (unsigned int)address[0], (unsigned int)address[1],
        (unsigned int)address[2], (unsigned int)address[3],
        (unsigned int)address[4], (unsigned int)address[5]);
}

static void log_frame(uint64_t now_ms, uint64_t number, struct mscpd_span frame)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_wire_error error;

    if (mscpd_nisca_decode_envelope(frame, &envelope, &error) != MSCPD_WIRE_OK) {
        (void)printf("time_ms=%" PRIu64 " layer=nisca frame=%" PRIu64
            " action=drop category=decode offset=%zu length=%zu\n",
            now_ms, number, error.offset, frame.size);
        return;
    }
    (void)printf("time_ms=%" PRIu64 " layer=nisca frame=%" PRIu64 " peer=",
        now_ms, number);
    print_address(envelope.source_mac);
    (void)printf(" destination=");
    print_address(envelope.destination_mac);
    (void)printf(" group=%u length=%zu ", (unsigned int)envelope.dx.group, frame.size);
    if (envelope.body_kind == MSCPD_NISCA_BODY_CC) {
        struct mscpd_nisca_cc15 cc;

        if (mscpd_nisca_decode_cc15(envelope.body, &cc, &error) != MSCPD_WIRE_OK) {
            (void)printf("kind=cc action=drop category=decode offset=%zu\n", error.offset);
            return;
        }
        (void)printf("kind=cc type=%s version=%u.%u channel=%u action=observe\n",
            mscpd_cc_type_name(cc.type), (unsigned int)cc.major,
            (unsigned int)cc.minor, (unsigned int)cc.channel_sequence);
    } else {
        struct mscpd_nisca_tr15 tr;

        if (mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK) {
            (void)printf("kind=tr action=drop category=decode offset=%zu\n", error.offset);
            return;
        }
        (void)printf("kind=tr flags=0x%02x channel=%u ack=%" PRIu32
            " sequence=%" PRIu32 " ppc_bytes=%zu action=observe\n",
            (unsigned int)tr.flags, (unsigned int)tr.remote_channel_sequence,
            tr.ack_sequence, tr.message_sequence, tr.ppc.size);
    }
}

int main(int argc, char **argv)
{
    const char *interface_name = NULL;
    uint32_t group_value = 0U;
    uint32_t duration_ms = 10000U;
    uint32_t maximum_frames = 10000U;
    uint64_t start_ms = 0U;
    uint64_t now_ms = 0U;
    uint64_t accepted = 0U;
    uint64_t wrong_group = 0U;
    bool failed = false;
    struct mscpd_packet_config config;
    struct mscpd_packet *packet = NULL;
    struct mscpd_packet_counters counters;
    uint8_t frame_bytes[PASSIVE_FRAME_BYTES];
    int index;

    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--interface") == 0 && index + 1 < argc) {
            interface_name = argv[++index];
        } else if (strcmp(argv[index], "--group") == 0 && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, UINT32_C(0xfeff), &group_value)) {
                usage(argv[0]);
                return EXIT_FAILURE;
            }
        } else if (strcmp(argv[index], "--duration-ms") == 0 && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, 300000U, &duration_ms)) {
                usage(argv[0]);
                return EXIT_FAILURE;
            }
        } else if (strcmp(argv[index], "--max-frames") == 0 && index + 1 < argc) {
            if (!parse_u32(argv[++index], 1U, 100000U, &maximum_frames)) {
                usage(argv[0]);
                return EXIT_FAILURE;
            }
        } else {
            usage(argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (interface_name == NULL || group_value == 0U) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    memset(&config, 0, sizeof(config));
    config.mode = MSCPD_PACKET_PASSIVE;
    config.interface_name = interface_name;
    config.receive_buffer_bytes = UINT32_C(1024) * UINT32_C(1024);
    mscpd_nisca_group_address((uint16_t)group_value, config.multicast_address);
    if (mscpd_packet_open(&config, &packet) != MSCPD_PACKET_OK) {
        (void)fprintf(stderr, "Failed to open a passive AF_PACKET socket on %s: %s\n",
            interface_name, strerror(errno));
        return EXIT_FAILURE;
    }
    if (!monotonic_ms(&start_ms)) {
        mscpd_packet_close(packet);
        return EXIT_FAILURE;
    }
    now_ms = start_ms;
    (void)printf("time_ms=%" PRIu64 " layer=packet mode=passive interface=%s"
        " group=%" PRIu32 " action=start transmit=disabled\n",
        start_ms, interface_name, group_value);
    while (!failed && now_ms - start_ms < duration_ms && accepted < maximum_frames) {
        struct pollfd descriptor;
        uint64_t remaining = duration_ms - (now_ms - start_ms);
        int timeout = remaining > 250U ? 250 : (int)remaining;
        int ready;

        descriptor.fd = mscpd_packet_fd(packet);
        descriptor.events = POLLIN;
        descriptor.revents = 0;
        ready = poll(&descriptor, 1U, timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                if (!monotonic_ms(&now_ms)) {
                    break;
                }
                continue;
            }
            failed = true;
            break;
        }
        if (ready > 0 && (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            failed = true;
        }
        if (ready > 0 && (descriptor.revents & POLLIN) != 0) {
            for (;;) {
                struct mscpd_packet_rx rx;
                enum mscpd_packet_status status = mscpd_packet_receive(
                    packet, frame_bytes, sizeof(frame_bytes), &rx);

                if (status == MSCPD_PACKET_AGAIN) {
                    break;
                }
                if (status == MSCPD_PACKET_OK) {
                    struct mscpd_nisca_envelope envelope;
                    struct mscpd_wire_error error;

                    if (mscpd_nisca_decode_envelope(
                        (struct mscpd_span){frame_bytes, rx.length}, &envelope, &error
                    ) == MSCPD_WIRE_OK && envelope.dx.group == (uint16_t)group_value) {
                        ++accepted;
                        if (!monotonic_ms(&now_ms)) {
                            break;
                        }
                        log_frame(now_ms, accepted,
                            (struct mscpd_span){frame_bytes, rx.length});
                    } else {
                        ++wrong_group;
                    }
                } else if (status != MSCPD_PACKET_OWN_OUTGOING
                    && status != MSCPD_PACKET_TRUNCATED) {
                    (void)fprintf(stderr, "receive status=%s\n",
                        mscpd_packet_status_name(status));
                    failed = true;
                    break;
                }
            }
        }
        if (!monotonic_ms(&now_ms)) {
            break;
        }
    }
    memset(&counters, 0, sizeof(counters));
    mscpd_packet_get_counters(packet, &counters);
    (void)printf("time_ms=%" PRIu64 " layer=packet mode=passive action=stop"
        " accepted=%" PRIu64 " wrong_group=%" PRIu64
        " received=%" PRIu64 " own_outgoing=%" PRIu64
        " truncated=%" PRIu64 " sent=%" PRIu64 " send_blocked=%" PRIu64 "\n",
        now_ms, accepted, wrong_group, counters.received, counters.own_outgoing,
        counters.truncated, counters.sent, counters.send_blocked);
    mscpd_packet_close(packet);
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
