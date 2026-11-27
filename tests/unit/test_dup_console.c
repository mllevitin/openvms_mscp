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

static void start(void)
{
    struct mscpd_dup_console_info info;

    memset(&info, 0, sizeof(info));
    info.node_name = "TESTC";
    info.model = "HS50";
    info.version = "V1.0";
    info.system_id[0] = 0x8bU;
    info.system_id[1] = 0x69U;
    info.boot_seconds = 1000U;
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
static void ready(void)
{
    char output[64];

    start();
    (void)exchange("\x03", 0U, output, sizeof(output));
}

static void check_wake_and_editing(void)
{
    char output[256];

    start();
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

    ready();
    (void)exchange("sh sys\r", 4600U, output, sizeof(output));
    CHECK(strstr(output, "Up:   1:00\r\n") != NULL);
    CHECK(strstr(output, "Version: V1.0             System ID: "
        "%X00000000698B     Name: TESTC\r\n") != NULL);
    CHECK(strstr(output, "\r\nHSC Type: HS50\r\n"
        "SETSHO-I Program Exit\r\nHSC> ") != NULL);
}

int main(void)
{
    check_wake_and_editing();
    check_show_system();
    if (failures != 0U) {
        (void)fprintf(stderr, "%u of %u checks failed\n", failures, checks);
        return 1;
    }
    (void)printf("%u checks passed\n", checks);
    return 0;
}
