/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_WIRE_SCS_H
#define MSCPD_WIRE_SCS_H

#include "mscpd/wire/base.h"

#define MSCPD_PPD_START_SIZE 64U
#define MSCPD_SCS_HEADER_SIZE 16U
#define MSCPD_SCS_BLOCK_DESCRIPTOR_SIZE 28U
#define MSCPD_SCS_CONNECT_SIZE 68U
#define MSCPD_SCS_CONTROL_MAX_SIZE 24U

enum mscpd_ppd_type {
    MSCPD_PPD_START = 0,
    MSCPD_PPD_STACK = 1,
    MSCPD_PPD_ACK = 2,
    MSCPD_PPD_SCS_DG = 3,
    MSCPD_PPD_SCS_MSG = 4
};

enum mscpd_scs_type {
    MSCPD_SCS_CON_REQ = 0,
    MSCPD_SCS_CON_RSP = 1,
    MSCPD_SCS_ACCP_REQ = 2,
    MSCPD_SCS_ACCP_RSP = 3,
    MSCPD_SCS_REJ_REQ = 4,
    MSCPD_SCS_REJ_RSP = 5,
    MSCPD_SCS_DISC_REQ = 6,
    MSCPD_SCS_DISC_RSP = 7,
    MSCPD_SCS_CR_REQ = 8,
    MSCPD_SCS_CR_RSP = 9,
    MSCPD_SCS_APPL_MSG = 10,
    MSCPD_SCS_APPL_DG = 11
};

enum mscpd_scs_status {
    MSCPD_SCS_STNORMAL = 1,
    MSCPD_SCS_STNOMAT = 10,
    MSCPD_SCS_STNORS = 18,
    MSCPD_SCS_STDISC = 25,
    MSCPD_SCS_STINSFCR = 33,
    MSCPD_SCS_STBALANCE = 41,
    MSCPD_SCS_USE_ALTERNATE_PORT = 42
};

struct mscpd_ppd_start {
    uint16_t type;
    uint8_t system_id[6];
    uint8_t protocol;
    uint16_t max_datagram;
    uint16_t max_message;
    uint8_t software_type[4];
    uint8_t software_version[4];
    uint64_t software_incarnation;
    uint8_t hardware_type[4];
    uint8_t hardware_version[12];
    uint8_t node_name[8];
    uint64_t current_time;
};

struct mscpd_scs_message {
    uint16_t length;
    uint16_t ppd_type;
    uint16_t type;
    uint16_t credit;
    uint32_t destination_connection;
    uint32_t source_connection;
    struct mscpd_span body;
    size_t wire_size;
};

struct mscpd_scs_connect {
    struct mscpd_scs_message common;
    uint16_t minimum_credit;
    uint16_t status;
    uint8_t destination_process[16];
    uint8_t source_process[16];
    uint8_t connection_data[16];
};

struct mscpd_scs_control {
    struct mscpd_scs_message common;
    uint16_t minimum_credit;
    uint16_t status;
    uint32_t response;
};

struct mscpd_scs_block_descriptor {
    uint32_t local_connection;
    uint32_t response_id;
    uint32_t transfer_length;
    uint32_t send_name;
    uint32_t send_offset;
    uint32_t receive_name;
    uint32_t receive_offset;
};

struct mscpd_scs_block_lp {
    struct mscpd_scs_message message;
    struct mscpd_scs_block_descriptor descriptor;
    struct mscpd_span data;
    size_t descriptor_offset;
};

enum mscpd_wire_status mscpd_ppd_decode_start(
    struct mscpd_span input,
    struct mscpd_ppd_start *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_ppd_encode_start(
    const struct mscpd_ppd_start *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_ppd_decode_ack(
    struct mscpd_span input,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_ppd_encode_ack(
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_decode_message(
    struct mscpd_span input,
    struct mscpd_scs_message *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_encode_message(
    const struct mscpd_scs_message *value,
    struct mscpd_span body,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_decode_connect(
    struct mscpd_span input,
    struct mscpd_scs_connect *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_encode_connect(
    const struct mscpd_scs_connect *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_decode_control(
    struct mscpd_span input,
    struct mscpd_scs_control *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_encode_control(
    const struct mscpd_scs_control *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_decode_block_descriptor(
    struct mscpd_span input,
    struct mscpd_scs_block_descriptor *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_encode_block_descriptor(
    const struct mscpd_scs_block_descriptor *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_scs_decode_block_lp(
    struct mscpd_span input,
    struct mscpd_scs_block_lp *result,
    struct mscpd_wire_error *error
);
const char *mscpd_scs_type_name(uint16_t type);

#endif
