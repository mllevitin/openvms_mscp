#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Safely analyze NI-SCA/NISCA pcapng captures offline (EtherType 0x6007).

The tool uses only the standard library and reads captures without modifying
them. Its output excludes authorization bytes and block-data payloads.
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import struct
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import BinaryIO, Iterable
from zoneinfo import ZoneInfo


SHB = 0x0A0D0D0A
IDB = 0x00000001
EPB = 0x00000006
ISB = 0x00000005
ETHERNET = 1
ETHERTYPE_NISCA = 0x6007
VLAN_TYPES = {0x8100, 0x88A8, 0x9100}

CC_NAMES = {
    0: "HELLO",
    1: "BYE",
    2: "CCSTART",
    3: "VERF",
    4: "VACK",
    5: "DONE",
    6: "SOLICIT_SRV",
}

PPC_NAMES = {
    0: "SNT_DG",
    1: "SNT_LB",
    2: "SNT_SEQ",
    3: "SNT_DATM",
    4: "SNT_DAT",
    5: "SNT_DAT_LP",
    6: "REQ_ID",
    7: "REQ_DATM",
    8: "REQ_DAT0",
    9: "REQ_DAT1",
    10: "REQ_DAT2",
    11: "RET_DATM",
    12: "RET_DAT",
    13: "RET_DAT_LP",
    14: "RET_CNFM",
    15: "RET_CNF",
    16: "RET_ID",
    17: "RET_LB",
    18: "RESET",
    19: "START",
    20: "SNT_DATWM",
    21: "SNT_DATWM_LP",
    22: "RET_CNFWM",
}

PPD_HANDSHAKE_NAMES = {
    0: "START",
    1: "STACK",
    2: "ACK",
    3: "SCS_DG",
    4: "SCS_MSG",
    5: "ELOG",
    6: "HOSTSHUT",
    7: "FU_DG",
    0x8000: "CACHECLR",
    0x8001: "CKTCLSD",
}

SCS_NAMES = {
    0: "CON_REQ",
    1: "CON_RSP",
    2: "ACCP_REQ",
    3: "ACCP_RSP",
    4: "REJ_REQ",
    5: "REJ_RSP",
    6: "DISC_REQ",
    7: "DISC_RSP",
    8: "CR_REQ",
    9: "CR_RSP",
    10: "APPL_MSG",
    11: "APPL_DG",
}

SCS_STATUS_NAMES = {
    1: "STNORMAL",
    10: "STNOMAT",
    18: "STNORS",
    25: "STDISC",
    33: "STINSFCR",
    41: "STBALANCE",
    42: "USE_ALTERNATE_PORT",
}

MSCP_NAMES = {
    0x01: "ABORT",
    0x02: "GTCMD",
    0x03: "GTUNT",
    0x04: "STCON",
    0x07: "GTUNM",
    0x08: "AVAIL",
    0x09: "ONLIN",
    0x0A: "STUNT",
    0x0B: "DTACP",
    0x10: "ACCESS",
    0x11: "CMPCD",
    0x12: "ERASE",
    0x13: "FLUSH",
    0x14: "REPLC",
    0x19: "WRHIM",
    0x20: "COMP",
    0x21: "READ",
    0x22: "WRITE",
    0x30: "TERCO",
}

TMSCP_NAMES = {
    0x01: "ABORT",
    0x02: "GTCMD",
    0x03: "GTUNT",
    0x04: "STCON",
    0x06: "DSPLY",
    0x07: "GTUNM",
    0x08: "AVAIL",
    0x09: "ONLIN",
    0x0A: "STUNT",
    0x0B: "DTACP",
    0x10: "ACCESS",
    0x12: "ERASE",
    0x13: "FLUSH",
    0x16: "ERGAP",
    0x20: "COMP",
    0x21: "READ",
    0x22: "WRITE",
    0x24: "WRITM",
    0x25: "REPOS",
}

MSCP_STATUS_NAMES = {
    0: "ST_SUCC",
    1: "ST_ICMD",
    2: "ST_ABRTD",
    3: "ST_OFFLN",
    4: "ST_AVLBL",
    5: "ST_MFMTE",
    6: "ST_WRTPR",
    7: "ST_COMP",
    10: "ST_CNTLR",
    11: "ST_DRIVE",
    12: "ST_FMTER",
    13: "ST_BOT",
    14: "ST_TAPEM",
    16: "ST_RDTRN",
    17: "ST_PLOST",
    18: "ST_PRESE",
    19: "ST_LED",
}

TR_LENGTHS = {"1.0": 6, "1.3": 9, "1.4": 21, "1.5": 25}


class CaptureError(RuntimeError):
    pass


@dataclass
class Interface:
    section: int
    local_id: int
    linktype: int
    snaplen: int
    name: str
    ts_denom: int = 1_000_000
    tsoffset_seconds: int = 0
    packet_count: int = 0
    isb_drops: int | None = None

    @property
    def key(self) -> str:
        return f"s{self.section}:i{self.local_id}:{self.name}"


@dataclass
class Packet:
    frame: int
    interface: Interface
    timestamp_ns: int
    caplen: int
    origlen: int
    data: bytes
    decoded: dict[str, object] = field(default_factory=dict)


def u16le(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset : offset + 2], "little")


def u32le(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset : offset + 4], "little")


def u64le(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset : offset + 8], "little")


def text_field(data: bytes) -> str:
    data = data.rstrip(b"\x00 ")
    return "".join(
        chr(byte) if 0x20 <= byte <= 0x7E else f"\\x{byte:02x}" for byte in data
    )


def observed_counted_text_field(data: bytes) -> tuple[int, str]:
    """Decode the counted representation observed in CC identity cells."""
    if not data:
        return 0, ""
    length = min(data[0], len(data) - 1)
    return data[0], text_field(data[1 : 1 + length])


def mac(data: bytes) -> str:
    return ":".join(f"{byte:02x}" for byte in data)


def id48(data: bytes) -> str:
    return "-".join(f"{byte:02x}" for byte in data)


