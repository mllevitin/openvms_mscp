/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/target.h"

#include "mscpd/mscp/limits.h"
#include "mscpd/wire/mscp.h"

#include <stdlib.h>
#include <string.h>

#define MSCP_OP_ABORT UINT8_C(0x01)
#define MSCP_OP_GTCMD UINT8_C(0x02)
#define MSCP_OP_GTUNT UINT8_C(0x03)
#define MSCP_OP_STCON UINT8_C(0x04)
#define MSCP_OP_GTUNM UINT8_C(0x07)
#define MSCP_OP_AVAIL UINT8_C(0x08)
#define MSCP_OP_ONLIN UINT8_C(0x09)
#define MSCP_OP_STUNT UINT8_C(0x0a)
#define MSCP_OP_DTACP UINT8_C(0x0b)
#define MSCP_OP_CMPCD UINT8_C(0x11)
#define MSCP_OP_ERASE UINT8_C(0x12)
#define MSCP_OP_FLUSH UINT8_C(0x13)
#define MSCP_OP_COMP UINT8_C(0x20)
#define MSCP_OP_READ UINT8_C(0x21)
#define MSCP_OP_WRITE UINT8_C(0x22)
#define MSCP_OP_TERCO UINT8_C(0x30)

#define MSCP_ST_SUCC UINT16_C(0)
#define MSCP_ST_ICMD UINT16_C(1)
#define MSCP_ST_ABRTD UINT16_C(2)
#define MSCP_ST_OFFLN UINT16_C(3)
#define MSCP_ST_OFFLN_NOVOL UINT16_C(0x0023)
#define MSCP_ST_AVLBL UINT16_C(4)
#define MSCP_ST_WRTPR UINT16_C(6)
#define MSCP_ST_COMP UINT16_C(7)
#define MSCP_ST_HSTBF UINT16_C(9)
#define MSCP_ST_DRIVE UINT16_C(11)

#define MSCP_MD_NXUNT UINT16_C(0x0001)
#define MSCP_MD_SPNDW UINT16_C(0x0001)
#define MSCP_MD_IGNMF UINT16_C(0x0002)
#define MSCP_MD_SEREC UINT16_C(0x0100)
#define MSCP_MD_SECOR UINT16_C(0x0200)
#define MSCP_MD_EXPRS UINT16_C(0x8000)
#define MSCP_MD_CLSEX UINT16_C(0x2000)
#define MSCP_MD_COMP UINT16_C(0x4000)
#define MSCP_CF_REPLC UINT16_C(0x8000)
#define MSCP_UF_REPLC UINT16_C(0x8000)
#define MSCP_UF_RMVBL UINT16_C(0x0080)
#define MSCP_UF_WRTPS UINT16_C(0x1000)
#define MSCP_MEDIA_GENERIC_DU UINT32_C(0x25495c00)
#define MSCP_DEVICE_DUA UINT16_C(0x12a1)
#define MSCP_CONTROLLER_CLASS UINT8_C(1)
#define MSCP_DISK_CLASS UINT8_C(2)
/* Keep the HSC virtual drive identity stable across changes of media. */
#define MSCP_HSC_DRIVE_MODEL UINT8_C(5)
#define MSCP_MODEL_HSC50 UINT8_C(1)
#define MSCP_MODEL_EMULA UINT8_C(4)
#define MSCP_EMULATOR_MIN_HARDWARE_REVISION UINT8_C(5)

struct request {
    bool used;
    uint32_t generation;
    struct mscpd_mscp_host_handle host;
    enum mscpd_mscp_request_state state;
    uint8_t opcode;
    uint32_t command_reference;
    uint16_t unit;
    uint32_t byte_count;
    uint32_t completed_bytes;
    uint32_t chunk_bytes;
    bool verify;
    uint32_t logical_block;
    uint32_t remote_buffer_offset;
    uint32_t remote_buffer_name;
    uint32_t remote_connection;
    uint32_t progress;
    bool detached;
    bool abort_requested;
    bool end_committed;
    uint32_t abort_command_reference;
    /* After a compare READ is delivered or a compare WRITE is durable,
     * fetch the host buffer and compare it with a fresh read of the unit. */
    enum { COMPARE_NONE = 0, COMPARE_FETCH, COMPARE_CHECK } compare_phase;
    bool compare_retried;
    bool suppress_recovery;
    bool own_error_log;
    uint16_t last_log_sequence;
};

struct host_state {
    size_t queued;
    uint32_t generation;
    uint16_t log_flags;
    bool configured;
    bool terminating;
};

struct write_range {
    uint64_t offset;
    uint32_t bytes;
};

struct pending_command {
    struct write_range write;
    struct target_unit *unit;
    struct pending_command *previous;
    struct pending_command *next;
    struct mscpd_mscp_host_handle host;
    uint32_t reference;
    uint8_t opcode;
    bool verify;
    size_t size;
    uint8_t bytes[MSCPD_MSCP_TARGET_MESSAGE_MAX];
};

struct target_unit {
    struct pending_command *first;
    struct pending_command *last;
    size_t running;
    size_t plain_reads;
    size_t write_count;
    struct request *writes[MSCPD_MSCP_TARGET_MAX_COMMANDS];
    uint16_t wire_unit;
    struct mscpd_mscp_unit_config config;
    struct mscpd_mscp_unit_access *access;
    bool controller_replacement;
    bool faulted;
    bool no_volume;
};

struct mscpd_mscp_target {
    struct mscpd_mscp_target_config config;
    struct target_unit units[MSCPD_MSCP_TARGET_MAX_UNITS];
    uint16_t unit_prefix;
    size_t next_unit;
    uint16_t next_log_sequence;
    bool dispatching;
    size_t outstanding;
    size_t queued;
    struct host_state hosts[MSCPD_MSCP_ACCESS_MAX_HOSTS];
    struct request requests[MSCPD_MSCP_TARGET_MAX_COMMANDS];
    struct pending_command pending[];
};

static uint64_t identifier_from_system(
    const uint8_t system_id[6],
    uint8_t model,
    uint8_t device_class
)
{
    uint64_t result = 0U;
    size_t index;

    for (index = 0U; index < 6U; ++index) {
        result |= (uint64_t)system_id[index] << (index * 8U);
    }
    result |= (uint64_t)model << 48U;
    result |= (uint64_t)device_class << 56U;
    return result;
}

/* MSCP identifiers have a 48-bit number, an 8-bit model and an 8-bit class. */
static bool is_hsc50(const struct mscpd_mscp_target_config *config)
{
    return (uint8_t)(config->controller_identifier >> 56U) == MSCP_CONTROLLER_CLASS
        && (uint8_t)(config->controller_identifier >> 48U) == MSCP_MODEL_HSC50;
}

static struct mscpd_mscp_target_config controller_config(
    const uint8_t local_system_id[6], uint8_t allocation_class, uint8_t model
)
{
    struct mscpd_mscp_target_config config;
    static const uint8_t zero_id[6];
    const uint8_t *system_id = local_system_id == NULL ? zero_id : local_system_id;

    memset(&config, 0, sizeof(config));
    config.maximum_commands = MSCPD_MSCP_TARGET_MAX_COMMANDS;
    config.maximum_hosts = 1U;
    config.credits_per_host = MSCPD_MSCP_CREDITS_DEFAULT;
    config.allocation_class = allocation_class;
    config.controller_timeout = 20U;
    config.controller_identifier = identifier_from_system(system_id, model, MSCP_CONTROLLER_CLASS);
    return config;
}

struct mscpd_mscp_target_config mscpd_mscp_target_config_init(
    const uint8_t local_system_id[6], uint8_t allocation_class)
{
    return controller_config(local_system_id, allocation_class, MSCP_MODEL_EMULA);
}

struct mscpd_mscp_target_config mscpd_mscp_target_config_hsc50(
    const uint8_t local_system_id[6], uint8_t allocation_class)
{
    return controller_config(local_system_id, allocation_class, MSCP_MODEL_HSC50);
}

static bool valid_disk(const struct mscpd_mscp_target_config *config,
    const struct mscpd_mscp_unit_config *unit, size_t prior_count)
{
    if (unit->unit_number == 0U
        || unit->unit_number > MSCPD_MSCP_TARGET_MAX_UNIT_NUMBER
        || unit->track == 0U || unit->group == 0U || unit->cylinder == 0U
        || unit->track > UINT8_MAX || unit->group > UINT8_MAX / unit->cylinder
        || unit->maximum_lbn / ((uint32_t)unit->track * unit->group * unit->cylinder) >= UINT16_MAX
        || unit->media_identifier == 0U
        || unit->unit_identifier == 0U) {
        return false;
    }
    if (is_hsc50(config)) {
        /* An EMULA SLUN tuple must never be exposed as a disk identifier. */
        if ((uint8_t)(unit->unit_identifier >> 56U) != MSCP_DISK_CLASS
            || (uint8_t)(unit->unit_identifier >> 48U) == 0U) {
            return false;
        }
        for (size_t prior = 0U; prior < prior_count; ++prior) {
            if (unit->unit_identifier == config->units[prior].unit_identifier) {
                return false;
            }
        }
    }
    return true;
}

static bool add_disk(struct mscpd_mscp_target_config *config, struct mscpd_mscp_unit_config unit)
{
    size_t index;

    if (config->unit_count >= MSCPD_MSCP_TARGET_MAX_UNITS
        || !valid_disk(config, &unit, config->unit_count)) {
        return false;
    }
    for (index = 0U; index < config->unit_count; ++index) {
        if (config->units[index].unit_number == unit.unit_number) {
            return false;
        }
        if (config->units[index].unit_number > unit.unit_number) {
            break;
        }
    }
    memmove(&config->units[index + 1U], &config->units[index],
        (config->unit_count - index) * sizeof(config->units[0]));
    config->units[index] = unit;
    ++config->unit_count;
    return true;
}

bool mscpd_mscp_target_config_add_hsc_disk(struct mscpd_mscp_target_config *config,
    const struct mscpd_mscp_unit_config *disk)
{
    return config != NULL && disk != NULL && is_hsc50(config) && add_disk(config, *disk);
}

bool mscpd_mscp_target_config_add_unit(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable
)
{
    return mscpd_mscp_target_config_add_unit_with_media(
        config, unit_number, maximum_lbn, writable, false);
}

