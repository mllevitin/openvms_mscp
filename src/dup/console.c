/* SPDX-License-Identifier: Apache-2.0
 * Written by Claude (Opus 5.5).
 */

#include "mscpd/dup/console.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Command and message text follows the HSC V6.5 Software User Guide
 * (AD-GMEAA-T6, 1992). */

static const char prompt[] = "HSC> ";

/* The longest SHOW output, plus SETSHO's exit line and the prompt, must fit;
 * text beyond the buffer is dropped. */
_Static_assert(MSCPD_DUP_CONSOLE_OUTPUT_SIZE >= MSCPD_DUP_CONSOLE_LINE_MAX
        * (MSCPD_DUP_STATUS_MAX_NODES
            * (2U + 2U * MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS) + 3U),
    "SHOW CONNECTIONS must fit in the console output");
_Static_assert(MSCPD_DUP_CONSOLE_OUTPUT_SIZE >= MSCPD_DUP_CONSOLE_LINE_MAX
        * (MSCPD_DUP_STATUS_MAX_DISKS + 3U),
    "SHOW DISKS must fit in the console output");

static void append(
    struct mscpd_dup_console *console,
    const char *text,
    size_t length
)
{
    if (console->output_head + console->output_length + length
            > sizeof(console->output)) {
        memmove(console->output, console->output + console->output_head,
            console->output_length);
        console->output_head = 0U;
    }
    if (console->output_length + length > sizeof(console->output)) {
        return;
    }
    memcpy(console->output + console->output_head + console->output_length,
        text, length);
    console->output_length += length;
}

/* Queue one line of output, ending in CR LF. */
static void say(struct mscpd_dup_console *console, const char *format, ...)
{
    char text[MSCPD_DUP_CONSOLE_LINE_MAX];
    va_list arguments;
    int length;

    va_start(arguments, format);
    length = vsnprintf(text, sizeof(text) - 2U, format, arguments);
    va_end(arguments);
    if (length < 0) {
        length = 0;
    } else if ((size_t)length > sizeof(text) - 3U) {
        length = (int)(sizeof(text) - 3U);
    }
    text[length++] = '\r';
    text[length++] = '\n';
    append(console, text, (size_t)length);
}

static void queue_prompt(struct mscpd_dup_console *console)
{
    append(console, prompt, sizeof(prompt) - 1U);
}

void mscpd_dup_console_start(
    struct mscpd_dup_console *console,
    const struct mscpd_dup_console_info *info
)
{
    memset(console, 0, sizeof(*console));
    console->info = *info;
}

bool mscpd_dup_console_pending(const struct mscpd_dup_console *console)
{
    return console->output_length != 0U;
}

size_t mscpd_dup_console_read(
    struct mscpd_dup_console *console,
    uint8_t *output,
    size_t capacity
)
{
    size_t size = console->output_length < capacity
        ? console->output_length : capacity;

    memcpy(output, console->output + console->output_head, size);
    console->output_head += size;
    console->output_length -= size;
    if (console->output_length == 0U) {
        console->output_head = 0U;
    }
    return size;
}

/* Split the line into upper-case words; return the word count. */
static size_t split_words(
    const char *line,
    size_t size,
    char words[4][32]
)
{
    size_t count = 0U;
    size_t index = 0U;

    while (index < size && count < 4U) {
        size_t length = 0U;

        while (index < size && (line[index] == ' ' || line[index] == '\t')) {
            ++index;
        }
        if (index == size) {
            break;
        }
        while (index < size && line[index] != ' ' && line[index] != '\t') {
            if (length < 31U) {
                words[count][length++] = (char)toupper((unsigned char)line[index]);
            }
            ++index;
        }
        words[count][length] = '\0';
        ++count;
    }
    return count;
}

/* True if word is an abbreviation of keyword at least minimum letters long. */
static bool matches(const char *word, const char *keyword, size_t minimum)
{
    size_t length = strlen(word);

    return length >= minimum && length <= strlen(keyword)
        && strncmp(word, keyword, length) == 0;
}

static void format_time(char *output, size_t size, uint64_t seconds)
{
    static const char months[12][4] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    time_t value = (time_t)seconds;
    struct tm parts;

    if (localtime_r(&value, &parts) == NULL) {
        (void)snprintf(output, size, "%s", "?");
        return;
    }
    (void)snprintf(output, size, "%2d-%s-%04d %02d:%02d:%02d.00",
        parts.tm_mday, months[parts.tm_mon], parts.tm_year + 1900,
        parts.tm_hour, parts.tm_min, parts.tm_sec);
}

