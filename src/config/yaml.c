/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/config/yaml.h"
#include "mscpd/mscp/limits.h"

#include <yaml.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const struct mscpd_controller_identity mscpd_default_controller_identity = {
    .hardware_type = "HS50",
    .software_version = "V1.0",
    .hardware_version = "            "
};

enum root_field {
    ROOT_VERSION = 1U << 0,
    ROOT_NETWORK = 1U << 1,
    ROOT_AUTHORIZATION = 1U << 2,
    ROOT_CONTROLLER = 1U << 3,
    ROOT_DEVICES = 1U << 4
};

enum network_field {
    NETWORK_INTERFACE = 1U << 0,
    NETWORK_GROUP = 1U << 1,
    NETWORK_PEERS = 1U << 2,
    NETWORK_SCS_ID = 1U << 3
};

enum controller_field {
    CONTROLLER_PROFILE = 1U << 0,
    CONTROLLER_NODE = 1U << 1,
    CONTROLLER_CLASS = 1U << 2,
    CONTROLLER_CREDITS = 1U << 3,
    CONTROLLER_CONSOLE = 1U << 4,
    CONTROLLER_HW_TYPE = 1U << 5,
    CONTROLLER_SW_VERSION = 1U << 6,
    CONTROLLER_HW_VERSION = 1U << 7
};

enum device_field {
    DEVICE_SERVICE = 1U << 0,
    DEVICE_UNIT = 1U << 1,
    DEVICE_ACCESS = 1U << 2,
    DEVICE_BACKEND = 1U << 3,
    DEVICE_DRIVE_PROFILE = 1U << 4
};

enum backend_field {
    BACKEND_TYPE = 1U << 0,
    BACKEND_PATH = 1U << 1
};

static void set_error(
    struct mscpd_config_error *error,
    enum mscpd_config_status status,
    size_t line,
    const char *format,
    ...
)
{
    va_list arguments;

    if (error == NULL) {
        return;
    }
    error->status = status;
    error->line = line;
    va_start(arguments, format);
    (void)vsnprintf(error->message, sizeof(error->message), format, arguments);
    va_end(arguments);
}

static size_t parser_line(const yaml_parser_t *parser)
{
    return parser != NULL ? parser->problem_mark.line + 1U : 0U;
}

static bool event_has_anchor_or_tag(const yaml_event_t *event)
{
    switch (event->type) {
    case YAML_SCALAR_EVENT:
        return event->data.scalar.anchor != NULL
            || event->data.scalar.tag != NULL;
    case YAML_SEQUENCE_START_EVENT:
        return event->data.sequence_start.anchor != NULL
            || event->data.sequence_start.tag != NULL;
    case YAML_MAPPING_START_EVENT:
        return event->data.mapping_start.anchor != NULL
            || event->data.mapping_start.tag != NULL;
    default:
        return false;
    }
}

static bool validate_yaml_stream(
    const unsigned char *bytes,
    size_t length,
    struct mscpd_config_error *error
)
{
    yaml_parser_t parser;
    yaml_event_t event;
    size_t documents = 0U;
    bool complete = false;
    bool valid = false;

    if (!yaml_parser_initialize(&parser)) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "libyaml parser initialization failed");
        return false;
    }
    yaml_parser_set_input_string(&parser, bytes, length);
    while (!complete) {
        if (!yaml_parser_parse(&parser, &event)) {
            set_error(error, MSCPD_CONFIG_SYNTAX, parser_line(&parser),
                "YAML parse error: %s",
                parser.problem != NULL ? parser.problem : "unknown error");
            goto cleanup;
        }
        if (event.type == YAML_ALIAS_EVENT || event_has_anchor_or_tag(&event)) {
            set_error(error, MSCPD_CONFIG_SCHEMA,
                event.start_mark.line + 1U,
                "anchors, aliases, and explicit tags are forbidden");
            yaml_event_delete(&event);
            goto cleanup;
        }
        if (event.type == YAML_DOCUMENT_START_EVENT) {
            ++documents;
            if (documents != 1U
                || event.data.document_start.version_directive != NULL
                || event.data.document_start.tag_directives.start
                    != event.data.document_start.tag_directives.end) {
                set_error(error, MSCPD_CONFIG_SCHEMA,
                    event.start_mark.line + 1U,
                    "exactly one document without directives is required");
                yaml_event_delete(&event);
                goto cleanup;
            }
        }
        complete = event.type == YAML_STREAM_END_EVENT;
        yaml_event_delete(&event);
    }
    if (documents != 1U) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "exactly one YAML document is required");
        goto cleanup;
    }
    valid = true;

