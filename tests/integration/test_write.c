/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/daemon/storage_worker.h"
#include "mscpd/mscp/target.h"
#include "mscpd/transfer/engine.h"
#include "mscpd/wire/mscp.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", \
            __FILE__, __LINE__, #condition); \
    } \
} while (false)

enum fault { NO_FAULT, WRITE_EIO, PARTIAL_ENOSPC, WRITE_ZERO, SYNC_EIO,
    VERIFY_MISMATCH, VERIFY_EIO };

struct io_context {
    enum fault fault;
    unsigned int writes;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool sync_entered;
    bool sync_released;
};

struct action_log {
    struct mscpd_mscp_action action;
    size_t count;
};

static void record_action(void *context, const struct mscpd_mscp_action *action)
{
    struct action_log *log = context;
    log->action = *action;
    ++log->count;
}

static ssize_t test_pread(void *context, int fd, void *buffer, size_t length, off_t offset)
{
    struct io_context *io = context;
    ssize_t result;
    if (io->fault == VERIFY_EIO) {
        errno = EIO;
        return -1;
    }
    result = pread(fd, buffer, length, offset);
    if (io->fault == VERIFY_MISMATCH && result > 0) {
        ((uint8_t *)buffer)[0] ^= 1U;
    }
    return result;
}

static ssize_t test_pwrite(void *context, int fd, const void *buffer,
    size_t length, off_t offset)
{
    struct io_context *io = context;

    ++io->writes;
    if (io->fault == WRITE_EIO) {
        errno = EIO;
        return -1;
    }
    if (io->fault == WRITE_ZERO) {
        return 0;
    }
    if (io->fault == PARTIAL_ENOSPC) {
        if (io->writes > 1U) {
            errno = ENOSPC;
            return -1;
        }
        length = length > 257U ? 257U : length;
    }
    return pwrite(fd, buffer, length, offset);
}

static int test_sync(void *context, int fd)
{
    struct io_context *io = context;

    if (io->fault == SYNC_EIO) {
        errno = EIO;
        return -1;
    }
    (void)pthread_mutex_lock(&io->mutex);
    io->sync_entered = true;
    (void)pthread_cond_broadcast(&io->condition);
    while (!io->sync_released) {
        (void)pthread_cond_wait(&io->condition, &io->mutex);
    }
    (void)pthread_mutex_unlock(&io->mutex);
    return fdatasync(fd);
}

static int test_stat(void *context, int fd, struct stat *status)
{
    (void)context;
    return fstat(fd, status);
}

static void put32(uint8_t *bytes, size_t size, size_t offset, uint32_t value)
{
    CHECK(mscpd_wire_write_le32((struct mscpd_mut_span){bytes, size},
        offset, value) == MSCPD_WIRE_OK);
}

static void receive_command(struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host, struct action_log *log,
    uint32_t reference, uint8_t opcode, uint32_t lbn)
{
    uint8_t unaligned[37];
    uint8_t *bytes = unaligned + 1U;

    memset(bytes, 0, 36U);
    put32(bytes, 36U, 0U, reference);
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){bytes, 36U}, 4U,
        opcode == 0x04U ? 0U : UINT16_C(0x4001)) == MSCPD_WIRE_OK);
    bytes[8] = opcode;
    if (opcode == 0x22U) {
        CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){bytes, 36U},
            10U, UINT16_C(0x4000)) == MSCPD_WIRE_OK);
    }
    if (opcode == 0x21U || opcode == 0x22U) {
        put32(bytes, 36U, 12U, 2048U);
        put32(bytes, 36U, 16U, 3U);
        put32(bytes, 36U, 20U, UINT32_C(0xaabbccdd));
        put32(bytes, 36U, 24U, UINT32_C(0x11223344));
        put32(bytes, 36U, 28U, lbn);
    }
    log->count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){bytes, 36U}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
}

static bool take_completion(struct mscpd_storage_worker *worker,
    struct mscpd_storage_completion *completion)
{
    struct pollfd descriptor = {mscpd_storage_worker_notification_fd(worker), POLLIN, 0};
    int ready;

    do {
        ready = poll(&descriptor, 1U, 3000);
    } while (ready < 0 && errno == EINTR);
    CHECK(ready == 1 && (descriptor.revents & POLLIN) != 0);
    if (ready != 1) {
        return false;
    }
    return mscpd_storage_worker_take_completion(worker, completion)
        == MSCPD_STORAGE_WORKER_OK;
}

