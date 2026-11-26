/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* Lab only: stop before sending REQUEST_DATA or after a real non-final
 * receive. Production transfer and storage are not replaced. */
#include "mscpd/transfer/engine.h"
#include "mscpd/wire/nisca.h"
#include "receive_fault.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

enum mscpd_transfer_status __real_mscpd_transfer_start_receive(
    struct mscpd_transfer_engine *, uint32_t, uint32_t, uint32_t,
    struct mscpd_transfer_buffer_handle, uint32_t, uint32_t, uint32_t,
    uint32_t, uint8_t, uint64_t, struct mscpd_transfer_handle *,
    struct mscpd_transfer_packet *);
enum mscpd_transfer_status __wrap_mscpd_transfer_start_receive(
    struct mscpd_transfer_engine *, uint32_t, uint32_t, uint32_t,
    struct mscpd_transfer_buffer_handle, uint32_t, uint32_t, uint32_t,
    uint32_t, uint8_t, uint64_t, struct mscpd_transfer_handle *,
    struct mscpd_transfer_packet *);
enum mscpd_transfer_status __real_mscpd_transfer_receive_segment(
    struct mscpd_transfer_engine *, uint32_t, uint8_t, struct mscpd_span,
    uint64_t, bool *, struct mscpd_transfer_completion *);
enum mscpd_transfer_status __wrap_mscpd_transfer_receive_segment(
    struct mscpd_transfer_engine *, uint32_t, uint8_t, struct mscpd_span,
    uint64_t, bool *, struct mscpd_transfer_completion *);

static int armed(void)
{
    const char *path = getenv("MSCPD_LAB_ARM_FILE");
    struct stat info;
    if (path == NULL || path[0] != '/') { return -1; }
    if (lstat(path, &info) != 0) { return errno == ENOENT ? 0 : -1; }
    return S_ISREG(info.st_mode) ? 1 : -1;
}

enum mscpd_transfer_status __wrap_mscpd_transfer_start_receive(
    struct mscpd_transfer_engine *engine, uint32_t generation,
    uint32_t connection, uint32_t response,
    struct mscpd_transfer_buffer_handle destination, uint32_t destination_offset,
    uint32_t remote_name, uint32_t remote_offset, uint32_t length,
    uint8_t opcode, uint64_t now, struct mscpd_transfer_handle *result,
    struct mscpd_transfer_packet *request)
{
    const char *mode = getenv("MSCPD_LAB_FAULT");
    int ready = mscpd_lab_is_receive_fault(mode) ? armed() : 0;
    enum mscpd_transfer_status status;
    if (ready < 0) { return MSCPD_TRANSFER_INVALID; }
    status = __real_mscpd_transfer_start_receive(engine, generation, connection,
        response, destination, destination_offset, remote_name, remote_offset,
        length, opcode, now, result, request);
    if (ready == 1 && strcmp(mode, "receive-crash-before") == 0
        && status == MSCPD_TRANSFER_OK && length != 0U) {
        (void)fprintf(stderr, "lab_fault=%s pid=%ld request_bytes=%u request_sent=0\n",
            mode, (long)getpid(), (unsigned int)length);
        (void)fflush(stderr);
        (void)raise(SIGKILL);
    }
    return status;
}

enum mscpd_transfer_status __wrap_mscpd_transfer_receive_segment(
    struct mscpd_transfer_engine *engine, uint32_t generation, uint8_t opcode,
    struct mscpd_span payload, uint64_t now, bool *duplicate,
    struct mscpd_transfer_completion *completion)
{
    const char *mode = getenv("MSCPD_LAB_FAULT");
    int ready = mscpd_lab_is_receive_fault(mode) ? armed() : 0;
    enum mscpd_transfer_status status;
    if (ready < 0) { return MSCPD_TRANSFER_INVALID; }
    status = __real_mscpd_transfer_receive_segment(engine, generation, opcode,
        payload, now, duplicate, completion);
    if (ready == 1 && strcmp(mode, "receive-crash-partial") == 0
        && status == MSCPD_TRANSFER_OK && opcode == MSCPD_PPC_RET_DAT
        && duplicate != NULL && !*duplicate) {
        (void)fprintf(stderr, "lab_fault=%s pid=%ld nonfinal_received=1 payload_bytes=%zu\n",
            mode, (long)getpid(), payload.size);
        (void)fflush(stderr);
        (void)raise(SIGKILL);
    }
    return status;
}