cleanup:
    yaml_parser_delete(&parser);
    return valid;
}

static bool scalar_equals(const yaml_node_t *node, const char *text)
{
    size_t length = strlen(text);

    return node != NULL && node->type == YAML_SCALAR_NODE
        && node->data.scalar.length == length
        && memcmp(node->data.scalar.value, text, length) == 0;
}

static bool scalar_copy(
    const yaml_node_t *node,
    char *destination,
    size_t capacity
)
{
    size_t length;

    if (node == NULL || node->type != YAML_SCALAR_NODE
        || destination == NULL || capacity == 0U) {
        return false;
    }
    length = node->data.scalar.length;
    if (length == 0U || length >= capacity
        || memchr(node->data.scalar.value, '\0', length) != NULL) {
        return false;
    }
    memcpy(destination, node->data.scalar.value, length);
    destination[length] = '\0';
    return true;
}

static bool scalar_u32(
    const yaml_node_t *node,
    uint32_t minimum,
    uint32_t maximum,
    uint32_t *result
)
{
    uint64_t value = 0U;
    size_t index;

    if (node == NULL || node->type != YAML_SCALAR_NODE
        || node->data.scalar.length == 0U || result == NULL) {
        return false;
    }
    for (index = 0U; index < node->data.scalar.length; ++index) {
        unsigned int digit;
        unsigned char byte = node->data.scalar.value[index];

        if (byte < (unsigned char)'0' || byte > (unsigned char)'9') {
            return false;
        }
        digit = (unsigned int)(byte - (unsigned char)'0');
        if (value > (UINT32_MAX - digit) / 10U) {
            return false;
        }
        value = value * 10U + digit;
    }
    if (value < minimum || value > maximum) {
        return false;
    }
    *result = (uint32_t)value;
    return true;
}

static int hex_digit(unsigned char value)
{
    if (value >= (unsigned char)'0' && value <= (unsigned char)'9') {
        return (int)(value - (unsigned char)'0');
    }
    if (value >= (unsigned char)'a' && value <= (unsigned char)'f') {
        return (int)(value - (unsigned char)'a') + 10;
    }
    if (value >= (unsigned char)'A' && value <= (unsigned char)'F') {
        return (int)(value - (unsigned char)'A') + 10;
    }
    return -1;
}

static bool scalar_system_id(const yaml_node_t *node, uint8_t result[6])
{
    size_t index;

    if (node == NULL || node->type != YAML_SCALAR_NODE
        || node->data.scalar.length != 17U) {
        return false;
    }
    for (index = 0U; index < 6U; ++index) {
        int high = hex_digit(node->data.scalar.value[index * 3U]);
        int low = hex_digit(node->data.scalar.value[index * 3U + 1U]);

        if (high < 0 || low < 0
            || (index != 5U
                && node->data.scalar.value[index * 3U + 2U]
                    != (unsigned char)':')) {
            return false;
        }
        result[index] = (uint8_t)((unsigned int)high << 4U
            | (unsigned int)low);
    }
    return (result[0] | result[1]) != 0U;
}

static bool hardware_version(const yaml_node_t *node,
    struct mscpd_controller_identity *identity)
{
    const size_t length = sizeof(identity->hardware_version);

