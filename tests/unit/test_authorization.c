/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/nisca/authorization.h"

#include <stdbool.h>
#include <stdio.h>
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

static void check_known_autodin_vector(void)
{
    static const uint8_t password[] = "123456789";
    static const uint8_t expected[MSCPD_NISCA_AUTHORIZATION_SIZE] = {
        0xd9U, 0xc6U, 0x0bU, 0x34U, 0U, 0U, 0U, 0U
    };
    uint8_t result[MSCPD_NISCA_AUTHORIZATION_SIZE];

    CHECK(mscpd_nisca_authorization_from_password(password,
        sizeof(password) - 1U, result) == MSCPD_NISCA_AUTHORIZATION_OK);
    CHECK(memcmp(result, expected, sizeof(result)) == 0);
}

static void check_uppercase_and_alphabet(void)
{
    static const uint8_t lower[] = "cluster$pass_1";
    static const uint8_t upper[] = "CLUSTER$PASS_1";
    static const uint8_t invalid[] = "BAD-PASS";
    uint8_t lower_result[MSCPD_NISCA_AUTHORIZATION_SIZE];
    uint8_t upper_result[MSCPD_NISCA_AUTHORIZATION_SIZE];

    CHECK(mscpd_nisca_authorization_from_password(lower,
        sizeof(lower) - 1U, lower_result) == MSCPD_NISCA_AUTHORIZATION_OK);
    CHECK(mscpd_nisca_authorization_from_password(upper,
        sizeof(upper) - 1U, upper_result) == MSCPD_NISCA_AUTHORIZATION_OK);
    CHECK(memcmp(lower_result, upper_result, sizeof(lower_result)) == 0);
    CHECK(mscpd_nisca_authorization_from_password(invalid,
        sizeof(invalid) - 1U, lower_result)
        == MSCPD_NISCA_AUTHORIZATION_BAD_CHARACTER);
}

static void check_boundaries(void)
{
    uint8_t password[MSCPD_NISCA_CLUSTER_PASSWORD_MAX + 1U];
    uint8_t result[MSCPD_NISCA_AUTHORIZATION_SIZE];

    memset(password, 'A', sizeof(password));
    CHECK(mscpd_nisca_authorization_from_password(password,
        MSCPD_NISCA_CLUSTER_PASSWORD_MAX, result)
        == MSCPD_NISCA_AUTHORIZATION_OK);
    CHECK(mscpd_nisca_authorization_from_password(password,
        sizeof(password), result) == MSCPD_NISCA_AUTHORIZATION_BAD_LENGTH);
    CHECK(mscpd_nisca_authorization_from_password(password, 0U, result)
        == MSCPD_NISCA_AUTHORIZATION_BAD_LENGTH);
    CHECK(mscpd_nisca_authorization_from_password(NULL, 1U, result)
        == MSCPD_NISCA_AUTHORIZATION_BAD_ARGUMENT);
    CHECK(mscpd_nisca_authorization_from_password(password, 1U, NULL)
        == MSCPD_NISCA_AUTHORIZATION_BAD_ARGUMENT);
}

int main(void)
{
    check_known_autodin_vector();
    check_uppercase_and_alphabet();
    check_boundaries();
    (void)printf("authorization checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? 0 : 1;
}