static void fetch_write_data(struct mscpd_transfer_engine *engine, struct mscpd_mscp_target *target,
    const struct mscpd_mscp_action *action, uint32_t response_id, uint64_t *now,
    const uint8_t *pattern, uint8_t *buffer, bool segment_length)
{
    struct mscpd_transfer_buffer_handle buffer_handle;
    struct mscpd_transfer_handle transfer;
    struct mscpd_transfer_packet request;
    struct mscpd_transfer_completion transferred;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_mscp_request_info info;
    struct mscpd_wire_error error;
    uint8_t packet[1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + 1426U];
    uint32_t cursor = 0U;

    CHECK(mscpd_transfer_buffer_register(engine, 17U, buffer, 2048U,
        MSCPD_TRANSFER_BUFFER_WRITE, &buffer_handle) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_start_receive(engine, 17U, UINT32_C(0x11223344),
        response_id, buffer_handle, 0U, action->remote_buffer_name,
        action->remote_buffer_offset, action->byte_count, MSCPD_PPC_REQ_DAT0,
        *now, &transfer, &request) == MSCPD_TRANSFER_OK);
    CHECK(request.size == 29U && request.bytes[0] == MSCPD_PPC_REQ_DAT0);
    CHECK(mscpd_scs_decode_block_descriptor(
        (struct mscpd_span){request.bytes + 1U, request.size - 1U}, &descriptor,
        &error) == MSCPD_WIRE_OK);
    CHECK(descriptor.transfer_length == 2048U && descriptor.send_offset == 3U);
    while (cursor < 2048U) {
        uint32_t remaining = 2048U - cursor;
        uint32_t count = remaining > 1426U ? 1426U : remaining;
        bool final = count == remaining;
        bool duplicate = false;
        uint8_t opcode = final ? MSCPD_PPC_RET_DAT_LP : MSCPD_PPC_RET_DAT;
        struct mscpd_span payload = {packet + 1U, MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE + count};

        descriptor.transfer_length = segment_length ? count : remaining;
        descriptor.send_offset = 3U + cursor;
        descriptor.receive_offset = cursor;
        CHECK(mscpd_scs_encode_block_descriptor(&descriptor,
            (struct mscpd_mut_span){packet + 1U, sizeof(packet) - 1U}, &error)
            == MSCPD_WIRE_OK);
        memcpy(packet + 1U + MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE, pattern + cursor, count);
        CHECK(mscpd_transfer_receive_segment(engine, 17U, opcode, payload, ++*now,
            &duplicate, &transferred) == MSCPD_TRANSFER_OK);
        CHECK(!duplicate);
        if (!final) {
            CHECK(mscpd_transfer_receive_segment(engine, 17U, opcode, payload, ++*now,
                &duplicate, &transferred) == MSCPD_TRANSFER_OK);
            CHECK(duplicate);
            CHECK(mscpd_mscp_target_request_info(target, action->request, &info));
            CHECK(info.state == MSCPD_MSCP_REQUEST_TRANSFER);
        }
        cursor += count;
    }
    CHECK(transferred.status == MSCPD_TRANSFER_COMPLETE && transferred.transferred == 2048U);
    CHECK(memcmp(buffer, pattern, 2048U) == 0);
    CHECK(mscpd_transfer_buffer_unregister(engine, buffer_handle) == MSCPD_TRANSFER_OK);
    CHECK(mscpd_transfer_active(engine) == 0U);
}