    if (node->type != YAML_SCALAR_NODE || node->data.scalar.length != length * 2U) {
        return false;
    }
    /* SHOW CLUSTER prints the most significant byte first. Reverse the
     * octets, keeping the two hex digits of each octet together. */
    for (size_t i = 0U; i < length; ++i) {
        int high = hex_digit(node->data.scalar.value[2U * i]);
        int low = hex_digit(node->data.scalar.value[2U * i + 1U]);

        if (high < 0 || low < 0) {
            return false;
        }
        identity->hardware_version[length - 1U - i] = (uint8_t)(high * 16 + low);
    }
    return true;
}

static bool node_name_valid(const char *name)
{
    size_t length;
    size_t index;

    if (name == NULL) {
        return false;
    }
    length = strlen(name);
    if (length == 0U || length >= MSCPD_CONFIG_NODE_NAME_SIZE) {
        return false;
    }
    for (index = 0U; index < length; ++index) {
        unsigned char value = (unsigned char)name[index];

        if (!isupper(value) && !isdigit(value)
            && value != (unsigned char)'$' && value != (unsigned char)'_') {
            return false;
        }
    }
    return true;
}

static yaml_node_t *mapping_value(
    yaml_document_t *document,
    yaml_node_pair_t *pair,
    const char **key_text,
    char key_buffer[64]
)
{
    yaml_node_t *key = yaml_document_get_node(document, pair->key);
    yaml_node_t *value = yaml_document_get_node(document, pair->value);

    if (!scalar_copy(key, key_buffer, 64U)) {
        return NULL;
    }
    *key_text = key_buffer;
    return value;
}

static bool set_unique(unsigned int *fields, unsigned int field)
{
    if ((*fields & field) != 0U) {
        return false;
    }
    *fields |= field;
    return true;
}

static bool parse_network(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    static const unsigned int required = NETWORK_INTERFACE
        | NETWORK_GROUP | NETWORK_PEERS;
    unsigned int fields = 0U;
    yaml_node_pair_t *pair;

    if (node == NULL || node->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U, "network must be a mapping");
        return false;
    }
    for (pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);
        uint32_t number;

        if (value == NULL) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "network keys must be short scalars");
            return false;
        }
        if (strcmp(key, "interface") == 0) {
            if (!set_unique(&fields, NETWORK_INTERFACE)
                || !scalar_copy(value, config->interface_name,
                    sizeof(config->interface_name))) {
                goto invalid;
            }
        } else if (strcmp(key, "group") == 0) {
            if (!set_unique(&fields, NETWORK_GROUP)
                || !scalar_u32(value, 1U, UINT32_C(0xfeff), &number)) {
                goto invalid;
            }
            config->group = (uint16_t)number;
        } else if (strcmp(key, "accept_cluster_peers") == 0) {
            if (!set_unique(&fields, NETWORK_PEERS)
                || !scalar_u32(value, 1U, 8U, &number)) {
                goto invalid;
            }
            config->maximum_peers = (size_t)number;
        } else if (strcmp(key, "scs_system_id") == 0) {
            if (!set_unique(&fields, NETWORK_SCS_ID)
                || !scalar_system_id(value, config->scs_system_id)) {
                goto invalid;
            }
            config->scs_system_id_explicit = true;
        } else {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "unknown network field '%s'", key);
            return false;
        }
        continue;

invalid:
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "invalid or duplicate network field '%s'", key);
        return false;
    }
    if ((fields & required) != required) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "required network fields are missing");
        return false;
    }
    return true;
}

static bool parse_authorization(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    yaml_node_pair_t *pair;
    unsigned int fields = 0U;

    if (node == NULL || node->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "authorization must be a mapping");
        return false;
    }
    for (pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);

        if (value == NULL || strcmp(key, "password_file") != 0) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "authorization accepts only password_file");
            return false;
        }
        if (!set_unique(&fields, 1U)
            || !scalar_copy(value, config->password_file,
                sizeof(config->password_file))
            || config->password_file[0] != '/') {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "password_file must be one absolute path");
            return false;
        }
    }
    if (fields != 1U) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "password_file is required");
        return false;
    }
    return true;
}

