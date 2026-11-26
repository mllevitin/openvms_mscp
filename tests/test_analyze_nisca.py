# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Decoder regression tests using synthetic data."""

from __future__ import annotations

import hashlib
import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import analyze_nisca as analyzer  # noqa: E402


def load_hex(name: str) -> bytes:
    return bytes.fromhex((ROOT / "tests" / "fixtures" / name).read_text())


def packet(data: bytes) -> analyzer.Packet:
    interface = analyzer.Interface(0, 0, analyzer.ETHERNET, 262144, "fixture")
    return analyzer.Packet(1, interface, 0, len(data), len(data), data)


class DecodeProtocolVectors(unittest.TestCase):
    def test_write_failure_names_and_zero_count(self) -> None:
        """major status is not a POSIX errno."""
        for status, name in ((7, "ST_COMP"), (10, "ST_CNTLR"), (11, "ST_DRIVE")):
            data = bytearray(36)
            data[8] = 0xA2
            data[10:12] = status.to_bytes(2, "little")
            decoded: dict[str, object] = {}
            analyzer.decode_mscp(bytes(data), decoded)
            self.assertEqual(decoded["mscp_status_name"], name)
            self.assertEqual(decoded["mscp_byte_count"], 0)

    def test_reused_server_conid_is_labelled_in_capture_order(self) -> None:
        """Disk and directory may exchange prior connection numbers after restart."""
        events: list[dict[str, object]] = []
        end = bytes.fromhex("0100000001000000a200000000020000") + bytes(20)
        for client_id, client, server in (
            (101, "VMS$DISK_CL_DRVR", "MSCP$DISK"),
            (102, "SCS$DIR_LOOKUP", "SCS$DIRECTORY"),
        ):
            events.append({"inner_layer": "SCS", "scs_mtype": 2,
                           "dx_src": "controller", "dx_dst": "client",
                           "scs_src_conid": 65537, "scs_dst_conid": client_id,
                           "scs_src_proc": server, "scs_dst_proc": client})
            events.append({"inner_layer": "SCS", "scs_mtype": 10,
                           "dx_src": "controller", "dx_dst": "client",
                           "scs_src_conid": 65537, "scs_dst_conid": client_id,
                           "_scs_application": end})
        labels: dict[tuple[str, int], str] = {}
        analyzer.enrich_connections(events, labels)
        self.assertEqual(events[1]["mscp_name"], "WRITE")
        self.assertEqual(events[1]["mscp_byte_count"], 512)
        self.assertNotIn("mscp_name", events[3])
        self.assertEqual(labels[("controller", 65537)],
                         "SCS$DIR_LOOKUP<->SCS$DIRECTORY")

    def test_erase_byte_count_without_host_descriptor(self) -> None:
        """Synthetic ERASE: fields 16-27 are not a host buffer."""
        data = bytearray(32)
        data[8] = 0x12
        data[12:16] = (0xFFFFFE00).to_bytes(4, "little")
        data[28:32] = (1).to_bytes(4, "little")
        decoded: dict[str, object] = {}
        analyzer.decode_mscp(bytes(data), decoded)
        self.assertEqual(decoded["mscp_name"], "ERASE")
        self.assertEqual(decoded["mscp_byte_count"], 0xFFFFFE00)
        self.assertEqual(decoded["mscp_lbn"], 1)
        self.assertNotIn("mscp_buffer_bname", decoded)

    def test_tmscp_connection_is_labelled_and_decoded(self) -> None:
        events: list[dict[str, object]] = [
            {
                "inner_layer": "SCS",
                "scs_mtype": 2,
                "dx_src": "controller",
                "dx_dst": "client",
                "scs_src_conid": 65538,
                "scs_dst_conid": 103,
                "scs_src_proc": "MSCP$TAPE",
                "scs_dst_proc": "VMS$TAPE_CL_DRVR",
            },
            {
                "inner_layer": "SCS",
                "inner_offset": 56,
                "scs_mtype": 10,
                "dx_src": "client",
                "dx_dst": "controller",
                "scs_src_conid": 103,
                "scs_dst_conid": 65538,
                "_scs_application": bytes.fromhex(
                    "0100000000400000250000000000000000000000"
                ),
            },
        ]
        labels: dict[tuple[str, int], str] = {}

        analyzer.enrich_connections(events, labels)

        self.assertEqual(
            events[1]["scs_connection"], "VMS$TAPE_CL_DRVR<->MSCP$TAPE"
        )
        self.assertEqual(events[1]["tmscp_offset"], 72)
        self.assertEqual(events[1]["tmscp_name"], "REPOS")
        self.assertEqual(events[1]["tmscp_record_count"], 0)
        self.assertEqual(events[1]["tmscp_tape_mark_count"], 0)
        self.assertNotIn("mscp_name", events[1])

    def test_tmscp_gtunt_end_fields(self) -> None:
        data = bytearray(44)
        data[4:6] = (0x4000).to_bytes(2, "little")
        data[8] = 0x83
        data[12:14] = (0x4000).to_bytes(2, "little")
        data[16:18] = (1).to_bytes(2, "little")
        data[20:28] = (0x35620000000000E8).to_bytes(8, "little")
        data[28:32] = (0x6ADABC00).to_bytes(4, "little")
        decoded: dict[str, object] = {}

        analyzer.decode_tmscp(bytes(data), decoded)

        self.assertEqual(decoded["tmscp_name"], "GTUNT")
        self.assertTrue(decoded["tmscp_is_end"])
        self.assertEqual(decoded["tmscp_status_name"], "ST_SUCC")
        self.assertEqual(decoded["tmscp_unit_id"], "0x35620000000000e8")
        self.assertEqual(decoded["tmscp_media_id"], "0x6adabc00")

    def test_tmscp_gtcmd_progress_fields(self) -> None:
        command = bytearray(16)
        command[8] = 0x02
        command[12:16] = (0x83330007).to_bytes(4, "little")
        decoded: dict[str, object] = {}

        analyzer.decode_tmscp(bytes(command), decoded)

        self.assertEqual(decoded["tmscp_name"], "GTCMD")
        self.assertEqual(decoded["tmscp_outstanding_reference"], "0x83330007")
        self.assertNotIn("tmscp_command_status", decoded)

        end = bytearray(20)
        end[8] = 0x82
        end[12:16] = (0x83330007).to_bytes(4, "little")
        end[16:20] = (0xFFFFFFFE).to_bytes(4, "little")
        analyzer.decode_tmscp(bytes(end), decoded)

        self.assertEqual(decoded["tmscp_outstanding_reference"], "0x83330007")
        self.assertEqual(decoded["tmscp_command_status"], "0xfffffffe")

    def test_tmscp_tape_status_and_position(self) -> None:
        data = bytearray(36)
        data[8] = 0xA1
        data[9] = 0x10
        data[10:12] = (14).to_bytes(2, "little")
        data[12:16] = (80).to_bytes(4, "little")
        data[28:32] = (4).to_bytes(4, "little")
        decoded: dict[str, object] = {}

        analyzer.decode_tmscp(bytes(data), decoded)

        self.assertEqual(decoded["tmscp_status_name"], "ST_TAPEM")
        self.assertEqual(decoded["tmscp_position"], 4)
        self.assertEqual(decoded["tmscp_tape_record"], 0)

    def test_tmscp_write_mark_position(self) -> None:
        data = bytearray(32)
        data[8] = 0xA4
        data[28:32] = (5).to_bytes(4, "little")
        decoded: dict[str, object] = {}

        analyzer.decode_tmscp(bytes(data), decoded)

        self.assertEqual(decoded["tmscp_name"], "WRITM")
        self.assertTrue(decoded["tmscp_is_end"])
        self.assertEqual(decoded["tmscp_position"], 5)

    def test_tmscp_display(self) -> None:
        data = bytearray(36)
        data[8] = 0x06
        data[12:14] = (1).to_bytes(2, "little")
        data[14:16] = (1).to_bytes(2, "little")
        data[16:21] = b"\x04TEST"
        decoded: dict[str, object] = {}

        analyzer.decode_tmscp(bytes(data), decoded)

        self.assertEqual(decoded["tmscp_name"], "DSPLY")
        self.assertEqual(decoded["tmscp_display_item"], 1)
        self.assertEqual(decoded["tmscp_display_text"], "\\x04TEST")

    def test_synthetic_hello_envelope_and_cc(self) -> None:
        decoded = analyzer.decode_packet(
            packet(load_hex("synthetic-nisca-hello.hex")), "1.5"
        )

        self.assertEqual(decoded["eth_type"], "0x6007")
        self.assertEqual(decoded["datalink_length_offset"], 14)
        self.assertEqual(decoded["datalink_pdu_length"], 118)
        self.assertTrue(decoded["datalink_length_ok"])
        self.assertEqual(decoded["nisca_offset"], 16)
        self.assertEqual(decoded["dx_group"], 42)
        self.assertEqual(decoded["dx_src_u48_le"], "0x220000000002")
        self.assertEqual(decoded["cc_tr_offset"], 30)
        self.assertEqual(decoded["cc_name"], "HELLO")
        self.assertEqual(decoded["cc_length"], 104)
        self.assertEqual(decoded["cc_nodename"], "CLIENT")
        self.assertEqual(decoded["cc_device_name"], "NET")
        self.assertEqual(decoded["cc_authorization"], "not-valid")

    def test_synthetic_mscp_connect_scs_header(self) -> None:
        decoded = analyzer.decode_packet(
            packet(load_hex("synthetic-scs-connect.hex")), "1.5"
        )

        self.assertEqual(decoded["ppc_offset"], 55)
        self.assertEqual(decoded["ppc_name"], "SNT_SEQ")
        self.assertEqual(decoded["inner_offset"], 56)
        self.assertEqual(decoded["inner_length"], 66)
        self.assertEqual(decoded["scs_name"], "CON_REQ")
        self.assertEqual(decoded["scs_src_conid"], 0x00020006)
        self.assertEqual(decoded["scs_min_cr"], 2)
        self.assertEqual(decoded["scs_status_name"], "STNORMAL")
        self.assertEqual(decoded["scs_dst_proc"], "MSCP$DISK")
        self.assertEqual(decoded["scs_src_proc"], "VMS$DISK_CL_DRVR")
        self.assertEqual(decoded["scs_connect_data"], "V5.0          +")

    def test_synthetic_gtunt_command(self) -> None:
        decoded: dict[str, object] = {"mscp_offset": 72}
        analyzer.decode_mscp(load_hex("synthetic-mscp-gtunt-command.hex"), decoded)

        self.assertEqual(decoded["mscp_offset"], 72)
        self.assertEqual(decoded["mscp_cmd_ref"], "0x00040001")
        self.assertEqual(decoded["mscp_unit"], 1)
        self.assertEqual(decoded["mscp_name"], "GTUNT")
        self.assertFalse(decoded["mscp_is_end"])
        self.assertEqual(decoded["mscp_modifier_status"], "0x0001")


