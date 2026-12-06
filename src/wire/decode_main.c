/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#include "mscpd/wire/cluster.h"
#include "mscpd/wire/quorum_file.h"
#include "mscpd/wire/mscp.h"
#include "mscpd/wire/nisca.h"
#include "mscpd/wire/scs.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INPUT_LIMIT 4096U

static int hex_value(int character)
{
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

static bool load_hex(const char *path, uint8_t *bytes, size_t capacity, size_t *length)
{
    FILE *input;
    bool valid;
    int character;
    int high = -1;
    size_t used = 0U;

    input = fopen(path, "rb");
    if (input == NULL) {
        return false;
    }
    while ((character = fgetc(input)) != EOF) {
        int value;

        if (isspace((unsigned char)character) != 0) {
            continue;
        }
        value = hex_value(character);
        if (value < 0 || used >= capacity) {
            (void)fclose(input);
            return false;
        }
        if (high < 0) {
            high = value;
        } else {
            bytes[used] = (uint8_t)((unsigned int)high << 4U | (unsigned int)value);
            ++used;
            high = -1;
        }
    }
    valid = ferror(input) == 0 && high < 0;
    if (fclose(input) != 0) {
        valid = false;
    }
    if (!valid) {
        return false;
    }
    *length = used;
    return true;
}

static void print_fixed_text(const uint8_t *text, size_t length)
{
    size_t index;

    for (index = 0U; index < length; ++index) {
        unsigned char character = text[index];

        if (character == 0U || character == (unsigned char)' ') {
            continue;
        }
        (void)putchar(isprint(character) != 0 ? (int)character : (int)'?');
    }
}

static void print_counted_text(const uint8_t *text, size_t length)
{
    size_t count;

    if (length == 0U) {
        return;
    }
    count = text[0] < length ? text[0] : length - 1U;
    print_fixed_text(text + 1U, count);
}

static int report_error(const char *layer, const struct mscpd_wire_error *error)
{
    (void)fprintf(
        stderr,
        "%s: %s at offset %zu\n",
        layer,
        mscpd_wire_status_name(error->status),
        error->offset
    );
    return 2;
}

static int print_mscp(struct mscpd_span bytes)
{
    struct mscpd_mscp_message message;
    struct mscpd_wire_error error;

    if (mscpd_mscp_decode(bytes, &message, &error) != MSCPD_WIRE_OK) {
        return report_error("MSCP", &error);
    }
    (void)printf(
        "MSCP opcode=%s end=%u cmd_ref=0x%08" PRIx32 " unit=%" PRIu16
        " length=%zu\n",
        mscpd_mscp_opcode_name(message.header.opcode),
        message.is_end ? 1U : 0U,
        message.header.command_reference,
        message.header.unit,
        message.wire_size
    );
    return 0;
}

static int print_block_lp(struct mscpd_span bytes)
{
    struct mscpd_ppc_view ppc;
    struct mscpd_scs_block_lp block;
    struct mscpd_wire_error error;

    if (mscpd_ppc_decode(bytes, &ppc, &error) != MSCPD_WIRE_OK) {
        return report_error("PPC", &error);
    }
    if (ppc.opcode != MSCPD_PPC_SNT_DATWM_LP) {
        error.status = MSCPD_WIRE_UNSUPPORTED;
        error.offset = 0U;
        return report_error("PPC", &error);
    }
    if (mscpd_scs_decode_block_lp(ppc.payload, &block, &error) != MSCPD_WIRE_OK) {
        return report_error("SCS block", &error);
    }
    (void)printf(
        "PPC opcode=%s SCS=%s descriptor_offset=%zu lconid=0x%08" PRIx32
        " rspid=0x%08" PRIx32 " xct_len=%" PRIu32 " data=%zu\n",
        mscpd_ppc_opcode_name(ppc.opcode),
        mscpd_scs_type_name(block.message.type),
        block.descriptor_offset,
        block.descriptor.local_connection,
        block.descriptor.response_id,
        block.descriptor.transfer_length,
        block.data.size
    );
    return 0;
}

static int print_frame(struct mscpd_span bytes)
{
    struct mscpd_nisca_envelope envelope;
    struct mscpd_wire_error error;

    if (mscpd_nisca_decode_envelope(bytes, &envelope, &error) != MSCPD_WIRE_OK) {
        return report_error("NISCA envelope", &error);
    }
    (void)printf(
        "NISCA pdu=%" PRIu16 " group=%" PRIu16 " pdu_end=%zu ",
        envelope.pdu_length,
        envelope.dx.group,
        envelope.pdu_end
    );
    if (envelope.body_kind == MSCPD_NISCA_BODY_CC) {
        struct mscpd_nisca_cc15 cc;

        if (mscpd_nisca_decode_cc15(envelope.body, &cc, &error) != MSCPD_WIRE_OK) {
            return report_error("CC V1.5", &error);
        }
        (void)printf(
            "CC type=%s version=%" PRIu8 ".%" PRIu8 " node=",
            mscpd_cc_type_name(cc.type),
            cc.major,
            cc.minor
        );
        print_counted_text(cc.node_name, sizeof(cc.node_name));
        (void)putchar('\n');
        return 0;
    }
    {
        struct mscpd_nisca_tr15 tr;
        struct mscpd_ppc_view ppc;

        if (mscpd_nisca_decode_tr15(envelope.body, &tr, &error) != MSCPD_WIRE_OK) {
            return report_error("TR V1.5", &error);
        }
        if (tr.ppc.size == 0U) {
            (void)printf("TR ack-only\n");
            return 0;
        }
        if (mscpd_ppc_decode(tr.ppc, &ppc, &error) != MSCPD_WIRE_OK) {
            return report_error("PPC", &error);
        }
        (void)printf("TR seq=%" PRIu32 " PPC=%s ", tr.message_sequence, mscpd_ppc_opcode_name(ppc.opcode));
        if (ppc.opcode == MSCPD_PPC_SNT_SEQ) {
            struct mscpd_scs_message message;

            if (mscpd_scs_decode_message(ppc.payload, &message, &error) != MSCPD_WIRE_OK) {
                return report_error("SCS", &error);
            }
            (void)printf("SCS type=%s", mscpd_scs_type_name(message.type));
            if (message.type == MSCPD_SCS_CON_REQ || message.type == MSCPD_SCS_ACCP_REQ) {
                struct mscpd_scs_connect connect;

                if (mscpd_scs_decode_connect(ppc.payload, &connect, &error) != MSCPD_WIRE_OK) {
                    return report_error("SCS connect", &error);
                }
                (void)printf(" dst_proc=");
                print_fixed_text(connect.destination_process, sizeof(connect.destination_process));
                if (memcmp(connect.destination_process, "VMS$VAXcluster  ", 16U) == 0
                    && memcmp(connect.source_process, "VMS$VAXcluster  ", 16U) == 0) {
                    struct mscpd_cluster_connect c;
                    struct mscpd_span data = {connect.connection_data, sizeof(connect.connection_data)};
                    if (mscpd_cluster_decode_connect(data, &c) != MSCPD_WIRE_OK) {
                        return 2;
                    }
                    (void)printf(" cluster_protocol=%u eco=%u kind=%u members=%u votes=%u quorum=%u",
                        (unsigned int)c.version, (unsigned int)c.eco, (unsigned int)c.kind,
                        (unsigned int)c.members, (unsigned int)c.votes, (unsigned int)c.quorum);
                }
            }
            (void)putchar('\n');
            return 0;
        }
        (void)putchar('\n');
        return 0;
    }
}

static int print_ppd(struct mscpd_span bytes)
{
    struct mscpd_ppd_start start;
    struct mscpd_wire_error error;

    if (mscpd_ppd_decode_start(bytes, &start, &error) != MSCPD_WIRE_OK) {
        return report_error("PPD", &error);
    }
    (void)printf(
        "PPD type=%s protocol=%" PRIu8 " maxdg=%" PRIu16 " maxmsg=%" PRIu16 " node=",
        start.type == MSCPD_PPD_START ? "START" : "STACK",
        start.protocol,
        start.max_datagram,
        start.max_message
    );
    print_fixed_text(start.node_name, sizeof(start.node_name));
    (void)putchar('\n');
    return 0;
}

static int print_cluster(struct mscpd_span input)
{
    struct mscpd_cluster_header header;
    enum mscpd_wire_status status = mscpd_cluster_decode_header(input, &header);
    if (status != MSCPD_WIRE_OK) {
        (void)fprintf(stderr, "cluster header: %s\n", mscpd_wire_status_name(status));
        return 2;
    }
    (void)printf("cluster seq=%" PRIu16 " ack=%" PRIu16 " rspid=%08" PRIx32
        " facility=%u function=%u response=%u\n",
        header.sequence, header.acknowledged, header.response_id,
        (unsigned int)header.facility, (unsigned int)header.function, header.response ? 1U : 0U);
    if (header.facility == MSCPD_CLUSTER_CSP && header.function == 0U) {
        struct mscpd_cluster_csp csp;
        status = mscpd_cluster_decode_csp(input, &csp);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "P27 CSP: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        if (header.response) {
            (void)printf("CSP reply result=%u\n", (unsigned int)csp.result);
        } else {
            (void)printf("CSP request client=%u server=%u descriptor_bytes=%" PRIu32 "\n",
                (unsigned int)csp.client, (unsigned int)csp.server, csp.descriptor_size);
        }
        return 0;
    }
    if (header.facility == 1U && header.function == 1U && !header.response) {
        struct mscpd_cluster_status report;
        status = mscpd_cluster_decode_p27_status(input, &report);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "P27 STATUS: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("STATUS member=%u members=%u node_quorum=%u node_votes=%u expected_votes=%u"
            " directory_weight=%u formation_time=%016" PRIx64 " software=",
            report.member ? 1U : 0U, (unsigned int)report.members,
            (unsigned int)report.node_quorum, (unsigned int)report.node_votes,
            (unsigned int)report.expected_votes, (unsigned int)report.lock_directory_weight,
            report.formation_time);
        print_fixed_text(report.software_version, sizeof(report.software_version));
        (void)printf(" dynamic_quorum=%u qf_active=%u qf_watcher=%u qf_noaccess=%u disk_votes=%u disk_name=",
            (unsigned int)report.dynamic_quorum, (unsigned int)report.quorum_file_active,
            (unsigned int)report.quorum_file_watcher, (unsigned int)report.quorum_file_noaccess,
            (unsigned int)report.quorum_disk_votes);
        print_counted_text(report.quorum_disk_name, sizeof(report.quorum_disk_name));
        (void)putchar('\n');
    }
    if (header.facility == 1U && header.function == 15U) {
        struct mscpd_cluster_topology topology;
        status = mscpd_cluster_decode_topology(input, &topology);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "TOPOLOGY: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("TOPOLOGY transaction=%" PRIu32 " reachable=", topology.transaction);
        for (size_t i = 0; i < sizeof(topology.reachable); ++i) {
            (void)printf("%02x", (unsigned int)topology.reachable[i]);
        }
        (void)putchar('\n');
    }
    if (header.facility == 1U && header.function == 8U && !header.response) {
        struct mscpd_cluster_reconfig proposal;
        status = mscpd_cluster_decode_reconfig(input, &proposal);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "RECONFIG: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("RECONFIG transaction=%" PRIu32 " membership_sequence=%" PRIu32
            " quorum=%u expected_votes=%u rebuild=%u\n", proposal.transaction, proposal.membership_sequence,
            (unsigned int)proposal.quorum, (unsigned int)proposal.expected_votes, (unsigned int)proposal.rebuild_type);
    }
    if (header.facility == 1U && header.function == 9U && !header.response) {
        struct mscpd_cluster_join join;
        status = mscpd_cluster_decode_join(input, &join);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "JOIN: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("JOIN transaction=%" PRIu32 " generation=%" PRIu32
            " membership_sequence=%" PRIu32 " quorum=%u expected_votes=%u next_csid=%u next_node=%u\n",
            join.transaction, join.generation, join.membership_sequence,
            (unsigned int)join.quorum, (unsigned int)join.expected_votes,
            (unsigned int)join.next_csid, (unsigned int)join.next_node);
    }
    if (header.facility == 1U && (header.function == 11U || header.function == 12U)) {
        struct mscpd_cluster_step event;
        status = mscpd_cluster_decode_step(input, &event);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "cluster recovery step: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        if (event.kind == MSCPD_CLUSTER_READY_REPLY) {
            (void)printf("READY reply transaction=%" PRIu32 " accepted=%u\n",
                event.transaction, event.accepted ? 1U : 0U);
        } else {
            (void)printf("%s transaction=%" PRIu32 " step=%" PRIu32 "\n",
                event.kind == MSCPD_CLUSTER_READY ? "READY" : "DOSTEP", event.transaction, event.step);
        }
    }
    if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && !header.response
        && header.function == MSCPD_DLM_NEW_LOCK) {
        struct mscpd_dlm_new_lock lock;
        status = mscpd_dlm_decode_new_lock(input, &lock);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "NEWLOCK: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("NEWLOCK mode=%u process_lock=%08" PRIx32 " name_hex=",
            (unsigned int)lock.mode, lock.process_lock);
        for (size_t i = 0; i < lock.name.size; ++i) {
            (void)printf("%02x", (unsigned int)lock.name.data[i]);
        }
        (void)putchar('\n');
    }
    if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && !header.response && header.function == MSCPD_DLM_DEADLOCK_FOUND) {
        struct mscpd_dlm_deadlock_found notice;
        status = mscpd_dlm_decode_deadlock_found(input, &notice);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "DLCKFND: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("DLCKFND victim_lock=%08" PRIx32 " victim_csid=%08" PRIx32
            " origin_lock=%08" PRIx32 " origin_csid=%08" PRIx32 " lifetime=%u rebuild=%u directory=%u\n",
            notice.victim_lock, notice.victim_csid, notice.origin_lock, notice.origin_csid,
            (unsigned int)notice.lifetime, (unsigned int)notice.rebuild_sequence, (unsigned int)notice.directory_sequence);
    }
    if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && !header.response && header.function == MSCPD_DLM_REMOVE_DIR) {
        mscpd_dlm_directory_record record;
        status = mscpd_dlm_decode_remove_dir(input, &record);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "RMVDIR: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("RMVDIR group=%u access=%u name_bytes=%zu hash=%08" PRIx32 " directory=%u\n",
            (unsigned int)record.group, (unsigned int)record.access_mode, record.name.size, record.hash,
            (unsigned int)record.directory_sequence);
    }
    if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && header.function == MSCPD_DLM_ENTER_DIR) {
        if (header.response) {
            struct mscpd_dlm_enter_dir_reply reply;
            status = mscpd_dlm_decode_enter_dir_reply(input, &reply);
            if (status == MSCPD_WIRE_OK) {
                (void)printf("ENTER_DIR reply=%s rebuild=%u directory=%u\n",
                    reply.result == MSCPD_DIR_DO_LOCAL ? "do_local" : "retry",
                    (unsigned int)reply.rebuild_sequence, (unsigned int)reply.directory_sequence);
            }
        } else {
            struct mscpd_dlm_enter_dir entry;
            status = mscpd_dlm_decode_enter_dir(input, &entry);
            if (status == MSCPD_WIRE_OK) {
                (void)printf("ENTER_DIR group=%u access=%u name_bytes=%zu hash=%08" PRIx32
                    " rebuild=%u directory=%u\n", (unsigned int)entry.group, (unsigned int)entry.access_mode,
                    entry.name.size, entry.hash, (unsigned int)entry.rebuild_sequence,
                    (unsigned int)entry.directory_sequence);
            }
        }
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "ENTER_DIR: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
    }
    if (header.facility == MSCPD_CLUSTER_LOCK_MANAGER && !header.response
        && header.function == MSCPD_DLM_GRANTED) {
        struct mscpd_dlm_grant grant;
        status = mscpd_dlm_decode_grant(input, &grant);
        if (status != MSCPD_WIRE_OK) {
            (void)fprintf(stderr, "GRANTED: %s\n", mscpd_wire_status_name(status));
            return 2;
        }
        (void)printf("GRANTED master_lock=%08" PRIx32 " process_lock=%08" PRIx32
            " mode=%u value_sequence=%" PRIu32 " value_invalid=%u\n",
            grant.master_lock, grant.process_lock, (unsigned int)grant.granted_mode,
            grant.value_sequence, grant.value_invalid ? 1U : 0U);
    }
    return 0;
}

