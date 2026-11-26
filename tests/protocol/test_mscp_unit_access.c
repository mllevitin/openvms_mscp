/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/mscp/unit_access.h"

#include <stdio.h>
#include <stdlib.h>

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

static void test_wire_constants(void)
{
    CHECK(MSCPD_MSCP_CF_MLTHS == UINT16_C(0x0004));
    CHECK(MSCPD_MSCP_MD_EXCAC == UINT16_C(0x0020));
    CHECK(MSCPD_MSCP_ST_OFFLN_EXUSE == UINT16_C(0x0203));
}

static void test_shared_online_and_per_host_available(void)
{
    struct mscpd_mscp_unit_access *access = NULL;
    struct mscpd_mscp_host_handle vax;
    struct mscpd_mscp_host_handle alpha;

    CHECK(mscpd_mscp_unit_access_create(2U, &access) == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, UINT64_C(0x000000000402), &vax)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, UINT64_C(0x00000000040d), &alpha)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_host_attached(access, vax));
    CHECK(mscpd_mscp_unit_access_host_attached(access, alpha));
    CHECK(mscpd_mscp_unit_access_host_count(access) == 2U);
    CHECK(mscpd_mscp_unit_access_online(access, vax, false)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, alpha, false)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online_count(access) == 2U);
    CHECK(mscpd_mscp_unit_access_online(access, vax, false)
        == MSCPD_MSCP_ACCESS_ALREADY_ONLINE);
    CHECK(mscpd_mscp_unit_access_available(access, vax)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(!mscpd_mscp_unit_access_host_online(access, vax));
    CHECK(mscpd_mscp_unit_access_host_online(access, alpha));
    CHECK(mscpd_mscp_unit_access_any_online(access));
    CHECK(mscpd_mscp_unit_access_online_count(access) == 1U);
    CHECK(mscpd_mscp_unit_access_detach(access, vax) == MSCPD_MSCP_ACCESS_OK);
    CHECK(!mscpd_mscp_unit_access_host_attached(access, vax));
    CHECK(mscpd_mscp_unit_access_host_online(access, alpha));
    CHECK(mscpd_mscp_unit_access_detach(access, alpha) == MSCPD_MSCP_ACCESS_OK);
    CHECK(!mscpd_mscp_unit_access_any_online(access));
    mscpd_mscp_unit_access_destroy(access);
}

static void test_exclusive_admission(void)
{
    struct mscpd_mscp_unit_access *access = NULL;
    struct mscpd_mscp_host_handle first;
    struct mscpd_mscp_host_handle second;

    CHECK(mscpd_mscp_unit_access_create(2U, &access) == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, 1U, &first)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, 2U, &second)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, first, true)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_host_exclusive(access, first));
    CHECK(mscpd_mscp_unit_access_online(access, second, false)
        == MSCPD_MSCP_ACCESS_EXCLUSIVE_USE);
    CHECK(mscpd_mscp_unit_access_available(access, first)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, first, false)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, second, false)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, first, true)
        == MSCPD_MSCP_ACCESS_EXCLUSIVE_USE);
    CHECK(mscpd_mscp_unit_access_available(access, second)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_online(access, first, true)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_host_exclusive(access, first));
    CHECK(mscpd_mscp_unit_access_online(access, first, false)
        == MSCPD_MSCP_ACCESS_ALREADY_ONLINE);
    CHECK(mscpd_mscp_unit_access_host_exclusive(access, first));
    mscpd_mscp_unit_access_destroy(access);
}

static void test_handles_identity_and_limits(void)
{
    struct mscpd_mscp_unit_access *access = NULL;
    struct mscpd_mscp_host_handle old_host;
    struct mscpd_mscp_host_handle new_host;
    struct mscpd_mscp_host_handle other;

    CHECK(mscpd_mscp_unit_access_create(0U, &access) == MSCPD_MSCP_ACCESS_INVALID);
    CHECK(mscpd_mscp_unit_access_create(MSCPD_MSCP_ACCESS_MAX_HOSTS + 1U, &access)
        == MSCPD_MSCP_ACCESS_INVALID);
    CHECK(mscpd_mscp_unit_access_create(1U, &access) == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, 0U, &old_host)
        == MSCPD_MSCP_ACCESS_INVALID);
    CHECK(mscpd_mscp_unit_access_attach(access, UINT64_C(0x0001000000000000),
        &old_host) == MSCPD_MSCP_ACCESS_INVALID);
    CHECK(mscpd_mscp_unit_access_attach(access, 7U, &old_host)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, 7U, &other)
        == MSCPD_MSCP_ACCESS_DUPLICATE_HOST);
    CHECK(mscpd_mscp_unit_access_attach(access, 8U, &other)
        == MSCPD_MSCP_ACCESS_CAPACITY);
    CHECK(mscpd_mscp_unit_access_detach(access, old_host) == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_attach(access, 8U, &new_host)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(new_host.slot == old_host.slot);
    CHECK(new_host.generation != old_host.generation);
    CHECK(mscpd_mscp_unit_access_online(access, old_host, false)
        == MSCPD_MSCP_ACCESS_STALE);
    CHECK(mscpd_mscp_unit_access_available(access, old_host)
        == MSCPD_MSCP_ACCESS_STALE);
    CHECK(mscpd_mscp_unit_access_detach(access, old_host)
        == MSCPD_MSCP_ACCESS_STALE);
    CHECK(!mscpd_mscp_unit_access_host_online(access, old_host));
    CHECK(mscpd_mscp_unit_access_online(access, new_host, false)
        == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_detach(access, new_host) == MSCPD_MSCP_ACCESS_OK);
    CHECK(mscpd_mscp_unit_access_host_count(access) == 0U);
    mscpd_mscp_unit_access_destroy(access);
}

int main(void)
{
    test_wire_constants();
    test_shared_online_and_per_host_available();
    test_exclusive_admission();
    test_handles_identity_and_limits();
    (void)printf("mscp unit access checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
