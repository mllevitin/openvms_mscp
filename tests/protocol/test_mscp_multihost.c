/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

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

    /* CMD_REF is connection-local: Alpha may use the same value. */
    command(bytes, 10U, UINT16_C(0x4001), 0x22U, 0U);
    set_transfer(bytes, 512U, 9U);
    log.count = 0U;
    CHECK(mscpd_mscp_target_receive_host(target, alpha,
        (struct mscpd_span){bytes, 36U}, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 0U && mscpd_mscp_target_outstanding(target) == 2U);

    old_vax = vax;
    log.count = 0U;
    CHECK(mscpd_mscp_target_host_detach(target, vax, record_action, &log)
        == MSCPD_MSCP_TARGET_OK);
    CHECK(log.count == 1U && log.actions[0].type == MSCPD_MSCP_ACTION_CANCEL_STORAGE);
    CHECK(same_host(log.actions[0].host, old_vax));
    CHECK(!mscpd_mscp_target_host_online(target, old_vax));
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

int main(void)
{
    test_single_host_capacity_is_explicit();
    test_multihost_target();
    (void)printf("mscp multihost checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
