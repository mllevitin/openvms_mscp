/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/unit_access.h"

#include <stdlib.h>
#include <string.h>

#define MSCPD_SCS_SYSTEM_ID_MAX UINT64_C(0x0000ffffffffffff)

struct host_slot {
    bool used;
    bool online;
    bool exclusive;
    uint32_t generation;
    uint64_t identity;
};

struct mscpd_mscp_unit_access {
    uint8_t maximum_hosts;
    size_t host_count;
    size_t online_count;
    struct host_slot hosts[MSCPD_MSCP_ACCESS_MAX_HOSTS];
};

static struct host_slot *host_from_handle(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    struct host_slot *host;

    if (access == NULL || handle.slot >= access->maximum_hosts) {
        return NULL;
    }
    host = &access->hosts[handle.slot];
    if (!host->used || host->generation != handle.generation) {
        return NULL;
    }
    return host;
}

static const struct host_slot *const_host_from_handle(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    if (access == NULL || handle.slot >= access->maximum_hosts
        || !access->hosts[handle.slot].used
        || access->hosts[handle.slot].generation != handle.generation) {
        return NULL;
    }
    return &access->hosts[handle.slot];
}

enum mscpd_mscp_access_status mscpd_mscp_unit_access_create(
    uint8_t maximum_hosts,
    struct mscpd_mscp_unit_access **result
)
{
    struct mscpd_mscp_unit_access *access;

    if (result == NULL || maximum_hosts == 0U
        || maximum_hosts > MSCPD_MSCP_ACCESS_MAX_HOSTS) {
        return MSCPD_MSCP_ACCESS_INVALID;
    }
    *result = NULL;
    access = calloc(1U, sizeof(*access));
    if (access == NULL) {
        return MSCPD_MSCP_ACCESS_CAPACITY;
    }
    access->maximum_hosts = maximum_hosts;
    *result = access;
    return MSCPD_MSCP_ACCESS_OK;
}

void mscpd_mscp_unit_access_destroy(struct mscpd_mscp_unit_access *access)
{
    if (access != NULL) {
        memset(access, 0, sizeof(*access));
        free(access);
    }
}

enum mscpd_mscp_access_status mscpd_mscp_unit_access_attach(
    struct mscpd_mscp_unit_access *access,
    uint64_t host_identity,
    struct mscpd_mscp_host_handle *result
)
{
    size_t index;

    if (access == NULL || result == NULL || host_identity == 0U
        || host_identity > MSCPD_SCS_SYSTEM_ID_MAX) {
        return MSCPD_MSCP_ACCESS_INVALID;
    }
    for (index = 0U; index < access->maximum_hosts; ++index) {
        if (access->hosts[index].used
            && access->hosts[index].identity == host_identity) {
            return MSCPD_MSCP_ACCESS_DUPLICATE_HOST;
        }
    }
    for (index = 0U; index < access->maximum_hosts; ++index) {
        struct host_slot *host = &access->hosts[index];

        if (!host->used) {
            ++host->generation;
            if (host->generation == 0U) {
                ++host->generation;
            }
            host->used = true;
            host->online = false;
            host->exclusive = false;
            host->identity = host_identity;
            ++access->host_count;
            result->slot = (uint32_t)index;
            result->generation = host->generation;
            return MSCPD_MSCP_ACCESS_OK;
        }
    }
    return MSCPD_MSCP_ACCESS_CAPACITY;
}

enum mscpd_mscp_access_status mscpd_mscp_unit_access_detach(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    struct host_slot *host = host_from_handle(access, handle);

    if (host == NULL) {
        return access == NULL ? MSCPD_MSCP_ACCESS_INVALID : MSCPD_MSCP_ACCESS_STALE;
    }
    if (host->online) {
        --access->online_count;
    }
    host->used = false;
    host->online = false;
    host->exclusive = false;
    host->identity = 0U;
    --access->host_count;
    return MSCPD_MSCP_ACCESS_OK;
}

enum mscpd_mscp_access_status mscpd_mscp_unit_access_online(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle,
    bool exclusive
)
{
    struct host_slot *host = host_from_handle(access, handle);
    size_t index;

    if (host == NULL) {
        return access == NULL ? MSCPD_MSCP_ACCESS_INVALID : MSCPD_MSCP_ACCESS_STALE;
    }
    if (host->online) {
        if (!exclusive || host->exclusive) {
            return MSCPD_MSCP_ACCESS_ALREADY_ONLINE;
        }
        if (access->online_count != 1U) {
            return MSCPD_MSCP_ACCESS_EXCLUSIVE_USE;
        }
        host->exclusive = true;
        return MSCPD_MSCP_ACCESS_OK;
    }
    for (index = 0U; index < access->maximum_hosts; ++index) {
        if (access->hosts[index].used && access->hosts[index].online
            && access->hosts[index].exclusive) {
            return MSCPD_MSCP_ACCESS_EXCLUSIVE_USE;
        }
    }
    if (exclusive && access->online_count != 0U) {
        return MSCPD_MSCP_ACCESS_EXCLUSIVE_USE;
    }
    host->online = true;
    host->exclusive = exclusive;
    ++access->online_count;
    return MSCPD_MSCP_ACCESS_OK;
}

enum mscpd_mscp_access_status mscpd_mscp_unit_access_available(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    struct host_slot *host = host_from_handle(access, handle);

    if (host == NULL) {
        return access == NULL ? MSCPD_MSCP_ACCESS_INVALID : MSCPD_MSCP_ACCESS_STALE;
    }
    if (!host->online) {
        return MSCPD_MSCP_ACCESS_NOT_ONLINE;
    }
    host->online = false;
    host->exclusive = false;
    --access->online_count;
    return MSCPD_MSCP_ACCESS_OK;
}

bool mscpd_mscp_unit_access_host_online(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    const struct host_slot *host = const_host_from_handle(access, handle);
    return host != NULL && host->online;
}

bool mscpd_mscp_unit_access_host_attached(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    return const_host_from_handle(access, handle) != NULL;
}

bool mscpd_mscp_unit_access_host_exclusive(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle handle
)
{
    const struct host_slot *host = const_host_from_handle(access, handle);
    return host != NULL && host->online && host->exclusive;
}

bool mscpd_mscp_unit_access_any_online(const struct mscpd_mscp_unit_access *access)
{
    return access != NULL && access->online_count != 0U;
}

size_t mscpd_mscp_unit_access_online_count(
    const struct mscpd_mscp_unit_access *access
)
{
    return access == NULL ? 0U : access->online_count;
}

size_t mscpd_mscp_unit_access_host_count(
    const struct mscpd_mscp_unit_access *access
)
{
    return access == NULL ? 0U : access->host_count;
}