bool mscpd_mscp_target_config_add_unit_with_media(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable,
    bool removable
)
{
    return mscpd_mscp_target_config_add_profiled_unit(config, unit_number,
        maximum_lbn, writable, removable, NULL);
}

static void generic_geometry(struct mscpd_mscp_unit_config *unit, uint32_t maximum_lbn)
{
    /* Keep the original geometry while it fits. ONLINE always reports the
     * exact block count, even when the final cylinder is incomplete. */
    unit->track = 128U;
    unit->group = 32U;
    unit->cylinder = 1U;
    while (maximum_lbn / ((uint32_t)unit->track * unit->group) >= UINT16_MAX) {
        if (unit->group < 128U) {
            unit->group *= 2U;
        } else if (unit->group == 128U) {
            unit->group = UINT8_MAX;
        } else {
            unit->track = UINT8_MAX;
        }
    }
}

bool mscpd_mscp_target_config_add_profiled_unit(
    struct mscpd_mscp_target_config *config,
    uint16_t unit_number,
    uint32_t maximum_lbn,
    bool writable,
    bool removable,
    const struct mscpd_drive_profile *drive
)
{
    struct mscpd_mscp_unit_config unit;
    uint8_t model = MSCP_HSC_DRIVE_MODEL;

    if (config == NULL || maximum_lbn >= MSCPD_MSCP_GEOMETRY_MAX_BLOCKS) {
        return false;
    }
    memset(&unit, 0, sizeof(unit));
    unit.unit_number = unit_number;
    unit.maximum_lbn = maximum_lbn;
    if (drive != NULL) {
        if (!is_hsc50(config) || removable || maximum_lbn + 1U != drive->blocks) {
            return false;
        }
        unit.track = drive->sectors_per_track;
        unit.group = 1U;
        unit.cylinder = drive->tracks_per_cylinder;
        unit.media_identifier = drive->media_identifier;
        model = drive->model;
    } else {
        unit.media_identifier = MSCP_MEDIA_GENERIC_DU;
        generic_geometry(&unit, maximum_lbn);
    }
    if (is_hsc50(config)) {
        unit.volume_serial = ((uint32_t)config->allocation_class << 16U) | unit_number;
        unit.unit_identifier = (uint64_t)MSCP_DISK_CLASS << 56U
            | (uint64_t)model << 48U | unit.volume_serial;
    } else {
        unit.volume_serial = UINT32_C(0x00001350) + unit_number - 1U;
        unit.unit_identifier = (uint64_t)config->allocation_class
            | (uint64_t)unit_number << 32U
            | (uint64_t)MSCP_DEVICE_DUA << 48U;
    }
    unit.writable = writable;
    unit.removable = removable;
    return add_disk(config, unit);
}

struct mscpd_mscp_target_config mscpd_mscp_target_ro_config(
    const uint8_t local_system_id[6],
    uint8_t allocation_class,
    uint32_t maximum_lbn
)
{
    struct mscpd_mscp_target_config config =
        mscpd_mscp_target_config_init(local_system_id, allocation_class);

    (void)mscpd_mscp_target_config_add_unit(&config, 1U, maximum_lbn, false);
    return config;
}

bool mscpd_mscp_target_config_valid(const struct mscpd_mscp_target_config *config)
{
    size_t index;

    if (config == NULL || config->maximum_commands == 0U
        || config->maximum_commands > MSCPD_MSCP_TARGET_MAX_COMMANDS
        || (config->credits_per_host != 0U
            && config->credits_per_host < MSCPD_MSCP_CREDITS_MIN)
        || config->credits_per_host > MSCPD_MSCP_CREDITS_MAX
        || config->maximum_hosts == 0U
        || config->maximum_hosts > MSCPD_MSCP_ACCESS_MAX_HOSTS
        || config->allocation_class == 0U || config->unit_count == 0U
        || config->unit_count > MSCPD_MSCP_TARGET_MAX_UNITS
        || config->controller_timeout == 0U
        || config->controller_identifier == 0U) {
        return false;
    }
    for (index = 0U; index < config->unit_count; ++index) {
        const struct mscpd_mscp_unit_config *unit = &config->units[index];

        if (!valid_disk(config, unit, index)
            || (index != 0U
                && config->units[index - 1U].unit_number >= unit->unit_number)) {
            return false;
        }
    }
    return true;
}

enum mscpd_mscp_target_status mscpd_mscp_target_create(
    const struct mscpd_mscp_target_config *config,
    struct mscpd_mscp_target **result
)
{
    struct mscpd_mscp_target *target;
    uint16_t credits;
    size_t waiting_slots;

    if (result == NULL || !mscpd_mscp_target_config_valid(config)) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    *result = NULL;
    /* At most one disk connection per host. Each queued message holds its
     * incoming SCS credit until a reply is prepared or sent. */
    credits = config->credits_per_host != 0U
        ? config->credits_per_host : MSCPD_MSCP_CREDITS_DEFAULT;
    waiting_slots = (size_t)config->maximum_hosts * credits;
    target = calloc(1U, sizeof(*target) + waiting_slots * sizeof(target->pending[0]));
    if (target == NULL) {
        return MSCPD_MSCP_TARGET_CAPACITY;
    }
    target->config = *config;
    target->config.credits_per_host = credits;
    target->unit_prefix = is_hsc50(config) ? 0U : MSCPD_MSCP_SLUN;
    for (size_t index = 0U; index < config->unit_count; ++index) {
        target->units[index].config = config->units[index];
        target->units[index].controller_replacement = is_hsc50(config);
        target->units[index].wire_unit = mscpd_mscp_target_wire_unit(target,
            config->units[index].unit_number);
        if (mscpd_mscp_unit_access_create(config->maximum_hosts,
            &target->units[index].access) != MSCPD_MSCP_ACCESS_OK) {
            while (index != 0U) {
                --index;
                mscpd_mscp_unit_access_destroy(target->units[index].access);
            }
            free(target);
            return MSCPD_MSCP_TARGET_CAPACITY;
        }
    }
    *result = target;
    return MSCPD_MSCP_TARGET_OK;
}

void mscpd_mscp_target_destroy(struct mscpd_mscp_target *target)
{
    if (target != NULL) {
        for (size_t index = 0U; index < target->config.unit_count; ++index) {
            mscpd_mscp_unit_access_destroy(target->units[index].access);
        }
        memset(target, 0, sizeof(*target));
        free(target);
    }
}

static bool host_equal(
    struct mscpd_mscp_host_handle left,
    struct mscpd_mscp_host_handle right
)
{
    return left.slot == right.slot && left.generation == right.generation;
}

static struct host_state *host_state_from_handle(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
)
{
    if (target == NULL || host.slot >= target->config.maximum_hosts
        || !mscpd_mscp_unit_access_host_attached(target->units[0].access, host)
        || target->hosts[host.slot].generation != host.generation) {
        return NULL;
    }
    return &target->hosts[host.slot];
}

enum mscpd_mscp_target_status mscpd_mscp_target_host_attach(
    struct mscpd_mscp_target *target,
    uint64_t host_identity,
    struct mscpd_mscp_host_handle *result
)
{
    enum mscpd_mscp_access_status status;
    struct mscpd_mscp_host_handle first = {0U, 0U};
    size_t index;

    if (target == NULL || result == NULL) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    for (index = 0U; index < target->config.unit_count; ++index) {
        struct mscpd_mscp_host_handle current;

        status = mscpd_mscp_unit_access_attach(target->units[index].access,
            host_identity, &current);
        if (status != MSCPD_MSCP_ACCESS_OK
            || (index != 0U && !host_equal(first, current))) {
            if (status == MSCPD_MSCP_ACCESS_OK) {
                (void)mscpd_mscp_unit_access_detach(
                    target->units[index].access, current);
            }
            while (index != 0U) {
                --index;
                (void)mscpd_mscp_unit_access_detach(
                    target->units[index].access, first);
            }
            return status == MSCPD_MSCP_ACCESS_CAPACITY
                ? MSCPD_MSCP_TARGET_CAPACITY : MSCPD_MSCP_TARGET_INVALID;
        }
        if (index == 0U) {
            first = current;
        }
    }
    *result = first;
    memset(&target->hosts[result->slot], 0, sizeof(target->hosts[result->slot]));
    target->hosts[result->slot].generation = result->generation;
    return MSCPD_MSCP_TARGET_OK;
}

struct routed_action {
    struct mscpd_mscp_host_handle host;
    mscpd_mscp_action_fn action;
    void *context;
};

static void emit_routed_action(
    void *context,
    const struct mscpd_mscp_action *action
)
{
    struct routed_action *route = context;
    struct mscpd_mscp_action emitted = *action;

    emitted.host = route->host;
    route->action(route->context, &emitted);
}

static void emit(
    enum mscpd_mscp_action_type type,
    const struct mscpd_mscp_action *source,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_action emitted;

    if (action == NULL) {
        return;
    }
    if (source == NULL) {
        memset(&emitted, 0, sizeof(emitted));
    } else {
        emitted = *source;
    }
    emitted.type = type;
    action(context, &emitted);
}

uint16_t mscpd_mscp_target_wire_unit(const struct mscpd_mscp_target *target,
    uint16_t unit_number)
{
    return (uint16_t)(target->unit_prefix | unit_number);
}

static struct target_unit *find_unit(
    struct mscpd_mscp_target *target,
    uint16_t wire_unit
)
{
    size_t index;

    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].wire_unit == wire_unit) {
            return &target->units[index];
        }
    }
    return NULL;
}

bool mscpd_mscp_target_set_removable_media(struct mscpd_mscp_target *target,
    uint16_t wire_unit, uint64_t blocks)
{
    struct target_unit *unit = target != NULL ? find_unit(target, wire_unit) : NULL;

    if (unit == NULL || !unit->config.removable || unit->config.writable
        || blocks > MSCPD_MSCP_GEOMETRY_MAX_BLOCKS
        || unit->first != NULL || unit->running != 0U
        || mscpd_mscp_unit_access_any_online(unit->access)) {
        return false;
    }
    unit->no_volume = blocks == 0U;
    unit->faulted = false;
    unit->config.maximum_lbn = blocks != 0U ? (uint32_t)(blocks - 1U) : 0U;
    generic_geometry(&unit->config, unit->config.maximum_lbn);
    return true;
}