def iso_msk(timestamp_ns: int) -> str:
    seconds, nanos = divmod(timestamp_ns, 1_000_000_000)
    stamp = datetime.fromtimestamp(seconds, timezone.utc).astimezone(
        ZoneInfo("Europe/Moscow")
    )
    return f"{stamp:%Y-%m-%dT%H:%M:%S}.{nanos:09d}{stamp:%z}"


def parse_options(data: bytes, endian: str) -> dict[int, list[bytes]]:
    result: dict[int, list[bytes]] = defaultdict(list)
    offset = 0
    while offset + 4 <= len(data):
        code, length = struct.unpack_from(endian + "HH", data, offset)
        offset += 4
        if code == 0:
            break
        end = offset + length
        if end > len(data):
            raise CaptureError("truncated pcapng option")
        result[code].append(data[offset:end])
        offset = (end + 3) & ~3
    return result


def option_text(options: dict[int, list[bytes]], code: int, fallback: str) -> str:
    values = options.get(code)
    if not values:
        return fallback
    return values[0].decode("utf-8", "replace")


def read_exact(handle: BinaryIO, length: int) -> bytes:
    data = handle.read(length)
    if len(data) != length:
        raise CaptureError("unexpected end of pcapng file")
    return data


def read_capture(path: Path) -> tuple[list[Interface], list[Packet], Counter[str]]:
    interfaces: list[Interface] = []
    packets: list[Packet] = []
    block_counts: Counter[str] = Counter()
    section_interfaces: list[Interface] = []
    section = -1
    endian: str | None = None

    with path.open("rb") as handle:
        while True:
            prefix = handle.read(8)
            if not prefix:
                break
            if len(prefix) != 8:
                raise CaptureError("truncated pcapng block header")

            raw_type = prefix[:4]
            if raw_type == b"\x0a\x0d\x0d\x0a":
                bom = read_exact(handle, 4)
                if bom == b"\x4d\x3c\x2b\x1a":
                    endian = "<"
                elif bom == b"\x1a\x2b\x3c\x4d":
                    endian = ">"
                else:
                    raise CaptureError("unknown pcapng byte-order magic")
                total_length = struct.unpack(endian + "I", prefix[4:8])[0]
                if total_length < 28 or total_length % 4:
                    raise CaptureError("invalid section header length")
                rest = read_exact(handle, total_length - 12)
                if struct.unpack(endian + "I", rest[-4:])[0] != total_length:
                    raise CaptureError("section header lengths do not match")
                section += 1
                section_interfaces = []
                block_counts["SHB"] += 1
                continue

            if endian is None:
                raise CaptureError("pcapng file does not begin with a section header")
            block_type, total_length = struct.unpack(endian + "II", prefix)
            if total_length < 12 or total_length % 4 or total_length > 64 * 1024 * 1024:
                raise CaptureError(f"invalid block length: {total_length}")
            rest = read_exact(handle, total_length - 8)
            if struct.unpack(endian + "I", rest[-4:])[0] != total_length:
                raise CaptureError("pcapng block header and trailer lengths do not match")
            body = rest[:-4]

            if block_type == IDB:
                if len(body) < 8:
                    raise CaptureError("truncated interface description block")
                linktype, _reserved, snaplen = struct.unpack_from(endian + "HHI", body)
                options = parse_options(body[8:], endian)
                name = option_text(options, 2, f"interface-{len(section_interfaces)}")
                resolution = options.get(9, [b"\x06"])[0][0]
                if resolution & 0x80:
                    denominator = 2 ** (resolution & 0x7F)
                else:
                    denominator = 10**resolution
                tsoffset = 0
                if options.get(14) and len(options[14][0]) == 8:
                    tsoffset = struct.unpack(endian + "q", options[14][0])[0]
                interface = Interface(
                    section=section,
                    local_id=len(section_interfaces),
                    linktype=linktype,
                    snaplen=snaplen,
                    name=name,
                    ts_denom=denominator,
                    tsoffset_seconds=tsoffset,
                )
                section_interfaces.append(interface)
                interfaces.append(interface)
                block_counts["IDB"] += 1
                continue

            if block_type == EPB:
                if len(body) < 20:
                    raise CaptureError("truncated enhanced packet block")
                interface_id, ts_hi, ts_lo, caplen, origlen = struct.unpack_from(
                    endian + "IIIII", body
                )
                if interface_id >= len(section_interfaces):
                    raise CaptureError("enhanced packet block has an unknown interface ID")
                padded_length = (caplen + 3) & ~3
                if 20 + padded_length > len(body):
                    raise CaptureError("truncated packet data in enhanced packet block")
                interface = section_interfaces[interface_id]
                ticks = (ts_hi << 32) | ts_lo
                timestamp_ns = (
                    ticks * 1_000_000_000 // interface.ts_denom
                    + interface.tsoffset_seconds * 1_000_000_000
                )
                interface.packet_count += 1
                packets.append(
                    Packet(
                        frame=len(packets) + 1,
                        interface=interface,
                        timestamp_ns=timestamp_ns,
                        caplen=caplen,
                        origlen=origlen,
                        data=body[20 : 20 + caplen],
                    )
                )
                block_counts["EPB"] += 1
                continue

            if block_type == ISB:
                block_counts["ISB"] += 1
                if len(body) >= 12:
                    interface_id = struct.unpack_from(endian + "I", body)[0]
                    if interface_id < len(section_interfaces):
                        options = parse_options(body[12:], endian)
                        if options.get(5) and len(options[5][0]) == 8:
                            section_interfaces[interface_id].isb_drops = struct.unpack(
                                endian + "Q", options[5][0]
                            )[0]
                continue

            block_counts[f"0x{block_type:08x}"] += 1

    if not interfaces:
        raise CaptureError("pcapng file contains no interfaces")
    if not packets:
        raise CaptureError("pcapng file contains no packets")
    return interfaces, packets, block_counts