static int print_quorum_file(struct mscpd_span input)
{
    struct mscpd_quorum_record record;
    enum mscpd_wire_status status = mscpd_quorum_decode_record(input, &record);
    if (status != MSCPD_WIRE_OK) {
        (void)fprintf(stderr, "quorum file: %s\n", mscpd_wire_status_name(status));
        return 2;
    }
    (void)printf("quorum-file version=2 owner=%08" PRIx32 " formation=%016" PRIx64
        " ignore_owner=%u recorded_quorum=%u recorded_votes=%u activity=%" PRIu32 "\n",
        record.owner_csid, record.formation_time, record.ignore_owner ? 1U : 0U,
        (unsigned int)record.quorum, (unsigned int)record.votes, record.activity);
    return 0;
}

/* VMS identifies the first of two consecutive 512-byte blocks by a 32-bit LBN. */
static int inspect_quorum_disk(const char *path, const char *number)
{
    char *end;
    errno = 0;
    uintmax_t lbn = strtoumax(number, &end, 10);
    if (!isdigit((unsigned char)number[0]) || *end != '\0' || errno == ERANGE || lbn >= UINT32_MAX) {
        (void)fprintf(stderr, "invalid quorum file LBN: %s\n", number);
        return 64;
    }
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        perror(path);
        return 66;
    }
    uint8_t bytes[MSCPD_QUORUM_FILE_SIZE];
    const off_t offset = (off_t)(lbn * UINT64_C(512));
    size_t used = 0;
    while (used < sizeof(bytes)) {
        ssize_t n = pread(fd, bytes + used, sizeof(bytes) - used, offset + (off_t)used);
        if (n > 0) {
            used += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) perror(path);
        else (void)fprintf(stderr, "%s: short quorum record at LBN %s (%zu bytes)\n", path, number, used);
        break;
    }
    if (close(fd) != 0) {
        perror(path);
        return 66;
    }
    if (used != sizeof(bytes)) return 66;
    return print_quorum_file((struct mscpd_span){bytes, used});
}

