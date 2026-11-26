/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_NISCA_AUTHORIZATION_H
#define MSCPD_NISCA_AUTHORIZATION_H

#include <stddef.h>
#include <stdint.h>

#define MSCPD_NISCA_AUTHORIZATION_SIZE 8U
#define MSCPD_NISCA_CLUSTER_PASSWORD_MAX 31U

enum mscpd_nisca_authorization_status {
    MSCPD_NISCA_AUTHORIZATION_OK = 0,
    MSCPD_NISCA_AUTHORIZATION_BAD_ARGUMENT,
    MSCPD_NISCA_AUTHORIZATION_BAD_LENGTH,
    MSCPD_NISCA_AUTHORIZATION_BAD_CHARACTER
};

/*
 * Computes CC.AUTHORIZE from a cluster password using the VMS algorithm:
 * uppercase ASCII and UAF$C_AD_II (AUTODIN-II CRC-32, initial CRC -1).
 */
enum mscpd_nisca_authorization_status
mscpd_nisca_authorization_from_password(
    const uint8_t *password,
    size_t password_length,
    uint8_t result[MSCPD_NISCA_AUTHORIZATION_SIZE]
);

#endif