static const struct target_unit *find_unit_const(
    const struct mscpd_mscp_target *target,
    uint16_t wire_unit
)
{
    size_t index;

    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].wire_unit == wire_unit) {
            return &target->units[index];
        }
    }
    return NULL;
}

static struct target_unit *find_next_unit(
    struct mscpd_mscp_target *target,
    uint16_t requested
)
{
    size_t index;

    for (index = 0U; index < target->config.unit_count; ++index) {
        if (target->units[index].config.unit_number >= requested) {
            return &target->units[index];
        }
    }
    return NULL;
}

static bool transfer_descriptor_valid(const struct mscpd_mscp_transfer *transfer)
{
    return transfer->byte_count <= MSCPD_MSCP_MAX_DATA_BYTES
        && transfer->buffer_name != 0U && transfer->remote_connection != 0U
        && transfer->buffer_offset <= UINT32_MAX - transfer->byte_count;
}

/* Callers handle a successful zero-length command before consulting its LBN. */
static bool transfer_fits_unit(const struct mscpd_mscp_transfer *transfer, uint32_t maximum_lbn)
{
    return transfer->logical_block <= maximum_lbn
        && (transfer->byte_count - 1U) / MSCPD_STORAGE_BLOCK_SIZE <= maximum_lbn - transfer->logical_block;
}

/* A multi-chunk WRITE owns the unit until its final completion. Only
 * single-buffer writes are eligible for a shared durability barrier. */
static bool groupable_write(const struct mscpd_mscp_message *command)
{
    return command->header.opcode == MSCP_OP_WRITE && command->header.modifier_status == 0U
        && command->transfer.byte_count > 0U
        && command->transfer.byte_count <= MSCPD_STORAGE_MAX_TRANSFER;
}

static struct write_range plain_write_range(const struct mscpd_mscp_message *command,
    const struct target_unit *unit)
{
    struct write_range range = {0};
    if (groupable_write(command) && transfer_descriptor_valid(&command->transfer)
        && transfer_fits_unit(&command->transfer, unit->config.maximum_lbn)) {
        range.offset = (uint64_t)command->transfer.logical_block * MSCPD_STORAGE_BLOCK_SIZE;
        range.bytes = command->transfer.byte_count;
    }
    return range;
}

static bool can_dispatch(
    const struct mscpd_mscp_target *target,
    const struct target_unit *unit,
    uint8_t opcode,
    bool verify,
    struct write_range write,
    struct mscpd_mscp_host_handle host
)
{
    if (target->outstanding >= target->config.maximum_commands) {
        return false;
    }
    if (unit->running == 0U || (!unit->config.writable && opcode == MSCP_OP_READ)) {
        return true;
    }
    /* Only a consecutive run of ordinary reads may overlap on a writable
     * disk. A verified read owns the disk through the comparison phase. */
    if (opcode == MSCP_OP_READ) {
        return !verify && unit->plain_reads == unit->running && !unit->faulted
            && mscpd_mscp_unit_access_host_online(unit->access, host);
    }
    if (write.bytes == 0U || unit->write_count != unit->running || unit->faulted
        || !mscpd_mscp_unit_access_host_online(unit->access, host)) {
        return false;
    }
    for (size_t i = 0U; i < unit->write_count; ++i) {
        const struct request *earlier = unit->writes[i];
        uint64_t offset = (uint64_t)earlier->logical_block * MSCPD_STORAGE_BLOCK_SIZE;
        if (write.offset < offset + earlier->byte_count && offset < write.offset + write.bytes) {
            return false;
        }
    }
    return true;
}

/* Each connection owns a slice of the descriptor pool. Each disk owns the
 * FIFO linking its waiting commands across all connections. */
static struct pending_command *host_commands(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
)
{
    return &target->pending[(size_t)host.slot * target->config.credits_per_host];
}

static struct pending_command *find_pending(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint32_t reference
)
{
    if (target->hosts[host.slot].queued != 0U) {
        struct pending_command *entries = host_commands(target, host);
        for (size_t i = 0U; i < target->config.credits_per_host; ++i) {
            if (entries[i].unit != NULL && entries[i].reference == reference) {
                return &entries[i];
            }
        }
    }
    return NULL;
}

static enum mscpd_mscp_target_status enqueue_command(
    struct mscpd_mscp_target *target,
    struct target_unit *unit,
    struct mscpd_mscp_host_handle host,
    const struct mscpd_mscp_message *command,
    struct mscpd_span raw
)
{
    struct pending_command *entries = host_commands(target, host);

    if (raw.size > sizeof(entries[0].bytes)) {
        return MSCPD_MSCP_TARGET_CAPACITY;
    }
    for (size_t i = 0U; i < target->config.credits_per_host; ++i) {
        struct pending_command *entry = &entries[i];

        if (entry->unit != NULL) {
            continue;
        }
        entry->unit = unit;
        entry->host = host;
        entry->reference = command->header.command_reference;
        entry->opcode = command->header.opcode;
        entry->verify = (command->header.modifier_status & MSCP_MD_COMP) != 0U;
        entry->write = plain_write_range(command, unit);
        entry->size = raw.size;
        memcpy(entry->bytes, raw.data, raw.size);
        entry->next = NULL;
        entry->previous = unit->last;
        if (unit->last != NULL) {
            unit->last->next = entry;
        } else {
            unit->first = entry;
        }
        unit->last = entry;
        ++target->hosts[host.slot].queued;
        ++target->queued;
        return MSCPD_MSCP_TARGET_OK;
    }
    return MSCPD_MSCP_TARGET_CAPACITY;
}

static void remove_pending(struct mscpd_mscp_target *target, struct pending_command *entry)
{
    if (entry->previous != NULL) {
        entry->previous->next = entry->next;
    } else {
        entry->unit->first = entry->next;
    }
    if (entry->next != NULL) {
        entry->next->previous = entry->previous;
    } else {
        entry->unit->last = entry->previous;
    }
    --target->hosts[entry->host.slot].queued;
    --target->queued;
    entry->unit = NULL;
}

static bool put_header(
    uint8_t *bytes,
    size_t size,
    uint32_t command_reference,
    uint16_t unit,
    uint8_t opcode,
    uint16_t status
)
{
    struct mscpd_mut_span output = {bytes, size};

    if (bytes == NULL || size < MSCPD_MSCP_BASIC_SIZE) {
        return false;
    }
    memset(bytes, 0, size);
    if (mscpd_wire_write_le32(output, 0U, command_reference) != MSCPD_WIRE_OK
        || mscpd_wire_write_le16(output, 4U, unit) != MSCPD_WIRE_OK
        || mscpd_wire_write_le16(output, 6U, 0U) != MSCPD_WIRE_OK
        || mscpd_wire_write_le16(output, 10U, status) != MSCPD_WIRE_OK) {
        return false;
    }
    bytes[8] = (uint8_t)(opcode | UINT8_C(0x80));
    return true;
}

static void basic_end(
    struct mscpd_mscp_action *result,
    uint32_t command_reference,
    uint16_t unit,
    uint8_t opcode,
    uint16_t status,
    size_t size
)
{
    memset(result, 0, sizeof(*result));
    result->message_size = size;
    (void)put_header(result->message, size, command_reference, unit, opcode, status);
}

static void invalid_end(
    const uint8_t *command,
    size_t command_size,
    size_t field_offset,
    struct mscpd_mscp_action *result
)
{
    uint32_t command_reference = 0U;
    uint16_t unit = 0U;
    uint8_t opcode = command_size > 8U ? command[8] & UINT8_C(0x3f) : 0U;
    struct mscpd_span input = {command, command_size};
    uint16_t status = (uint16_t)(MSCP_ST_ICMD | ((field_offset & 0xffU) << 8U));

    if (command_size >= 4U) {
        (void)mscpd_wire_read_le32(input, 0U, &command_reference);
    }
    if (command_size >= 6U) {
        (void)mscpd_wire_read_le16(input, 4U, &unit);
    }
    basic_end(result, command_reference, unit, opcode, status, 36U);
}

static void unit_characteristics(
    const struct target_unit *unit,
    struct mscpd_mscp_action *result,
    uint32_t command_reference,
    uint8_t opcode,
    uint16_t status,
    bool include_geometry
)
{
    struct mscpd_mscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    end.header.command_reference = command_reference;
    end.header.unit = unit->wire_unit;
    end.header.opcode = opcode;
    end.header.modifier_status = status;
    end.is_end = true;
    end.has_unit_characteristics = true;
    end.wire_size = include_geometry ? 52U : 44U;
    end.unit_characteristics.multiple_unit =
        (uint16_t)(unit->config.unit_number << 8U);
    end.unit_characteristics.unit_flags =
        (unit->config.writable ? 0U : MSCP_UF_WRTPS)
        | (unit->config.removable ? MSCP_UF_RMVBL : 0U)
        | (unit->controller_replacement ? MSCP_UF_REPLC : 0U);
    end.unit_characteristics.unit_identifier = unit->config.unit_identifier;
    end.unit_characteristics.media_identifier = unit->config.media_identifier;
    if (include_geometry) {
        end.unit_characteristics.track = unit->config.track;
        end.unit_characteristics.group = unit->config.group;
        end.unit_characteristics.cylinder = unit->config.cylinder;
        end.unit_characteristics.software_revision = 1U;
    } else {
        /* UNT_SIZE is a block count; maximum_lbn is a local bound. */
        end.unit_characteristics.unit_size = unit->no_volume ? 0U : unit->config.maximum_lbn + 1U;
        end.unit_characteristics.volume_serial = unit->config.volume_serial;
    }
    memset(result, 0, sizeof(*result));
    result->message_size = end.wire_size;
    if (mscpd_mscp_encode(&end,
        (struct mscpd_mut_span){result->message, sizeof(result->message)}, &error)
        != MSCPD_WIRE_OK) {
        result->message_size = 0U;
    }
}

static void terminal_gtunt(
    uint32_t command_reference,
    struct mscpd_mscp_action *result
)
{
    struct mscpd_mscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    end.header.command_reference = command_reference;
    end.header.opcode = MSCP_OP_GTUNT;
    end.header.modifier_status = MSCP_ST_OFFLN;
    end.is_end = true;
    end.has_unit_characteristics = true;
    end.wire_size = 52U;
    memset(result, 0, sizeof(*result));
    result->message_size = end.wire_size;
    if (mscpd_mscp_encode(&end,
        (struct mscpd_mut_span){result->message, sizeof(result->message)}, &error)
        != MSCPD_WIRE_OK) {
        result->message_size = 0U;
    }
}