/* Twelve hex digits, most significant byte first. */
static void format_system_id(char output[13], const uint8_t system_id[6])
{
    unsigned int index;

    for (index = 0U; index < 6U; ++index) {
        (void)snprintf(output + 2U * index, 3U, "%02X",
            (unsigned int)system_id[5U - index]);
    }
}

static void show_system(struct mscpd_dup_console *console, uint64_t now)
{
    const struct mscpd_dup_console_info *info = &console->info;
    char current[32];
    char boot[32];
    uint64_t up = now > info->boot_seconds ? now - info->boot_seconds : 0U;
    char id[13];

    format_time(current, sizeof(current), now);
    format_time(boot, sizeof(boot), info->boot_seconds);
    format_system_id(id, info->system_id);
    say(console, "%s   Boot: %s   Up: %3u:%02u", current, boot,
        (unsigned int)(up / 3600U), (unsigned int)((up / 60U) % 60U));
    say(console, "Version: %-16s System ID: %%X%s     Name: %s",
        info->version, id, info->node_name);
    say(console, "HSC Type: %s", info->model);
}

static void take_status(
    const struct mscpd_dup_console *console,
    struct mscpd_dup_status *status
)
{
    memset(status, 0, sizeof(*status));
    if (console->info.status != NULL) {
        console->info.status(console->info.status_context, status);
    }
    if (status->disk_count > MSCPD_DUP_STATUS_MAX_DISKS) {
        status->disk_count = MSCPD_DUP_STATUS_MAX_DISKS;
    }
    if (status->node_count > MSCPD_DUP_STATUS_MAX_NODES) {
        status->node_count = MSCPD_DUP_STATUS_MAX_NODES;
    }
}

static void say_disk_header(struct mscpd_dup_console *console)
{
    say(console, "%s",
        "Unit    Req      Port      Type     State          Cached  Access  Version");
}

/* mscpd has no requestors or ports, so those print as "--". It has no
 * cache and no NOHOST_ACCESS table, so every unit is uncached and open to
 * hosts. */
static void say_disk(
    struct mscpd_dup_console *console,
    const struct mscpd_dup_disk *disk
)
{
    say(console, "%7u%6s%10s      %-9s%-16s%-7s%-8sMC-%u, HV-%u",
        (unsigned int)disk->unit, "--", "--", disk->type,
        disk->offline ? "Offline" : disk->online ? "Online" : "Available", "No", "Host",
        (unsigned int)disk->microcode_version,
        (unsigned int)disk->hardware_version);
}

static void show_disks(struct mscpd_dup_console *console)
{
    struct mscpd_dup_status status;
    size_t index;

    take_status(console, &status);
    say_disk_header(console);
    for (index = 0U; index < status.disk_count; ++index) {
        say_disk(console, &status.disks[index]);
    }
}

static void show_disk(struct mscpd_dup_console *console, unsigned long unit)
{
    struct mscpd_dup_status status;
    size_t index;

    take_status(console, &status);
    for (index = 0U; index < status.disk_count; ++index) {
        if (status.disks[index].unit == unit) {
            say_disk_header(console);
            say_disk(console, &status.disks[index]);
            return;
        }
    }
    say(console, "SETSHO-I Disk unit %lu not found.", unit);
}

static void show_connections(struct mscpd_dup_console *console)
{
    struct mscpd_dup_status status;
    size_t node_index;
    size_t open_connections = 0U;

    take_status(console, &status);
    for (node_index = 0U; node_index < status.node_count; ++node_index) {
        const struct mscpd_dup_node *node = &status.nodes[node_index];
        size_t count = node->connection_count;
        size_t index;
        char id[13];

        if (count > MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS) {
            count = MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS;
        }
        format_system_id(id, node->system_id);
        say(console, "Node --, VC State: %s", node->open ? "OPEN" : "CLOSED");
        say(console, "System ID:  %%X%s       Name:  %s", id, node->name);
        for (index = 0U; index < count; ++index) {
            const struct mscpd_dup_connection *connection =
                &node->connections[index];

            say(console, "        Connection %-16s -> %-16s   State:  %s",
                connection->remote_process, connection->local_process,
                connection->state != NULL ? connection->state : "");
            say(console, "                Credits:  %u",
                (unsigned int)connection->credits);
            if (connection->open) {
                ++open_connections;
            }
        }
    }
    say(console, "Total of %zu Virtual Circuits, %zu Open Connections",
        status.node_count, open_connections);
}