def decode_cc(cc: bytes, result: dict[str, object]) -> None:
    result["layer"] = "CC"
    result["cc_wire_length"] = len(cc)
    if not cc:
        result["warning"] = "empty CC"
        return
    flags = cc[0]
    code = flags & 0x0F
    result["cc_code"] = code
    result["cc_name"] = CC_NAMES.get(code, f"UNKNOWN_{code}")
    result["cc_flags"] = f"0x{flags:02x}"
    result["cc_authorize_flag"] = bool(flags & 0x10)
    result["cc_ok_xmt"] = bool(flags & 0x20)
    result["cc_no_xmt"] = bool(flags & 0x40)
    if len(cc) >= 2:
        result["cc_reason"] = cc[1]
    if len(cc) >= 10:
        result["cc_maint"] = u32le(cc, 2)
        result["cc_minor"] = cc[6]
        result["cc_major"] = cc[7]
        result["cc_eco"] = u16le(cc, 8)
        version = (cc[7], cc[6])
        if version >= (1, 5):
            header_length = 104
        elif version >= (1, 3):
            header_length = 98
        elif version >= (1, 2):
            header_length = 62
        else:
            header_length = 46
        result["cc_length"] = min(len(cc), header_length)
        result["cc_size_probe_pad_length"] = max(0, len(cc) - header_length)
        cc = cc[:header_length]
    else:
        result["cc_length"] = len(cc)
    if len(cc) >= 18:
        count, value = observed_counted_text_field(cc[10:18])
        result["cc_nodename_count"] = count
        result["cc_nodename"] = value
    if len(cc) >= 26:
        result["cc_port_fcn"] = f"0x{u32le(cc, 18):08x}"
        result["cc_sta_info"] = f"0x{u32le(cc, 22):08x}"
    if len(cc) >= 38:
        result["cc_pipe_quota"] = cc[33]
        result["cc_p_srv"] = f"0x{u16le(cc, 34):04x}"
        result["cc_r_srv"] = f"0x{u16le(cc, 36):04x}"
    if len(cc) >= 46:
        # Authorization bytes intentionally never leave the decoder.
        result["cc_authorization"] = "REDACTED" if flags & 0x10 else "not-valid"
    if len(cc) >= 62:
        result["cc_service"] = text_field(cc[46:62])
    if len(cc) >= 66:
        result["cc_channel_seq"] = u16le(cc, 62)
        result["cc_bus_buffer_size"] = u16le(cc, 64)
    if len(cc) >= 90:
        count, value = observed_counted_text_field(cc[74:90])
        result["cc_device_name_count"] = count
        result["cc_device_name"] = value
    if len(cc) >= 98:
        result["cc_lan_hwa"] = mac(cc[90:96])
        result["cc_device_type"] = cc[96]
        result["cc_node_hw_type"] = cc[97]
    if len(cc) >= 104:
        result["cc_tr_rcvcache"] = u16le(cc, 98)
        result["cc_load_class"] = u32le(cc, 100)


def decode_ppd_handshake(data: bytes, result: dict[str, object]) -> None:
    result["inner_layer"] = "PPD_HANDSHAKE"
    if len(data) < 4:
        result["warning"] = "short PPD handshake"
        return
    length = u16le(data, 0)
    mtype = u16le(data, 2)
    result["inner_length"] = length
    result["ppd_mtype"] = mtype
    result["ppd_name"] = PPD_HANDSHAKE_NAMES.get(mtype, f"UNKNOWN_{mtype}")
    result["inner_length_ok"] = length + 2 <= len(data)
    if mtype in (0, 1) and length >= 62 and len(data) >= 64:
        result["ppd_systemid"] = id48(data[4:10])
        result["ppd_protocol"] = data[10]
        result["ppd_maxdg"] = u16le(data, 12)
        result["ppd_maxmsg"] = u16le(data, 14)
        result["ppd_swtype"] = text_field(data[16:20])
        result["ppd_swvers"] = text_field(data[20:24])
        result["ppd_swincarn"] = f"0x{u64le(data, 24):016x}"
        result["ppd_hwtype"] = text_field(data[32:36])
        result["ppd_hwvers_hex"] = data[36:48].hex()
        result["ppd_nodename"] = text_field(data[48:56])


def decode_scs(data: bytes, result: dict[str, object]) -> None:
    result["inner_layer"] = "SCS"
    if len(data) < 16:
        result["warning"] = "short SCS header"
        return
    length = u16le(data, 0)
    mtype = u16le(data, 4)
    result["inner_length"] = length
    result["inner_length_ok"] = length + 2 <= len(data)
    result["scs_fill"] = u16le(data, 2)
    result["scs_mtype"] = mtype
    result["scs_name"] = SCS_NAMES.get(mtype, f"UNKNOWN_{mtype}")
    result["scs_credit"] = u16le(data, 6)
    result["scs_dst_conid"] = u32le(data, 8)
    result["scs_src_conid"] = u32le(data, 12)
    if mtype in {0, 1, 2, 3, 4, 6} and length >= 18 and len(data) >= 20:
        result["scs_min_cr"] = u16le(data, 16)
        result["scs_status"] = u16le(data, 18)
        result["scs_status_name"] = SCS_STATUS_NAMES.get(
            int(result["scs_status"]), f"UNKNOWN_{result['scs_status']}"
        )
    if mtype in (0, 2) and length >= 66 and len(data) >= 68:
        result["scs_dst_proc"] = text_field(data[20:36])
        result["scs_src_proc"] = text_field(data[36:52])
        result["scs_connect_data"] = text_field(data[52:68])
    if mtype in (10, 11) and length >= 14:
        body_len = min(length - 14, max(0, len(data) - 16))
        result["scs_application_length"] = body_len
        result["_scs_application"] = data[16 : 16 + body_len]