static bool parse_controller(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    static const unsigned int required = CONTROLLER_PROFILE
        | CONTROLLER_NODE | CONTROLLER_CLASS;
    unsigned int fields = 0U;
    yaml_node_pair_t *pair;

    if (node == NULL || node->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "controller must be a mapping");
        return false;
    }
    for (pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);
        uint32_t number;

        if (value == NULL) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "controller keys must be short scalars");
            return false;
        }
        if (strcmp(key, "profile") == 0) {
            if (!set_unique(&fields, CONTROLLER_PROFILE)
                || (!scalar_equals(value, "cmdnas-hsc") && !scalar_equals(value, "hsc50"))
                || !scalar_copy(value, config->controller_profile,
                    sizeof(config->controller_profile))) {
                goto invalid;
            }
        } else if (strcmp(key, "node_name") == 0) {
            if (!set_unique(&fields, CONTROLLER_NODE)
                || !scalar_copy(value, config->node_name,
                    sizeof(config->node_name))
                || !node_name_valid(config->node_name)) {
                goto invalid;
            }
        } else if (strcmp(key, "hardware_type") == 0) {
            char *type = config->identity.hardware_type;

            if (!set_unique(&fields, CONTROLLER_HW_TYPE)
                || !scalar_copy(value, type, sizeof(config->identity.hardware_type))
                || strlen(type) != 4U || type[0] != 'H' || type[1] != 'S'
                || !isdigit((unsigned char)type[2]) || !isdigit((unsigned char)type[3])) {
                goto invalid;
            }
        } else if (strcmp(key, "software_version") == 0) {
            char *version = config->identity.software_version;

            if (!set_unique(&fields, CONTROLLER_SW_VERSION)
                || !scalar_copy(value, version, sizeof(config->identity.software_version))
                || strlen(version) != 4U || version[0] != 'V'
                || !isdigit((unsigned char)version[1])
                || (version[2] != '.' && !isdigit((unsigned char)version[2]))
                || !isdigit((unsigned char)version[3])) {
                goto invalid;
            }
        } else if (strcmp(key, "hardware_version") == 0) {
            if (!set_unique(&fields, CONTROLLER_HW_VERSION)
                || !hardware_version(value, &config->identity)) {
                goto invalid;
            }
        } else if (strcmp(key, "allocation_class") == 0) {
            if (!set_unique(&fields, CONTROLLER_CLASS)
                || !scalar_u32(value, 1U, UINT8_MAX, &number)) {
                goto invalid;
            }
            config->allocation_class = (uint8_t)number;
        } else if (strcmp(key, "mscp_credits") == 0) {
            if (!set_unique(&fields, CONTROLLER_CREDITS)
                || !scalar_u32(value, MSCPD_MSCP_CREDITS_MIN,
                    MSCPD_MSCP_CREDITS_MAX, &number)) {
                goto invalid;
            }
            config->mscp_credits = (uint16_t)number;
        } else if (strcmp(key, "console") == 0) {
            if (!set_unique(&fields, CONTROLLER_CONSOLE)
                || !(scalar_equals(value, "true")
                    || scalar_equals(value, "false"))) {
                goto invalid;
            }
            config->console = scalar_equals(value, "true");
        } else {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "unknown controller field '%s'", key);
            return false;
        }
        continue;

invalid:
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "invalid or duplicate controller field '%s'", key);
        return false;
    }
    if ((fields & required) != required) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "required controller fields are missing");
        return false;
    }
    return true;
}

static bool parse_backend(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config_device *device,
    struct mscpd_config_error *error
)
{
    unsigned int fields = 0U;
    yaml_node_pair_t *pair;

    if (node == NULL || node->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U, "backend must be a mapping");
        return false;
    }
    for (pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);

        if (value == NULL) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "backend keys must be short scalars");
            return false;
        }
        if (strcmp(key, "type") == 0) {
            if (!set_unique(&fields, BACKEND_TYPE)) {
                goto invalid;
            }
            if (scalar_equals(value, "file-image")) {
                device->backend = MSCPD_CONFIG_BACKEND_FILE_IMAGE;
            } else if (scalar_equals(value, "block-device")) {
                device->backend = MSCPD_CONFIG_BACKEND_BLOCK_DEVICE;
            } else if (scalar_equals(value, "optical-device")) {
                device->backend = MSCPD_CONFIG_BACKEND_OPTICAL_DEVICE;
            } else if (scalar_equals(value, "tape-device")) {
                device->backend = MSCPD_CONFIG_BACKEND_TAPE_DEVICE;
            } else {
                goto invalid;
            }
        } else if (strcmp(key, "path") == 0) {
            if (!set_unique(&fields, BACKEND_PATH)
                || !scalar_copy(value, device->path, sizeof(device->path))
                || device->path[0] != '/') {
                goto invalid;
            }
        } else {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "unknown backend field '%s'", key);
            return false;
        }
        continue;