class DecodeBlockVectors(unittest.TestCase):
    def test_snt_datwm_intermediate_descriptor(self) -> None:
        descriptor = bytes.fromhex(
            "0600020008000200003a000001200000000000000230000000000000"
        )
        decoded: dict[str, object] = {}

        analyzer.decode_block(20, descriptor + b"x" * 1426, decoded)

        self.assertEqual(decoded["block_lconid"], 0x00020006)
        self.assertEqual(decoded["block_rspid"], 0x00020008)
        self.assertEqual(decoded["block_xct_len"], 14848)
        self.assertEqual(decoded["block_descriptor_offset"], 0)
        self.assertEqual(decoded["block_payload_length"], 1426)
        self.assertEqual(decoded["block_payload"], "REDACTED")
        self.assertEqual(
            decoded["block_payload_sha256"],
            hashlib.sha256(b"x" * 1426).hexdigest(),
        )

    def test_snt_datwm_last_has_scs_before_descriptor(self) -> None:
        mscp_end = bytes.fromhex(
            "0300040002400000a1000000000600000000000000000000000000000000000000"
        )
        scs = (
            (14 + len(mscp_end)).to_bytes(2, "little")
            + b"\x00\x00"
            + (10).to_bytes(2, "little")
            + (1).to_bytes(2, "little")
            + (0x00020006).to_bytes(4, "little")
            + (0x00010002).to_bytes(4, "little")
            + mscp_end
        )
        descriptor = bytes.fromhex(
            "06000200080002006e00000001200000920500000230000092050000"
        )
        decoded: dict[str, object] = {}

        analyzer.decode_block(21, scs + descriptor + b"x" * 110, decoded)

        self.assertEqual(decoded["inner_layer"], "PPC_BLOCK_WITH_SCS")
        self.assertEqual(decoded["block_piggyback_length"], len(scs) - 2)
        self.assertEqual(decoded["block_descriptor_offset"], len(scs))
        self.assertEqual(decoded["scs_name"], "APPL_MSG")
        self.assertEqual(decoded["scs_credit"], 1)
        self.assertEqual(decoded["block_lconid"], 0x00020006)
        self.assertEqual(decoded["block_payload_length"], 110)
        self.assertEqual(
            decoded["block_payload_sha256"],
            hashlib.sha256(b"x" * 110).hexdigest(),
        )

    def test_synthetic_snt_datwm_lp_header_without_disk_payload(self) -> None:
        header = load_hex("synthetic-read-datwm-lp-header.hex")
        decoded: dict[str, object] = {}

        analyzer.decode_block(header[0], header[1:], decoded)
        analyzer.decode_mscp(decoded.pop("_scs_application"), decoded)

        self.assertEqual(decoded["block_piggyback_length"], 46)
        self.assertEqual(decoded["block_descriptor_offset"], 48)
        self.assertEqual(decoded["scs_name"], "APPL_MSG")
        self.assertEqual(decoded["scs_credit"], 1)
        self.assertEqual(decoded["mscp_cmd_ref"], "0x00040003")
        self.assertEqual(decoded["mscp_name"], "READ")
        self.assertTrue(decoded["mscp_is_end"])
        self.assertEqual(decoded["mscp_status_name"], "ST_SUCC")
        self.assertEqual(decoded["mscp_byte_count"], 512)
        self.assertEqual(decoded["mscp_lbn"], 1)
        self.assertEqual(decoded["block_lconid"], 0x00020008)
        self.assertEqual(decoded["block_rspid"], 0x00030003)
        self.assertEqual(decoded["block_xct_len"], 512)
        self.assertEqual(decoded["block_payload_length"], 0)


if __name__ == "__main__":
    unittest.main()
