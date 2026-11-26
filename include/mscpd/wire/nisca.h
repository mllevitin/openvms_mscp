/* SPDX-License-Identifier: Apache-2.0
 * Created by mlevitin & Codex.
 */

#ifndef MSCPD_WIRE_NISCA_H
#define MSCPD_WIRE_NISCA_H

#include "mscpd/wire/base.h"

#define MSCPD_ETHERNET_HEADER_SIZE 14U
#define MSCPD_NISCA_LENGTH_SIZE 2U
#define MSCPD_NISCA_DX_SIZE 14U
#define MSCPD_NISCA_PREFIX_SIZE 30U
#define MSCPD_NISCA_CC15_SIZE 104U
#define MSCPD_NISCA_TR15_SIZE 25U
#define MSCPD_NISCA_ETHERTYPE 0x6007U
/* CC flag indicating that AUTHORIZATION carries the cluster token. */
#define MSCPD_NISCA_CC_FLAG_AUTHORIZE UINT8_C(0x10)

enum mscpd_nisca_body_kind {
    MSCPD_NISCA_BODY_CC = 0,
    MSCPD_NISCA_BODY_TR
};

enum mscpd_cc_type {
    MSCPD_CC_HELLO = 0,
    MSCPD_CC_BYE = 1,
    MSCPD_CC_START = 2,
    MSCPD_CC_VERF = 3,
    MSCPD_CC_VACK = 4,
    MSCPD_CC_DONE = 5,
    MSCPD_CC_SOLICIT_SRV = 6
};

enum mscpd_ppc_opcode {
    MSCPD_PPC_SNT_DG = 0,
    MSCPD_PPC_SNT_LB = 1,
    MSCPD_PPC_SNT_SEQ = 2,
    MSCPD_PPC_SNT_DATM = 3,
    MSCPD_PPC_SNT_DAT = 4,
    MSCPD_PPC_SNT_DAT_LP = 5,
    MSCPD_PPC_REQ_ID = 6,
    MSCPD_PPC_REQ_DATM = 7,
    MSCPD_PPC_REQ_DAT0 = 8,
    MSCPD_PPC_REQ_DAT1 = 9,
    MSCPD_PPC_REQ_DAT2 = 10,
    MSCPD_PPC_RET_DATM = 11,
    MSCPD_PPC_RET_DAT = 12,
    MSCPD_PPC_RET_DAT_LP = 13,
    MSCPD_PPC_RET_CNFM = 14,
    MSCPD_PPC_RET_CNF = 15,
    MSCPD_PPC_RET_ID = 16,
    MSCPD_PPC_RET_LB = 17,
    MSCPD_PPC_RESET = 18,
    MSCPD_PPC_START = 19,
    MSCPD_PPC_SNT_DATWM = 20,
    MSCPD_PPC_SNT_DATWM_LP = 21,
    MSCPD_PPC_RET_CNFWM = 22
};

struct mscpd_nisca_dx {
    uint32_t destination_low;
    uint16_t destination_high;
    uint16_t group;
    uint32_t source_low;
    uint16_t source_high;
};

struct mscpd_nisca_envelope {
    uint8_t destination_mac[6];
    uint8_t source_mac[6];
    uint16_t pdu_length;
    struct mscpd_nisca_dx dx;
    enum mscpd_nisca_body_kind body_kind;
    struct mscpd_span body;
    size_t pdu_end;
};

struct mscpd_nisca_cc15 {
    uint8_t type;
    uint8_t flags;
    uint8_t reason;
    uint32_t maintenance;
    uint8_t minor;
    uint8_t major;
    uint16_t eco;
    uint8_t node_name[8];
    uint32_t port_functions;
    uint32_t station_info;
    uint8_t reset_port[6];
    uint8_t pipe_quota;
    uint16_t protocol_services;
    uint16_t remote_services;
    uint8_t authorization[8];
    uint8_t service[16];
    uint16_t channel_sequence;
    uint16_t bus_buffer_size;
    uint64_t transmit_time;
    uint8_t device_name[16];
    uint8_t lan_address[6];
    uint8_t device_type;
    uint8_t node_hardware_type;
    uint16_t receive_cache;
    uint32_t load_class;
    uint16_t size_probe_pad_length;
};

struct mscpd_nisca_tr15 {
    uint8_t flags;
    uint16_t ack_compat;
    uint16_t sequence_compat;
    uint16_t remote_channel_sequence;
    uint32_t ack_sequence;
    uint32_t message_sequence;
    uint32_t last_accepted;
    uint16_t flags_extension;
    struct mscpd_span ppc;
};

struct mscpd_ppc_view {
    uint8_t opcode;
    struct mscpd_span payload;
};

enum mscpd_wire_status mscpd_nisca_decode_envelope(
    struct mscpd_span frame,
    struct mscpd_nisca_envelope *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_nisca_encode_prefix(
    const struct mscpd_nisca_envelope *value,
    size_t body_size,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_nisca_decode_cc15(
    struct mscpd_span body,
    struct mscpd_nisca_cc15 *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_nisca_encode_cc15(
    const struct mscpd_nisca_cc15 *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_nisca_decode_tr15(
    struct mscpd_span body,
    struct mscpd_nisca_tr15 *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_nisca_encode_tr15(
    const struct mscpd_nisca_tr15 *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_ppc_decode(
    struct mscpd_span input,
    struct mscpd_ppc_view *result,
    struct mscpd_wire_error *error
);
enum mscpd_wire_status mscpd_ppc_encode(
    const struct mscpd_ppc_view *value,
    struct mscpd_mut_span output,
    struct mscpd_wire_error *error
);
const char *mscpd_cc_type_name(uint8_t type);
const char *mscpd_ppc_opcode_name(uint8_t opcode);

#endif
