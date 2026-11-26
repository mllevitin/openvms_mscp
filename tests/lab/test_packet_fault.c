/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Offline fault-shim test only; not evidence of VMS compatibility. */
#include "mscpd/net/packet.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum mscpd_packet_status __real_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length);
enum mscpd_packet_status __wrap_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length);
enum mscpd_packet_status __wrap_mscpd_packet_receive(
    struct mscpd_packet *packet, uint8_t *buffer, size_t capacity,
    struct mscpd_packet_rx *result);
enum mscpd_packet_status __real_mscpd_packet_receive(
    struct mscpd_packet *packet, uint8_t *buffer, size_t capacity,
    struct mscpd_packet_rx *result);
static unsigned int sent;
static unsigned int received;
static uint8_t receive_frames[2][14];
static size_t receive_count;
static size_t receive_index;

enum mscpd_packet_status __real_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length)
{
    (void)packet;
    (void)frame;
    (void)length;
    ++sent;
    return MSCPD_PACKET_OK;
}

enum mscpd_packet_status __real_mscpd_packet_receive(
    struct mscpd_packet *packet,
    uint8_t *buffer,
    size_t capacity,
    struct mscpd_packet_rx *result)
{
    (void)packet;
    if (buffer == NULL || result == NULL || capacity < 14U) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (receive_index == receive_count) {
        return MSCPD_PACKET_AGAIN;
    }
    memcpy(buffer, receive_frames[receive_index], 14U);
    ++receive_index;
    ++received;
    result->length = 14U;
    result->interface_index = 1U;
    return MSCPD_PACKET_OK;
}

static void require_at(bool condition, unsigned int line)
{
    if (!condition) {
        (void)fprintf(stderr, "lab_test_failed line=%u\n", line);
        _exit(10);
    }
}
#define require(condition) require_at((condition), __LINE__)

static void make_frame(uint8_t frame[56], uint8_t opcode)
{
    struct mscpd_nisca_envelope envelope = {0};
    struct mscpd_nisca_tr15 tr = {0};
    struct mscpd_wire_error error;

    envelope.pdu_length = 40U;
    envelope.dx.group = 42U;
    tr.flags = 0x4bU;
    tr.remote_channel_sequence = 123U;
    tr.message_sequence = 456U;
    tr.sequence_compat = 456U;
    tr.flags_extension = 1U;
    tr.ppc = (struct mscpd_span){&opcode, 1U};
    require(mscpd_nisca_encode_prefix(&envelope, 26U,
        (struct mscpd_mut_span){frame, 56U}, &error) == MSCPD_WIRE_OK);
    require(mscpd_nisca_encode_tr15(&tr,
        (struct mscpd_mut_span){frame + 30U, 26U}, &error) == MSCPD_WIRE_OK);
    frame[55] = opcode;
}

static void make_write_end(uint8_t frame[108], uint16_t status, uint32_t count)
{
    uint8_t body[36] = {0};
    uint8_t ppc[53] = {MSCPD_PPC_SNT_SEQ};
    struct mscpd_nisca_envelope envelope = {0};
    struct mscpd_nisca_tr15 tr = {0};
    struct mscpd_scs_message scs = {0};
    struct mscpd_wire_error error;
    body[0] = 123U;
    body[8] = 0xa2U;
    body[10] = (uint8_t)status;
    body[11] = (uint8_t)(status >> 8U);
    body[12] = (uint8_t)count;
    body[13] = (uint8_t)(count >> 8U);
    body[14] = (uint8_t)(count >> 16U);
    body[15] = (uint8_t)(count >> 24U);
    scs.length = 50U;
    scs.ppd_type = 4U;
    scs.type = MSCPD_SCS_APPL_MSG;
    scs.credit = 1U;
    scs.source_connection = 65538U;
    scs.destination_connection = 123U;
    require(mscpd_scs_encode_message(&scs, (struct mscpd_span){body, sizeof(body)},
        (struct mscpd_mut_span){ppc + 1U, sizeof(ppc) - 1U}, &error) == MSCPD_WIRE_OK);
    envelope.pdu_length = 92U;
    envelope.dx.group = 42U;
    tr.flags = 0x4bU;
    tr.message_sequence = 456U;
    tr.sequence_compat = 456U;
    tr.flags_extension = 1U;
    tr.ppc = (struct mscpd_span){ppc, sizeof(ppc)};
    require(mscpd_nisca_encode_prefix(&envelope, 78U,
        (struct mscpd_mut_span){frame, 108U}, &error) == MSCPD_WIRE_OK);
    require(mscpd_nisca_encode_tr15(&tr,
        (struct mscpd_mut_span){frame + 30U, 78U}, &error) == MSCPD_WIRE_OK);
    memcpy(frame + 55U, ppc, sizeof(ppc));
}

