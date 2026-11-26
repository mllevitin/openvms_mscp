/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Lab executable only: fault injection between the NISCA cache and AF_PACKET.
 * The production target does not link this file. MSCP replies are unchanged. */
#include "mscpd/net/packet.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/mscp.h"
#include "mscpd/wire/scs.h"
#include "storage_fault.h"
#include "receive_fault.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum mscpd_packet_status __real_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length);
enum mscpd_packet_status __wrap_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length);
enum mscpd_packet_status __real_mscpd_packet_receive(
    struct mscpd_packet *packet, uint8_t *buffer, size_t capacity,
    struct mscpd_packet_rx *result);
enum mscpd_packet_status __wrap_mscpd_packet_receive(
    struct mscpd_packet *packet, uint8_t *buffer, size_t capacity,
    struct mscpd_packet_rx *result);

static bool data_done;
static bool lp_done;
static bool isolation_reported;
static uint64_t isolated_tx;
static uint64_t isolated_rx;

static int parse_mac(const char *text, uint8_t result[6])
{
    unsigned int octets[6];
    char trailing;
    size_t index;

    if (text == NULL
        || sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x%c",
            &octets[0], &octets[1], &octets[2], &octets[3],
            &octets[4], &octets[5], &trailing) != 6) {
        return 0;
    }
    for (index = 0U; index < 6U; ++index) {
        if (octets[index] > 255U) {
            return 0;
        }
        result[index] = (uint8_t)octets[index];
    }
    return 1;
}

/* Returns 1 for an active marker, 0 when absent, and -1 for unsafe or invalid
 * configuration. */
