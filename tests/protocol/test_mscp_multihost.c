/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/limits.h"
#include "mscpd/mscp/target.h"
#include "mscpd/wire/base.h"
#include "mscpd/wire/mscp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define ACTION_MAX 8U

struct action_log {
    struct mscpd_mscp_action actions[ACTION_MAX];
    size_t count;
};

static void record_action(void *context, const struct mscpd_mscp_action *action)
{
    struct action_log *log = context;

    if (log->count < ACTION_MAX) {
        log->actions[log->count++] = *action;
    }
}

static bool same_host(
    struct mscpd_mscp_host_handle left,
    struct mscpd_mscp_host_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static size_t command(
    uint8_t bytes[36],
    uint32_t reference,
    uint16_t unit,
    uint8_t opcode,
    uint16_t modifier
)
{
    struct mscpd_mut_span output = {bytes, 36U};

    memset(bytes, 0, 36U);
    CHECK(mscpd_wire_write_le32(output, 0U, reference) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le16(output, 4U, unit) == MSCPD_WIRE_OK);
    bytes[8] = opcode;
    CHECK(mscpd_wire_write_le16(output, 10U, modifier) == MSCPD_WIRE_OK);
    return 36U;
}

static void set_transfer(uint8_t bytes[36], uint32_t count, uint32_t lbn)
{
    struct mscpd_mut_span output = {bytes, 36U};

    CHECK(mscpd_wire_write_le32(output, 12U, count) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 16U, 4U) == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 20U, UINT32_C(0x11223344))
        == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 24U, UINT32_C(0x55667788))
        == MSCPD_WIRE_OK);
    CHECK(mscpd_wire_write_le32(output, 28U, lbn) == MSCPD_WIRE_OK);
}

static struct mscpd_mscp_message decode_end(
    const struct mscpd_mscp_action *action
)
{
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;

    memset(&message, 0, sizeof(message));
    CHECK(action->message_size != 0U);
    CHECK(mscpd_mscp_decode(
        (struct mscpd_span){action->message, action->message_size},
        &message, &error) == MSCPD_WIRE_OK);
    return message;
}

static void configure_host(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint32_t reference,
    struct action_log *log
)
{
    uint8_t bytes[36];
    struct mscpd_mscp_message end;

    command(bytes, reference, 0U, 0x04U, 0U);
    log->count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){bytes, 36U}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && same_host(log->actions[0].host, host));
    end = decode_end(&log->actions[0]);
    CHECK(end.stcon.controller_flags == MSCPD_MSCP_CF_MLTHS);
    CHECK(end.header.unit == 223U);
}

static uint16_t online_host(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint32_t reference,
    uint16_t modifier,
    struct action_log *log
)
{
    uint8_t bytes[36];

    command(bytes, reference, UINT16_C(0x4001), 0x09U, modifier);
    log->count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){bytes, 36U}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log->count == 1U && same_host(log->actions[0].host, host));
    return decode_end(&log->actions[0]).header.modifier_status;
}