invalid:
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "invalid or duplicate backend field '%s'", key);
        return false;
    }
    if (fields != (BACKEND_TYPE | BACKEND_PATH)) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "backend type and path are required");
        return false;
    }
    return true;
}

static bool parse_drive_profile(const yaml_node_t *value,
    struct mscpd_config_device *device)
{
    static const struct mscpd_drive_profile profiles[] = {
        /* Name, user blocks, media ID, model, sectors/track, tracks/cylinder. */
        {"ra81",  891072U, UINT32_C(0x25641051),  5U, 51U, 14U},
        {"ra82", 1216665U, UINT32_C(0x25641052), 11U, 57U, 15U},
        {"ra90", 2376153U, UINT32_C(0x2564105a), 19U, 69U, 13U},
        {"ra92", 2940951U, UINT32_C(0x2564105c), 29U, 73U, 13U}
    };

    if (scalar_equals(value, "generic")) {
        device->drive_profile = NULL;
        return true;
    }
    for (size_t i = 0U; i < sizeof(profiles) / sizeof(profiles[0]); ++i) {
        if (scalar_equals(value, profiles[i].name)) {
            device->drive_profile = &profiles[i];
            return true;
        }
    }
    return false;
}

static bool parse_device(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config_device *device,
    struct mscpd_config_error *error
)
{
    static const unsigned int required = DEVICE_SERVICE | DEVICE_UNIT
        | DEVICE_ACCESS | DEVICE_BACKEND;
    unsigned int fields = 0U;
    yaml_node_pair_t *pair;

    if (node == NULL || node->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "each device must be a mapping");
        return false;
    }
    for (pair = node->data.mapping.pairs.start;
         pair < node->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);
        uint32_t number;

        if (value == NULL) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "device keys must be short scalars");
            return false;
        }
        if (strcmp(key, "service") == 0) {
            if (!set_unique(&fields, DEVICE_SERVICE)) {
                goto invalid;
            }
            if (scalar_equals(value, "mscp")) {
                device->service = MSCPD_CONFIG_SERVICE_MSCP;
            } else if (scalar_equals(value, "tmscp")) {
                device->service = MSCPD_CONFIG_SERVICE_TMSCP;
            } else {
                goto invalid;
            }
        } else if (strcmp(key, "unit") == 0) {
            if (!set_unique(&fields, DEVICE_UNIT)
                || !scalar_u32(value, 0U, UINT8_MAX, &number)) {
                goto invalid;
            }
            device->unit = (uint16_t)number;
        } else if (strcmp(key, "access") == 0) {
            if (!set_unique(&fields, DEVICE_ACCESS)) {
                goto invalid;
            }
            if (scalar_equals(value, "read-only")) {
                device->access = MSCPD_CONFIG_ACCESS_READ_ONLY;
            } else if (scalar_equals(value, "read-write")) {
                device->access = MSCPD_CONFIG_ACCESS_READ_WRITE;
            } else {
                goto invalid;
            }
        } else if (strcmp(key, "drive_profile") == 0) {
            if (!set_unique(&fields, DEVICE_DRIVE_PROFILE)
                || !parse_drive_profile(value, device)) {
                goto invalid;
            }
        } else if (strcmp(key, "backend") == 0) {
            if (!set_unique(&fields, DEVICE_BACKEND)) {
                goto invalid;
            }
            if (!parse_backend(document, value, device, error)) {
                return false;
            }
        } else {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "unknown device field '%s'", key);
            return false;
        }
        continue;

