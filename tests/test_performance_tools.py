# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Regression tests for offline analysis of the T-19 performance matrix."""

from __future__ import annotations

import contextlib
import csv
import io
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import analyze_performance as analyzer  # noqa: E402
import summarize_performance as summarizer  # noqa: E402


class AnalyzePerformance(unittest.TestCase):
    def test_single_read_uses_following_transport_ack(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            boundaries = root / "boundaries.tsv"
            runtime = root / "runtime.log"
            boundaries.write_text(
                "label\tuptime_s\tutime_ticks\tstime_ticks\trss_pages\n"
                "R1-P01_START\t1.000\t10\t20\t100\n"
                "R1-P01_END\t2.000\t12\t23\t101\n",
                encoding="utf-8",
            )
            runtime.write_text(
                "time_ms=1100 layer=mscp peer=0 action=command opcode=READ bytes=36\n"
                "time_ms=1100 layer=mscp peer=0 action=1 request=0/1 bytes=1024\n"
                "time_ms=1110 layer=storage peer=0 unit=1 action=completion "
                "operation=0 request=0/1 status=ok bytes=1024 errno=0\n"
                "time_ms=1112 layer=nisca peer=0 channel_generation=1 "
                "vc_generation=1 action=TRANSMIT_ACKED\n",
                encoding="utf-8",
            )
            output = io.StringIO()
            arguments = [
                "analyze_performance.py",
                str(runtime),
                str(boundaries),
                "--vax-peer",
                "0",
                "--alpha-peer",
                "2",
                "--logical-bytes",
                "1024",
            ]
            with mock.patch.object(sys, "argv", arguments):
                with contextlib.redirect_stdout(output):
                    self.assertEqual(analyzer.main(), 0)

        rows = list(csv.DictReader(io.StringIO(output.getvalue()), delimiter="\t"))
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["stream_start_ms"], "1100")
        self.assertEqual(rows[0]["stream_end_ms"], "1112")
        self.assertEqual(rows[0]["elapsed_ms"], "12")
        self.assertEqual(rows[0]["kib_per_s"], "83.333")
        self.assertEqual(rows[0]["backend_latency_mean_ms"], "10.000")


class SummarizePerformance(unittest.TestCase):
    @staticmethod
    def make_rows() -> list[dict[str, str]]:
        rows: list[dict[str, str]] = []
        for repeat in range(1, 4):
            for scenario, identities in summarizer.SCENARIOS.items():
                trial = f"R{repeat}-{scenario}"
                for index, (client, operation) in enumerate(identities):
                    rate = 1000.0 + int(scenario[1:]) * 10 + index
                    rows.append(
                        {
                            "trial": trial,
                            "scenario": scenario,
                            "client": client,
                            "operation": operation,
                            "logical_bytes": "102400",
                            "stream_start_ms": str(1000 + index * 10),
                            "stream_end_ms": str(2000 - index * 10),
                            "kib_per_s": f"{rate / 8:.3f}",
                            "kbit_per_s": f"{rate:.3f}",
                            "backend_latency_mean_ms": "1.000",
                            "backend_latency_p95_ms": "2.000",
                            "backend_latency_max_ms": "3.000",
                            "outer_elapsed_ms": "1100",
                            "user_ticks": "1",
                            "system_ticks": "2",
                            "cpu_percent": "2.500",
                            "rss_kib_start": "2048",
                            "rss_kib_end": "2052",
                            "retransmits": "0",
                        }
                    )
        return rows

    def test_full_matrix_produces_stream_and_pair_rows(self) -> None:
        rows = self.make_rows()
        summarizer.validate_rows(rows, 3)
        streams = summarizer.stream_summaries(rows, 10000.0, 9272.0)
        pairs = summarizer.pair_summaries(rows, 10000.0, 9272.0)

        self.assertEqual(len(streams), 12)
        self.assertEqual(len(pairs), 4)
        p01 = next(row for row in streams if row["scenario"] == "P01")
        self.assertEqual(p01["kbit_s_median"], "1010.000")
        self.assertEqual(p01["single_baseline_percent"], "100.000")
        self.assertEqual(p01["overlap_ms_median"], "NA")
        p05 = next(row for row in pairs if row["scenario"] == "P05")
        self.assertEqual(p05["kib_s_median"], "NA")
        self.assertEqual(p05["overlap_ms_median"], "980.000")
        self.assertEqual(p05["retransmits"], "0")

    def test_rejects_incomplete_matrix(self) -> None:
        rows = self.make_rows()
        rows.pop()
        with self.assertRaisesRegex(ValueError, "expected"):
            summarizer.validate_rows(rows, 3)


if __name__ == "__main__":
    unittest.main()
