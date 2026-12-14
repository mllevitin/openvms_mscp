/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/config/yaml.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned int checks;
static unsigned int failures;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        (void)fprintf(stderr, "FAIL %s:%d: %s\n", \
            __FILE__, __LINE__, #condition); \
    } \
} while (0)

static const char current_config[] =
    "version: 1\n"
    "network:\n"
    "  interface: enp1s0\n"
    "  group: 42\n"
    "  accept_cluster_peers: 3\n"
    "  scs_system_id: '34:12:00:00:00:00'\n"
    "authorization: {password_file: /etc/mscpd/cluster-password}\n"
    "controller:\n"
    "  profile: cmdnas-hsc\n"
    "  node_name: HSC001\n"
    "  allocation_class: 17\n"
    "devices:\n"
    "  - service: mscp\n"
    "    unit: 1\n"
    "    access: read-write\n"
    "    backend: {type: file-image, path: /var/lib/mscpd/unit1.img}\n"
    "  - {service: mscp, unit: 2, access: read-only, backend: {type: block-device, path: /dev/disk/by-id/wwn-test}}\n";

static const char all_types_config[] =
    "version: 1\n"
    "network: {interface: en0, group: 42, accept_cluster_peers: 8}\n"
    "authorization: {password_file: /etc/mscpd/password}\n"
    "controller: {profile: cmdnas-hsc, node_name: HSC001, allocation_class: 1}\n"
    "devices:\n"
    "  - {service: mscp, unit: 1, access: read-write, backend: {type: file-image, path: /var/lib/mscpd/unit1.img}}\n"
    "  - {service: mscp, unit: 9, access: read-only, backend: {type: optical-device, path: /dev/cdrom}}\n"
    "  - {service: tmscp, unit: 0, access: read-only, backend: {type: tape-device, path: /dev/tape/by-id/test-nst}}\n";

static enum mscpd_config_status load(
    const char *text,
    struct mscpd_config *config,
    struct mscpd_config_error *error
)
{
    return mscpd_config_load_text(text, strlen(text), config, error);
}

static void expect_failure(const char *text, enum mscpd_config_status expected)
{
    struct mscpd_config config;
    struct mscpd_config_error error;
    enum mscpd_config_status status = load(text, &config, &error);

    CHECK(status == expected);
    CHECK(error.status == expected);
    CHECK(error.message[0] != '\0');
}