static int isolation_state(uint8_t peer_mac[6])
{
    const char *arm_path = getenv("MSCPD_LAB_ARM_FILE");
    const char *mac_text = getenv("MSCPD_LAB_PEER_MAC");
    struct stat arm_info;

    if (arm_path == NULL || arm_path[0] != '/'
        || !parse_mac(mac_text, peer_mac)) {
        return -1;
    }
    if (lstat(arm_path, &arm_info) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    return S_ISREG(arm_info.st_mode) ? 1 : -1;
}

static void report_isolation(bool active)
{
    if (active && !isolation_reported) {
        isolation_reported = true;
        (void)fprintf(stderr, "lab_fault=isolate-peer phase=active pid=%ld\n",
            (long)getpid());
        (void)fflush(stderr);
    } else if (!active && isolation_reported) {
        isolation_reported = false;
        (void)fprintf(stderr,
            "lab_fault=isolate-peer phase=released pid=%ld dropped_tx=%" PRIu64
            " dropped_rx=%" PRIu64 "\n",
            (long)getpid(), isolated_tx, isolated_rx);
        (void)fflush(stderr);
    }
}

enum mscpd_packet_status __wrap_mscpd_packet_receive(
    struct mscpd_packet *packet,
    uint8_t *buffer,
    size_t capacity,
    struct mscpd_packet_rx *result)
{
    const char *mode = getenv("MSCPD_LAB_FAULT");
    size_t attempt;

    if (mode == NULL || strcmp(mode, "isolate-peer") != 0) {
        return __real_mscpd_packet_receive(packet, buffer, capacity, result);
    }
    for (attempt = 0U; attempt < 64U; ++attempt) {
        uint8_t peer_mac[6];
        enum mscpd_packet_status status = __real_mscpd_packet_receive(
            packet, buffer, capacity, result);
        int active;

        if (status != MSCPD_PACKET_OK) {
            return status;
        }
        active = isolation_state(peer_mac);
        if (active < 0) {
            return MSCPD_PACKET_BAD_CONFIG;
        }
        report_isolation(active != 0);
        if (active == 0 || result->length < 14U
            || memcmp(buffer + 6U, peer_mac, sizeof(peer_mac)) != 0) {
            return MSCPD_PACKET_OK;
        }
        ++isolated_rx;
    }
    return MSCPD_PACKET_AGAIN;
}

enum mscpd_packet_status __wrap_mscpd_packet_send(
    struct mscpd_packet *packet, const uint8_t *frame, size_t length)
{
    const char *mode = getenv("MSCPD_LAB_FAULT");
    struct mscpd_nisca_envelope envelope;
    struct mscpd_nisca_tr15 tr;
    struct mscpd_wire_error error;
    enum mscpd_packet_status status;
    bool final;
    bool stop_gtunt;
    bool write_end;

    if (mode == NULL || strcmp(mode, "none") == 0 || mscpd_lab_is_storage_fault(mode)
        || mscpd_lab_is_receive_fault(mode)) {
        return __real_mscpd_packet_send(packet, frame, length);
    }
    if (strcmp(mode, "isolate-peer") == 0) {
        uint8_t peer_mac[6];
        int active = isolation_state(peer_mac);

        if (active < 0) {
            return MSCPD_PACKET_BAD_CONFIG;
        }
        report_isolation(active != 0);
        if (active != 0 && length >= 14U
            && memcmp(frame, peer_mac, sizeof(peer_mac)) == 0) {
            ++isolated_tx;
            return MSCPD_PACKET_OK;
        }
        return __real_mscpd_packet_send(packet, frame, length);
    }
    stop_gtunt = strcmp(mode, "stop-on-gtunt-end") == 0;
    write_end = strcmp(mode, "drop-write-end") == 0
        || strcmp(mode, "crash-write-end") == 0;
    if (!stop_gtunt && !write_end && strcmp(mode, "drop-data-and-lp") != 0
        && strcmp(mode, "crash-data") != 0
        && strcmp(mode, "pause-data") != 0) {
        return MSCPD_PACKET_BAD_CONFIG;
    }
    if (stop_gtunt || write_end) {
        const char *arm_path = getenv("MSCPD_LAB_ARM_FILE");
        struct stat arm_info;
        if (arm_path == NULL || arm_path[0] != '/') {
            return MSCPD_PACKET_BAD_CONFIG;
        }
        if (lstat(arm_path, &arm_info) != 0) {
            return errno == ENOENT
                ? __real_mscpd_packet_send(packet, frame, length)
                : MSCPD_PACKET_BAD_CONFIG;
        }
        if (!S_ISREG(arm_info.st_mode)) { return MSCPD_PACKET_BAD_CONFIG; }
    }
    if (mscpd_nisca_decode_envelope((struct mscpd_span){frame, length},
            &envelope, &error) != MSCPD_WIRE_OK
        || envelope.body_kind != MSCPD_NISCA_BODY_TR
        || mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK
        || tr.ppc.size == 0U) {
        return __real_mscpd_packet_send(packet, frame, length);
    }
    if (stop_gtunt || write_end) {
        struct mscpd_scs_message scs;
        struct mscpd_mscp_message mscp;
        bool matches = tr.ppc.data[0] == MSCPD_PPC_SNT_SEQ
            && mscpd_scs_decode_message(
                (struct mscpd_span){tr.ppc.data + 1U, tr.ppc.size - 1U},
                &scs, &error) == MSCPD_WIRE_OK
            && scs.type == MSCPD_SCS_APPL_MSG
            && mscpd_mscp_decode(scs.body, &mscp, &error) == MSCPD_WIRE_OK
            && mscp.is_end
            && ((stop_gtunt && mscp.header.opcode == 0x03U)
                || (write_end && mscp.header.opcode == 0x22U
                    && mscp.header.modifier_status == 0U
                    && mscp.has_transfer && mscp.transfer.byte_count != 0U));
        if (write_end && matches && !data_done) {
            data_done = true;
            (void)fprintf(stderr, "lab_fault=%s pid=%ld sequence=%" PRIu32
                " cmd_ref=%" PRIu32 " bytes=%" PRIu32 " sent=0\n",
                mode, (long)getpid(), tr.message_sequence,
                mscp.header.command_reference, mscp.transfer.byte_count);
            (void)fflush(stderr);
            if (strcmp(mode, "crash-write-end") == 0) {
                /* Backend completed durably, but the end was not sent yet. */
                (void)raise(SIGKILL);
                return MSCPD_PACKET_SYSTEM_ERROR;
            }
            /* Drop only the first send; the cached retransmit remains real. */
            return MSCPD_PACKET_OK;
        }
        status = __real_mscpd_packet_send(packet, frame, length);
        if (stop_gtunt && matches && !data_done && status == MSCPD_PACKET_OK) {
            data_done = true;
            (void)fprintf(stderr, "lab_fault=stop-on-gtunt-end pid=%ld sequence=%" PRIu32
                "\n", (long)getpid(), tr.message_sequence);
            (void)fflush(stderr);
            (void)raise(SIGTERM);
        }
        return status;
    }
    if (tr.ppc.data[0] != MSCPD_PPC_SNT_DATWM
        && tr.ppc.data[0] != MSCPD_PPC_SNT_DATWM_LP) {
        return __real_mscpd_packet_send(packet, frame, length);
    }
    final = tr.ppc.data[0] == MSCPD_PPC_SNT_DATWM_LP;
    if (strcmp(mode, "drop-data-and-lp") == 0) {
        if ((final && lp_done) || (!final && data_done)) {
            return __real_mscpd_packet_send(packet, frame, length);
        }
        if (final) {
            lp_done = true;
        } else {
            data_done = true;
        }
        (void)fprintf(stderr, "lab_fault=drop sequence=%" PRIu32
            " ppc=%s bytes=%zu\n", tr.message_sequence,
            mscpd_ppc_opcode_name(tr.ppc.data[0]), length);
        /* The NISCA cache owns the frame; only the first send is dropped. */
        return MSCPD_PACKET_OK;
    }
    status = __real_mscpd_packet_send(packet, frame, length);
    if (!final && !data_done && status == MSCPD_PACKET_OK) {
        data_done = true;
        (void)fprintf(stderr, "lab_fault=%s pid=%ld sequence=%" PRIu32
            " sent_nonfinal=1\n", mode, (long)getpid(), tr.message_sequence);
        (void)fflush(stderr);
        /* Stop only this lab process, after real non-final data was sent. */
        (void)raise(strcmp(mode, "crash-data") == 0 ? SIGKILL : SIGSTOP);
    }
    return status;
}