invalid:
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "invalid or duplicate device field '%s'", key);
        return false;
    }
    if ((fields & required) != required) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "service, unit, access, and backend are required");
        return false;
    }
    if ((fields & DEVICE_DRIVE_PROFILE) != 0U
        && (device->service != MSCPD_CONFIG_SERVICE_MSCP
            || (device->backend != MSCPD_CONFIG_BACKEND_FILE_IMAGE
                && device->backend != MSCPD_CONFIG_BACKEND_BLOCK_DEVICE))) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "drive_profile requires an MSCP file-image or block-device");
        return false;
    }
    return true;
}

static bool parse_devices(
    yaml_document_t *document,
    const yaml_node_t *node,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    yaml_node_item_t *item;
    size_t index;
    size_t previous;

    if (node == NULL || node->type != YAML_SEQUENCE_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "devices must be a sequence");
        return false;
    }
    config->device_count = (size_t)(node->data.sequence.items.top
        - node->data.sequence.items.start);
    if (config->device_count == 0U
        || config->device_count > MSCPD_CONFIG_MAX_DEVICES) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "devices must contain between 1 and 8 entries");
        return false;
    }
    index = 0U;
    for (item = node->data.sequence.items.start;
         item < node->data.sequence.items.top; ++item, ++index) {
        struct mscpd_config_device *device = &config->devices[index];
        yaml_node_t *device_node = yaml_document_get_node(document, *item);

        if (!parse_device(document, device_node, device, error)) {
            return false;
        }
        if (device->service == MSCPD_CONFIG_SERVICE_MSCP) {
            if (device->unit == 0U
                || device->backend == MSCPD_CONFIG_BACKEND_TAPE_DEVICE
                || (device->backend == MSCPD_CONFIG_BACKEND_OPTICAL_DEVICE
                    && device->access != MSCPD_CONFIG_ACCESS_READ_ONLY)) {
                set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                    "device %zu has an invalid MSCP unit/backend/access", index);
                return false;
            }
        } else if (device->backend != MSCPD_CONFIG_BACKEND_TAPE_DEVICE) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "device %zu requires tape-device for TMSCP", index);
            return false;
        }
        for (previous = 0U; previous < index; ++previous) {
            if (config->devices[previous].service == device->service
                && config->devices[previous].unit == device->unit) {
                set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                    "duplicate service/unit pair at device %zu", index);
                return false;
            }
        }
    }
    return true;
}

static bool parse_document(
    yaml_document_t *document,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    static const unsigned int required = ROOT_VERSION | ROOT_NETWORK
        | ROOT_AUTHORIZATION | ROOT_CONTROLLER | ROOT_DEVICES;
    yaml_node_t *root = yaml_document_get_root_node(document);
    yaml_node_pair_t *pair;
    unsigned int fields = 0U;

    if (root == NULL || root->type != YAML_MAPPING_NODE) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "document root must be a mapping");
        return false;
    }
    for (pair = root->data.mapping.pairs.start;
         pair < root->data.mapping.pairs.top; ++pair) {
        char key_buffer[64];
        const char *key;
        yaml_node_t *value = mapping_value(document, pair, &key, key_buffer);
        uint32_t number;

        if (value == NULL) {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "top-level keys must be short scalars");
            return false;
        }
        if (strcmp(key, "version") == 0) {
            if (!set_unique(&fields, ROOT_VERSION)
                || !scalar_u32(value, MSCPD_CONFIG_FORMAT_VERSION,
                    MSCPD_CONFIG_FORMAT_VERSION, &number)) {
                goto invalid;
            }
            config->version = number;
        } else if (strcmp(key, "network") == 0) {
            if (!set_unique(&fields, ROOT_NETWORK)) {
                goto invalid;
            }
            if (!parse_network(document, value, config, error)) {
                return false;
            }
        } else if (strcmp(key, "authorization") == 0) {
            if (!set_unique(&fields, ROOT_AUTHORIZATION)) {
                goto invalid;
            }
            if (!parse_authorization(document, value, config, error)) {
                return false;
            }
        } else if (strcmp(key, "controller") == 0) {
            if (!set_unique(&fields, ROOT_CONTROLLER)) {
                goto invalid;
            }
            if (!parse_controller(document, value, config, error)) {
                return false;
            }
        } else if (strcmp(key, "devices") == 0) {
            if (!set_unique(&fields, ROOT_DEVICES)) {
                goto invalid;
            }
            if (!parse_devices(document, value, config, error)) {
                return false;
            }
        } else {
            set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                "unknown top-level field '%s'", key);
            return false;
        }
        continue;

