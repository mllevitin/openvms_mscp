/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_MSCP_UNIT_ACCESS_H
#define MSCPD_MSCP_UNIT_ACCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_MSCP_ACCESS_MAX_HOSTS 8U

/* Wire values from MSCPDEF.SDL; they are independent of host byte order. */
#define MSCPD_MSCP_CF_MLTHS UINT16_C(0x0004)
#define MSCPD_MSCP_MD_EXCAC UINT16_C(0x0020)
#define MSCPD_MSCP_ST_OFFLN_EXUSE UINT16_C(0x0203)

enum mscpd_mscp_access_status {
    MSCPD_MSCP_ACCESS_OK = 0,
    MSCPD_MSCP_ACCESS_ALREADY_ONLINE,
    MSCPD_MSCP_ACCESS_EXCLUSIVE_USE,
    MSCPD_MSCP_ACCESS_NOT_ONLINE,
    MSCPD_MSCP_ACCESS_DUPLICATE_HOST,
    MSCPD_MSCP_ACCESS_CAPACITY,
    MSCPD_MSCP_ACCESS_STALE,
    MSCPD_MSCP_ACCESS_INVALID
};

struct mscpd_mscp_host_handle {
    uint32_t slot;
    uint32_t generation;
};

struct mscpd_mscp_unit_access;

/* Reactor-owned state: functions are deliberately not internally synchronized. */
enum mscpd_mscp_access_status mscpd_mscp_unit_access_create(
    uint8_t maximum_hosts,
    struct mscpd_mscp_unit_access **result
);
void mscpd_mscp_unit_access_destroy(struct mscpd_mscp_unit_access *access);

/* host_identity is the non-zero 48-bit SCS system identity, not a MAC address. */
enum mscpd_mscp_access_status mscpd_mscp_unit_access_attach(
    struct mscpd_mscp_unit_access *access,
    uint64_t host_identity,
    struct mscpd_mscp_host_handle *result
);
enum mscpd_mscp_access_status mscpd_mscp_unit_access_detach(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host
);
enum mscpd_mscp_access_status mscpd_mscp_unit_access_online(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host,
    bool exclusive
);
enum mscpd_mscp_access_status mscpd_mscp_unit_access_available(
    struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host
);

bool mscpd_mscp_unit_access_host_online(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host
);
bool mscpd_mscp_unit_access_host_attached(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host
);
bool mscpd_mscp_unit_access_host_exclusive(
    const struct mscpd_mscp_unit_access *access,
    struct mscpd_mscp_host_handle host
);
bool mscpd_mscp_unit_access_any_online(const struct mscpd_mscp_unit_access *access);
size_t mscpd_mscp_unit_access_online_count(
    const struct mscpd_mscp_unit_access *access
);
size_t mscpd_mscp_unit_access_host_count(
    const struct mscpd_mscp_unit_access *access
);

#endif
