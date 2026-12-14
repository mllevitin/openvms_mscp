/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_CONFIG_YAML_H
#define MSCPD_CONFIG_YAML_H

#include "mscpd/mscp/drive.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSCPD_CONFIG_FORMAT_VERSION UINT32_C(1)
#define MSCPD_CONFIG_MAX_FILE_BYTES (64U * 1024U)
#define MSCPD_CONFIG_MAX_DEVICES 8U
#define MSCPD_CONFIG_INTERFACE_SIZE 64U
#define MSCPD_CONFIG_NODE_NAME_SIZE 8U
#define MSCPD_CONFIG_PATH_SIZE 4096U
#define MSCPD_CONFIG_ERROR_SIZE 160U

enum mscpd_config_service {
    MSCPD_CONFIG_SERVICE_MSCP = 0,
    MSCPD_CONFIG_SERVICE_TMSCP
};

enum mscpd_config_access {
    MSCPD_CONFIG_ACCESS_READ_ONLY = 0,
    MSCPD_CONFIG_ACCESS_READ_WRITE
};

enum mscpd_config_backend {
    MSCPD_CONFIG_BACKEND_FILE_IMAGE = 0,
    MSCPD_CONFIG_BACKEND_BLOCK_DEVICE,
    MSCPD_CONFIG_BACKEND_OPTICAL_DEVICE,
    MSCPD_CONFIG_BACKEND_TAPE_DEVICE
};

enum mscpd_config_status {
    MSCPD_CONFIG_OK = 0,
    MSCPD_CONFIG_IO,
    MSCPD_CONFIG_TOO_LARGE,
    MSCPD_CONFIG_SYNTAX,
    MSCPD_CONFIG_SCHEMA,
    MSCPD_CONFIG_UNSUPPORTED
};

struct mscpd_config_device {
    enum mscpd_config_service service;
    uint16_t unit;
    enum mscpd_config_access access;
    enum mscpd_config_backend backend;
    const struct mscpd_drive_profile *drive_profile; /* Static, NULL for generic. */
    char path[MSCPD_CONFIG_PATH_SIZE];
};

/* PPD hardware and software labels, independent of the MSCP model.
 * The two four-character strings include a terminator for the DUP console. */
struct mscpd_controller_identity {
    char hardware_type[5];
    char software_version[5];
    uint8_t hardware_version[12]; /* Binary bytes in PPD order. */
};

extern const struct mscpd_controller_identity mscpd_default_controller_identity;

struct mscpd_config {
    uint32_t version;
    char interface_name[MSCPD_CONFIG_INTERFACE_SIZE];
    uint16_t group;
    size_t maximum_peers;
    bool scs_system_id_explicit;
    uint8_t scs_system_id[6];
    char password_file[MSCPD_CONFIG_PATH_SIZE];
    char controller_profile[32];
    struct mscpd_controller_identity identity;
    char node_name[MSCPD_CONFIG_NODE_NAME_SIZE];
    uint8_t allocation_class;
    uint16_t mscp_credits;
    /* Serve the HSC console over MSCP$DUP (SET HOST/HSC). */
    bool console;
    struct mscpd_config_device devices[MSCPD_CONFIG_MAX_DEVICES];
    size_t device_count;
};

struct mscpd_config_error {
    enum mscpd_config_status status;
    size_t line;
    char message[MSCPD_CONFIG_ERROR_SIZE];
};

enum mscpd_config_status mscpd_config_load_text(
    const char *text,
    size_t length,
    struct mscpd_config *config,
    struct mscpd_config_error *error
);

enum mscpd_config_status mscpd_config_load_file(
    const char *path,
    struct mscpd_config *config,
    struct mscpd_config_error *error
);

enum mscpd_config_status mscpd_config_validate_runtime(
    const struct mscpd_config *config,
    struct mscpd_config_error *error
);

const char *mscpd_config_status_name(enum mscpd_config_status status);

#endif