invalid:
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "invalid or duplicate top-level field '%s'", key);
        return false;
    }
    if (fields != required) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "required top-level fields are missing");
        return false;
    }
    if (strcmp(config->controller_profile, "hsc50") != 0) {
        for (size_t i = 0U; i < config->device_count; ++i) {
            const struct mscpd_config_device *device = &config->devices[i];

            if (device->drive_profile != NULL) {
                set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
                    "unit %u drive_profile '%s' requires controller.profile: hsc50",
                    (unsigned int)device->unit, device->drive_profile->name);
                return false;
            }
        }
    }
    return true;
}

enum mscpd_config_status mscpd_config_load_text(
    const char *text,
    size_t length,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    yaml_parser_t parser;
    yaml_document_t document;
    bool valid;

    if (error != NULL) {
        memset(error, 0, sizeof(*error));
    }
    if (text == NULL || config == NULL || length == 0U) {
        set_error(error, MSCPD_CONFIG_SYNTAX, 0U, "empty configuration");
        return MSCPD_CONFIG_SYNTAX;
    }
    if (length > MSCPD_CONFIG_MAX_FILE_BYTES) {
        set_error(error, MSCPD_CONFIG_TOO_LARGE, 0U,
            "configuration exceeds the 64 KiB limit");
        return MSCPD_CONFIG_TOO_LARGE;
    }
    if (memchr(text, '\0', length) != NULL) {
        set_error(error, MSCPD_CONFIG_SYNTAX, 0U,
            "configuration contains a NUL byte");
        return MSCPD_CONFIG_SYNTAX;
    }
    if (!validate_yaml_stream((const unsigned char *)text, length, error)) {
        return error != NULL ? error->status : MSCPD_CONFIG_SCHEMA;
    }
    if (!yaml_parser_initialize(&parser)) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "libyaml parser initialization failed");
        return MSCPD_CONFIG_IO;
    }
    yaml_parser_set_input_string(&parser, (const unsigned char *)text, length);
    if (!yaml_parser_load(&parser, &document)) {
        set_error(error, MSCPD_CONFIG_SYNTAX, parser_line(&parser),
            "YAML load error: %s",
            parser.problem != NULL ? parser.problem : "unknown error");
        yaml_parser_delete(&parser);
        return MSCPD_CONFIG_SYNTAX;
    }
    memset(config, 0, sizeof(*config));
    config->mscp_credits = MSCPD_MSCP_CREDITS_DEFAULT;
    config->identity = mscpd_default_controller_identity;
    valid = parse_document(&document, config, error);
    yaml_document_delete(&document);
    yaml_parser_delete(&parser);
    if (!valid) {
        return error != NULL ? error->status : MSCPD_CONFIG_SCHEMA;
    }
    if (error != NULL) {
        error->status = MSCPD_CONFIG_OK;
        error->line = 0U;
        error->message[0] = '\0';
    }
    return MSCPD_CONFIG_OK;
}

