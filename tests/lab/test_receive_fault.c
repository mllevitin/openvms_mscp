/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

/* The real transfer engine and a shared buffer expose the crash point. This
 * is an offline fault-shim test, not an OpenVMS client model. */
#include "mscpd/transfer/engine.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void require_at(bool ok, unsigned int line)
{
    if (!ok) {
        (void)fprintf(stderr, "receive_fault_test_failed line=%u\n", line);
        _exit(10);
    }
}
#define require(condition) require_at((condition), __LINE__)

static void mark(const char *path)
{
    FILE *file = fopen(path, "wx");
    require(file != NULL && fclose(file) == 0);
}

static void run_child(const char *mode, const char *arm, uint8_t *destination)
{
    struct mscpd_transfer_config config = mscpd_transfer_target_ro_config();
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_transfer_buffer_handle buffer;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet request;
    struct mscpd_transfer_completion completion;
    struct mscpd_scs_block_descriptor descriptor = {0};
    struct mscpd_wire_error error;
    uint8_t segment[MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + 1000U];
    bool duplicate;
    unsigned int part;
    (void)alarm(5U);
    require(setenv("MSCPD_LAB_FAULT", mode, 1) == 0);
    require(setenv("MSCPD_LAB_ARM_FILE", arm, 1) == 0);
    require(mscpd_transfer_engine_create(&config, &engine) == MSCPD_TRANSFER_OK);
    require(mscpd_transfer_buffer_register(engine, 7U, destination, 3000U,
        MSCPD_TRANSFER_BUFFER_WRITE, &buffer) == MSCPD_TRANSFER_OK);

    if (strcmp(mode, "receive-crash-before") == 0) {
        const char *invalid[] = {"relative", "/tmp"};
        size_t index;
        require(unsetenv("MSCPD_LAB_ARM_FILE") == 0);
        require(mscpd_transfer_start_receive(engine, 7U, 42U, 43U, buffer,
            0U, 44U, 0U, 3000U, MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
            == MSCPD_TRANSFER_INVALID);
        for (index = 0U; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
            require(setenv("MSCPD_LAB_ARM_FILE", invalid[index], 1) == 0);
            require(mscpd_transfer_start_receive(engine, 7U, 42U, 43U, buffer,
                0U, 44U, 0U, 3000U, MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
                == MSCPD_TRANSFER_INVALID);
        }
        require(setenv("MSCPD_LAB_ARM_FILE", arm, 1) == 0);
        require(symlink("/dev/null", arm) == 0);
        require(mscpd_transfer_start_receive(engine, 7U, 42U, 43U, buffer,
            0U, 44U, 0U, 3000U, MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
            == MSCPD_TRANSFER_INVALID);
        require(unlink(arm) == 0);
    }
    /* With no marker, the real start_receive call proceeds. */
    require(mscpd_transfer_start_receive(engine, 7U, 42U, 43U, buffer,
        0U, 44U, 0U, 3000U, MSCPD_PPC_REQ_DAT0, 1U, &transfer, &request)
        == MSCPD_TRANSFER_OK);
    if (strcmp(mode, "receive-crash-before") == 0) {
        require(mscpd_transfer_cancel(engine, transfer, &completion) == MSCPD_TRANSFER_OK);
        mark(arm);
        (void)mscpd_transfer_start_receive(engine, 7U, 42U, 43U, buffer,
            0U, 44U, 0U, 3000U, MSCPD_PPC_REQ_DAT0, 2U, &transfer, &request);
        _exit(11);
    }
    for (part = 0U; part < 3U; ++part) {
        uint8_t opcode = part == 2U ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        descriptor.local_connection = 42U;
        descriptor.response_id = 43U;
        descriptor.transfer_length = 1000U;
        descriptor.send_name = 44U;
        descriptor.receive_name = buffer.name;
        descriptor.send_offset = part * 1000U;
        descriptor.receive_offset = part * 1000U;
        require(mscpd_scs_encode_block_descriptor(&descriptor,
            (struct mscpd_mut_span){segment, sizeof(segment)}, &error) == MSCPD_WIRE_OK);
        memset(segment + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, (int)(part + 1U), 1000U);
        require(mscpd_transfer_receive_segment(engine, 7U, opcode,
            (struct mscpd_span){segment, sizeof(segment)}, 2U + part,
            &duplicate, &completion) == MSCPD_TRANSFER_OK && !duplicate);
        if (part == 0U) {
            mark(arm);
            /* Repeating an already accepted segment does not trigger a crash. */
            require(mscpd_transfer_receive_segment(engine, 7U, opcode,
                (struct mscpd_span){segment, sizeof(segment)}, 2U,
                &duplicate, &completion) == MSCPD_TRANSFER_OK && duplicate);
        }
    }
    require(completion.status == MSCPD_TRANSFER_COMPLETE && completion.transferred == 3000U);
    require(mscpd_transfer_buffer_unregister(engine, buffer) == MSCPD_TRANSFER_OK);
    mscpd_transfer_engine_destroy(engine);
    _exit(0);
}

int main(void)
{
    const char *modes[] = {"none", "receive-crash-before", "receive-crash-partial"};
    size_t index;
    for (index = 0U; index < sizeof(modes) / sizeof(modes[0]); ++index) {
        char buffer_path[] = "/tmp/mscpd-receive-buffer-XXXXXX";
        char arm_path[] = "/tmp/mscpd-receive-arm-XXXXXX";
        int fd = mkstemp(buffer_path);
        int arm_fd = mkstemp(arm_path);
        uint8_t *destination;
        pid_t child;
        int status;
        size_t offset;
        require(fd >= 0 && arm_fd >= 0);
        require(unlink(buffer_path) == 0 && unlink(arm_path) == 0 && close(arm_fd) == 0);
        require(ftruncate(fd, 3000) == 0);
        destination = mmap(NULL, 3000U, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        require(destination != MAP_FAILED && close(fd) == 0);
        memset(destination, 0xa5, 3000U);
        child = fork();
        require(child >= 0);
        if (child == 0) { run_child(modes[index], arm_path, destination); }
        require(waitpid(child, &status, 0) == child);
        if (index == 0U) { require(WIFEXITED(status) && WEXITSTATUS(status) == 0); }
        else { require(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL); }
        for (offset = 0U; offset < 3000U; ++offset) {
            uint8_t expected = (uint8_t)(offset / 1000U + 1U);
            if (index == 1U || (index == 2U && offset >= 2000U)) { expected = 0xa5U; }
            require(destination[offset] == expected);
        }
        require(munmap(destination, 3000U) == 0 && unlink(arm_path) == 0);
    }
    (void)puts("lab receive fault scenarios=3 failures=0");
    return 0;
}