static void run_child(const char *mode)
{
    uint8_t frame[56];

    (void)alarm(5U);
    require(setenv("MSCPD_LAB_FAULT", mode, 1) == 0);
    make_frame(frame, MSCPD_PPC_SNT_DATWM);
    if (strcmp(mode, "drop-write-end") == 0 || strcmp(mode, "crash-write-end") == 0) {
        uint8_t end[108];
        const char *configured = getenv("MSCPD_LAB_ARM_FILE");
        char arm[256];
        require(configured != NULL && strlen(configured) < sizeof(arm));
        (void)snprintf(arm, sizeof(arm), "%s", configured);
        make_write_end(end, 0U, 512U);
        require(unsetenv("MSCPD_LAB_ARM_FILE") == 0);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_BAD_CONFIG);
        require(setenv("MSCPD_LAB_ARM_FILE", "relative", 1) == 0);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_BAD_CONFIG);
        require(setenv("MSCPD_LAB_ARM_FILE", "/tmp", 1) == 0);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_BAD_CONFIG);
        require(unlink(arm) == 0 && setenv("MSCPD_LAB_ARM_FILE", arm, 1) == 0);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_OK);
        require(sent == 1U); /* No marker means no injection. */
        require(symlink("/dev/null", arm) == 0);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_BAD_CONFIG);
        require(unlink(arm) == 0);
        {
            FILE *marker = fopen(arm, "wx");
            require(marker != NULL && fclose(marker) == 0);
        }
        make_write_end(end, 11U, 512U);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_OK);
        make_write_end(end, 0U, 0U);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_OK);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 4U); /* Errors, zero-count, and READ do not match. */
        make_write_end(end, 0U, 512U);
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_OK);
        require(sent == 4U); /* The first successful WRITE end is dropped. */
        require(__wrap_mscpd_packet_send(NULL, end, sizeof(end)) == MSCPD_PACKET_OK);
        require(sent == 5U); /* Retransmit sent; injection is one-shot. */
    } else if (strcmp(mode, "stop-on-gtunt-end") == 0) {
        uint8_t gtunt[124];
        uint8_t body[52] = {0};
        uint8_t ppc[69] = {MSCPD_PPC_SNT_SEQ};
        struct mscpd_nisca_envelope envelope = {0};
        struct mscpd_nisca_tr15 tr = {0};
        struct mscpd_scs_message scs = {0};
        struct mscpd_wire_error error;
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 1U); /* READ does not match a GTUNT end. */
        body[8] = 0x83U;
        scs.length = 66U;
        scs.ppd_type = 4U;
        scs.type = MSCPD_SCS_APPL_MSG;
        scs.credit = 1U;
        scs.source_connection = 65538U;
        scs.destination_connection = 123U;
        require(mscpd_scs_encode_message(&scs, (struct mscpd_span){body, sizeof(body)},
            (struct mscpd_mut_span){ppc + 1U, sizeof(ppc) - 1U}, &error) == MSCPD_WIRE_OK);
        envelope.pdu_length = 108U;
        envelope.dx.group = 42U;
        tr.flags = 0x4bU;
        tr.remote_channel_sequence = 123U;
        tr.message_sequence = 456U;
        tr.sequence_compat = 456U;
        tr.flags_extension = 1U;
        tr.ppc = (struct mscpd_span){ppc, sizeof(ppc)};
        require(mscpd_nisca_encode_prefix(&envelope, 94U,
            (struct mscpd_mut_span){gtunt, sizeof(gtunt)}, &error) == MSCPD_WIRE_OK);
        require(mscpd_nisca_encode_tr15(&tr,
            (struct mscpd_mut_span){gtunt + 30U, 94U}, &error) == MSCPD_WIRE_OK);
        memcpy(gtunt + 55U, ppc, sizeof(ppc));
        (void)__wrap_mscpd_packet_send(NULL, gtunt, sizeof(gtunt));
        _exit(11); /* Expect SIGTERM, not a return from the shim. */
    } else if (strcmp(mode, "invalid") == 0) {
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame))
            == MSCPD_PACKET_BAD_CONFIG && sent == 0U);
    } else if (strcmp(mode, "isolate-peer") == 0) {
        static const uint8_t isolated[6] = {0xaaU, 0U, 4U, 0U, 1U, 4U};
        static const uint8_t other[6] = {0xaaU, 0U, 4U, 0U, 13U, 4U};
        struct mscpd_packet_rx rx;
        uint8_t received_frame[14];
        const char *arm = getenv("MSCPD_LAB_ARM_FILE");

        require(arm != NULL);
        require(setenv("MSCPD_LAB_PEER_MAC", "aa:00:04:00:01:04", 1) == 0);
        memcpy(frame, isolated, sizeof(isolated));
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 0U);
        memcpy(frame, other, sizeof(other));
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 1U);

        memcpy(receive_frames[0] + 6U, isolated, sizeof(isolated));
        memcpy(receive_frames[1] + 6U, other, sizeof(other));
        receive_count = 2U;
        require(__wrap_mscpd_packet_receive(NULL, received_frame,
            sizeof(received_frame), &rx) == MSCPD_PACKET_OK);
        require(received == 2U && receive_index == 2U);
        require(memcmp(received_frame + 6U, other, sizeof(other)) == 0);

        require(unlink(arm) == 0);
        memcpy(frame, isolated, sizeof(isolated));
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 2U);
        memcpy(receive_frames[0] + 6U, isolated, sizeof(isolated));
        receive_index = 0U;
        receive_count = 1U;
        require(__wrap_mscpd_packet_receive(NULL, received_frame,
            sizeof(received_frame), &rx) == MSCPD_PACKET_OK);
        require(received == 3U && receive_index == 1U);
    } else if (strcmp(mode, "drop-data-and-lp") == 0) {
        /* Truncated input must not falsely match data. */
        require(__wrap_mscpd_packet_send(NULL, frame, 20U) == MSCPD_PACKET_OK);
        require(sent == 1U);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 1U);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 2U);
        make_frame(frame, MSCPD_PPC_SNT_DATWM_LP);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 2U);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 3U);
    } else {
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 1U);
        require(__wrap_mscpd_packet_send(NULL, frame, sizeof(frame)) == MSCPD_PACKET_OK);
        require(sent == 2U);
    }
    _exit(0);
}