def decode_block(opcode: int, data: bytes, result: dict[str, object]) -> None:
    if opcode in {6, 14, 15, 18, 19}:
        if len(data) >= 8:
            result["block_xct_id"] = f"0x{u64le(data, 0):016x}"
        return
    if opcode == 16:
        if len(data) >= 8:
            result["block_xct_id"] = f"0x{u64le(data, 0):016x}"
        return
    descriptor = data
    descriptor_offset = 0
    if opcode == 21:
        if len(data) < 2:
            result["warning"] = "short SNT_DATWM_LP message length"
            return
        message_length = u16le(data, 0)
        message_wire_length = message_length + 2
        result["block_piggyback_length"] = message_length
        result["block_piggyback_wire_length"] = message_wire_length
        if message_wire_length + 28 > len(data):
            result["warning"] = "SNT_DATWM_LP message or descriptor exceeds payload"
            return
        decode_scs(data[:message_wire_length], result)
        result["inner_layer"] = "PPC_BLOCK_WITH_SCS"
        descriptor = data[message_wire_length:]
        descriptor_offset = message_wire_length
    elif opcode not in {4, 5, 7, 8, 9, 10, 11, 12, 13, 20}:
        return
    if len(descriptor) < 28:
        result["warning"] = "short block descriptor"
        return
    result["block_descriptor_offset"] = descriptor_offset
    result["block_lconid"] = u32le(descriptor, 0)
    result["block_rspid"] = u32le(descriptor, 4)
    result["block_xct_len"] = u32le(descriptor, 8)
    result["block_snd_name"] = f"0x{u32le(descriptor, 12):08x}"
    result["block_snd_boff"] = u32le(descriptor, 16)
    result["block_rec_name"] = f"0x{u32le(descriptor, 20):08x}"
    result["block_rec_boff"] = u32le(descriptor, 24)
    payload = descriptor[28:]
    result["block_payload_length"] = len(payload)
    result["block_payload"] = "REDACTED" if payload else "none"
    if payload:
        result["block_payload_sha256"] = hashlib.sha256(payload).hexdigest()


def decode_mscp(data: bytes, result: dict[str, object]) -> None:
    if len(data) < 12:
        result["warning"] = "short MSCP basic packet"
        return
    opcode_raw = data[8]
    opcode = opcode_raw & 0x3F
    is_end = bool(opcode_raw & 0x80)
    is_attention = bool(opcode_raw & 0x40) and not is_end
    result["mscp_length"] = len(data)
    result["mscp_cmd_ref"] = f"0x{u32le(data, 0):08x}"
    result["mscp_unit"] = u16le(data, 4)
    result["mscp_seq_num"] = u16le(data, 6)
    result["mscp_opcode_raw"] = f"0x{opcode_raw:02x}"
    result["mscp_opcode"] = opcode
    result["mscp_name"] = MSCP_NAMES.get(opcode, f"UNKNOWN_{opcode}")
    result["mscp_is_end"] = is_end
    result["mscp_is_attention"] = is_attention
    result["mscp_flags"] = f"0x{data[9]:02x}"
    result["mscp_modifier_status"] = f"0x{u16le(data, 10):04x}"
    if is_end:
        status = u16le(data, 10)
        result["mscp_status_major"] = status & 0x1F
        result["mscp_status_name"] = MSCP_STATUS_NAMES.get(
            status & 0x1F, f"UNKNOWN_{status & 0x1f}"
        )
        result["mscp_status_subcode"] = status >> 5
    if opcode == 0x04 and is_end:
        result["mscp_cnt_alcs"] = data[4]
        result.pop("mscp_unit", None)
    if opcode in (0x12, 0x21, 0x22) and len(data) >= 32:
        result["mscp_byte_count"] = u32le(data, 12)
        result["mscp_lbn"] = u32le(data, 28)
    if opcode in (0x21, 0x22) and len(data) >= 32:
        result["mscp_buffer_boff"] = u32le(data, 16)
        result["mscp_buffer_bname"] = f"0x{u32le(data, 20):08x}"
        result["mscp_buffer_rconid"] = f"0x{u32le(data, 24):08x}"
    if opcode == 0x04 and len(data) >= 28:
        result["mscp_stcon_version"] = u16le(data, 12)
        result["mscp_stcon_flags"] = f"0x{u16le(data, 14):04x}"
        result["mscp_stcon_timeout"] = u16le(data, 16)
        result["mscp_stcon_id_time"] = f"0x{u64le(data, 20):016x}"
    if opcode in (0x03, 0x09, 0x0A) and is_end and len(data) >= 44:
        result["mscp_unit_flags"] = f"0x{u16le(data, 14):04x}"
        result["mscp_unit_id"] = f"0x{u64le(data, 20):016x}"
        result["mscp_media_id"] = f"0x{u32le(data, 28):08x}"
        if opcode == 0x03 and len(data) >= 48:
            result["mscp_track"] = u16le(data, 36)
            result["mscp_group"] = u16le(data, 38)
            result["mscp_cylinder"] = u16le(data, 40)
        if opcode in (0x09, 0x0A):
            result["mscp_unt_size"] = u32le(data, 36)
            result["mscp_vol_ser"] = u32le(data, 40)


