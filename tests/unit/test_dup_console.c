/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#include "mscpd/dup/console.h"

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

static struct mscpd_dup_console console;

/* An invented controller: two disks, and nodes with two connections each,
 * or the maximum when a node count is given. */
static void fake_status(void *context, struct mscpd_dup_status *status)
{
    size_t nodes = context != NULL ? *(const size_t *)context : 1U;
    size_t index;

    status->disk_count = 2U;
    status->disks[0].unit = 3U;
    (void)strcpy(status->disks[0].type, "RA81");
    status->disks[0].online = true;
    status->disks[0].microcode_version = 1U;
    status->disks[1].unit = 140U;
    (void)strcpy(status->disks[1].type, "DUX0");
    status->disks[1].microcode_version = 1U;
    status->disks[1].hardware_version = 12U;
    status->node_count = nodes;
    for (index = 0U; index < nodes; ++index) {
        struct mscpd_dup_node *node = &status->nodes[index];
        size_t connection;

        node->system_id[0] = (uint8_t)(0x10U + index);
        node->system_id[1] = 0x20U;
        (void)snprintf(node->name, sizeof(node->name), "TEST%c",
            (char)('A' + index));
        node->open = true;
        node->connection_count = context != NULL
            ? MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS : 2U;
        for (connection = 0U; connection < node->connection_count;
                ++connection) {
            struct mscpd_dup_connection *item = &node->connections[connection];

            (void)strcpy(item->remote_process,
                connection == 0U ? "HOST$ONE" : "HOST$TWO_DRIVER");
            (void)strcpy(item->local_process,
                connection == 0U ? "MSCP$DISK" : "MSCP$DUP");
            item->state = "OPEN";
            item->credits = (uint16_t)(10U + connection);
            item->open = true;
        }
    }
}

static void start(size_t *nodes)
{
    struct mscpd_dup_console_info info;

    memset(&info, 0, sizeof(info));
    info.node_name = "TESTC";
    info.model = "HS50";
    info.version = "V1.0";
    info.system_id[0] = 0x8bU;
    info.system_id[1] = 0x69U;
    info.boot_seconds = 1000U;
    info.status = fake_status;
    info.status_context = nodes;
    mscpd_dup_console_start(&console, &info);
}

/* Send bytes and collect everything the console queues in reply, in reads
 * of a host-sized buffer. */
static size_t exchange(
    const char *input,
    uint64_t now,
    char *output,
    size_t capacity
)
{
    size_t total = 0U;
    size_t size;

    mscpd_dup_console_input(&console, (const uint8_t *)input, strlen(input),
        now);
    do {
        size = mscpd_dup_console_read(&console, (uint8_t *)output + total,
            capacity - 1U - total < 512U ? capacity - 1U - total : 512U);
        total += size;
    } while (size != 0U);
    output[total] = '\0';
    return total;
}

/* A started console whose prompt has been woken and collected. */
static void ready(size_t *nodes)
{
    char output[64];

    start(nodes);
    (void)exchange("\x03", 0U, output, sizeof(output));
}