static void test_multihost_target(void)
{
    const uint8_t system_id[6] = {0xdfU, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(system_id, 223U, 4095U);
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_host_handle vax;
    struct mscpd_mscp_host_handle old_vax;
    struct mscpd_mscp_host_handle alpha;
    struct mscpd_mscp_request_handle read;
    struct mscpd_mscp_request_handle write;
    struct mscpd_mscp_request_info info;
    struct mscpd_storage_result storage = {MSCPD_STORAGE_OK, 512U, 0};
    struct action_log log;
    uint8_t bytes[36];

    memset(&log, 0, sizeof(log));
    config.maximum_hosts = 2U;
    config.units[0].writable = true;
    CHECK(mscpd_mscp_target_config_valid(&config));
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_receive_host(target,
        (struct mscpd_mscp_host_handle){0U, 0U},
        (struct mscpd_span){bytes, 0U}, record_action, &log)
        == MSCPD_MSCP_TARGET_INVALID);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x000000000402), &vax)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x00000000040d), &alpha)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x000000000402), &old_vax)
        == MSCPD_MSCP_TARGET_INVALID);
    configure_host(target, vax, 1U, &log);
    configure_host(target, alpha, 2U, &log);
    CHECK(online_host(target, vax, 3U, 0U, &log) == 0U);
    CHECK(online_host(target, alpha, 4U, 0U, &log) == 0U);
    CHECK(mscpd_mscp_target_host_online(target, vax));
    CHECK(mscpd_mscp_target_host_online(target, alpha));

    command(bytes, 10U, UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, 512U, 8U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, vax,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
    CHECK(same_host(log.actions[0].host, vax));
    read = log.actions[0].request;
    CHECK(mscpd_mscp_target_request_info(target, read, &info));
    CHECK(same_host(info.host, vax));
    CHECK(mscpd_mscp_target_host_busy(target, vax));
    CHECK(!mscpd_mscp_target_host_busy(target, alpha));

    /* CMD_REF is connection-local: Alpha may use the same value. */
    command(bytes, 10U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 9U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, alpha,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U && mscpd_mscp_target_outstanding(target) == 2U);
    CHECK(mscpd_mscp_target_host_busy(target, alpha));

    old_vax = vax;
    log.count = 0U;
    CHECK(mscpd_mscp_target_host_detach(target, vax, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
    CHECK(same_host(log.actions[0].host, old_vax));
    CHECK(!mscpd_mscp_target_host_online(target, old_vax));
    CHECK(!mscpd_mscp_target_host_busy(target, old_vax));
    CHECK(mscpd_mscp_target_host_online(target, alpha));
    CHECK(!mscpd_mscp_target_request_info(target, read, &info));
    CHECK(mscpd_mscp_target_storage_complete(target, read, &storage,
        record_action, &log) == MSCPD_MSCP_TARGET_BAD_STATE);

    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    CHECK(same_host(log.actions[0].host, alpha));
    write = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, write, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
    CHECK(same_host(log.actions[0].host, alpha));
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, write, &storage,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && same_host(log.actions[0].host, alpha));
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 0U);

    command(bytes, 20U, UINT16_C(0x4001), 0x08U, 0U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, alpha,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(!mscpd_mscp_target_host_online(target, alpha));
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x000000000402), &vax)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(vax.generation != old_vax.generation);
    configure_host(target, vax, 21U, &log);
    CHECK(online_host(target, vax, 22U, MSCPD_MSCP_MD_EXCAC, &log) == 0U);
    CHECK(online_host(target, alpha, 23U, 0U, &log)
        == MSCPD_MSCP_ST_OFFLN_EXUSE);
    CHECK(mscpd_mscp_target_host_online(target, vax));
    CHECK(!mscpd_mscp_target_host_online(target, alpha));
    CHECK(mscpd_mscp_target_host_detach(target, vax, NULL, NULL)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(online_host(target, alpha, 24U, 0U, &log) == 0U);
    CHECK(mscpd_mscp_target_host_online(target, alpha));

    /* A backend fault affects the shared unit and offlines every host. */
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x000000000402), &vax)
        == MSCPD_MSCP_TARGET_OK);
    configure_host(target, vax, 25U, &log);
    CHECK(online_host(target, vax, 26U, 0U, &log) == 0U);
    command(bytes, 27U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 10U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, alpha,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    write = log.actions[0].request;
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, write, true,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    storage.status = MSCPD_STORAGE_IO;
    storage.bytes_transferred = 0U;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, write, &storage,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && same_host(log.actions[0].host, alpha));
    CHECK(decode_end(&log.actions[0]).header.modifier_status == 11U);
    CHECK(!mscpd_mscp_target_host_online(target, vax));
    CHECK(!mscpd_mscp_target_host_online(target, alpha));
    mscpd_mscp_target_destroy(target);
}

static void test_single_host_capacity_is_explicit(void)
{
    const uint8_t system_id[6] = {0xdfU, 0x04U, 0U, 0U, 0U, 0U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(system_id, 223U, 4095U);
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_host_handle host;
    struct mscpd_mscp_host_handle extra;

    CHECK(config.maximum_hosts == 1U);
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x000000000402),
        &host) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x00000000040d),
        &extra) == MSCPD_MSCP_TARGET_CAPACITY);
    CHECK(mscpd_mscp_target_host_detach(target, host, NULL, NULL)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_host_attach(target, UINT64_C(0x00000000040d),
        &extra) == MSCPD_MSCP_TARGET_OK);
    mscpd_mscp_target_destroy(target);
}

