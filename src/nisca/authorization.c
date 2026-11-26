/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/nisca/authorization.h"

#include <stdbool.h>

/* Reflected representation of the CRC-32/AUTODIN-II polynomial 0x04c11db7. */
#define AUTODIN_II_REVERSED UINT32_C(0xedb88320)

static bool password_character(uint8_t value)
{
    return (value >= (uint8_t)'A' && value <= (uint8_t)'Z')
        || (value >= (uint8_t)'0' && value <= (uint8_t)'9')
        || value == (uint8_t)'$' || value == (uint8_t)'_';
}

static uint8_t uppercase_ascii(uint8_t value)
{
    if (value >= (uint8_t)'a' && value <= (uint8_t)'z') {
        return (uint8_t)(value - (uint8_t)'a' + (uint8_t)'A');
    }
    return value;
}

enum mscpd_nisca_authorization_status
mscpd_nisca_authorization_from_password(
    const uint8_t *password,
    size_t password_length,
    uint8_t result[MSCPD_NISCA_AUTHORIZATION_SIZE]
)
{
    uint32_t crc = UINT32_MAX;
    size_t index;

    if (password == NULL || result == NULL) {
        return MSCPD_NISCA_AUTHORIZATION_BAD_ARGUMENT;
    }
    if (password_length == 0U
        || password_length > MSCPD_NISCA_CLUSTER_PASSWORD_MAX) {
        return MSCPD_NISCA_AUTHORIZATION_BAD_LENGTH;
    }
    for (index = 0U; index < password_length; ++index) {
        uint8_t value = uppercase_ascii(password[index]);
        unsigned int bit;

        if (!password_character(value)) {
            return MSCPD_NISCA_AUTHORIZATION_BAD_CHARACTER;
        }
        crc ^= (uint32_t)value;
        for (bit = 0U; bit < 8U; ++bit) {
            uint32_t polynomial = (crc & UINT32_C(1)) != 0U
                ? AUTODIN_II_REVERSED : UINT32_C(0);
            crc = (crc >> 1U) ^ polynomial;
        }
    }

    /* VMS quadword: CRC in the low longword, zero in the high longword. */
    result[0] = (uint8_t)(crc & UINT32_C(0xff));
    result[1] = (uint8_t)((crc >> 8U) & UINT32_C(0xff));
    result[2] = (uint8_t)((crc >> 16U) & UINT32_C(0xff));
    result[3] = (uint8_t)((crc >> 24U) & UINT32_C(0xff));
    result[4] = 0U;
    result[5] = 0U;
    result[6] = 0U;
    result[7] = 0U;
    return MSCPD_NISCA_AUTHORIZATION_OK;
}