static struct request *request_from_handle(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle handle
)
{
    struct request *request;

    if (handle.slot >= target->config.maximum_commands) {
        return NULL;
    }
    request = &target->requests[handle.slot];
    if (!request->used || request->generation != handle.generation) {
        return NULL;
    }
    return request;
}

static struct request *allocate_request(
    struct mscpd_mscp_target *target,
    struct target_unit *unit,
    struct mscpd_mscp_host_handle host,
    struct mscpd_mscp_request_handle *handle
)
{
    size_t index;

    if (target->outstanding >= target->config.maximum_commands) {
        return NULL;
    }
    for (index = 0U; index < target->config.maximum_commands; ++index) {
        struct request *request = &target->requests[index];

        if (!request->used) {
            uint32_t generation = request->generation + 1U;

            if (generation == 0U) {
                generation = 1U;
            }
            memset(request, 0, sizeof(*request));
            request->used = true;
            request->generation = generation;
            request->host = host;
            request->unit = unit->wire_unit;
            ++unit->running;
            handle->slot = (uint32_t)index;
            handle->generation = generation;
            ++target->outstanding;
            return request;
        }
    }
    return NULL;
}

static void release_request(struct mscpd_mscp_target *target, struct request *request)
{
    request->used = false;
    request->state = MSCPD_MSCP_REQUEST_FREE;
    ++request->generation;
    if (request->generation == 0U) {
        ++request->generation;
    }
    struct target_unit *unit = find_unit(target, request->unit);
    for (size_t i = 0U; i < unit->write_count; ++i) {
        if (unit->writes[i] == request) {
            --unit->write_count;
            memmove(&unit->writes[i], &unit->writes[i + 1U],
                (unit->write_count - i) * sizeof(unit->writes[0]));
            break;
        }
    }
    if (request->opcode == MSCP_OP_READ && !request->verify) {
        --unit->plain_reads;
    }
    --unit->running;
    --target->outstanding;
}

static struct request *find_command(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint16_t unit,
    uint32_t command_reference,
    struct mscpd_mscp_request_handle *handle
)
{
    size_t index;

    for (index = 0U; index < target->config.maximum_commands; ++index) {
        struct request *request = &target->requests[index];

        if (request->used && host_equal(request->host, host)
            && !request->end_committed && request->unit == unit
            && request->command_reference == command_reference) {
            handle->slot = (uint32_t)index;
            handle->generation = request->generation;
            return request;
        }
    }
    return NULL;
}

bool mscpd_mscp_target_host_busy(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
)
{
    size_t index;

    if (target == NULL || host.slot >= target->config.maximum_hosts
        || target->hosts[host.slot].generation != host.generation) {
        return false;
    }
    for (index = 0U; index < target->config.maximum_commands; ++index) {
        if (target->requests[index].used
            && host_equal(target->requests[index].host, host)) {
            return true;
        }
    }
    return target->hosts[host.slot].queued != 0U;
}

static void clear_unit_online(
    struct mscpd_mscp_target *target,
    struct target_unit *unit
)
{
    size_t index;

    for (index = 0U; index < target->config.maximum_hosts; ++index) {
        struct mscpd_mscp_host_handle host;

        host.slot = (uint32_t)index;
        host.generation = target->hosts[index].generation;
        if (mscpd_mscp_unit_access_host_online(unit->access, host)) {
            (void)mscpd_mscp_unit_access_available(unit->access, host);
        }
    }
}

static void clear_all_online(struct mscpd_mscp_target *target)
{
    size_t index;

    for (index = 0U; index < target->config.unit_count; ++index) {
        clear_unit_online(target, &target->units[index]);
    }
}

static void clear_host_online(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
)
{
    size_t index;

    for (index = 0U; index < target->config.unit_count; ++index) {
        struct mscpd_mscp_unit_access *access = target->units[index].access;

        if (mscpd_mscp_unit_access_host_online(access, host)) {
            (void)mscpd_mscp_unit_access_available(access, host);
        }
    }
}

enum mscpd_mscp_target_status mscpd_mscp_target_host_detach(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    mscpd_mscp_action_fn action,
    void *context
)
{
    size_t index;

    if (host_state_from_handle(target, host) == NULL) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    for (index = 0U; index < target->config.maximum_commands; ++index) {
        struct request *request = &target->requests[index];

        if (request->used && host_equal(request->host, host)) {
            struct mscpd_mscp_request_handle handle;

            handle.slot = (uint32_t)index;
            handle.generation = request->generation;
            if (action != NULL) {
                struct mscpd_mscp_action emitted;

                memset(&emitted, 0, sizeof(emitted));
                emitted.host = host;
                emitted.request = handle;
                emitted.unit = request->unit;
                emitted.type = request->state == MSCPD_MSCP_REQUEST_STORAGE
                    ? MSCPD_MSCP_ACTION_CANCEL_STORAGE
                    : MSCPD_MSCP_ACTION_CANCEL_TRANSFER;
                action(context, &emitted);
            }
            request = request_from_handle(target, handle);
            if (request != NULL && request->state == MSCPD_MSCP_REQUEST_STORAGE
                && request->opcode == MSCP_OP_WRITE && action != NULL) {
                /* Keep the disk fenced until a submitted write actually finishes. */
                request->detached = true;
            } else if (request != NULL) {
                release_request(target, request);
            }
        }
    }
    struct pending_command *entries = host_commands(target, host);
    for (index = 0U; index < target->config.credits_per_host; ++index) {
        if (entries[index].unit != NULL) {
            remove_pending(target, &entries[index]);
        }
    }
    for (index = 0U; index < target->config.unit_count; ++index) {
        if (mscpd_mscp_unit_access_detach(target->units[index].access, host)
            != MSCPD_MSCP_ACCESS_OK) {
            return MSCPD_MSCP_TARGET_BAD_STATE;
        }
    }
    memset(&target->hosts[host.slot], 0, sizeof(target->hosts[host.slot]));
    return MSCPD_MSCP_TARGET_OK;
}

static bool modifier_supported(uint8_t opcode, uint16_t modifier)
{
    if (opcode == MSCP_OP_READ || opcode == MSCP_OP_COMP) {
        /* Express preserves disk order. There is no controller ECC layer. */
        uint16_t allowed = MSCP_MD_CLSEX | MSCP_MD_EXPRS | MSCP_MD_SECOR | MSCP_MD_SEREC;
        if (opcode == MSCP_OP_READ) {
            allowed |= MSCP_MD_COMP;
        }
        return (modifier & (uint16_t)~allowed) == 0U;
    }
    if (opcode == MSCP_OP_WRITE || opcode == MSCP_OP_ERASE) {
        uint16_t allowed = MSCP_MD_COMP | MSCP_MD_CLSEX;
        if (opcode == MSCP_OP_WRITE) {
            allowed |= MSCP_MD_SEREC;
        }
        return (modifier & (uint16_t)~allowed) == 0U;
    }
    if ((opcode == MSCP_OP_ONLIN || opcode == MSCP_OP_STUNT)
        && (modifier & (uint16_t)~(MSCP_MD_CLSEX | MSCP_MD_IGNMF
            | MSCPD_MSCP_MD_EXCAC)) == 0U) {
        return true;
    }
    if (modifier == 0U || modifier == MSCP_MD_CLSEX) {
        return true;
    }
    return (opcode == MSCP_OP_GTUNT && modifier == MSCP_MD_NXUNT)
        || (opcode == MSCP_OP_AVAIL && modifier == MSCP_MD_SPNDW);
}

static size_t transfer_end_size(uint8_t opcode)
{
    return opcode == MSCP_OP_WRITE || opcode == MSCP_OP_ERASE ? 36U : 32U;
}

static bool unit_ordered(uint8_t opcode)
{
    return opcode == MSCP_OP_COMP || opcode == MSCP_OP_READ || opcode == MSCP_OP_WRITE
        || opcode == MSCP_OP_FLUSH || opcode == MSCP_OP_ERASE
        || opcode == MSCP_OP_ONLIN || opcode == MSCP_OP_AVAIL
        || opcode == MSCP_OP_STUNT || opcode == MSCP_OP_DTACP
        || opcode == MSCP_OP_CMPCD;
}

static size_t end_size(uint8_t opcode)
{
    if (opcode == MSCP_OP_ONLIN || opcode == MSCP_OP_STUNT) {
        return 44U;
    }
    if (opcode == MSCP_OP_AVAIL || opcode == MSCP_OP_DTACP) {
        return 12U;
    }
    if (opcode == MSCP_OP_ERASE) {
        return 36U;
    }
    return transfer_end_size(opcode);
}

static uint16_t unit_status(
    const struct target_unit *unit,
    struct mscpd_mscp_host_handle host
)
{
    if (unit->no_volume) {
        return MSCP_ST_OFFLN_NOVOL;
    }
    return unit->faulted ? MSCP_ST_OFFLN
        : mscpd_mscp_unit_access_host_online(unit->access, host)
            ? MSCP_ST_SUCC : MSCP_ST_AVLBL;
}

/* The END refers to the last log generated for the issuing class driver. */
static void emit_request_end(const struct request *request, struct mscpd_mscp_action *end,
    mscpd_mscp_action_fn action, void *context)
{
    if (request->own_error_log) {
        end->message[9] |= MSCPD_MSCP_EF_ERLOG;
        (void)mscpd_wire_write_le16((struct mscpd_mut_span){end->message, end->message_size},
            6U, request->last_log_sequence);
    }
    emit(MSCPD_MSCP_ACTION_SEND_END, end, action, context);
}

static void finish_abort(
    struct mscpd_mscp_target *target,
    struct request *request,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_action emitted;
    struct mscpd_mscp_request_handle handle;

    handle.slot = (uint32_t)(request - target->requests);
    handle.generation = request->generation;

    basic_end(&emitted, request->command_reference, request->unit,
        request->opcode, MSCP_ST_ABRTD, transfer_end_size(request->opcode));
    emitted.request = handle;
    emit_request_end(request, &emitted, action, context);
    basic_end(&emitted, request->abort_command_reference, request->unit,
        MSCP_OP_ABORT, MSCP_ST_SUCC, 16U);
    emitted.request = handle;
    emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
    release_request(target, request);
}