def decode_tmscp(data: bytes, result: dict[str, object]) -> None:
    if len(data) < 12:
        result["warning"] = "short TMSCP basic packet"
        return
    opcode_raw = data[8]
    opcode = opcode_raw & 0x3F
    is_end = bool(opcode_raw & 0x80)
    is_attention = bool(opcode_raw & 0x40) and not is_end
    result["tmscp_length"] = len(data)
    result["tmscp_cmd_ref"] = f"0x{u32le(data, 0):08x}"
    result["tmscp_unit"] = u16le(data, 4)
    result["tmscp_seq_num"] = u16le(data, 6)
    result["tmscp_opcode_raw"] = f"0x{opcode_raw:02x}"
    result["tmscp_opcode"] = opcode
    result["tmscp_name"] = TMSCP_NAMES.get(opcode, f"UNKNOWN_{opcode}")
    result["tmscp_is_end"] = is_end
    result["tmscp_is_attention"] = is_attention
    result["tmscp_flags"] = f"0x{data[9]:02x}"
    result["tmscp_modifier_status"] = f"0x{u16le(data, 10):04x}"
    if is_end:
        status = u16le(data, 10)
        result["tmscp_status_major"] = status & 0x1F
        result["tmscp_status_name"] = MSCP_STATUS_NAMES.get(
            status & 0x1F, f"UNKNOWN_{status & 0x1f}"
        )
        result["tmscp_status_subcode"] = status >> 5
    if opcode == 0x04 and len(data) >= 32:
        result["tmscp_stcon_version"] = u16le(data, 12)
        result["tmscp_stcon_flags"] = f"0x{u16le(data, 14):04x}"
        result["tmscp_stcon_timeout"] = u16le(data, 16)
        result["tmscp_stcon_software_revision"] = data[18]
        result["tmscp_stcon_hardware_revision"] = data[19]
        result["tmscp_stcon_id_time"] = f"0x{u64le(data, 20):016x}"
        result["tmscp_stcon_maximum_byte_count"] = u32le(data, 28)
    if opcode == 0x02 and len(data) >= 16:
        result["tmscp_outstanding_reference"] = f"0x{u32le(data, 12):08x}"
        if is_end and len(data) >= 20:
            result["tmscp_command_status"] = f"0x{u32le(data, 16):08x}"
    if opcode in (0x20, 0x21, 0x22) and len(data) >= 28:
        result["tmscp_byte_count"] = u32le(data, 12)
        result["tmscp_buffer_boff"] = u32le(data, 16)
        result["tmscp_buffer_bname"] = f"0x{u32le(data, 20):08x}"
        result["tmscp_buffer_rconid"] = f"0x{u32le(data, 24):08x}"
        if len(data) >= 32:
            result["tmscp_position"] = u32le(data, 28)
        if is_end and len(data) >= 36:
            result["tmscp_tape_record"] = u32le(data, 32)
    if opcode == 0x25 and len(data) >= 20:
        result["tmscp_record_count"] = u32le(data, 12)
        result["tmscp_tape_mark_count"] = u32le(data, 16)
    if is_end and opcode in (0x24, 0x25) and len(data) >= 32:
        result["tmscp_position"] = u32le(data, 28)
    if opcode == 0x07 and is_end and len(data) >= 44:
        name_length = min(u32le(data, 12), 28)
        result["tmscp_unit_name_length"] = u32le(data, 12)
        result["tmscp_unit_name"] = text_field(data[16 : 16 + name_length])
    if opcode == 0x06 and len(data) >= 32:
        result["tmscp_display_item"] = u16le(data, 12)
        result["tmscp_display_mode"] = u16le(data, 14)
        result["tmscp_display_text"] = text_field(data[16:32])
    if opcode in (0x03, 0x09, 0x0A) and len(data) >= 36:
        result["tmscp_multiple_unit"] = u16le(data, 12)
        result["tmscp_unit_flags"] = f"0x{u16le(data, 14):04x}"
        result["tmscp_tape_characteristics"] = f"0x{u16le(data, 16):04x}"
        result["tmscp_unit_reserved"] = f"0x{u16le(data, 18):04x}"
        result["tmscp_unit_id"] = f"0x{u64le(data, 20):016x}"
        result["tmscp_media_id"] = f"0x{u32le(data, 28):08x}"
        result["tmscp_format"] = u16le(data, 32)
        result["tmscp_speed"] = u16le(data, 34)
        if is_end and len(data) >= 44:
            if opcode == 0x03:
                result["tmscp_format_menu"] = u16le(data, 36)
                result["tmscp_free_capacity"] = data[38]
            else:
                result["tmscp_maximum_write_record"] = u32le(data, 36)
                result["tmscp_noise_record"] = u16le(data, 40)


def decode_packet(packet: Packet, tr_version: str) -> dict[str, object]:
    result: dict[str, object] = {
        "frame": packet.frame,
        "interface_id": packet.interface.local_id,
        "interface_name": packet.interface.name,
        "timestamp_ns": packet.timestamp_ns,
        "timestamp_msk": iso_msk(packet.timestamp_ns),
        "caplen": packet.caplen,
        "origlen": packet.origlen,
    }
    data = packet.data
    if len(data) < 14:
        result["warning"] = "short Ethernet header"
        return result
    result["eth_dst"] = mac(data[0:6])
    result["eth_src"] = mac(data[6:12])
    ether_type = int.from_bytes(data[12:14], "big")
    offset = 14
    vlan_tags: list[str] = []
    while ether_type in VLAN_TYPES and offset + 4 <= len(data):
        vlan_tags.append(f"0x{int.from_bytes(data[offset:offset+2], 'big'):04x}")
        ether_type = int.from_bytes(data[offset + 2 : offset + 4], "big")
        offset += 4
    result["eth_type"] = f"0x{ether_type:04x}"
    result["vlan_tags"] = ",".join(vlan_tags)
    result["l2_length"] = offset
    if ether_type != ETHERTYPE_NISCA:
        result["layer"] = "OTHER"
        return result
    if len(data) < offset + 2:
        result["warning"] = "short NI-SCA length word"
        return result

    outer_length = u16le(data, offset)
    available = len(data) - offset - 2
    result["datalink_length_offset"] = offset
    result["datalink_pdu_length"] = outer_length
    result["datalink_length_ok"] = outer_length <= available
    result["ethernet_pad_length"] = max(0, available - outer_length)
    if outer_length > available:
        result["warning"] = "NI-SCA length exceeds frame payload"
        return result
    nisca_offset = offset + 2
    nisca = data[nisca_offset : nisca_offset + outer_length]
    result["nisca_offset"] = nisca_offset
    if len(nisca) < 14:
        result["warning"] = "short DX header"
        return result
    result["dx_dst"] = id48(nisca[0:6])
    result["dx_dst_u48_le"] = f"0x{int.from_bytes(nisca[0:6], 'little'):012x}"
    result["dx_group"] = u16le(nisca, 6)
    result["dx_src"] = id48(nisca[8:14])
    result["dx_src_u48_le"] = f"0x{int.from_bytes(nisca[8:14], 'little'):012x}"
    result["cc_tr_offset"] = nisca_offset + 14
    rest = nisca[14:]
    if not rest:
        result["warning"] = "missing CC/TR header"
        return result
    if rest[0] & 0x80:
        decode_cc(rest, result)
        return result

    result["layer"] = "TR"
    tr_length = TR_LENGTHS[tr_version]
    result["tr_profile"] = tr_version
    result["tr_length"] = tr_length
    if len(rest) < tr_length:
        result["warning"] = "short TR header"
        return result
    result["tr_flags"] = f"0x{rest[0]:02x}"
    result["tr_data"] = bool(rest[0] & 0x01)
    result["tr_seq_valid"] = bool(rest[0] & 0x02)
    result["tr_nak"] = bool(rest[0] & 0x04)
    result["tr_ack_valid"] = bool(rest[0] & 0x08)
    result["tr_rsvp"] = bool(rest[0] & 0x10)
    result["tr_rexmt"] = bool(rest[0] & 0x20)
    result["tr_flag_ext_valid"] = bool(rest[0] & 0x40)
    result["tr_pad"] = rest[1]
    result["tr_ack"] = u16le(rest, 2)
    result["tr_seq"] = u16le(rest, 4)
    if tr_length >= 9:
        result["tr_remote_channel_seq"] = u16le(rest, 6)
        result["tr_pad_data_len"] = rest[8]
    if tr_length >= 21:
        result["tr_ack_seq"] = u32le(rest, 10)
        result["tr_msg_seq"] = u32le(rest, 14)
    if tr_length >= 25:
        result["tr_last_accepted"] = u32le(rest, 18)
        result["tr_flags_ext"] = f"0x{u16le(rest, 22):04x}"
    ppc_offset = nisca_offset + 14 + tr_length
    result["ppc_offset"] = ppc_offset
    ppc = rest[tr_length:]
    if not ppc:
        result["inner_layer"] = "NONE"
        if result["tr_data"]:
            result["warning"] = "TR_DATA set but PPC opcode is missing"
        return result
    opcode = ppc[0]
    payload = ppc[1:]
    result["ppc_opcode"] = opcode
    result["ppc_name"] = PPC_NAMES.get(opcode, f"UNKNOWN_{opcode}")
    result["ppc_payload_length"] = len(payload)
    result["inner_offset"] = ppc_offset + 1
    if opcode == 0:
        decode_ppd_handshake(payload, result)
    elif opcode == 2:
        decode_scs(payload, result)
    else:
        result["inner_layer"] = "PPC_BLOCK_OR_FIXED"
        decode_block(opcode, payload, result)
        if "block_descriptor_offset" in result:
            result["block_descriptor_frame_offset"] = (
                int(result["inner_offset"]) + int(result["block_descriptor_offset"])
            )
            result["block_payload_frame_offset"] = (
                int(result["block_descriptor_frame_offset"]) + 28
            )
    return result