static void run_write(enum fault fault, uint32_t lbn, bool disconnect, bool segment_length)
{
    static const struct mscpd_storage_io_ops ops = {
        test_pread, test_pwrite, test_sync, test_stat
    };
    const uint8_t id[6] = {0xe0U, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(id, 224U, UINT32_C(0x007fffff));
    struct mscpd_transfer_config transfer_config = mscpd_transfer_target_ro_config();
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_worker *worker = NULL;
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_transfer_engine *engine = NULL;
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_host_handle host;
    struct mscpd_storage_job job;
    struct mscpd_storage_completion completion;
    struct mscpd_storage_result result;
    struct mscpd_mscp_message end;
    struct mscpd_wire_error error;
    struct action_log log;
    struct io_context io;
    uint8_t buffer_space[2050], pattern_space[2050], verified[2048];
    uint8_t *buffer = buffer_space + 1U;
    uint8_t *pattern = pattern_space + 1U;
    uint64_t offset = (uint64_t)lbn * 512U;
    uint64_t now = 1000U;
    int saved_error = 0;
    char path[] = "/tmp/mscpd-write-integration-XXXXXX";
    int fd = mkstemp(path);

    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    CHECK(ftruncate(fd, (off_t)UINT64_C(0x100000000)) == 0);
    CHECK(close(fd) == 0);
    memset(&io, 0, sizeof(io));
    io.fault = fault;
    CHECK(pthread_mutex_init(&io.mutex, NULL) == 0);
    CHECK(pthread_cond_init(&io.condition, NULL) == 0);
    result = mscpd_storage_open_with_io(path, MSCPD_STORAGE_READ_WRITE, 512U,
        &ops, &io, &storage);
    CHECK(result.status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_worker_start(storage, 8U, &worker, &saved_error)
        == MSCPD_STORAGE_WORKER_OK);
    config.units[0].writable = true;
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, 1U, &host)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_transfer_engine_create(&transfer_config, &engine) == MSCPD_TRANSFER_OK);
    receive_command(target, host, &log, 1U, 0x04U, 0U);
    receive_command(target, host, &log, 2U, 0x09U, 0U);
    CHECK(mscpd_mscp_target_host_online(target, host));
    receive_command(target, host, &log, UINT32_C(0x1234abcd), 0x22U, lbn);
    CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    handle = log.action.request;
    memset(buffer_space, 0x5a, sizeof(buffer_space));
    for (size_t i = 0U; i < 2048U; ++i) {
        pattern[i] = (uint8_t)((i * 37U + 11U + (lbn & 0xffU)) & 0xffU);
    }
    fetch_write_data(engine, target, &log.action, UINT32_C(0x90abcdef), &now, pattern, buffer, segment_length);
    CHECK(buffer_space[0] == 0x5aU && buffer_space[2049] == 0x5aU);
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
    CHECK(log.action.storage_offset == offset && log.action.byte_count == 2048U);
    memset(&job, 0, sizeof(job));
    job.local_id = 1U;
    job.generation.channel = 3U;
    job.generation.virtual_circuit = 5U;
    job.generation.connection = 17U;
    job.generation.request = handle.generation;
    job.storage = storage;
    CHECK(!log.action.verify);
    job.operation = MSCPD_STORAGE_JOB_WRITE_SYNC;
    job.offset = offset;
    job.buffer = buffer;
    job.length = 2048U;
    CHECK(mscpd_storage_worker_submit(worker, &job) == MSCPD_STORAGE_WORKER_OK);
    if (fault == NO_FAULT || fault == VERIFY_EIO) {
        struct timespec deadline;
        int waited = 0;

        CHECK(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
        deadline.tv_sec += 3;
        CHECK(pthread_mutex_lock(&io.mutex) == 0);
        while (!io.sync_entered && waited == 0) {
            waited = pthread_cond_timedwait(&io.condition, &io.mutex, &deadline);
        }
        CHECK(io.sync_entered);
        CHECK(mscpd_storage_worker_take_completion(worker, &completion)
            == MSCPD_STORAGE_WORKER_EMPTY);
        CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
        if (disconnect) {
            CHECK(mscpd_mscp_target_host_detach(target, host, NULL, NULL)
                == MSCPD_MSCP_TARGET_OK);
            CHECK(mscpd_mscp_target_host_attach(target, 1U, &host)
                == MSCPD_MSCP_TARGET_OK);
        }
        io.sync_released = true;
        CHECK(pthread_cond_broadcast(&io.condition) == 0);
        CHECK(pthread_mutex_unlock(&io.mutex) == 0);
    }
    memset(&completion, 0, sizeof(completion));
    CHECK(take_completion(worker, &completion));
    CHECK(mscpd_storage_generation_equal(&job.generation, &completion.job.generation));
    CHECK(completion.job.buffer == buffer);
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, handle, &completion.result,
        record_action, &log) == (disconnect ? MSCPD_MSCP_TARGET_BAD_STATE
            : MSCPD_MSCP_TARGET_OK));
    if (disconnect) {
        CHECK(log.count == 0U);
    } else {
        if (fault == NO_FAULT || fault == VERIFY_EIO) {
            CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER);
            memset(buffer, 0, 2048U);
            fetch_write_data(engine, target, &log.action, UINT32_C(0xe0abcdef), &now, pattern, buffer, segment_length);
            CHECK(buffer_space[0] == 0x5aU && buffer_space[2049] == 0x5aU);
            log.count = 0U;
            CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
                record_action, &log) == MSCPD_MSCP_TARGET_OK);
            CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_COMPARE_STORAGE);
            CHECK(log.action.storage_offset == offset && log.action.byte_count == job.length);
            job.operation = MSCPD_STORAGE_JOB_COMPARE;
            CHECK(mscpd_storage_worker_submit(worker, &job) == MSCPD_STORAGE_WORKER_OK);
            CHECK(take_completion(worker, &completion));
            log.count = 0U;
            CHECK(mscpd_mscp_target_storage_complete(target, handle, &completion.result,
                record_action, &log) == MSCPD_MSCP_TARGET_OK);
        }
        CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_SEND_END);
        CHECK(mscpd_mscp_decode((struct mscpd_span){log.action.message,
            log.action.message_size}, &end, &error) == MSCPD_WIRE_OK);
        CHECK(end.header.opcode == 0x22U && end.header.command_reference == UINT32_C(0x1234abcd));
        CHECK(end.header.modifier_status == (fault == NO_FAULT ? 0U : 11U));
        CHECK(end.transfer.byte_count == (fault == NO_FAULT ? 2048U : 0U));
    }
    CHECK(completion.result.status == (fault == NO_FAULT ? MSCPD_STORAGE_OK
        : fault == PARTIAL_ENOSPC ? MSCPD_STORAGE_NO_SPACE
        : fault == SYNC_EIO ? MSCPD_STORAGE_SYNC_FAILED : MSCPD_STORAGE_IO));
    CHECK(completion.result.bytes_transferred == (fault == PARTIAL_ENOSPC ? 257U
        : fault == WRITE_EIO || fault == WRITE_ZERO || fault == VERIFY_EIO ? 0U : 2048U));
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    CHECK(mscpd_storage_worker_stop(worker, &saved_error) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_destroy(&worker) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(pthread_cond_destroy(&io.condition) == 0);
    CHECK(pthread_mutex_destroy(&io.mutex) == 0);

    /* Reopen without a second writer; this is not a power-loss test. */
    CHECK(mscpd_storage_open(path, MSCPD_STORAGE_READ_ONLY, 512U, &storage).status
        == MSCPD_STORAGE_OK);
    result = mscpd_storage_read_exact(storage, offset, verified, sizeof(verified));
    CHECK(result.status == MSCPD_STORAGE_OK && result.bytes_transferred == sizeof(verified));
    for (size_t i = 0U; i < sizeof(verified); ++i) {
        bool changed = fault == NO_FAULT || fault == SYNC_EIO || fault == VERIFY_EIO
            || (fault == PARTIAL_ENOSPC && i < 257U);
        CHECK(verified[i] == (changed ? pattern[i] : 0U));
    }
    if (fault == NO_FAULT && !disconnect) {
        receive_command(target, host, &log, 9U, 0x21U, lbn);
        CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_READ_STORAGE);
        handle = log.action.request;
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_READ_TRANSFER);
        CHECK(mscpd_mscp_target_commit_read_end(target, handle) == MSCPD_MSCP_TARGET_OK);
        CHECK(mscpd_mscp_target_transfer_complete(target, handle, true,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
    }
    if (offset != 0U) {
        CHECK(mscpd_storage_read_exact(storage, offset - 512U, verified, 512U).status
            == MSCPD_STORAGE_OK);
        for (size_t i = 0U; i < 512U; ++i) {
            CHECK(verified[i] == 0U);
        }
    }
    if (offset + 2048U < UINT64_C(0x100000000)) {
        CHECK(mscpd_storage_read_exact(storage, offset + 2048U, verified, 512U).status
            == MSCPD_STORAGE_OK);
        for (size_t i = 0U; i < 512U; ++i) {
            CHECK(verified[i] == 0U);
        }
    }
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    mscpd_transfer_engine_destroy(engine);
    mscpd_mscp_target_destroy(target);
    CHECK(unlink(path) == 0);
}