static enum mscpd_mscp_target_status handle_abort(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    const struct mscpd_mscp_message *command,
    struct mscpd_span raw,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_action emitted;
    struct request *request;
    uint32_t target_reference = 0U;

    (void)mscpd_wire_read_le32(raw, 12U, &target_reference);
    struct pending_command *pending = find_pending(target, host, target_reference);
    if (pending != NULL && pending->unit->wire_unit == command->header.unit) {
        basic_end(&emitted, target_reference, command->header.unit,
            pending->opcode, MSCP_ST_ABRTD, end_size(pending->opcode));
        remove_pending(target, pending);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        basic_end(&emitted, command->header.command_reference,
            command->header.unit, MSCP_OP_ABORT, MSCP_ST_SUCC, 16U);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    request = find_command(target, host, command->header.unit,
        target_reference, &handle);
    if (request == NULL) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            MSCP_OP_ABORT, MSCP_ST_SUCC, 16U);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->abort_requested) {
        invalid_end(raw.data, raw.size, 12U, &emitted);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    request->abort_requested = true;
    request->abort_command_reference = command->header.command_reference;
    if (request->state == MSCPD_MSCP_REQUEST_WRITE_READY) {
        memset(&emitted, 0, sizeof(emitted));
        emitted.request = handle;
        emitted.unit = request->unit;
        emit(MSCPD_MSCP_ACTION_RELEASE_WRITE, &emitted, action, context);
        finish_abort(target, request, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->opcode == MSCP_OP_WRITE && request->compare_phase != COMPARE_FETCH
        && request->state == MSCPD_MSCP_REQUEST_TRANSFER) {
        /* ABORT_WRITE is checked after REQUEST_DATA. Consume the
         * already requested payload (or watchdog), but do not start pwrite. */
        return MSCPD_MSCP_TARGET_OK;
    }
    memset(&emitted, 0, sizeof(emitted));
    emitted.request = handle;
    emitted.unit = request->unit;
    emit(request->state == MSCPD_MSCP_REQUEST_STORAGE
        ? MSCPD_MSCP_ACTION_CANCEL_STORAGE : MSCPD_MSCP_ACTION_CANCEL_TRANSFER,
        &emitted, action, context);
    return MSCPD_MSCP_TARGET_OK;
}

static void handle_gtcmd(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    const struct mscpd_mscp_message *command,
    struct mscpd_span raw,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_request_handle handle;
    struct mscpd_mscp_action emitted;
    struct request *request;
    struct mscpd_mut_span output;
    uint32_t target_reference = 0U;
    uint32_t progress = 0U;

    (void)mscpd_wire_read_le32(raw, 12U, &target_reference);
    request = find_command(target, host, command->header.unit,
        target_reference, &handle);
    if (request != NULL) {
        progress = request->progress;
    } else {
        struct pending_command *pending = find_pending(target, host, target_reference);
        if (pending != NULL && pending->unit->wire_unit == command->header.unit) {
            progress = UINT32_MAX;
        }
    }
    basic_end(&emitted, command->header.command_reference, command->header.unit,
        MSCP_OP_GTCMD, MSCP_ST_SUCC, 20U);
    output.data = emitted.message;
    output.size = emitted.message_size;
    (void)mscpd_wire_write_le32(output, 12U, target_reference);
    (void)mscpd_wire_write_le32(output, 16U, progress);
    emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
}

static void read_end(const struct request *request, struct mscpd_mscp_action *result)
{
    struct mscpd_mscp_message end;
    struct mscpd_wire_error error;

    memset(&end, 0, sizeof(end));
    end.header.command_reference = request->command_reference;
    end.header.unit = request->unit;
    end.header.opcode = MSCP_OP_READ;
    end.header.modifier_status = MSCP_ST_SUCC;
    end.is_end = true;
    end.has_transfer = true;
    end.wire_size = 32U;
    end.transfer.byte_count = request->byte_count;
    end.transfer.buffer_offset = request->remote_buffer_offset;
    end.transfer.buffer_name = request->remote_buffer_name;
    end.transfer.remote_connection = request->remote_connection;
    end.transfer.logical_block = request->logical_block;
    memset(result, 0, sizeof(*result));
    result->message_size = end.wire_size;
    (void)mscpd_mscp_encode(&end,
        (struct mscpd_mut_span){result->message, sizeof(result->message)}, &error);
}

/* a large ERASE needs no host buffer. Each bounded chunk is made
 * durable before advancing while the reactor continues serving GTCMD/ABORT. */
static void erase_chunk(struct request *request,
    struct mscpd_mscp_request_handle handle,
    mscpd_mscp_action_fn action, void *context)
{
    struct mscpd_mscp_action emitted;
    request->chunk_bytes = request->byte_count - request->completed_bytes;
    if (request->chunk_bytes > MSCPD_STORAGE_MAX_TRANSFER) {
        request->chunk_bytes = MSCPD_STORAGE_MAX_TRANSFER;
    }
    memset(&emitted, 0, sizeof(emitted));
    emitted.request = handle;
    emitted.unit = request->unit;
    emitted.storage_offset = (uint64_t)request->logical_block
        * MSCPD_STORAGE_BLOCK_SIZE + request->completed_bytes;
    emitted.byte_count = request->chunk_bytes;
    emitted.verify = request->verify;
    emit(MSCPD_MSCP_ACTION_ERASE_STORAGE, &emitted, action, context);
}

static void emit_data_action(
    const struct request *request, struct mscpd_mscp_request_handle handle,
    enum mscpd_mscp_action_type type, mscpd_mscp_action_fn action, void *context
)
{
    struct mscpd_mscp_action emitted = {0};

    if (type == MSCPD_MSCP_ACTION_READ_TRANSFER && !request->verify
        && request->chunk_bytes == request->byte_count - request->completed_bytes) {
        read_end(request, &emitted);
    }
    emitted.request = handle;
    emitted.unit = request->unit;
    emitted.storage_offset = (uint64_t)request->logical_block * MSCPD_STORAGE_BLOCK_SIZE
        + request->completed_bytes;
    emitted.byte_count = request->chunk_bytes;
    emitted.remote_buffer_offset = request->remote_buffer_offset + request->completed_bytes;
    emitted.remote_buffer_name = request->remote_buffer_name;
    emitted.remote_connection = request->remote_connection;
    /* WRITE verification re-fetches the host bytes after durable storage. */
    emitted.verify = request->verify && type != MSCPD_MSCP_ACTION_WRITE_STORAGE;
    emitted.reuse_buffer = request->completed_bytes != 0U || request->compare_retried
        || (type == MSCPD_MSCP_ACTION_COMPARE_TRANSFER && request->verify);
    emit(type, &emitted, action, context);
}

static void fetch_for_compare(
    struct request *request, struct mscpd_mscp_request_handle handle,
    mscpd_mscp_action_fn action, void *context
)
{
    request->state = MSCPD_MSCP_REQUEST_TRANSFER;
    request->compare_phase = COMPARE_FETCH;
    --request->progress;
    emit_data_action(request, handle, MSCPD_MSCP_ACTION_COMPARE_TRANSFER, action, context);
}

/* Keep the original descriptor for the single END. A retry stays on the
 * same chunk. Only fully completed chunks advance both byte offsets. */
static void start_data_chunk(struct request *request, struct mscpd_mscp_request_handle handle,
    mscpd_mscp_action_fn action, void *context)
{
    bool write = request->opcode == MSCP_OP_WRITE;
    uint32_t remaining = request->byte_count - request->completed_bytes;

    request->chunk_bytes = remaining > MSCPD_STORAGE_MAX_TRANSFER
        ? MSCPD_STORAGE_MAX_TRANSFER : remaining;
    request->compare_phase = COMPARE_NONE;
    request->compare_retried = false;
    if (request->opcode == MSCP_OP_COMP) {
        fetch_for_compare(request, handle, action, context);
        return;
    }
    request->state = write ? MSCPD_MSCP_REQUEST_TRANSFER : MSCPD_MSCP_REQUEST_STORAGE;
    emit_data_action(request, handle,
        write ? MSCPD_MSCP_ACTION_WRITE_TRANSFER : MSCPD_MSCP_ACTION_READ_STORAGE, action, context);
}

static bool next_data_chunk(struct request *request, struct mscpd_mscp_request_handle handle,
    mscpd_mscp_action_fn action, void *context)
{
    request->completed_bytes += request->chunk_bytes;
    if (request->completed_bytes == request->byte_count) {
        return false;
    }
    --request->progress;
    start_data_chunk(request, handle, action, context);
    return true;
}

static enum mscpd_mscp_target_status handle_transfer(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    const struct mscpd_mscp_message *command,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_action emitted;
    struct mscpd_mscp_request_handle handle;
    struct request *request;
    struct target_unit *unit;
    uint8_t opcode = command->header.opcode;
    bool write = opcode == MSCP_OP_WRITE;
    bool erase = opcode == MSCP_OP_ERASE;

    unit = find_unit(target, command->header.unit);
    if (unit == NULL || unit->faulted || unit->no_volume) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, unit == NULL ? MSCP_ST_OFFLN : unit_status(unit, host),
            transfer_end_size(opcode));
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (!mscpd_mscp_unit_access_host_online(unit->access, host)) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, MSCP_ST_AVLBL, transfer_end_size(opcode));
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if ((write || erase) && !unit->config.writable) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, MSCP_ST_WRTPR, 36U);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    /* zero-count completes before consulting LBN/buffer descriptor. */
    if (command->transfer.byte_count == 0U) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, MSCP_ST_SUCC, transfer_end_size(opcode));
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (!erase && !transfer_descriptor_valid(&command->transfer)) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, (uint16_t)(MSCP_ST_ICMD | UINT16_C(0x0c00)), transfer_end_size(opcode));
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (!transfer_fits_unit(&command->transfer, unit->config.maximum_lbn)) {
        basic_end(&emitted, command->header.command_reference, command->header.unit,
            opcode, (uint16_t)(MSCP_ST_ICMD
                | (erase || command->transfer.logical_block <= unit->config.maximum_lbn
                    ? UINT16_C(0x0c00) : UINT16_C(0x1c00))), transfer_end_size(opcode));
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    request = allocate_request(target, unit, host, &handle);
    if (request == NULL) {
        emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
        return MSCPD_MSCP_TARGET_CAPACITY;
    }
    request->opcode = opcode;
    request->command_reference = command->header.command_reference;
    request->byte_count = command->transfer.byte_count;
    request->verify = (command->header.modifier_status & MSCP_MD_COMP) != 0U;
    if (opcode == MSCP_OP_READ && !request->verify) {
        ++unit->plain_reads;
    }
    request->suppress_recovery = (command->header.modifier_status & MSCP_MD_SEREC) != 0U;
    request->logical_block = command->transfer.logical_block;
    request->remote_buffer_offset = command->transfer.buffer_offset;
    request->remote_buffer_name = command->transfer.buffer_name;
    request->remote_connection = command->transfer.remote_connection;
    request->progress = UINT32_MAX - 1U;
    if (groupable_write(command)) {
        unit->writes[unit->write_count++] = request;
    }
    if (erase) {
        request->state = MSCPD_MSCP_REQUEST_STORAGE;
        erase_chunk(request, handle, action, context);
    } else {
        start_data_chunk(request, handle, action, context);
    }
    return MSCPD_MSCP_TARGET_OK;
}