static void test_current_config(void)
{
    struct mscpd_config config;
    struct mscpd_config_error error;

    char native[sizeof(current_config)];
    memcpy(native, current_config, sizeof(native));
    memcpy(strstr(native, "cmdnas-hsc"), "hsc50     ", 10U);
    CHECK(load(native, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(strcmp(config.controller_profile, "hsc50") == 0);
    CHECK(load(current_config, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(config.version == 1U);
    CHECK(strcmp(config.interface_name, "enp1s0") == 0);
    CHECK(config.group == 42U);
    CHECK(config.maximum_peers == 3U);
    CHECK(config.scs_system_id_explicit);
    CHECK(config.scs_system_id[0] == 0x34U);
    CHECK(config.scs_system_id[1] == 0x12U);
    CHECK(strcmp(config.password_file, "/etc/mscpd/cluster-password") == 0);
    CHECK(strcmp(config.controller_profile, "cmdnas-hsc") == 0);
    CHECK(strcmp(config.node_name, "HSC001") == 0);
    CHECK(config.allocation_class == 17U);
    CHECK(config.mscp_credits == 8U);
    CHECK(strcmp(config.identity.hardware_type, "HS50") == 0);
    CHECK(strcmp(config.identity.software_version, "V1.0") == 0);
    CHECK(memcmp(config.identity.hardware_version, "            ", 12U) == 0);
    CHECK(!config.console);
    CHECK(config.device_count == 2U);
    CHECK(config.devices[0].service == MSCPD_CONFIG_SERVICE_MSCP);
    CHECK(config.devices[0].unit == 1U);
    CHECK(config.devices[0].access == MSCPD_CONFIG_ACCESS_READ_WRITE);
    CHECK(config.devices[0].backend == MSCPD_CONFIG_BACKEND_FILE_IMAGE);
    CHECK(strcmp(config.devices[0].path, "/var/lib/mscpd/unit1.img") == 0);
    CHECK(config.devices[1].unit == 2U);
    CHECK(config.devices[1].access == MSCPD_CONFIG_ACCESS_READ_ONLY);
    CHECK(config.devices[1].backend == MSCPD_CONFIG_BACKEND_BLOCK_DEVICE);
    CHECK(mscpd_config_validate_runtime(&config, &error) == MSCPD_CONFIG_OK);
}

static void test_controller_identity(void)
{
    static const char *const bad[] = {
        "  hardware_type: HS7\n", "  hardware_type: HS700\n",
        "  hardware_type: HSC5\n", "  hardware_type: hs50\n",
        "  hardware_type: HS0X\n", "  hardware_type: [HS70]\n",
        "  hardware_type: HS70\n  hardware_type: HS70\n",
        "  software_version: V12\n", "  software_version: V1.00\n",
        "  software_version: V1.A\n", "  software_version: V...\n",
        "  software_version: X123\n", "  software_version: v394\n",
        "  software_version: V394\n  software_version: V860\n",
        "  hardware_version: ''\n", "  hardware_version: [0]\n",
        "  hardware_version: '00000000000000000000000'\n",
        "  hardware_version: '0000000000000000000000000'\n",
        "  hardware_version: '00000000000000000000000G'\n",
        "  hardware_version: '000000000000000000000000'\n"
        "  hardware_version: '111111111111111111111111'\n"
    };
    struct mscpd_config config;
    struct mscpd_config_error error;
    const char *devices = strstr(current_config, "devices:");
    char text[sizeof(current_config) + 160U];

    for (size_t i = 0U; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        int size = snprintf(text, sizeof(text), "%.*s%s%s",
            (int)(devices - current_config), current_config, bad[i], devices);
        CHECK(size > 0 && (size_t)size < sizeof(text));
        expect_failure(text, MSCPD_CONFIG_SCHEMA);
    }
    (void)snprintf(text, sizeof(text), "%.*s  hardware_version: '000000000000000000000000'\n%s",
        (int)(devices - current_config), current_config, devices);
    CHECK(load(text, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(memcmp(config.identity.hardware_version, (uint8_t[12]){0}, 12U) == 0);
    CHECK(strcmp(config.identity.hardware_type, "HS50") == 0);
    CHECK(strcmp(config.identity.software_version, "V1.0") == 0);
    (void)snprintf(text, sizeof(text), "%.*s  software_version: V8.6\n%s",
        (int)(devices - current_config), current_config, devices);
    CHECK(load(text, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(strcmp(config.identity.software_version, "V8.6") == 0);
    CHECK(memcmp(config.identity.hardware_version, "            ", 12U) == 0);
}

static void test_disk_credits(void)
{
    static const struct {
        const char *fields;
        uint16_t expected;
    } cases[] = {
        {"  mscp_credits: 2\n", 2U},
        {"  mscp_credits: 32\n", 32U},
        {"  mscp_credits: 128\n", 128U},
        {"  mscp_credits: 0\n", 0U},
        {"  mscp_credits: 1\n", 0U},
        {"  mscp_credits: 129\n", 0U},
        {"  mscp_credits: 8x\n", 0U},
        {"  mscp_credits: 8\n  mscp_credits: 8\n", 0U}
    };
    struct mscpd_config config;
    struct mscpd_config_error error;
    const char *devices = strstr(current_config, "devices:");
    char text[sizeof(current_config) + 64U];

    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int size = snprintf(text, sizeof(text), "%.*s%s%s",
            (int)(devices - current_config), current_config, cases[i].fields, devices);

        CHECK(size > 0 && (size_t)size < sizeof(text));
        if (cases[i].expected != 0U) {
            CHECK(load(text, &config, &error) == MSCPD_CONFIG_OK);
            CHECK(config.mscp_credits == cases[i].expected);
        } else {
            expect_failure(text, MSCPD_CONFIG_SCHEMA);
        }
    }
}

static void test_console(void)
{
    static const struct {
        const char *fields;
        int expected;
    } cases[] = {
        {"  console: true\n", 1},
        {"  console: false\n", 0},
        {"  console: yes\n", -1},
        {"  console: 1\n", -1},
        {"  console: true\n  console: true\n", -1}
    };
    struct mscpd_config config;
    struct mscpd_config_error error;
    const char *devices = strstr(current_config, "devices:");
    char text[sizeof(current_config) + 64U];

    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int size = snprintf(text, sizeof(text), "%.*s%s%s",
            (int)(devices - current_config), current_config, cases[i].fields, devices);

        CHECK(size > 0 && (size_t)size < sizeof(text));
        if (cases[i].expected >= 0) {
            CHECK(load(text, &config, &error) == MSCPD_CONFIG_OK);
            CHECK(config.console == (cases[i].expected == 1));
        } else {
            expect_failure(text, MSCPD_CONFIG_SCHEMA);
        }
    }
}

static void test_reserved_types(void)
{
    struct mscpd_config config;
    struct mscpd_config_error error;

    CHECK(load(all_types_config, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(!config.scs_system_id_explicit);
    CHECK(config.device_count == 3U);
    CHECK(config.devices[0].backend == MSCPD_CONFIG_BACKEND_FILE_IMAGE);
    CHECK(config.devices[1].backend == MSCPD_CONFIG_BACKEND_OPTICAL_DEVICE);
    CHECK(config.devices[2].service == MSCPD_CONFIG_SERVICE_TMSCP);
    CHECK(config.devices[2].backend == MSCPD_CONFIG_BACKEND_TAPE_DEVICE);
    CHECK(mscpd_config_validate_runtime(&config, &error) == MSCPD_CONFIG_OK);
    CHECK(error.status == MSCPD_CONFIG_OK);
}

static void test_rejections(void)
{
    static const char duplicate_version[] =
        "version: 1\nversion: 1\nnetwork: {}\n";
    static const char alias[] =
        "version: &v 1\nnetwork: *v\n";
    static const char tag[] =
        "version: !!int 1\n";
    static const char multiple[] =
        "---\nversion: 1\n---\nversion: 1\n";
    static const char unknown[] =
        "version: 1\nunknown: true\n";
    static const char malformed[] =
        "version: [1\n";
    static const char duplicate_nested[] =
        "version: 1\nnetwork: {interface: en0, interface: en1}\n";
    static const char bad_optical[] =
        "version: 1\nnetwork: {interface: en0, group: 42, accept_cluster_peers: 1}\n"
        "authorization: {password_file: /x}\n"
        "controller: {profile: cmdnas-hsc, node_name: HSC1, allocation_class: 1}\n"
        "devices: [{service: mscp, unit: 1, access: read-write, backend: {type: optical-device, path: /dev/cdrom}}]\n";
    static const char bad_tape_service[] =
        "version: 1\nnetwork: {interface: en0, group: 42, accept_cluster_peers: 1}\n"
        "authorization: {password_file: /x}\n"
        "controller: {profile: cmdnas-hsc, node_name: HSC1, allocation_class: 1}\n"
        "devices: [{service: mscp, unit: 1, access: read-only, backend: {type: tape-device, path: /dev/nst0}}]\n";
    static const char bad_tmscp_backend[] =
        "version: 1\nnetwork: {interface: en0, group: 42, accept_cluster_peers: 1}\n"
        "authorization: {password_file: /x}\n"
        "controller: {profile: cmdnas-hsc, node_name: HSC1, allocation_class: 1}\n"
        "devices: [{service: tmscp, unit: 0, access: read-only, backend: {type: block-device, path: /dev/sda}}]\n";
    static const char duplicate_unit[] =
        "version: 1\nnetwork: {interface: en0, group: 42, accept_cluster_peers: 1}\n"
        "authorization: {password_file: /x}\n"
        "controller: {profile: cmdnas-hsc, node_name: HSC1, allocation_class: 1}\n"
        "devices:\n"
        " - {service: mscp, unit: 1, access: read-only, backend: {type: file-image, path: /a}}\n"
        " - {service: mscp, unit: 1, access: read-only, backend: {type: file-image, path: /b}}\n";
    static const char relative_path[] =
        "version: 1\nnetwork: {interface: en0, group: 42, accept_cluster_peers: 1}\n"
        "authorization: {password_file: relative}\n"
        "controller: {profile: cmdnas-hsc, node_name: HSC1, allocation_class: 1}\n"
        "devices: []\n";
    char nul_text[] = {'v', 'e', 'r', '\0', 's'};
    char *too_large = malloc(MSCPD_CONFIG_MAX_FILE_BYTES + 1U);
    struct mscpd_config config;
    struct mscpd_config_error error;

    expect_failure(duplicate_version, MSCPD_CONFIG_SCHEMA);
    expect_failure(alias, MSCPD_CONFIG_SCHEMA);
    expect_failure(tag, MSCPD_CONFIG_SCHEMA);
    expect_failure(multiple, MSCPD_CONFIG_SCHEMA);
    expect_failure(unknown, MSCPD_CONFIG_SCHEMA);
    expect_failure(malformed, MSCPD_CONFIG_SYNTAX);
    expect_failure(duplicate_nested, MSCPD_CONFIG_SCHEMA);
    expect_failure(bad_optical, MSCPD_CONFIG_SCHEMA);
    expect_failure(bad_tape_service, MSCPD_CONFIG_SCHEMA);
    expect_failure(bad_tmscp_backend, MSCPD_CONFIG_SCHEMA);
    expect_failure(duplicate_unit, MSCPD_CONFIG_SCHEMA);
    expect_failure(relative_path, MSCPD_CONFIG_SCHEMA);
    CHECK(mscpd_config_load_text(nul_text, sizeof(nul_text), &config, &error)
        == MSCPD_CONFIG_SYNTAX);
    CHECK(too_large != NULL);
    if (too_large != NULL) {
        memset(too_large, 'x', MSCPD_CONFIG_MAX_FILE_BYTES + 1U);
        CHECK(mscpd_config_load_text(too_large,
            MSCPD_CONFIG_MAX_FILE_BYTES + 1U, &config, &error)
            == MSCPD_CONFIG_TOO_LARGE);
        free(too_large);
    }
}

static bool write_all(int descriptor, const char *bytes, size_t length)
{
    size_t done = 0U;

    while (done < length) {
        ssize_t count = write(descriptor, bytes + done, length - done);

        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        done += (size_t)count;
    }
    return true;
}

static void test_file_loading(void)
{
    char directory[] = "/tmp/mscpd-yaml-test-XXXXXX";
    char path[256];
    char link_path[256];
    struct mscpd_config config;
    struct mscpd_config_error error;
    int descriptor;

    CHECK(mkdtemp(directory) != NULL);
    CHECK(snprintf(path, sizeof(path), "%s/config.yaml", directory) > 0);
    CHECK(snprintf(link_path, sizeof(link_path), "%s/link.yaml", directory) > 0);
    descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    CHECK(descriptor >= 0);
    if (descriptor >= 0) {
        CHECK(write_all(descriptor, current_config, strlen(current_config)));
        CHECK(close(descriptor) == 0);
        CHECK(mscpd_config_load_file(path, &config, &error) == MSCPD_CONFIG_OK);
        CHECK(symlink(path, link_path) == 0);
        CHECK(mscpd_config_load_file(link_path, &config, &error)
            == MSCPD_CONFIG_IO);
        CHECK(unlink(link_path) == 0);
        CHECK(unlink(path) == 0);
    }
    CHECK(rmdir(directory) == 0);
}

static void test_drive_profiles(void)
{
    /* Devices may precede the controller in YAML. */
    static const char format[] =
        "version: 1\n"
        "network: {interface: en0, group: 42, accept_cluster_peers: 2}\n"
        "authorization: {password_file: /etc/mscpd/password}\n"
        "devices:\n"
        "  - {service: %s, unit: 3, access: read-only, drive_profile: %s, "
        "backend: {type: %s, path: /dev/test}}\n"
        "controller: {profile: %s, node_name: HSC001, allocation_class: 1}\n";
    static const struct {
        const char *service, *profile, *backend, *controller;
        bool valid;
    } cases[] = {
        {"mscp", "generic", "file-image", "cmdnas-hsc", true},
        {"mscp", "ra92", "block-device", "hsc50", true},
        {"mscp", "ra81", "file-image", "cmdnas-hsc", false},
        {"mscp", "ra99", "file-image", "hsc50", false},
        {"mscp", "ra90, drive_profile: ra90", "file-image", "hsc50", false},
        {"mscp", "ra82", "optical-device", "hsc50", false},
        {"tmscp", "ra82", "tape-device", "hsc50", false}
    };
    struct mscpd_config config;
    struct mscpd_config_error error;
    char text[1024];

    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        (void)snprintf(text, sizeof(text), format, cases[i].service, cases[i].profile,
            cases[i].backend, cases[i].controller);
        if (cases[i].valid) {
            CHECK(load(text, &config, &error) == MSCPD_CONFIG_OK);
            const struct mscpd_drive_profile *drive = config.devices[0].drive_profile;
            CHECK(strcmp(drive == NULL ? "generic" : drive->name, cases[i].profile) == 0);
        } else {
            expect_failure(text, MSCPD_CONFIG_SCHEMA);
        }
    }
    CHECK(load(current_config, &config, &error) == MSCPD_CONFIG_OK);
    CHECK(config.devices[0].drive_profile == NULL && config.devices[1].drive_profile == NULL);
}

int main(void)
{
    test_current_config();
    test_drive_profiles();
    test_controller_identity();
    test_disk_credits();
    test_console();
    test_reserved_types();
    test_rejections();
    test_file_loading();
    (void)printf("YAML config checks=%u failures=%u\n", checks, failures);
    return failures == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