static void check_wake_and_editing(void)
{
    char output[256];

    start(NULL);
    CHECK(!mscpd_dup_console_pending(&console));
    (void)exchange("\x03", 0U, output, sizeof(output));
    CHECK(strcmp(output, "HSC> ") == 0);
    /* No echo; the rubout removes X, and the line runs on CR. */
    (void)exchange("FX\x7fROB\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "KMON-F Invalid or Ambiguous Command\r\nHSC> ") == 0);
    (void)exchange("SHOW\x19", 0U, output, sizeof(output));
    CHECK(strcmp(output, "HSC> ") == 0);
    (void)exchange("\r", 0U, output, sizeof(output));
    CHECK(strcmp(output, "HSC> ") == 0);
}

static void check_show_system(void)
{
    char output[512];

    ready(NULL);
    (void)exchange("sh sys\r", 4600U, output, sizeof(output));
    CHECK(strstr(output, "Up:   1:00\r\n") != NULL);
    CHECK(strstr(output, "Version: V1.0             System ID: "
        "%X00000000698B     Name: TESTC\r\n") != NULL);
    CHECK(strstr(output, "\r\nHSC Type: HS50\r\n"
        "SETSHO-I Program Exit\r\nHSC> ") != NULL);
}

static void check_show_disks(void)
{
    char output[2048];

    ready(NULL);
    (void)exchange("sh disks\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Unit    Req      Port      Type     State          Cached  Access  Version\r\n"
        "      3    --        --      RA81     Online          No     Host    MC-1, HV-0\r\n"
        "    140    --        --      DUX0     Available       No     Host    MC-1, HV-12\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    (void)exchange("SHOW D140\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Unit    Req      Port      Type     State          Cached  Access  Version\r\n"
        "    140    --        --      DUX0     Available       No     Host    MC-1, HV-12\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    (void)exchange("SHOW D7\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "SETSHO-I Disk unit 7 not found.\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    (void)exchange("SHOW D\r", 0U, output, sizeof(output));
    CHECK(strcmp(output, "KMON-F Invalid or Ambiguous Command\r\nHSC> ") == 0);
}

static void check_show_connections(void)
{
    static const char tail[] = "SETSHO-I Program Exit\r\nHSC> ";
    char output[MSCPD_DUP_CONSOLE_OUTPUT_SIZE + 1U];
    size_t nodes = MSCPD_DUP_STATUS_MAX_NODES;
    size_t size;

    ready(NULL);
    (void)exchange("SHOW CONN\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Node --, VC State: OPEN\r\n"
        "System ID:  %X000000002010       Name:  TESTA\r\n"
        "        Connection HOST$ONE         -> MSCP$DISK          State:  OPEN\r\n"
        "                Credits:  10\r\n"
        "        Connection HOST$TWO_DRIVER  -> MSCP$DUP           State:  OPEN\r\n"
        "                Credits:  11\r\n"
        "Total of 1 Virtual Circuits, 2 Open Connections\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    /* The largest snapshot still ends with the exit line and the prompt. */
    ready(&nodes);
    size = exchange("SHOW CONNECTIONS\r", 0U, output, sizeof(output));
    CHECK(size > strlen(tail)
        && strcmp(output + size - strlen(tail), tail) == 0);
    CHECK(strstr(output, "Total of 8 Virtual Circuits, 24 Open Connections")
        != NULL);
}

static void check_hardware_screens(void)
{
    char output[1024];

    ready(NULL);
    (void)exchange("SHOW LINES\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Device   CSR      Attributes\r\n"
        "--       --       --      Enabled Pseudo-Terminal\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    (void)exchange("SHOW ME\r", 0U, output, sizeof(output));
    CHECK(strncmp(output, "Disabled Memory List:\r\n--\r\n\r\n", 28U) == 0);
    CHECK(strstr(output, "Data Memory:    --\r\nSETSHO-I Program Exit\r\n")
        != NULL);
    (void)exchange("SHOW POO\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Free Lists\r\n"
        "  -- - Control Blocks\r\n"
        "  -- - Short Lifetime Control Blocks\r\n"
        "  -- - Data Buffers\r\n"
        "SETSHO-I Program Exit\r\n"
        "HSC> ") == 0);
    (void)exchange("SHOW REQ\r", 0U, output, sizeof(output));
    CHECK(strncmp(output, "Req     Status  Type", 20U) == 0);
    CHECK(strstr(output, "Loaded\r\nSETSHO-I Program Exit\r\n") != NULL);
    (void)exchange("SHOW SE CA\r", 0U, output, sizeof(output));
    CHECK(strcmp(output,
        "Cache Status\r\n        --\r\nSETSHO-I Program Exit\r\nHSC> ") == 0);
    (void)exchange("SHOW SERVER DISK\r", 0U, output, sizeof(output));
    CHECK(strncmp(output, "Disk Server Options Enabled:\r\n", 30U) == 0);
}

/* An abbreviation must name one SHOW command in the guide, including the
 * ones mscpd does not answer; a command takes only the words it needs. */
static void check_show_keywords(void)
{
    static const char *const refused[] = {
        "SHOW PO\r", "SHOW S\r", "SHOW SERVER\r", "SHOW SERVER TAPE\r",
        "SHOW SYSTEM NOW\r", "SHOW D12 X\r", "SHOW HOSTS\r", "SHOW MAX\r"
    };
    char output[256];
    size_t index;

    ready(NULL);
    for (index = 0U; index < sizeof(refused) / sizeof(refused[0]); ++index) {
        (void)exchange(refused[index], 0U, output, sizeof(output));
        CHECK(strcmp(output,
            "KMON-F Invalid or Ambiguous Command\r\nHSC> ") == 0);
    }
    (void)exchange("SHOW CI\r", 0U, output, sizeof(output));
    CHECK(strcmp(output, "KMON-F Invalid or Ambiguous Command\r\nHSC> ") == 0);
    (void)exchange("SHOW SY\r", 0U, output, sizeof(output));
    CHECK(strstr(output, "HSC Type: HS50\r\n") != NULL);
}

static enum mscpd_dup_refresh_result fake_refresh(void *context, uint16_t unit, uint64_t *id)
{
    unsigned int *calls = context;

    ++*calls;
    if (unit == 9U) {
        *id = *calls;
        return MSCPD_DUP_REFRESH_STARTED;
    }
    if (unit == 255U) {
        return MSCPD_DUP_REFRESH_BUSY;
    }
    return MSCPD_DUP_REFRESH_NOT_OPTICAL;
}

static void check_refresh(void)
{
    static const char *const invalid[] = {
        "REF DU9\r", "REFRESH\r", "refresh D9\r", "refresh du9:\r",
        "refresh du0\r", "refresh du256\r", "refresh du9 extra\r",
        "refresh du-9\r", "refresh du9999999999999999999999999999999\r",
        "REFRESH DU9                                                                 "
        "                            EXTRA\r"
    };
    unsigned int calls = 0U;
    char output[256];

    ready(NULL);
    (void)exchange("REFRESH DU9\r", 0U, output, sizeof(output));
    CHECK(strstr(output, "unavailable") != NULL);
    console.info.refresh = fake_refresh;
    console.info.refresh_context = &calls;
    for (size_t i = 0U; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        (void)exchange(invalid[i], 0U, output, sizeof(output));
        CHECK(strstr(output, "HSC> ") != NULL && calls == 0U);
    }
    (void)exchange("refresh du1\r", 0U, output, sizeof(output));
    CHECK(strstr(output, "not a configured optical drive") != NULL);
    (void)exchange("REFRESH DU255\r", 0U, output, sizeof(output));
    CHECK(strstr(output, "busy") != NULL && calls == 2U);
    CHECK(exchange("reFreSH  du9\r", 0U, output, sizeof(output)) == 0U);
    CHECK(console.refresh_id == 3U);
    (void)exchange("refresh du9\r", 0U, output, sizeof(output));
    CHECK(strstr(output, "in progress") != NULL && calls == 3U);
    mscpd_dup_console_refresh_done(&console, 2U, MSCPD_DUP_DISC_CHECKED, 123U);
    CHECK(!mscpd_dup_console_pending(&console));
    mscpd_dup_console_refresh_done(&console, 3U, MSCPD_DUP_DISC_CHECKED, 700U);
    (void)exchange("", 0U, output, sizeof(output));
    CHECK(strcmp(output, "REFRESH-I DU9 ready, 700 blocks\r\nHSC> ") == 0);
    CHECK(exchange("refresh du9\r", 0U, output, sizeof(output)) == 0U);
    mscpd_dup_console_refresh_done(&console, 4U, MSCPD_DUP_DISC_CHECKED, 0U);
    (void)exchange("", 0U, output, sizeof(output));
    CHECK(strcmp(output, "REFRESH-I DU9 empty\r\nHSC> ") == 0);
    CHECK(exchange("refresh du9\r", 0U, output, sizeof(output)) == 0U);
    mscpd_dup_console_refresh_done(&console, 5U, MSCPD_DUP_DISC_CHANGED, 700U);
    (void)exchange("", 0U, output, sizeof(output));
    CHECK(strstr(output, "wait and retry") != NULL && strstr(output, "ready") == NULL);
    CHECK(exchange("refresh du9\r", 0U, output, sizeof(output)) == 0U);
    mscpd_dup_console_refresh_done(&console, 6U, MSCPD_DUP_DISC_ERROR, 700U);
    (void)exchange("", 0U, output, sizeof(output));
    CHECK(strstr(output, "offline") != NULL && strstr(output, "ready") == NULL);
    CHECK(exchange("refresh du9\r", 0U, output, sizeof(output)) == 0U);
    ready(NULL);
    mscpd_dup_console_refresh_done(&console, 7U, MSCPD_DUP_DISC_CHECKED, 700U);
    CHECK(!mscpd_dup_console_pending(&console));
}

static void check_media_name(void)
{
    char name[8];
    /* DU, then R A and no third letter, model 81 */
    uint32_t ra81 = (UINT32_C(4) << 27) | (UINT32_C(21) << 22)
        | (UINT32_C(18) << 17) | (UINT32_C(1) << 12) | 81U;

    mscpd_dup_media_name(ra81, name);
    CHECK(strcmp(name, "RA81") == 0);
    mscpd_dup_media_name(UINT32_C(0x25495c00), name);
    CHECK(strcmp(name, "DUX0") == 0);
}

int main(void)
{
    check_wake_and_editing();
    check_show_system();
    check_show_disks();
    check_show_connections();
    check_hardware_screens();
    check_show_keywords();
    check_media_name();
    check_refresh();
    if (failures != 0U) {
        (void)fprintf(stderr, "%u of %u checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("%u checks passed\n", checks);
    return 0;
}