/* "D" followed by a decimal unit number, as in SHOW D12. */
static bool disk_unit_word(const char *word, unsigned long *unit)
{
    unsigned long value = 0U;
    size_t index;

    if (word[0] != 'D' || word[1] == '\0') {
        return false;
    }
    for (index = 1U; word[index] != '\0'; ++index) {
        if (!isdigit((unsigned char)word[index]) || value > 65535U) {
            return false;
        }
        value = value * 10U + (unsigned long)(word[index] - '0');
    }
    if (value > 65535U) {
        return false;
    }
    *unit = value;
    return true;
}

/* The console sessions are the open MSCP$DUP connections. mscpd has no
 * terminal lines of its own, and the pseudo-terminal's name, CSR and scope
 * setting are HSC details, so they print as "--". */
static void show_lines(struct mscpd_dup_console *console)
{
    struct mscpd_dup_status status;
    size_t node_index;

    take_status(console, &status);
    say(console, "%s", "Device   CSR      Attributes");
    for (node_index = 0U; node_index < status.node_count; ++node_index) {
        const struct mscpd_dup_node *node = &status.nodes[node_index];
        size_t index;

        for (index = 0U; index < node->connection_count
                && index < MSCPD_DUP_STATUS_MAX_NODE_CONNECTIONS; ++index) {
            const struct mscpd_dup_connection *connection =
                &node->connections[index];

            if (connection->open
                    && strcmp(connection->local_process, "MSCP$DUP") == 0) {
                say(console, "%s", "--       --       --      Enabled Pseudo-Terminal");
            }
        }
    }
}

/* mscpd runs in host memory, not in HSC program, control and data
 * memory, and keeps no suspect or disabled memory lists. */
static void show_memory(struct mscpd_dup_console *console)
{
    static const char *const lines[] = {
        "Disabled Memory List:", "--", "",
        "Suspect Memory List:", "--", "",
        "Maximum Memory Available:", "",
        "Program Memory: --", "Control Memory: --", "Data Memory:    --", "",
        "Actual Memory Available:", "",
        "Program Memory: --", "Control Memory: --", "Data Memory:    --"
    };
    size_t index;

    for (index = 0U; index < sizeof(lines) / sizeof(lines[0]); ++index) {
        say(console, "%s", lines[index]);
    }
}

/* mscpd has no HSC control blocks or data buffer pools. */
static void show_pool(struct mscpd_dup_console *console)
{
    say(console, "%s", "Free Lists");
    say(console, "%s", "  -- - Control Blocks");
    say(console, "%s", "  -- - Short Lifetime Control Blocks");
    say(console, "%s", "  -- - Data Buffers");
}

/* mscpd has no requestor modules, so the table is empty. */
static void show_requestors(struct mscpd_dup_console *console)
{
    say(console, "%s",
        "Req     Status  Type            Version                 Microcode Loaded");
}

/* mscpd has no cache. */
static void show_server_cache(struct mscpd_dup_console *console)
{
    say(console, "%s", "Cache Status");
    say(console, "%s", "        --");
}

/* mscpd has no disk drive controllers or sectors to time or count, and
 * enables none of the HSC disk server options. */
static void show_server_disk(struct mscpd_dup_console *console)
{
    say(console, "%s", "Disk Server Options Enabled:");
    say(console, "%s", "        Disk Drive Controller Timeout: --");
    say(console, "%s", "        Maximum Sectors per Track: --");
}

enum show_command {
    SHOW_NONE = 0,
    SHOW_CONNECTIONS,
    SHOW_DISKS,
    SHOW_LINES,
    SHOW_MEMORY,
    SHOW_POOL,
    SHOW_REQUESTORS,
    SHOW_SERVER,
    SHOW_SYSTEM
};

/* Every SHOW keyword in the V6.5 guide, so that an abbreviation is
 * accepted only when it names one command. Those mscpd does not answer
 * map to SHOW_NONE. */