static void test_verify_errors(void)
{
    const struct mscpd_storage_io_ops ops = {test_pread, test_pwrite, test_sync, test_stat};
    const enum fault faults[] = {NO_FAULT, VERIFY_MISMATCH, VERIFY_EIO};
    char path[] = "/tmp/mscpd-verify-XXXXXX";
    uint8_t buffer[8192];
    struct mscpd_storage *storage = NULL;
    struct io_context io;
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) { return; }
    CHECK(ftruncate(fd, 8192) == 0);
    CHECK(close(fd) == 0);
    memset(buffer, 0xa5, sizeof(buffer));
    memset(&io, 0, sizeof(io));
    io.sync_released = true;
    CHECK(pthread_mutex_init(&io.mutex, NULL) == 0);
    CHECK(pthread_cond_init(&io.condition, NULL) == 0);
    CHECK(mscpd_storage_open_with_io(path, MSCPD_STORAGE_READ_WRITE, 512U,
        &ops, &io, &storage).status == MSCPD_STORAGE_OK);
    for (size_t i = 0U; i < sizeof(faults) / sizeof(faults[0]); ++i) {
        struct mscpd_storage_result result;
        io.fault = faults[i];
        result = mscpd_storage_write_sync_verify(storage, 0U, buffer, sizeof(buffer));
        CHECK(result.status == (faults[i] == NO_FAULT ? MSCPD_STORAGE_OK
            : faults[i] == VERIFY_MISMATCH ? MSCPD_STORAGE_COMPARE_FAILED
            : MSCPD_STORAGE_IO));
    }
    io.fault = NO_FAULT;
    memset(buffer, 0x5a, sizeof(buffer));
    CHECK(mscpd_storage_write_sync_verify(storage, 0U, buffer, 56U).status
        == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_read_exact(storage, 0U, buffer, sizeof(buffer)).status
        == MSCPD_STORAGE_OK);
    for (size_t i = 0U; i < sizeof(buffer); ++i) {
        CHECK(buffer[i] == (i < 56U ? 0x5aU : 0xa5U));
    }
    /* The read-compare check: the unit against a copy of the host buffer.
     * A difference reports where the differing chunk starts. */
    CHECK(mscpd_storage_compare(storage, 0U, buffer, sizeof(buffer)).status
        == MSCPD_STORAGE_OK);
    buffer[0] ^= 1U;
    CHECK(mscpd_storage_compare(storage, 0U, buffer, sizeof(buffer)).status
        == MSCPD_STORAGE_COMPARE_FAILED);
    buffer[0] ^= 1U;
    buffer[5000] ^= 1U;
    {
        struct mscpd_storage_result late = mscpd_storage_compare(
            storage, 0U, buffer, sizeof(buffer));
        CHECK(late.status == MSCPD_STORAGE_COMPARE_FAILED
            && late.bytes_transferred == 4096U);
    }
    buffer[5000] ^= 1U;
    io.fault = VERIFY_EIO;
    CHECK(mscpd_storage_compare(storage, 0U, buffer, sizeof(buffer)).status
        == MSCPD_STORAGE_IO);
    io.fault = NO_FAULT;
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(pthread_cond_destroy(&io.condition) == 0);
    CHECK(pthread_mutex_destroy(&io.mutex) == 0);
    CHECK(unlink(path) == 0);
}