static void test_disk_credit_window(bool writable, uint8_t host_count, uint16_t credits)
{
    const uint8_t system_id[6] = {1U};
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_ro_config(system_id, 223U, 4095U);
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_host_handle hosts[MSCPD_MSCP_ACCESS_MAX_HOSTS];
    struct mscpd_mscp_request_handle requests[MSCPD_MSCP_ACCESS_MAX_HOSTS * MSCPD_MSCP_CREDITS_MAX + 1U];
    struct mscpd_mscp_request_info info;
    struct mscpd_storage_result storage = {MSCPD_STORAGE_OK, 512U, 0};
    struct action_log log = {0};
    uint8_t bytes[36];
    size_t total = (size_t)host_count * credits;
    size_t started = 0U;
    size_t slots = config.maximum_commands;

    config.units[0].writable = writable;
    config.maximum_hosts = host_count;
    config.credits_per_host = credits;
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    for (size_t i = 0U; i < host_count; ++i) {
        CHECK(mscpd_mscp_target_host_attach(target, i + 1U, &hosts[i])
            == MSCPD_MSCP_TARGET_OK);
        configure_host(target, hosts[i], 1U, &log);
        CHECK(online_host(target, hosts[i], 2U, 0U, &log) == 0U);
    }

    for (size_t i = 0U; i < total; ++i) {
        command(bytes, (uint32_t)i + 3U, UINT16_C(0x4001), 0x21U, 0U);
        set_transfer(bytes, 512U, (uint32_t)i);
        log.count = 0U;
        CHECK(mscpd_mscp_target_receive_host(target, hosts[i % host_count],
            (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == (i < slots ? 1U : 0U));
        if (log.count == 1U) {
            CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
            requests[started++] = log.actions[0].request;
        }
    }
    CHECK(mscpd_mscp_target_outstanding(target) == total);

    command(bytes, (uint32_t)total + 3U, UINT16_C(0x4001), 0x21U, 0U);
    set_transfer(bytes, 512U, (uint32_t)total);
    CHECK(mscpd_mscp_target_receive_host(target, hosts[0],
        (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
        == MSCPD_MSCP_TARGET_CAPACITY);

    for (size_t i = 0U; i <= total && i < started; ++i) {
        CHECK(mscpd_mscp_target_request_info(target, requests[i], &info));
        CHECK(same_host(info.host, hosts[i % host_count]));
        CHECK(info.command_reference == i + 3U && info.logical_block == i);
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, requests[i], &storage,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
        CHECK(mscpd_mscp_target_commit_read_end(target, requests[i]) == MSCPD_MSCP_TARGET_OK);
        if (i == 0U) {
            /* Reuse the returned credit before the final ACK frees its slot. */
            log.count = 0U;
            CHECK(mscpd_mscp_target_receive_host(target, hosts[0],
                (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
                == MSCPD_MSCP_TARGET_OK);
            CHECK(log.count == (total < slots ? 1U : 0U));
            CHECK(mscpd_mscp_target_outstanding(target) == total + 1U);
            if (log.count == 1U) {
                CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
                requests[started++] = log.actions[0].request;
            }
        }
        CHECK(mscpd_mscp_target_transfer_complete(target, requests[i], true,
            record_action, &log) == MSCPD_MSCP_TARGET_OK);
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        if (log.count == 1U && started < total + 1U) {
            CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
            requests[started++] = log.actions[0].request;
        } else {
            CHECK(log.count == 0U);
        }
    }
    CHECK(started == total + 1U && mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void send_unit_command(
    struct mscpd_mscp_target *target, struct mscpd_mscp_host_handle host,
    uint16_t unit, uint8_t opcode, uint32_t reference, struct action_log *log
)
{
    uint8_t bytes[36];
    command(bytes, reference, MSCPD_MSCP_SLUN | unit, opcode, 0U);
    if (opcode == 0x22U || opcode == 0x21U || opcode == 0x12U) {
        set_transfer(bytes, 512U, 0U);
    }
    log->count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, host,
        (struct mscpd_span){bytes, sizeof(bytes)}, record_action, log)
        == MSCPD_MSCP_TARGET_OK);
}

/* Both clients access the same logical block on the same writable unit. */
static struct mscpd_mscp_target *start_two_reads(
    struct mscpd_mscp_host_handle hosts[2], struct mscpd_mscp_request_handle reads[2],
    uint32_t first_bytes)
{
    const uint8_t id[6] = {1U};
    struct mscpd_mscp_target_config config = mscpd_mscp_target_ro_config(id, 223U, 4095U);
    struct mscpd_mscp_target *target = NULL;
    struct action_log log = {0};

    config.units[0].writable = true;
    config.maximum_hosts = 2U;
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    for (unsigned i = 0; i < 2U; ++i) {
        CHECK(mscpd_mscp_target_host_attach(target, i + 1U, &hosts[i]) == MSCPD_MSCP_TARGET_OK);
        configure_host(target, hosts[i], 1U, &log);
        CHECK(online_host(target, hosts[i], 2U, 0U, &log) == 0U);
    }
    for (unsigned i = 0; i < 2U; ++i) {
        uint8_t bytes[36];
        command(bytes, 3U, UINT16_C(0x4001), 0x21U, 0U);
        set_transfer(bytes, i == 0U ? first_bytes : 512U, 0U);
        log.count = 0U;
        CHECK(mscpd_mscp_target_receive_host(target, hosts[i],
            (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE);
        reads[i] = log.actions[0].request;
    }
    return target;
}

static void test_read_barrier(uint8_t barrier_opcode)
{
    struct mscpd_mscp_host_handle hosts[2];
    struct mscpd_mscp_request_handle reads[2];
    struct mscpd_mscp_target *target = start_two_reads(hosts, reads, 512U);
    struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
    struct action_log log = {0};

    if (barrier_opcode == 0x21U) {
        uint8_t bytes[36];
        command(bytes, 4U, UINT16_C(0x4001), 0x21U, UINT16_C(0x4000));
        set_transfer(bytes, 512U, 0U);
        CHECK(mscpd_mscp_target_receive_host(target, hosts[1],
            (struct mscpd_span){bytes, sizeof(bytes)}, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
    } else {
        send_unit_command(target, hosts[1], 1U, barrier_opcode, 4U, &log);
    }
    CHECK(log.count == 0U);
    send_unit_command(target, hosts[0], 1U, 0x21U, 5U, &log);
    CHECK(log.count == 0U);
    for (unsigned i = 0; i < 2U; ++i) {
        log.count = 0U;
        CHECK(mscpd_mscp_target_storage_complete(target, reads[i], &ok, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
        CHECK(mscpd_mscp_target_commit_read_end(target, reads[i]) == MSCPD_MSCP_TARGET_OK);
    }

    /* The second client acknowledges first. Its barrier still waits for the first client. */
    log.count = 0U;
    CHECK(mscpd_mscp_target_transfer_complete(target, reads[1], true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_transfer_complete(target, reads[0], true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    if (barrier_opcode == 0x08U) {
        CHECK(log.count == 2U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END
            && decode_end(&log.actions[0]).header.command_reference == 4U);
        CHECK(!mscpd_mscp_target_host_online(target, hosts[1]));
        CHECK(log.actions[1].type == MSCPD_MSCP_ACTION_READ_STORAGE
            && same_host(log.actions[1].host, hosts[0]));
        mscpd_mscp_target_destroy(target);
        return;
    }
    CHECK(log.count == 1U && same_host(log.actions[0].host, hosts[1]));
    struct mscpd_mscp_request_handle barrier = log.actions[0].request;
    if (barrier_opcode == 0x21U) {
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE && log.actions[0].verify);
        log.count = 0U;
        CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 0U);
        CHECK(mscpd_mscp_target_storage_complete(target, barrier, &ok, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, barrier, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER);
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, barrier, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_COMPARE_STORAGE);
    } else if (barrier_opcode == 0x12U) {
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_ERASE_STORAGE);
    } else if (barrier_opcode == 0x22U) {
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
        log.count = 0U;
        CHECK(mscpd_mscp_target_transfer_complete(target, barrier, true, record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_STORAGE);
    } else {
        CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_SYNC_STORAGE);
        ok.bytes_transferred = 0U;
    }
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, barrier, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
    struct mscpd_mscp_message end = decode_end(&log.actions[0]);
    CHECK(end.header.command_reference == 4U && end.header.modifier_status == 0U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_STORAGE
        && same_host(log.actions[0].host, hosts[0]));
    struct mscpd_mscp_request_handle last = log.actions[0].request;
    ok.bytes_transferred = 512U;
    log.count = 0U;
    CHECK(mscpd_mscp_target_storage_complete(target, last, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(decode_end(&log.actions[0]).header.command_reference == 5U);
    CHECK(mscpd_mscp_target_commit_read_end(target, last) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_transfer_complete(target, last, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_read_after_disk_fault(void)
{
    struct mscpd_mscp_host_handle hosts[2];
    struct mscpd_mscp_request_handle reads[2];
    struct mscpd_mscp_target *target = start_two_reads(hosts, reads, 512U);
    struct mscpd_storage_result results[] = {{MSCPD_STORAGE_IO, 0U, 0}, {MSCPD_STORAGE_OK, 512U, 0}};
    for (unsigned i = 0; i < 2U; ++i) {
        struct action_log log = {0};
        CHECK(mscpd_mscp_target_storage_complete(target, reads[i], &results[i], record_action, &log)
            == MSCPD_MSCP_TARGET_OK);
        CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_SEND_END);
        CHECK(same_host(log.actions[0].host, hosts[i]));
        struct mscpd_mscp_message end = decode_end(&log.actions[0]);
        CHECK(end.header.command_reference == 3U && end.header.modifier_status == (i == 0U ? 11U : 3U));
        CHECK(end.transfer.byte_count == 0U);
        CHECK(!mscpd_mscp_target_host_online(target, hosts[0]));
        CHECK(!mscpd_mscp_target_host_online(target, hosts[1]));
    }
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_read_fault_between_chunks(void)
{
    struct mscpd_mscp_host_handle hosts[2];
    struct mscpd_mscp_request_handle reads[2];
    struct mscpd_mscp_target *target = start_two_reads(hosts, reads,
        MSCPD_STORAGE_MAX_TRANSFER + 512U);
    struct mscpd_storage_result first = {MSCPD_STORAGE_OK, MSCPD_STORAGE_MAX_TRANSFER, 0};
    struct mscpd_storage_result error = {MSCPD_STORAGE_IO, 0U, 0};
    struct action_log log = {0};

    CHECK(mscpd_mscp_target_storage_complete(target, reads[0], &first, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_READ_TRANSFER);
    CHECK(log.actions[0].message_size == 0U);
    CHECK(mscpd_mscp_target_storage_complete(target, reads[1], &error, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 2U && decode_end(&log.actions[1]).header.modifier_status == 11U);
    CHECK(mscpd_mscp_target_transfer_complete(target, reads[0], true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 3U && log.actions[2].type == MSCPD_MSCP_ACTION_SEND_END);
    struct mscpd_mscp_message end = decode_end(&log.actions[2]);
    CHECK(end.header.modifier_status == 3U && end.transfer.byte_count == MSCPD_STORAGE_MAX_TRANSFER);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

static void test_independent_unit_queues(void)
{
    const uint8_t id[6] = {1U};
    struct mscpd_mscp_target_config config = mscpd_mscp_target_config_init(id, 223U);
    struct mscpd_mscp_target *target = NULL;
    struct mscpd_mscp_host_handle hosts[2];
    struct mscpd_mscp_request_handle first, second;
    struct mscpd_storage_result ok = {MSCPD_STORAGE_OK, 512U, 0};
    struct action_log log = {0};

    config.maximum_hosts = 2U;
    config.maximum_commands = 2U;
    for (uint16_t u = 1U; u <= 3U; ++u) {
        CHECK(mscpd_mscp_target_config_add_unit(&config, u, 128U, true));
    }
    CHECK(mscpd_mscp_target_create(&config, &target) == MSCPD_MSCP_TARGET_OK);
    for (size_t h = 0U; h < 2U; ++h) {
        CHECK(mscpd_mscp_target_host_attach(target, h + 1U, &hosts[h]) == MSCPD_MSCP_TARGET_OK);
        configure_host(target, hosts[h], 1U, &log);
        for (uint16_t u = 1U; u <= 3U; ++u) {
            send_unit_command(target, hosts[h], u, 0x09U, u + 1U, &log);
            CHECK(log.count == 1U && decode_end(&log.actions[0]).header.modifier_status == 0U);
        }
    }

    /* Unit 1 is waiting for write data. A second host's FLUSH stays behind
     * that WRITE while two other writable disks compete for the free slot. */
    send_unit_command(target, hosts[0], 1U, 0x22U, 10U, &log);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    first = log.actions[0].request;
    send_unit_command(target, hosts[1], 1U, 0x13U, 10U, &log);
    CHECK(log.count == 0U);
    send_unit_command(target, hosts[1], 2U, 0x22U, 11U, &log);
    send_unit_command(target, hosts[1], 2U, 0x13U, 12U, &log);
    send_unit_command(target, hosts[0], 3U, 0x13U, 13U, &log);
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].unit == (MSCPD_MSCP_SLUN | 2U));
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_WRITE_TRANSFER);
    second = log.actions[0].request;
    CHECK(mscpd_mscp_target_transfer_complete(target, second, true, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_storage_complete(target, second, &ok, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);

    /* Both units 2 and 3 are ready. Unit 3 gets the next turn. */
    ok.bytes_transferred = 0U;
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].unit == (MSCPD_MSCP_SLUN | 3U));
    CHECK(log.actions[0].type == MSCPD_MSCP_ACTION_SYNC_STORAGE);
    CHECK(mscpd_mscp_target_storage_complete(target, log.actions[0].request, &ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].unit == (MSCPD_MSCP_SLUN | 2U));
    CHECK(mscpd_mscp_target_storage_complete(target, log.actions[0].request, &ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_outstanding(target) == 2U);

    /* Remove this host's queued commands from both disks, including the
     * head and tail around a surviving request from the other host. */
    send_unit_command(target, hosts[0], 1U, 0x13U, 14U, &log);
    send_unit_command(target, hosts[0], 2U, 0x13U, 15U, &log);
    CHECK(mscpd_mscp_target_host_detach(target, hosts[0], record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(mscpd_mscp_target_transfer_complete(target, first, true, record_action, &log)
        == MSCPD_MSCP_TARGET_BAD_STATE);
    log.count = 0U;
    CHECK(mscpd_mscp_target_pump(target, record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && same_host(log.actions[0].host, hosts[1]));
    CHECK(log.actions[0].unit == (MSCPD_MSCP_SLUN | 1U));
    CHECK(mscpd_mscp_target_storage_complete(target, log.actions[0].request, &ok,
        record_action, &log) == MSCPD_MSCP_TARGET_OK);
    CHECK(decode_end(&log.actions[1]).header.command_reference == 10U);
    CHECK(mscpd_mscp_target_outstanding(target) == 0U);
    mscpd_mscp_target_destroy(target);
}

int main(void)
{
    test_single_host_capacity_is_explicit();
    test_multihost_target();
    test_independent_unit_queues();
    test_read_barrier(0x22U);
    test_read_barrier(0x13U);
    test_read_barrier(0x08U);
    test_read_barrier(0x12U);
    test_read_barrier(0x21U);
    test_read_after_disk_fault();
    test_read_fault_between_chunks();
    test_disk_credit_window(true, 2U, 2U);
    test_disk_credit_window(true, 2U, 8U);
    test_disk_credit_window(false, 2U, 8U);
    test_disk_credit_window(false, 8U, 128U);
    (void)printf("mscp multihost checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