enum mscpd_mscp_target_status mscpd_mscp_target_receive_host(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    struct mscpd_span raw,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_message command;
    struct mscpd_wire_error error;
    struct mscpd_mscp_action emitted;
    enum mscpd_wire_status decoded;
    struct host_state *host_state;
    struct routed_action route;
    struct target_unit *unit;
    uint8_t opcode;

    if (target == NULL || raw.data == NULL || action == NULL
        || (host_state = host_state_from_handle(target, host)) == NULL) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    if (host_state->terminating) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    route.host = host;
    route.action = action;
    route.context = context;
    action = emit_routed_action;
    context = &route;
    decoded = mscpd_mscp_decode(raw, &command, &error);
    if (decoded != MSCPD_WIRE_OK) {
        if (raw.size < MSCPD_MSCP_BASIC_SIZE
            || (raw.data[8] & UINT8_C(0xc0)) != 0U) {
            emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
            return MSCPD_MSCP_TARGET_PROTOCOL;
        }
        invalid_end(raw.data, raw.size, error.offset, &emitted);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (command.is_end || command.is_attention) {
        emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
        return MSCPD_MSCP_TARGET_PROTOCOL;
    }
    opcode = command.header.opcode;
    if (!host_state->configured && opcode != MSCP_OP_STCON) {
        emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
        return MSCPD_MSCP_TARGET_PROTOCOL;
    }
    if (!modifier_supported(opcode, command.header.modifier_status)) {
        invalid_end(raw.data, raw.size, 10U, &emitted);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    unit = find_unit(target, command.header.unit);
    if (!target->dispatching && unit != NULL && unit_ordered(opcode)) {
        struct mscpd_mscp_request_handle duplicate;
        size_t awaiting_reply = host_state->queued;

        if (find_command(target, host, command.header.unit,
                command.header.command_reference, &duplicate) != NULL
            || find_pending(target, host, command.header.command_reference) != NULL) {
            return MSCPD_MSCP_TARGET_PROTOCOL;
        }
        for (size_t index = 0U; index < target->config.maximum_commands; ++index) {
            const struct request *request = &target->requests[index];

            /* A READ end returns credit before its final transport ACK. */
            if (request->used && !request->end_committed
                && host_equal(request->host, host)) {
                ++awaiting_reply;
            }
        }
        if (awaiting_reply >= target->config.credits_per_host) {
            return MSCPD_MSCP_TARGET_CAPACITY;
        }
        if (target->queued != 0U
            || !can_dispatch(target, unit, opcode,
                (command.header.modifier_status & MSCP_MD_COMP) != 0U,
                plain_write_range(&command, unit), host)) {
            return enqueue_command(target, unit, host, &command, raw);
        }
    }
    switch (opcode) {
    case MSCP_OP_STCON: {
        struct mscpd_mscp_message end;
        struct mscpd_wire_error wire_error;

        if (command.header.modifier_status != 0U || command.stcon.version != 0U
            || mscpd_mscp_target_host_busy(target, host)) {
            invalid_end(raw.data, raw.size,
                command.stcon.version != 0U ? 12U : 10U, &emitted);
            emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
            return MSCPD_MSCP_TARGET_OK;
        }
        host_state->configured = true;
        host_state->log_flags = command.stcon.controller_flags & (MSCPD_MSCP_CF_THIS | MSCPD_MSCP_CF_OTHER);
        clear_host_online(target, host);
        memset(&end, 0, sizeof(end));
        end.header.command_reference = command.header.command_reference;
        end.header.unit = target->config.allocation_class;
        end.header.opcode = MSCP_OP_STCON;
        end.is_end = true;
        end.has_stcon = true;
        end.wire_size = 28U;
        end.stcon.version = 0U;
        end.stcon.controller_flags = host_state->log_flags;
        if (is_hsc50(&target->config)) {
            /* The underlying storage owns bad blocks. No host RCT exists. */
            end.stcon.controller_flags |= MSCP_CF_REPLC;
        }
        if (target->config.maximum_hosts > 1U) {
            end.stcon.controller_flags |= MSCPD_MSCP_CF_MLTHS;
        }
        end.stcon.timeout = target->config.controller_timeout;
        end.stcon.software_revision = 1U;
        end.stcon.hardware_revision = MSCP_EMULATOR_MIN_HARDWARE_REVISION;
        end.stcon.identifier_or_time = target->config.controller_identifier;
        memset(&emitted, 0, sizeof(emitted));
        emitted.message_size = end.wire_size;
        if (mscpd_mscp_encode(&end,
            (struct mscpd_mut_span){emitted.message, sizeof(emitted.message)},
            &wire_error) != MSCPD_WIRE_OK) {
            emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
            return MSCPD_MSCP_TARGET_PROTOCOL;
        }
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    case MSCP_OP_GTUNT:
        if (command.header.modifier_status == MSCP_MD_NXUNT) {
            uint16_t requested = command.header.unit & (uint16_t)~target->unit_prefix;
            struct target_unit *next = find_next_unit(target, requested);

            if (next == NULL) {
                terminal_gtunt(command.header.command_reference, &emitted);
            } else {
                unit_characteristics(next, &emitted,
                    command.header.command_reference, MSCP_OP_GTUNT,
                    unit_status(next, host), true);
            }
        } else if (unit != NULL) {
            unit_characteristics(unit, &emitted,
                command.header.command_reference, MSCP_OP_GTUNT,
                unit_status(unit, host), true);
        } else {
            terminal_gtunt(command.header.command_reference, &emitted);
        }
        if (emitted.message_size == 0U) {
            emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
            return MSCPD_MSCP_TARGET_PROTOCOL;
        }
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_ONLIN:
        if (unit == NULL || unit->faulted || unit->no_volume) {
            basic_end(&emitted, command.header.command_reference,
                command.header.unit, opcode, unit == NULL ? MSCP_ST_OFFLN : unit_status(unit, host),
                44U);
        } else {
            enum mscpd_mscp_access_status access_status =
                mscpd_mscp_unit_access_online(unit->access, host,
                    (command.header.modifier_status & MSCPD_MSCP_MD_EXCAC) != 0U);
            uint16_t status = MSCP_ST_SUCC;

            if (access_status == MSCPD_MSCP_ACCESS_EXCLUSIVE_USE) {
                status = MSCPD_MSCP_ST_OFFLN_EXUSE;
            } else if (access_status == MSCPD_MSCP_ACCESS_ALREADY_ONLINE) {
                status = UINT16_C(0x0100);
            } else if (access_status != MSCPD_MSCP_ACCESS_OK) {
                return MSCPD_MSCP_TARGET_BAD_STATE;
            }
            unit_characteristics(unit, &emitted,
                command.header.command_reference, opcode, status, false);
        }
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_STUNT:
        if (unit == NULL) {
            basic_end(&emitted, command.header.command_reference,
                command.header.unit, opcode, MSCP_ST_OFFLN, 44U);
        } else {
            unit_characteristics(unit, &emitted,
                command.header.command_reference, opcode,
                unit_status(unit, host), false);
        }
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_AVAIL:
        if (unit == NULL) {
            basic_end(&emitted, command.header.command_reference,
                command.header.unit, opcode, MSCP_ST_OFFLN, 12U);
        } else {
            /* MD_SPNDW releases the unit; a file image has no spindle.
             * The file stays open and locked until runtime shutdown. */
            if (mscpd_mscp_unit_access_host_online(unit->access, host)) {
                (void)mscpd_mscp_unit_access_available(unit->access, host);
            }
            basic_end(&emitted, command.header.command_reference,
                command.header.unit, opcode, MSCP_ST_SUCC, 12U);
        }
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_DTACP:
        basic_end(&emitted, command.header.command_reference,
            command.header.unit, opcode, MSCP_ST_SUCC, 12U);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_CMPCD:
        basic_end(&emitted, command.header.command_reference,
            command.header.unit, opcode, MSCP_ST_SUCC, 32U);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_FLUSH: {
        struct mscpd_mscp_request_handle handle;
        struct request *request;

        if (unit == NULL || !unit->config.writable
            || !mscpd_mscp_unit_access_host_online(unit->access, host)
            || unit->faulted) {
            basic_end(&emitted, command.header.command_reference, command.header.unit,
                opcode, unit != NULL && !unit->config.writable ? MSCP_ST_SUCC
                    : unit == NULL ? MSCP_ST_OFFLN : unit_status(unit, host), 32U);
            emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
            return MSCPD_MSCP_TARGET_OK;
        }
        request = allocate_request(target, unit, host, &handle);
        if (request == NULL) {
            return MSCPD_MSCP_TARGET_CAPACITY;
        }
        request->opcode = opcode;
        request->state = MSCPD_MSCP_REQUEST_STORAGE;
        request->command_reference = command.header.command_reference;
        request->progress = UINT32_MAX - 1U;
        memset(&emitted, 0, sizeof(emitted));
        emitted.request = handle;
        emitted.unit = request->unit;
        emit(MSCPD_MSCP_ACTION_SYNC_STORAGE, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    case MSCP_OP_COMP:
    case MSCP_OP_READ:
    case MSCP_OP_WRITE:
    case MSCP_OP_ERASE:
        return handle_transfer(target, host, &command, action, context);
    case MSCP_OP_ABORT:
        return handle_abort(target, host, &command, raw, action, context);
    case MSCP_OP_GTCMD:
        handle_gtcmd(target, host, &command, raw, action, context);
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_TERCO:
        if (mscpd_mscp_target_host_busy(target, host)) {
            return MSCPD_MSCP_TARGET_BAD_STATE;
        }
        basic_end(&emitted, command.header.command_reference,
            command.header.unit, opcode, MSCP_ST_SUCC, 36U);
        emit(MSCPD_MSCP_ACTION_TERMINATE, &emitted, action, context);
        host_state->terminating = true;
        return MSCPD_MSCP_TARGET_OK;
    case MSCP_OP_GTUNM:
    default:
        invalid_end(raw.data, raw.size, 8U, &emitted);
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
}

/* Only a contiguous prefix with complete payloads may reach the backend.
 * A submitted prefix stays at the head until every completion has arrived. */
static void submit_ready_writes(
    struct mscpd_mscp_target *target,
    struct target_unit *unit,
    mscpd_mscp_action_fn action,
    void *context
)
{
    if (unit->write_count == 0U || unit->writes[0]->state != MSCPD_MSCP_REQUEST_WRITE_READY) {
        return;
    }
    struct mscpd_mscp_action emitted = {0};
    struct request *first = unit->writes[0];
    emitted.host = first->host;
    emitted.unit = first->unit;
    emitted.request.slot = (uint32_t)(first - target->requests);
    emitted.request.generation = first->generation;
    if (unit->faulted) {
        emitted.type = MSCPD_MSCP_ACTION_RELEASE_WRITE;
        action(context, &emitted);
        basic_end(&emitted, first->command_reference, first->unit, MSCP_OP_WRITE,
            MSCP_ST_DRIVE, transfer_end_size(MSCP_OP_WRITE));
        emitted.host = first->host;
        emitted.request.slot = (uint32_t)(first - target->requests);
        emitted.request.generation = first->generation;
        emit(MSCPD_MSCP_ACTION_SEND_END, &emitted, action, context);
        release_request(target, first);
        return;
    }
    emitted.byte_count = first->byte_count;
    emitted.storage_offset = (uint64_t)first->logical_block * MSCPD_STORAGE_BLOCK_SIZE;
    while (emitted.group_count < unit->write_count) {
        struct request *request = unit->writes[emitted.group_count];
        if (request->state != MSCPD_MSCP_REQUEST_WRITE_READY) {
            break;
        }
        request->state = MSCPD_MSCP_REQUEST_STORAGE;
        emitted.group[emitted.group_count++] = (struct mscpd_mscp_request_handle){
            (uint32_t)(request - target->requests), request->generation
        };
    }
    emitted.type = emitted.group_count == 1U ? MSCPD_MSCP_ACTION_WRITE_STORAGE
        : MSCPD_MSCP_ACTION_WRITE_GROUP;
    action(context, &emitted);
}

enum mscpd_mscp_target_status mscpd_mscp_target_pump(
    struct mscpd_mscp_target *target,
    mscpd_mscp_action_fn action,
    void *context
)
{
    if (target == NULL || action == NULL || target->dispatching) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    for (size_t i = 0U; i < target->config.unit_count; ++i) {
        struct target_unit *unit = &target->units[i];
        do {
            submit_ready_writes(target, unit, action, context);
        } while (unit->faulted && unit->write_count != 0U
            && unit->writes[0]->state == MSCPD_MSCP_REQUEST_WRITE_READY);
    }
    size_t skipped = 0U;
    while (target->queued != 0U && target->outstanding < target->config.maximum_commands
        && skipped < target->config.unit_count) {
        struct target_unit *unit = &target->units[target->next_unit];
        struct pending_command *entry = unit->first;
        struct mscpd_mscp_host_handle host;
        uint8_t bytes[MSCPD_MSCP_TARGET_MESSAGE_MAX];
        size_t size;
        enum mscpd_mscp_target_status status;

        if (++target->next_unit == target->config.unit_count) {
            target->next_unit = 0U;
        }
        if (entry == NULL || !can_dispatch(target, unit, entry->opcode,
                entry->verify, entry->write, entry->host)) {
            ++skipped;
            continue;
        }
        skipped = 0U;
        host = entry->host;
        size = entry->size;
        memcpy(bytes, entry->bytes, size);
        remove_pending(target, entry);
        target->dispatching = true;
        status = mscpd_mscp_target_receive_host(target, host,
            (struct mscpd_span){bytes, size}, action, context);
        target->dispatching = false;
        if (status != MSCPD_MSCP_TARGET_OK) {
            return status;
        }
    }
    return MSCPD_MSCP_TARGET_OK;
}

/* MSCP 5.9 permits one log per failed attempt for a short retry sequence. */
static void log_compare_error(struct mscpd_mscp_target *target, struct request *request,
    const struct target_unit *unit, uint32_t mismatch_offset, const struct routed_action *route)
{
    struct mscpd_mscp_action log = {0};
    bool generated = false;

    log.type = MSCPD_MSCP_ACTION_SEND_ERROR_LOG;
    log.compare_log = (struct mscpd_mscp_compare_log){
        .unit = request->unit,
        .sequence = target->next_log_sequence,
        .controller_id = target->config.controller_identifier,
        .unit_id = unit->config.unit_identifier,
        .volume_serial = unit->config.volume_serial,
        .lbn = request->logical_block + mismatch_offset / MSCPD_STORAGE_BLOCK_SIZE,
        .multiunit = (uint16_t)(unit->config.unit_number << 8U),
        .controller_software = 1U,
        .controller_hardware = MSCP_EMULATOR_MIN_HARDWARE_REVISION,
        .unit_software = 1U,
        .attempt = request->compare_retried ? 2U : 1U,
        .continuing = !request->compare_retried && !request->suppress_recovery
            && !request->abort_requested && !request->detached
    };
    for (uint32_t i = 0U; i < target->config.maximum_hosts; ++i) {
        const struct host_state *host = &target->hosts[i];
        log.host = (struct mscpd_mscp_host_handle){i, host->generation};
        bool owner = host_equal(log.host, request->host);
        if (!host->configured || host->terminating
            || !(host->log_flags & (owner ? MSCPD_MSCP_CF_THIS : MSCPD_MSCP_CF_OTHER))) {
            continue;
        }
        /* A foreign command reference cannot identify a request on this connection. */
        log.compare_log.command_reference = owner ? request->command_reference : 0U;
        if (owner) {
            request->own_error_log = true;
            request->last_log_sequence = log.compare_log.sequence;
        }
        if (!generated) {
            ++target->next_log_sequence;
            generated = true;
        }
        route->action(route->context, &log);
    }
}

/* Another outstanding read may have faulted the unit. Do not publish
 * newly collected data or start another chunk after the fault. */
static void finish_offline_read(
    struct mscpd_mscp_target *target, struct request *request,
    struct mscpd_mscp_request_handle handle, mscpd_mscp_action_fn action, void *context
)
{
    struct mscpd_mscp_action end;

    basic_end(&end, request->command_reference, request->unit,
        MSCP_OP_READ, MSCP_ST_OFFLN, transfer_end_size(MSCP_OP_READ));
    (void)mscpd_wire_write_le32((struct mscpd_mut_span){end.message, end.message_size},
        12U, request->completed_bytes);
    end.request = handle;
    emit_request_end(request, &end, action, context);
    release_request(target, request);
}

enum mscpd_mscp_target_status mscpd_mscp_target_storage_complete(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle handle,
    const struct mscpd_storage_result *result,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct mscpd_mscp_action emitted;
    struct request *request;
    struct routed_action route;
    struct target_unit *unit;

    if (target == NULL || result == NULL || action == NULL) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    request = request_from_handle(target, handle);
    if (request == NULL || request->state != MSCPD_MSCP_REQUEST_STORAGE) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    unit = find_unit(target, request->unit);
    if (unit == NULL) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    route.host = request->host;
    route.action = action;
    route.context = context;
    action = emit_routed_action;
    context = &route;
    if (request->compare_phase == COMPARE_CHECK
        && (result->status == MSCPD_STORAGE_COMPARE_FAILED
            || (result->status == MSCPD_STORAGE_OK && result->bytes_transferred != request->chunk_bytes))) {
        if (result->status == MSCPD_STORAGE_COMPARE_FAILED) {
            if (result->bytes_transferred >= request->chunk_bytes) {
                return MSCPD_MSCP_TARGET_INVALID;
            }
            /* A deliberate host comparison can differ without a device error. */
            if (request->opcode != MSCP_OP_COMP) {
                log_compare_error(target, request, unit,
                    request->completed_bytes + (uint32_t)result->bytes_transferred, &route);
            }
        }
        if (request->detached) {
            release_request(target, request);
        } else if (request->abort_requested) {
            finish_abort(target, request, action, context);
        } else if (request->opcode != MSCP_OP_COMP
                && !request->suppress_recovery && !request->compare_retried) {
            bool write = request->opcode == MSCP_OP_WRITE;
            request->compare_retried = true;
            request->compare_phase = COMPARE_NONE;
            request->state = write ? MSCPD_MSCP_REQUEST_TRANSFER : MSCPD_MSCP_REQUEST_STORAGE;
            --request->progress;
            emit_data_action(request, handle,
                write ? MSCPD_MSCP_ACTION_WRITE_TRANSFER : MSCPD_MSCP_ACTION_READ_STORAGE, action, context);
        } else {
            basic_end(&emitted, request->command_reference, request->unit,
                request->opcode, result->status == MSCPD_STORAGE_COMPARE_FAILED
                    ? MSCP_ST_COMP : MSCP_ST_DRIVE, transfer_end_size(request->opcode));
            uint32_t matched = result->status == MSCPD_STORAGE_COMPARE_FAILED
                ? (uint32_t)result->bytes_transferred : 0U;
            (void)mscpd_wire_write_le32((struct mscpd_mut_span){emitted.message,
                emitted.message_size}, 12U, request->completed_bytes + matched);
            emitted.request = handle;
            emit_request_end(request, &emitted, action, context);
            release_request(target, request);
        }
        return MSCPD_MSCP_TARGET_OK;
    }
    if (result->status == MSCPD_STORAGE_MEDIA_CHANGED
        || (unit->config.writable && (result->status == MSCPD_STORAGE_IO
            || result->status == MSCPD_STORAGE_NO_SPACE
            || result->status == MSCPD_STORAGE_SYNC_FAILED
            || result->status == MSCPD_STORAGE_BACKEND_CHANGED
            || result->status == MSCPD_STORAGE_COMPARE_FAILED
            || (result->status == MSCPD_STORAGE_OK
                && result->bytes_transferred != request->chunk_bytes)))) {
        /* ABORT neither hides a media error nor permits subsequent I/O. */
        unit->faulted = true;
        /* A media fault prevents I/O but does not release another host's
         * claim on the old disc. Wait for AVAILABLE or host disconnect. */
        if (!unit->config.removable) {
            clear_unit_online(target, unit);
        }
    }
    if (request->detached) {
        release_request(target, request);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->abort_requested) {
        finish_abort(target, request, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (result->status != MSCPD_STORAGE_OK
        || result->bytes_transferred != request->chunk_bytes) {
        if (result->status == MSCPD_STORAGE_MEDIA_CHANGED
            || (result->status == MSCPD_STORAGE_IO
                && (request->opcode == MSCP_OP_COMP || request->completed_bytes != 0U))
            || (unit->config.writable && (result->status == MSCPD_STORAGE_IO
                || result->status == MSCPD_STORAGE_NO_SPACE
                || result->status == MSCPD_STORAGE_SYNC_FAILED
                || result->status == MSCPD_STORAGE_BACKEND_CHANGED
                || result->status == MSCPD_STORAGE_COMPARE_FAILED
                || result->status == MSCPD_STORAGE_OK))) {
            /* partial bytes are not a durable prefix. */
            basic_end(&emitted, request->command_reference, request->unit,
                request->opcode, result->status == MSCPD_STORAGE_COMPARE_FAILED
                    ? MSCP_ST_COMP : MSCP_ST_DRIVE,
                transfer_end_size(request->opcode));
            (void)mscpd_wire_write_le32((struct mscpd_mut_span){emitted.message,
                emitted.message_size}, 12U, request->completed_bytes);
            emitted.request = handle;
            unit->faulted = true;
            if (!unit->config.removable) {
                clear_unit_online(target, unit);
            }
            emit_request_end(request, &emitted, action, context);
            release_request(target, request);
            return MSCPD_MSCP_TARGET_OK;
        }
        release_request(target, request);
        clear_unit_online(target, unit);
        emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->opcode == MSCP_OP_READ && unit->config.writable && unit->faulted) {
        finish_offline_read(target, request, handle, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->opcode == MSCP_OP_WRITE && request->verify && request->compare_phase == COMPARE_NONE) {
        fetch_for_compare(request, handle, action, context);
        return MSCPD_MSCP_TARGET_OK;
    }
    /* Plain READ advances on the transport ACK, never on the disk read. */
    if ((request->opcode == MSCP_OP_WRITE || request->compare_phase == COMPARE_CHECK)
        && next_data_chunk(request, handle, action, context)) {
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->opcode == MSCP_OP_READ && request->compare_phase == COMPARE_CHECK) {
        read_end(request, &emitted);
        emitted.request = handle;
        emit_request_end(request, &emitted, action, context);
        release_request(target, request);
        return MSCPD_MSCP_TARGET_OK;
    }
    if (request->opcode == MSCP_OP_ERASE) {
        request->completed_bytes += request->chunk_bytes;
        --request->progress;
        if (request->completed_bytes < request->byte_count) {
            erase_chunk(request, handle, action, context);
            return MSCPD_MSCP_TARGET_OK;
        }
    }
    if (request->opcode == MSCP_OP_COMP || request->opcode == MSCP_OP_WRITE
        || request->opcode == MSCP_OP_FLUSH
        || request->opcode == MSCP_OP_ERASE) {
        basic_end(&emitted, request->command_reference, request->unit,
            request->opcode, MSCP_ST_SUCC, transfer_end_size(request->opcode));
        emitted.request = handle;
        (void)mscpd_wire_write_le32((struct mscpd_mut_span){emitted.message,
            emitted.message_size}, 12U, request->byte_count);
        emit_request_end(request, &emitted, action, context);
        release_request(target, request);
        return MSCPD_MSCP_TARGET_OK;
    }
    request->state = MSCPD_MSCP_REQUEST_TRANSFER;
    --request->progress;
    emit_data_action(request, handle, MSCPD_MSCP_ACTION_READ_TRANSFER, action, context);
    return MSCPD_MSCP_TARGET_OK;
}

enum mscpd_mscp_target_status mscpd_mscp_target_commit_read_end(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle handle
)
{
    struct request *request;

    if (target == NULL) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    request = request_from_handle(target, handle);
    if (request == NULL || request->state != MSCPD_MSCP_REQUEST_TRANSFER
        || request->opcode != MSCP_OP_READ || request->verify
        || request->chunk_bytes != request->byte_count - request->completed_bytes
        || request->abort_requested || request->end_committed) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    request->end_committed = true;
    return MSCPD_MSCP_TARGET_OK;
}

enum mscpd_mscp_target_status mscpd_mscp_target_transfer_complete(
    struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle handle,
    bool transferred,
    mscpd_mscp_action_fn action,
    void *context
)
{
    struct request *request;
    struct routed_action route;

    if (target == NULL || action == NULL) {
        return MSCPD_MSCP_TARGET_INVALID;
    }
    request = request_from_handle(target, handle);
    if (request == NULL || request->state != MSCPD_MSCP_REQUEST_TRANSFER) {
        return MSCPD_MSCP_TARGET_BAD_STATE;
    }
    route.host = request->host;
    route.action = action;
    route.context = context;
    action = emit_routed_action;
    context = &route;
    if (request->abort_requested) {
        finish_abort(target, request, action, context);
    } else if (!transferred && (request->compare_phase == COMPARE_FETCH
            || (request->opcode == MSCP_OP_WRITE && request->compare_retried))) {
        /* The host buffer could not be read back: fail this command only. */
        struct mscpd_mscp_action emitted;

        basic_end(&emitted, request->command_reference, request->unit,
            request->opcode, MSCP_ST_HSTBF, transfer_end_size(request->opcode));
        (void)mscpd_wire_write_le32((struct mscpd_mut_span){emitted.message,
            emitted.message_size}, 12U, request->completed_bytes);
        emitted.request = handle;
        emit_request_end(request, &emitted, action, context);
        release_request(target, request);
    } else if (!transferred) {
        release_request(target, request);
        clear_all_online(target);
        emit(MSCPD_MSCP_ACTION_FATAL, NULL, action, context);
    } else if (request->compare_phase == COMPARE_FETCH) {
        request->compare_phase = COMPARE_CHECK;
        request->state = MSCPD_MSCP_REQUEST_STORAGE;
        --request->progress;
        emit_data_action(request, handle, MSCPD_MSCP_ACTION_COMPARE_STORAGE, action, context);
    } else if (request->opcode == MSCP_OP_READ && request->verify) {
        fetch_for_compare(request, handle, action, context);
    } else if (request->opcode == MSCP_OP_WRITE) {
        struct target_unit *unit = find_unit(target, request->unit);
        --request->progress;
        if (unit->write_count != 0U) {
            request->state = MSCPD_MSCP_REQUEST_WRITE_READY;
            submit_ready_writes(target, unit, route.action, route.context);
            return MSCPD_MSCP_TARGET_OK;
        }
        request->state = MSCPD_MSCP_REQUEST_STORAGE;
        emit_data_action(request, handle, MSCPD_MSCP_ACTION_WRITE_STORAGE, action, context);
    } else if (request->chunk_bytes < request->byte_count - request->completed_bytes
        && find_unit(target, request->unit)->faulted) {
        request->completed_bytes += request->chunk_bytes;
        finish_offline_read(target, request, handle, action, context);
    } else if (!next_data_chunk(request, handle, action, context)) {
        release_request(target, request);
    }
    return MSCPD_MSCP_TARGET_OK;
}

bool mscpd_mscp_target_request_info(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_request_handle handle,
    struct mscpd_mscp_request_info *result
)
{
    const struct request *request;

    if (target == NULL || result == NULL
        || handle.slot >= target->config.maximum_commands) {
        return false;
    }
    request = &target->requests[handle.slot];
    if (!request->used || request->generation != handle.generation) {
        return false;
    }
    result->host = request->host;
    result->state = request->state;
    result->opcode = request->opcode;
    result->command_reference = request->command_reference;
    result->unit = request->unit;
    result->byte_count = request->byte_count;
    result->logical_block = request->logical_block;
    result->progress = request->progress;
    result->abort_requested = request->abort_requested;
    result->end_committed = request->end_committed;
    return true;
}

size_t mscpd_mscp_target_outstanding(const struct mscpd_mscp_target *target)
{
    return target == NULL ? 0U : target->outstanding + target->queued;
}

bool mscpd_mscp_target_host_online(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host
)
{
    size_t index;

    if (target == NULL) {
        return false;
    }
    for (index = 0U; index < target->config.unit_count; ++index) {
        if (mscpd_mscp_unit_access_host_online(target->units[index].access, host)) {
            return true;
        }
    }
    return false;
}

bool mscpd_mscp_target_unit_offline(const struct mscpd_mscp_target *target,
    uint16_t wire_unit)
{
    const struct target_unit *unit = target != NULL ? find_unit_const(target, wire_unit) : NULL;

    return unit == NULL || unit->faulted || unit->no_volume;
}

bool mscpd_mscp_target_unit_config(
    const struct mscpd_mscp_target *target,
    uint16_t wire_unit,
    struct mscpd_mscp_unit_config *result
)
{
    const struct target_unit *unit;

    if (target == NULL || result == NULL) {
        return false;
    }
    unit = find_unit_const(target, wire_unit);
    if (unit == NULL) {
        return false;
    }
    *result = unit->config;
    return true;
}

bool mscpd_mscp_target_host_unit_online(
    const struct mscpd_mscp_target *target,
    struct mscpd_mscp_host_handle host,
    uint16_t wire_unit
)
{
    const struct target_unit *unit;

    if (target == NULL) {
        return false;
    }
    unit = find_unit_const(target, wire_unit);
    return unit != NULL && !unit->faulted
        && mscpd_mscp_unit_access_host_online(unit->access, host);
}