def pair_interfaces(packets: list[Packet], window_ns: int) -> list[list[Packet]]:
    by_bytes: dict[bytes, list[Packet]] = defaultdict(list)
    for packet in packets:
        by_bytes[packet.data].append(packet)

    groups: list[list[Packet]] = []
    for same_bytes in by_bytes.values():
        by_interface: dict[str, list[Packet]] = defaultdict(list)
        for packet in same_bytes:
            by_interface[packet.interface.key].append(packet)
        if len(by_interface) != 2:
            groups.extend([[packet] for packet in same_bytes])
            continue
        left, right = (
            sorted(items, key=lambda item: item.timestamp_ns)
            for items in by_interface.values()
        )
        used: set[int] = set()
        for packet in left:
            candidates = [
                other
                for other in right
                if other.frame not in used
                and abs(other.timestamp_ns - packet.timestamp_ns) <= window_ns
            ]
            if not candidates:
                groups.append([packet])
                continue
            other = min(
                candidates,
                key=lambda item: abs(item.timestamp_ns - packet.timestamp_ns),
            )
            used.add(other.frame)
            groups.append(sorted([packet, other], key=lambda item: item.frame))
        groups.extend([[packet] for packet in right if packet.frame not in used])

    groups.sort(key=lambda group: min(packet.frame for packet in group))
    return groups


def connection_labels(
    events: list[dict[str, object]],
    seed: dict[tuple[str, int], str] | None = None,
) -> dict[tuple[str, int], str]:
    labels: dict[tuple[str, int], str] = dict(seed or {})
    for event in events:
        if event.get("scs_mtype") not in (0, 2):
            continue
        src_proc = str(event.get("scs_src_proc", ""))
        dst_proc = str(event.get("scs_dst_proc", ""))
        if not src_proc and not dst_proc:
            continue
        endpoints = {src_proc, dst_proc}
        if endpoints == {"VMS$DISK_CL_DRVR", "MSCP$DISK"}:
            label = "VMS$DISK_CL_DRVR<->MSCP$DISK"
        elif endpoints == {"VMS$TAPE_CL_DRVR", "MSCP$TAPE"}:
            label = "VMS$TAPE_CL_DRVR<->MSCP$TAPE"
        elif endpoints == {"SCS$DIR_LOOKUP", "SCS$DIRECTORY"}:
            label = "SCS$DIR_LOOKUP<->SCS$DIRECTORY"
        elif src_proc == dst_proc:
            label = src_proc
        else:
            label = "<->".join(sorted(endpoints))
        src_id = str(event.get("dx_src", ""))
        dst_id = str(event.get("dx_dst", ""))
        src_conid = int(event.get("scs_src_conid", 0))
        dst_conid = int(event.get("scs_dst_conid", 0))
        if src_id and src_conid:
            labels[(src_id, src_conid)] = label
        if dst_id and dst_conid:
            labels[(dst_id, dst_conid)] = label
    return labels