enum mscpd_config_status mscpd_config_load_file(
    const char *path,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    struct stat path_status;
    struct stat fd_status;
    char *bytes = NULL;
    size_t done = 0U;
    int descriptor = -1;
    enum mscpd_config_status result = MSCPD_CONFIG_IO;

    if (error != NULL) {
        memset(error, 0, sizeof(*error));
    }
    if (path == NULL || path[0] != '/' || config == NULL) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "configuration path must be absolute");
        return MSCPD_CONFIG_IO;
    }
    if (lstat(path, &path_status) != 0 || !S_ISREG(path_status.st_mode)) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "configuration must be a regular file, not a symlink");
        return MSCPD_CONFIG_IO;
    }
    do {
        descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    } while (descriptor < 0 && errno == EINTR);
    if (descriptor < 0 || fstat(descriptor, &fd_status) != 0
        || !S_ISREG(fd_status.st_mode)
        || fd_status.st_dev != path_status.st_dev
        || fd_status.st_ino != path_status.st_ino) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "configuration changed or could not be opened safely");
        if (descriptor >= 0) {
            (void)close(descriptor);
        }
        return MSCPD_CONFIG_IO;
    }
    bytes = malloc(MSCPD_CONFIG_MAX_FILE_BYTES + 1U);
    if (bytes == NULL) {
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "configuration allocation failed");
        (void)close(descriptor);
        return MSCPD_CONFIG_IO;
    }
    while (done <= MSCPD_CONFIG_MAX_FILE_BYTES) {
        ssize_t count = read(descriptor, bytes + done,
            MSCPD_CONFIG_MAX_FILE_BYTES + 1U - done);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            set_error(error, MSCPD_CONFIG_IO, 0U,
                "configuration read failed");
            goto cleanup;
        }
        if (count == 0) {
            break;
        }
        done += (size_t)count;
    }
    if (close(descriptor) != 0) {
        descriptor = -1;
        set_error(error, MSCPD_CONFIG_IO, 0U,
            "configuration close failed");
        goto cleanup;
    }
    descriptor = -1;
    if (done > MSCPD_CONFIG_MAX_FILE_BYTES) {
        set_error(error, MSCPD_CONFIG_TOO_LARGE, 0U,
            "configuration exceeds the 64 KiB limit");
        result = MSCPD_CONFIG_TOO_LARGE;
        goto cleanup;
    }
    result = mscpd_config_load_text(bytes, done, config, error);

cleanup:
    if (descriptor >= 0) {
        (void)close(descriptor);
    }
    free(bytes);
    return result;
}

enum mscpd_config_status mscpd_config_validate_runtime(
    const struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    size_t index;

    if (error != NULL) {
        memset(error, 0, sizeof(*error));
    }
    if (config == NULL || config->version != MSCPD_CONFIG_FORMAT_VERSION) {
        set_error(error, MSCPD_CONFIG_SCHEMA, 0U,
            "configuration object is invalid");
        return MSCPD_CONFIG_SCHEMA;
    }
    for (index = 0U; index < config->device_count; ++index) {
        const struct mscpd_config_device *device = &config->devices[index];

        if ((device->service == MSCPD_CONFIG_SERVICE_MSCP
                && device->backend != MSCPD_CONFIG_BACKEND_FILE_IMAGE
                && device->backend != MSCPD_CONFIG_BACKEND_BLOCK_DEVICE
                && device->backend != MSCPD_CONFIG_BACKEND_OPTICAL_DEVICE)
            || (device->service == MSCPD_CONFIG_SERVICE_TMSCP
                && device->backend != MSCPD_CONFIG_BACKEND_TAPE_DEVICE)) {
            set_error(error, MSCPD_CONFIG_UNSUPPORTED, 0U,
                "device %zu requests an unimplemented backend", index);
            return MSCPD_CONFIG_UNSUPPORTED;
        }
    }
    return MSCPD_CONFIG_OK;
}

const char *mscpd_config_status_name(enum mscpd_config_status status)
{
    switch (status) {
    case MSCPD_CONFIG_OK:
        return "ok";
    case MSCPD_CONFIG_IO:
        return "io";
    case MSCPD_CONFIG_TOO_LARGE:
        return "too-large";
    case MSCPD_CONFIG_SYNTAX:
        return "syntax";
    case MSCPD_CONFIG_SCHEMA:
        return "schema";
    case MSCPD_CONFIG_UNSUPPORTED:
        return "unsupported";
    }
    return "unknown";
}