int main(void)
{
    const char *modes[] = {"none", "invalid", "drop-data-and-lp", "crash-data",
        "pause-data", "stop-on-gtunt-end", "drop-write-end", "crash-write-end",
        "isolate-peer"};
    size_t index;

    for (index = 0U; index < sizeof(modes) / sizeof(modes[0]); ++index) {
        char arm_path[] = "/tmp/mscpd-stop-arm-XXXXXX";
        bool stop_gtunt = strcmp(modes[index], "stop-on-gtunt-end") == 0;
        bool armed = stop_gtunt || strstr(modes[index], "write-end") != NULL
            || strcmp(modes[index], "isolate-peer") == 0;
        pid_t child;
        int status;

        if (armed) {
            int fd = mkstemp(arm_path);
            if (fd < 0 || close(fd) != 0
                || setenv("MSCPD_LAB_ARM_FILE", arm_path, 1) != 0) {
                return EXIT_FAILURE;
            }
        }
        child = fork();

        if (child == 0) {
            run_child(modes[index]);
        }
        if (child < 0 || waitpid(child, &status, WUNTRACED) != child) {
            if (armed) { (void)unlink(arm_path); }
            return EXIT_FAILURE;
        }
        if (armed) { (void)unlink(arm_path); }
        if (stop_gtunt) {
            if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM) {
                (void)fprintf(stderr, "stop-on-gtunt-end child_status=%d\n", status);
                return EXIT_FAILURE;
            }
            continue;
        }
        if (strcmp(modes[index], "pause-data") == 0) {
            if (!WIFSTOPPED(status) || WSTOPSIG(status) != SIGSTOP
                || kill(child, SIGCONT) != 0 || waitpid(child, &status, 0) != child) {
                return EXIT_FAILURE;
            }
        }
        if (strcmp(modes[index], "crash-data") == 0
            || strcmp(modes[index], "crash-write-end") == 0) {
            if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
                return EXIT_FAILURE;
            }
        } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            return EXIT_FAILURE;
        }
    }
    (void)printf("lab fault scenarios=9 failures=0\n");
    return EXIT_SUCCESS;
}