def enrich_connections(
    events: list[dict[str, object]], labels: dict[tuple[str, int], str]
) -> None:
    for event in events:
        # After restart the server may assign the same CONID to another SYSAP.
        # Do not apply the final capture table retroactively to earlier VCs.
        if event.get("scs_mtype") in (0, 2):
            labels.update(connection_labels([event]))
        if event.get("inner_layer") == "SCS":
            src_key = (
                str(event.get("dx_src", "")),
                int(event.get("scs_src_conid", 0)),
            )
            dst_key = (
                str(event.get("dx_dst", "")),
                int(event.get("scs_dst_conid", 0)),
            )
            label = labels.get(src_key) or labels.get(dst_key, "")
            event["scs_connection"] = label
            application = event.pop("_scs_application", None)
            if isinstance(application, bytes) and event.get("scs_mtype") in (10, 11):
                event["mscp_offset"] = int(event.get("inner_offset", 0)) + 16
                if "MSCP$DISK" in label:
                    decode_mscp(application, event)
                elif "MSCP$TAPE" in label:
                    event["tmscp_offset"] = event.pop("mscp_offset")
                    decode_tmscp(application, event)
            continue

        if event.get("inner_layer") not in {
            "PPC_BLOCK_OR_FIXED",
            "PPC_BLOCK_WITH_SCS",
        }:
            continue
        conid = int(event.get("block_lconid", 0))
        if not conid and event.get("block_xct_id"):
            conid = int(str(event["block_xct_id"]), 16) & 0xFFFFFFFF
        src_key = (str(event.get("dx_src", "")), conid)
        dst_key = (str(event.get("dx_dst", "")), conid)
        label = labels.get(src_key) or labels.get(dst_key, "")
        event["block_connection"] = label
        application = event.pop("_scs_application", None)
        if isinstance(application, bytes) and event.get("scs_mtype") in (10, 11):
            event["mscp_offset"] = int(event.get("inner_offset", 0)) + 16
            if "MSCP$DISK" in label:
                decode_mscp(application, event)
            elif "MSCP$TAPE" in label:
                event["tmscp_offset"] = event.pop("mscp_offset")
                decode_tmscp(application, event)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        while chunk := handle.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


def load_connection_seed(
    path: Path | None,
) -> tuple[dict[tuple[str, int], str], dict[str, object] | None]:
    if path is None:
        return {}, None
    with path.open(encoding="utf-8") as handle:
        data = json.load(handle)
    seed: dict[tuple[str, int], str] = {}
    for item in data.get("connection_labels", []):
        seed[(str(item["system_id_bytes"]), int(item["conid"]))] = str(
            item["label"]
        )
    return seed, {
        "path": str(path),
        "sha256": sha256(path),
        "capture_sha256": data.get("capture_sha256", data.get("sha256", "")),
        "labels_loaded": len(seed),
    }


def cleaned_event(event: dict[str, object]) -> dict[str, object]:
    return {key: value for key, value in event.items() if not key.startswith("_")}


def build_summary(
    path: Path,
    digest: str,
    interfaces: list[Interface],
    packets: list[Packet],
    groups: list[list[Packet]],
    events: list[dict[str, object]],
    block_counts: Counter[str],
    tr_version: str,
    pair_window_ns: int,
    labels: dict[tuple[str, int], str],
    connection_seed_info: dict[str, object] | None,
) -> dict[str, object]:
    def count(field: str) -> dict[str, int]:
        values = Counter(str(event[field]) for event in events if field in event)
        return dict(sorted(values.items()))

    paired = sum(1 for group in groups if len(group) == 2)
    unpaired = sum(1 for group in groups if len(group) == 1)
    capture_deltas = [
        max(packet.timestamp_ns for packet in group)
        - min(packet.timestamp_ns for packet in group)
        for group in groups
    ]
    warnings = Counter(str(event["warning"]) for event in events if event.get("warning"))
    lengths_bad = sum(
        1 for event in events if event.get("datalink_length_ok") is False
    )
    return {
        "capture": str(path),
        "sha256": digest,
        "file_size": path.stat().st_size,
        "first_timestamp_msk": iso_msk(min(packet.timestamp_ns for packet in packets)),
        "last_timestamp_msk": iso_msk(max(packet.timestamp_ns for packet in packets)),
        "packet_records": len(packets),
        "unique_events": len(groups),
        "paired_events": paired,
        "unpaired_events": unpaired,
        "maximum_pair_delta_ns": max(capture_deltas),
        "pair_window_ns": pair_window_ns,
        "tr_profile_selected": tr_version,
        "connection_seed": connection_seed_info,
        "connection_labels": [
            {
                "system_id_bytes": system_id,
                "conid": conid,
                "label": label,
            }
            for (system_id, conid), label in sorted(labels.items())
        ],
        "block_counts": dict(block_counts),
        "interfaces": [
            {
                "section": interface.section,
                "id": interface.local_id,
                "name": interface.name,
                "linktype": interface.linktype,
                "snaplen": interface.snaplen,
                "timestamp_denominator": interface.ts_denom,
                "packet_records": interface.packet_count,
                "isb_drops": interface.isb_drops,
            }
            for interface in interfaces
        ],
        "counts": {
            "eth_type": count("eth_type"),
            "eth_src": count("eth_src"),
            "eth_dst": count("eth_dst"),
            "dx_group": count("dx_group"),
            "dx_src": count("dx_src"),
            "dx_dst": count("dx_dst"),
            "layer": count("layer"),
            "cc_name": count("cc_name"),
            "cc_length": count("cc_length"),
            "cc_version": dict(
                sorted(
                    Counter(
                        f"{event['cc_major']}.{event['cc_minor']}"
                        for event in events
                        if "cc_major" in event and "cc_minor" in event
                    ).items()
                )
            ),
            "cc_node": count("cc_nodename"),
            "ppc_name": count("ppc_name"),
            "ppd_name": count("ppd_name"),
            "tr_data": count("tr_data"),
            "tr_ack_valid": count("tr_ack_valid"),
            "tr_nak": count("tr_nak"),
            "tr_rsvp": count("tr_rsvp"),
            "tr_rexmt": count("tr_rexmt"),
            "scs_name": count("scs_name"),
            "scs_connection": count("scs_connection"),
            "mscp_name": count("mscp_name"),
            "mscp_status_name": count("mscp_status_name"),
            "tmscp_name": count("tmscp_name"),
            "tmscp_status_name": count("tmscp_status_name"),
            "block_connection": count("block_connection"),
            "warnings": dict(warnings),
        },
        "datalink_length_failures": lengths_bad,
        "sensitive_output_policy": {
            "authorization": "REDACTED",
            "block_payload": "REDACTED",
        },
    }


def write_json(path: Path, data: object) -> None:
    with path.open("w", encoding="utf-8") as handle:
        json.dump(data, handle, ensure_ascii=False, indent=2, sort_keys=True)
        handle.write("\n")