static const struct {
    const char *keyword;
    enum show_command command;
} show_keywords[] = {
    { "ALL", SHOW_NONE },
    { "CI", SHOW_NONE },
    { "CONNECTIONS", SHOW_CONNECTIONS },
    { "CREDIT_MANAGER", SHOW_NONE },
    { "DISKS", SHOW_DISKS },
    { "ERROR", SHOW_NONE },
    { "EXCEPTION", SHOW_NONE },
    { "HOSTS", SHOW_NONE },
    { "LINES", SHOW_LINES },
    { "LOAD", SHOW_NONE },
    { "MAX_FORMATTERS", SHOW_NONE },
    { "MAX_TAPES", SHOW_NONE },
    { "MEMORY", SHOW_MEMORY },
    { "ODT", SHOW_NONE },
    { "POLLER", SHOW_NONE },
    { "POOL", SHOW_POOL },
    { "REQUESTORS", SHOW_REQUESTORS },
    { "SERVER", SHOW_SERVER },
    { "SYSTEM", SHOW_SYSTEM },
    { "TAPES", SHOW_NONE },
    { "VIRTUAL_CIRCUITS", SHOW_NONE }
};

/* An exact keyword, or an abbreviation of at least two letters that fits
 * no other keyword. */
static enum show_command find_show(const char *word)
{
    enum show_command found = SHOW_NONE;
    size_t count = 0U;
    size_t index;

    for (index = 0U; index < sizeof(show_keywords) / sizeof(show_keywords[0]);
            ++index) {
        if (strcmp(word, show_keywords[index].keyword) == 0) {
            return show_keywords[index].command;
        }
        if (matches(word, show_keywords[index].keyword, 2U)) {
            found = show_keywords[index].command;
            ++count;
        }
    }
    return count == 1U ? found : SHOW_NONE;
}

/* SHOW at the KMON prompt runs SETSHO for one command, which ends with
 * its exit message. detail is the word after the keyword, or NULL. */
static bool run_show(
    struct mscpd_dup_console *console,
    const char *what,
    const char *detail,
    uint64_t now_seconds
)
{
    unsigned long unit;
    enum show_command command;

    if (disk_unit_word(what, &unit)) {
        if (detail != NULL) {
            return false;
        }
        show_disk(console, unit);
        say(console, "%s", "SETSHO-I Program Exit");
        return true;
    }
    command = find_show(what);
    if ((detail != NULL) != (command == SHOW_SERVER)) {
        return false;
    }
    switch (command) {
    case SHOW_CONNECTIONS:
        show_connections(console);
        break;
    case SHOW_DISKS:
        show_disks(console);
        break;
    case SHOW_LINES:
        show_lines(console);
        break;
    case SHOW_MEMORY:
        show_memory(console);
        break;
    case SHOW_POOL:
        show_pool(console);
        break;
    case SHOW_REQUESTORS:
        show_requestors(console);
        break;
    case SHOW_SERVER:
        if (matches(detail, "CACHE", 2U)) {
            show_server_cache(console);
        } else if (matches(detail, "DISK", 2U)) {
            show_server_disk(console);
        } else {
            return false;
        }
        break;
    case SHOW_SYSTEM:
        show_system(console, now_seconds);
        break;
    case SHOW_NONE:
    default:
        return false;
    }
    say(console, "%s", "SETSHO-I Program Exit");
    return true;
}

/* REFRESH is an mscpd extension. Require the full verb and a DU number. */
static void refresh(struct mscpd_dup_console *console, const char *word)
{
    unsigned int unit = 0U;
    uint64_t id = 0U;

    size_t length = word != NULL ? strlen(word) : 0U;
    if (length < 3U || length > 5U || strncmp(word, "DU", 2U) != 0) {
        say(console, "REFRESH-E Expected REFRESH DU1 through DU255");
        return;
    }
    for (size_t i = 2U; i < length; ++i) {
        if (word[i] < '0' || word[i] > '9') {
            say(console, "REFRESH-E Invalid unit number");
            return;
        }
        unit = unit * 10U + (unsigned int)(word[i] - '0');
    }
    if (unit == 0U || unit > UINT8_MAX) {
        say(console, "REFRESH-E Invalid unit number");
        return;
    }
    if (console->refresh_id != 0U) {
        say(console, "REFRESH-E DU%u refresh already in progress",
            (unsigned int)console->refresh_unit);
        return;
    }
    if (console->info.refresh == NULL) {
        say(console, "REFRESH-E Command unavailable");
        return;
    }
    switch (console->info.refresh(console->info.refresh_context, (uint16_t)unit, &id)) {
    case MSCPD_DUP_REFRESH_STARTED:
        if (id != 0U) {
            console->refresh_id = id;
            console->refresh_unit = (uint16_t)unit;
            return;
        }
        break;
    case MSCPD_DUP_REFRESH_BUSY:
        say(console, "REFRESH-E DU%u busy, dismount on all hosts and retry", unit);
        return;
    case MSCPD_DUP_REFRESH_NOT_OPTICAL:
        say(console, "REFRESH-E DU%u is not a configured optical drive", unit);
        return;
    case MSCPD_DUP_REFRESH_FAILED:
        break;
    }
    say(console, "REFRESH-E DU%u refresh could not start", unit);
}