int main(int argc, char **argv)
{
    uint8_t bytes[INPUT_LIMIT];
    size_t length = 0U;
    struct mscpd_span input;

    if (argc == 4 && strcmp(argv[1], "quorum-disk") == 0) {
        return inspect_quorum_disk(argv[2], argv[3]);
    }
    if (argc != 3 || strcmp(argv[1], "quorum-disk") == 0) {
        (void)fprintf(stderr, "usage: %s frame|mscp|block-lp|ppd|cluster|quorum-file FILE.hex\n"
            "       %s quorum-disk DEVICE_OR_IMAGE FIRST_LBN\n", argv[0], argv[0]);
        return 64;
    }
    if (!load_hex(argv[2], bytes, sizeof(bytes), &length)) {
        (void)fprintf(stderr, "cannot read bounded hex input: %s\n", argv[2]);
        return 66;
    }
    input.data = bytes;
    input.size = length;
    if (strcmp(argv[1], "frame") == 0) {
        return print_frame(input);
    }
    if (strcmp(argv[1], "mscp") == 0) {
        return print_mscp(input);
    }
    if (strcmp(argv[1], "block-lp") == 0) {
        return print_block_lp(input);
    }
    if (strcmp(argv[1], "quorum-file") == 0) {
        return print_quorum_file(input);
    }
    if (strcmp(argv[1], "cluster") == 0) {
        return print_cluster(input);
    }
    if (strcmp(argv[1], "ppd") == 0) {
        return print_ppd(input);
    }
    (void)fprintf(stderr, "unknown mode: %s\n", argv[1]);
    return 64;
}