def write_tsv(path: Path, events: list[dict[str, object]]) -> None:
    preferred = [
        "event",
        "capture_frames",
        "interfaces",
        "capture_delta_ns",
        "timestamp_msk",
        "caplen",
        "origlen",
        "eth_src",
        "eth_dst",
        "eth_type",
        "datalink_length_offset",
        "datalink_pdu_length",
        "datalink_length_ok",
        "nisca_offset",
        "dx_dst",
        "dx_group",
        "dx_src",
        "cc_tr_offset",
        "layer",
        "cc_name",
        "cc_length",
        "cc_wire_length",
        "cc_size_probe_pad_length",
        "cc_major",
        "cc_minor",
        "cc_nodename",
        "cc_authorize_flag",
        "cc_authorization",
        "cc_channel_seq",
        "cc_bus_buffer_size",
        "cc_device_name",
        "cc_lan_hwa",
        "cc_node_hw_type",
        "cc_tr_rcvcache",
        "tr_flags",
        "tr_ack_seq",
        "tr_msg_seq",
        "tr_last_accepted",
        "ppc_offset",
        "ppc_name",
        "inner_offset",
        "inner_layer",
        "ppd_name",
        "ppd_systemid",
        "ppd_maxdg",
        "ppd_maxmsg",
        "ppd_swtype",
        "ppd_swvers",
        "ppd_nodename",
        "scs_name",
        "scs_credit",
        "scs_dst_conid",
        "scs_src_conid",
        "scs_dst_proc",
        "scs_src_proc",
        "scs_connect_data",
        "scs_connection",
        "scs_status_name",
        "mscp_offset",
        "mscp_length",
        "mscp_cmd_ref",
        "mscp_unit",
        "mscp_name",
        "mscp_is_end",
        "mscp_modifier_status",
        "mscp_status_name",
        "mscp_status_subcode",
        "mscp_byte_count",
        "mscp_lbn",
        "tmscp_offset",
        "tmscp_length",
        "tmscp_cmd_ref",
        "tmscp_unit",
        "tmscp_name",
        "tmscp_is_end",
        "tmscp_modifier_status",
        "tmscp_status_name",
        "tmscp_status_subcode",
        "tmscp_byte_count",
        "tmscp_position",
        "tmscp_tape_record",
        "tmscp_record_count",
        "tmscp_tape_mark_count",
        "tmscp_outstanding_reference",
        "tmscp_command_status",
        "block_lconid",
        "block_rspid",
        "block_xct_len",
        "block_piggyback_length",
        "block_piggyback_wire_length",
        "block_descriptor_offset",
        "block_descriptor_frame_offset",
        "block_payload_frame_offset",
        "block_snd_boff",
        "block_rec_boff",
        "block_payload_length",
        "block_payload",
        "block_payload_sha256",
        "block_connection",
        "warning",
    ]
    keys = set().union(*(event.keys() for event in events))
    columns = preferred + sorted(keys - set(preferred))
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.DictWriter(
            handle,
            fieldnames=columns,
            delimiter="\t",
            quotechar='"',
            escapechar="\\",
            doublequote=True,
            quoting=csv.QUOTE_MINIMAL,
            lineterminator="\n",
            extrasaction="ignore",
        )
        writer.writeheader()
        for event in events:
            writer.writerow(cleaned_event(event))


def parse_args(argv: Iterable[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, help="input pcapng file")
    parser.add_argument("--events", type=Path, required=True, help="output TSV file")
    parser.add_argument("--summary", type=Path, required=True, help="output JSON file")
    parser.add_argument(
        "--tr-version",
        choices=sorted(TR_LENGTHS),
        default="1.5",
        help="TR wire profile (default: 1.5)",
    )
    parser.add_argument(
        "--pair-window-us",
        type=int,
        default=1000,
        help="time window for pairing byte-identical packets across two interfaces",
    )
    parser.add_argument(
        "--connection-seed",
        type=Path,
        help="summary JSON from a previous capture, including connection_labels",
    )
    return parser.parse_args(list(argv))


def main(argv: Iterable[str] = sys.argv[1:]) -> int:
    args = parse_args(argv)
    if args.pair_window_us < 0:
        raise CaptureError("pairing window cannot be negative")
    capture = args.capture.resolve()
    events_path = args.events.resolve()
    summary_path = args.summary.resolve()
    if capture in (events_path, summary_path):
        raise CaptureError("output path must differ from the input capture path")
    events_path.parent.mkdir(parents=True, exist_ok=True)
    summary_path.parent.mkdir(parents=True, exist_ok=True)

    digest = sha256(capture)
    seed_labels, seed_info = load_connection_seed(args.connection_seed)
    interfaces, packets, block_counts = read_capture(capture)
    for packet in packets:
        if packet.interface.linktype != ETHERNET:
            raise CaptureError(f"unsupported link type {packet.interface.linktype}")
        packet.decoded = decode_packet(packet, args.tr_version)

    groups = pair_interfaces(packets, args.pair_window_us * 1000)
    events: list[dict[str, object]] = []
    for event_number, group in enumerate(groups, 1):
        primary = group[0]
        decoded = dict(primary.decoded)
        decoded["event"] = event_number
        decoded["capture_frames"] = ",".join(str(packet.frame) for packet in group)
        decoded["interfaces"] = ",".join(packet.interface.name for packet in group)
        decoded["capture_delta_ns"] = (
            max(packet.timestamp_ns for packet in group)
            - min(packet.timestamp_ns for packet in group)
        )
        decoded["timestamp_ns"] = min(packet.timestamp_ns for packet in group)
        decoded["timestamp_msk"] = iso_msk(int(decoded["timestamp_ns"]))
        events.append(decoded)

    labels = dict(seed_labels)
    enrich_connections(events, labels)
    summary = build_summary(
        capture,
        digest,
        interfaces,
        packets,
        groups,
        events,
        block_counts,
        args.tr_version,
        args.pair_window_us * 1000,
        labels,
        seed_info,
    )
    write_tsv(events_path, events)
    write_json(summary_path, summary)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (CaptureError, OSError, ValueError) as error:
        print(f"analyze_nisca.py: {error}", file=sys.stderr)
        raise SystemExit(1)