void mscpd_dup_console_refresh_done(struct mscpd_dup_console *console,
    uint64_t id, enum mscpd_dup_refresh_status status, uint64_t blocks)
{
    if (id == 0U || id != console->refresh_id) {
        return;
    }
    const unsigned int unit = console->refresh_unit;

    console->refresh_id = 0U;
    if (status == MSCPD_DUP_DISC_CHANGED) {
        say(console, "REFRESH-E DU%u media changed during check, wait and retry", unit);
    } else if (status != MSCPD_DUP_DISC_CHECKED) {
        say(console, "REFRESH-E DU%u offline, check the drive and controller log", unit);
    } else if (blocks == 0U) {
        say(console, "REFRESH-I DU%u empty", unit);
    } else {
        say(console, "REFRESH-I DU%u ready, %" PRIu64 " blocks", unit, blocks);
    }
    queue_prompt(console);
}

static void run_line(struct mscpd_dup_console *console, uint64_t now_seconds)
{
    char words[4][32];
    size_t count = split_words(console->line, console->line_length, words);

    if (console->line_overflow) {
        say(console, "KMON-F Command too long");
    } else if (count != 0U && strcmp(words[0], "REFRESH") == 0) {
        refresh(console, count == 2U ? words[1] : NULL);
        if (console->refresh_id != 0U) {
            return;
        }
    } else if (count != 0U && !((count == 2U || count == 3U)
            && matches(words[0], "SHOW", 2U)
            && run_show(console, words[1], count == 3U ? words[2] : NULL,
                now_seconds))) {
        say(console, "%s", "KMON-F Invalid or Ambiguous Command");
    }
    queue_prompt(console);
}

void mscpd_dup_console_input(
    struct mscpd_dup_console *console,
    const uint8_t *bytes,
    size_t size,
    uint64_t now_seconds
)
{
    size_t index;

    for (index = 0U; index < size; ++index) {
        uint8_t byte = bytes[index];

        if (byte == 0x03U || byte == 0x19U) {
            /* Ctrl/C or Ctrl/Y: abandon the line; the host echoes ^C/^Y. */
            console->line_length = 0U;
            console->line_overflow = false;
            queue_prompt(console);
        } else if (byte == '\r') {
            run_line(console, now_seconds);
            console->line_length = 0U;
            console->line_overflow = false;
        } else if ((byte == 0x7fU || byte == 0x08U)
            && console->line_length != 0U) {
            --console->line_length;
        } else if ((byte >= 0x20U && byte < 0x7fU) || byte == '\t') {
            if (console->line_length < sizeof(console->line)) {
                console->line[console->line_length++] = (char)byte;
            } else {
                console->line_overflow = true;
            }
        }
    }
}

void mscpd_dup_media_name(uint32_t media_identifier, char output[8])
{
    size_t length = 0U;
    unsigned int shift;

    /* Bits 31-22 name the device (DU); 21-7 hold three media letters, each
     * 1-26 for A-Z or 0 for none; 6-0 hold the model number. */
    for (shift = 17U; shift >= 7U; shift -= 5U) {
        unsigned int letter = (unsigned int)(media_identifier >> shift) & 0x1fU;

        if (letter >= 1U && letter <= 26U) {
            output[length++] = (char)('A' + letter - 1U);
        }
    }
    (void)snprintf(output + length, 8U - length, "%u",
        (unsigned int)(media_identifier & 0x7fU));
}