static void test_erase_pipeline(void)
{
    char path[] = "/tmp/mscpd-erase-XXXXXX";
    struct mscpd_storage *storage = NULL;
    struct mscpd_storage_worker *worker = NULL;
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_host_handle host;
    struct mscpd_mscp_target_config config = mscpd_mscp_target_ro_config(NULL, 224U,
        UINT32_C(0x007fffff));
    struct action_log log;
    uint8_t bytes[33];
    uint8_t guard[512];
    uint8_t *buffer = calloc(1U, MSCPD_STORAGE_MAX_TRANSFER);
    const uint64_t offset = UINT64_C(0x80000200);
    const uint32_t total = MSCPD_STORAGE_MAX_TRANSFER + 512U;
    int error = 0;
    int fd = mkstemp(path);
    CHECK(fd >= 0 && buffer != NULL);
    if (fd < 0 || buffer == NULL) { exit(EXIT_FAILURE); }
    CHECK(ftruncate(fd, (off_t)UINT64_C(0x100000000)) == 0);
    CHECK(close(fd) == 0);
    CHECK(mscpd_storage_open(path, MSCPD_STORAGE_READ_WRITE, 512U, &storage).status
        == MSCPD_STORAGE_OK);
    memset(buffer, 0xa5, MSCPD_STORAGE_MAX_TRANSFER);
    CHECK(mscpd_storage_write_exact(storage, offset - 512U, buffer,
        MSCPD_STORAGE_MAX_TRANSFER).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_write_sync(storage, offset + MSCPD_STORAGE_MAX_TRANSFER - 512U,
        buffer, 1536U).status == MSCPD_STORAGE_OK);
    memset(buffer, 0, MSCPD_STORAGE_MAX_TRANSFER);
    config.units[0].writable = true;
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, 1U, &host)
        == MSCPD_MSCP_TARGET_OK);
    receive_command(target, host, &log, 1U, 0x04U, 0U);
    receive_command(target, host, &log, 2U, 0x09U, 0U);
    CHECK(mscpd_storage_worker_start(storage, 8U, &worker, &error)
        == MSCPD_STORAGE_WORKER_OK);
    memset(bytes, 0, sizeof(bytes));
    put32(bytes + 1U, 32U, 0U, 3U);
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){bytes + 1U, 32U},
        4U, UINT16_C(0x4001)) == MSCPD_WIRE_OK);
    bytes[9] = 0x12U;
    CHECK(mscpd_wire_write_le16((struct mscpd_mut_span){bytes + 1U, 32U},
        10U, UINT16_C(0x4000)) == MSCPD_WIRE_OK);
    put32(bytes + 1U, 32U, 12U, total);
    put32(bytes + 1U, 32U, 28U, (uint32_t)(offset / 512U));
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){bytes + 1U, 32U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    for (unsigned int part = 0U; part < 2U; ++part) {
        struct mscpd_storage_job job;
        struct mscpd_storage_completion completion;
        struct mscpd_mscp_request_handle handle = log.action.request;
        CHECK(log.count == 1U && log.action.type == MSCPD_MSCP_ACTION_ERASE_STORAGE);
        CHECK(log.action.verify);
        memset(&job, 0, sizeof(job));
        job.local_id = 1U;
        job.generation.request = handle.generation;
        job.storage = storage;
        job.operation = MSCPD_STORAGE_JOB_WRITE_SYNC_VERIFY;
        job.offset = log.action.storage_offset;
        job.length = log.action.byte_count;
        job.buffer = buffer;
        CHECK(mscpd_storage_worker_submit(worker, &job) == MSCPD_STORAGE_WORKER_OK);
        CHECK(take_completion(worker, &completion));
        CHECK(completion.result.status == MSCPD_STORAGE_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, handle, &completion.result,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
    }
    CHECK(log.action.type == MSCPD_MSCP_ACTION_SEND_END);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    CHECK(mscpd_storage_worker_stop(worker, &error) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_worker_destroy(&worker) == MSCPD_STORAGE_WORKER_OK);
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    CHECK(mscpd_storage_open(path, MSCPD_STORAGE_READ_ONLY, 512U, &storage).status
        == MSCPD_STORAGE_OK);
    for (uint32_t done = 0U; done < total;) {
        uint32_t count = total - done;
        if (count > MSCPD_STORAGE_MAX_TRANSFER) { count = MSCPD_STORAGE_MAX_TRANSFER; }
        CHECK(mscpd_storage_read_exact(storage, offset + done, buffer, count).status
            == MSCPD_STORAGE_OK);
        for (uint32_t i = 0U; i < count; ++i) { CHECK(buffer[i] == 0U); }
        done += count;
    }
    CHECK(mscpd_storage_read_exact(storage, offset - 512U, guard, 512U).status == MSCPD_STORAGE_OK);
    for (size_t i = 0U; i < sizeof(guard); ++i) { CHECK(guard[i] == 0xa5U); }
    CHECK(mscpd_storage_read_exact(storage, offset + total, guard, 512U).status == MSCPD_STORAGE_OK);
    for (size_t i = 0U; i < sizeof(guard); ++i) { CHECK(guard[i] == 0xa5U); }
    CHECK(mscpd_storage_close(&storage).status == MSCPD_STORAGE_OK);
    mscpd_mscp_target_destroy(target);
    free(buffer);
    CHECK(unlink(path) == 0);
}

int main(void)
{
    for (unsigned int mode = 0U; mode < 2U; ++mode) {
        run_write(NO_FAULT, 0U, false, mode != 0U);
        run_write(NO_FAULT, UINT32_C(0x00400001), false, mode != 0U);
        run_write(NO_FAULT, UINT32_C(0x007ffffc), false, mode != 0U);
        run_write(NO_FAULT, 10U, true, mode != 0U);
        run_write(WRITE_EIO, 10U, false, mode != 0U);
        run_write(PARTIAL_ENOSPC, 10U, false, mode != 0U);
        run_write(WRITE_ZERO, 10U, false, mode != 0U);
        run_write(SYNC_EIO, 10U, false, mode != 0U);
        run_write(VERIFY_EIO, 10U, false, mode != 0U);
    }
    test_verify_errors();
    test_erase_pipeline();
    (void)printf("write integration checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
