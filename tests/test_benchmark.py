# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Offline tests of the benchmark protocol, portable counters and reporting."""

import csv
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
import analyze_performance as analyze
import run_performance as bench
import summarize_performance as summary


class Benchmark(unittest.TestCase):
    def test_history_and_cross_preparation(self):
        schedule = list(bench.trials(3))
        self.assertEqual(len(schedule), 24)
        self.assertEqual(sum(len(ops) for _, ops in schedule), 36)
        self.assertEqual("".join(tag[-1] for tag, _ in schedule), "123456788765432136184527")
        calls = []
        args = mock.Mock(repeats=3, pid=123, hosts=["left", "right"])
        run = bench.Matrix(args)
        run.peers = {"A": 0, "B": 3}
        run.centers = {("A", "READ"): 100, ("B", "READ"): 200,
                       ("A", "WRITE"): 120, ("B", "WRITE"): 250}
        run.invoke = lambda *args: calls.append(args)
        table = io.StringIO()
        with mock.patch.object(bench, "usage", return_value=(100, 1000)), \
                mock.patch.object(bench.time, "sleep"), mock.patch.object(bench, "wait_for_start") as wait, \
                mock.patch("sys.stdout", new=io.StringIO()), \
                bench.concurrent.futures.ThreadPoolExecutor(2) as pool:
            run.measure(pool, table, io.StringIO())
        self.assertEqual(len(table.getvalue().splitlines()), 48)
        self.assertEqual(len(set(run.files)), 36)
        self.assertEqual(wait.call_count, 12)
        self.assertEqual(sum(op == "READ" for _, op, _, _ in calls), 18)
        for i, (actor, op, producer, name) in enumerate(calls):
            if op == "READ":
                self.assertNotEqual(actor, producer)
                self.assertIn((producer, "WRITE", producer, name), calls[:i])

    def test_live_start_requires_matching_peer_and_operation(self):
        log = io.StringIO("time_ms=10 layer=mscp peer=1 action=command opcode=READ\n"
                          "time_ms=20 layer=mscp peer=0 action=command opcode=WRITE\n"
                          "time_ms=30 layer=mscp peer=0 action=command opcode=READ\n"
                          "remaining\n")
        bench.wait_for_start(log, 0, "READ", bench.time.monotonic() + 1)
        self.assertEqual(log.read(), "remaining\n")

    def test_disjoint_pair_is_rejected(self):
        rows = [
            dict(scenario="P05", trial="X1-P05", logical_bytes="1024",
                 stream_start_ms=str(start), stream_end_ms=str(start + 100))
            for start in (50, 150)
        ]
        with self.assertRaisesRegex(ValueError, "did not overlap"):
            summary.pair_summaries(rows, 10000, 9272)

    def test_ps_cpu_and_rss(self):
        self.assertEqual(bench.ps_usage(" 0:01.23   1200"), (1230, 1200))
        self.assertEqual(bench.ps_usage("1-02:03:04  512"), (93784000, 512))
        with self.assertRaises(ValueError):
            bench.ps_usage("bad 10")

    def test_marker_and_transport(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = bench.Matrix(mock.Mock(output=Path(tmp), hosts=["left", "right"],
                                         directory="DUA1:[TEST]", records=10, adapter=None))
            result = subprocess.CompletedProcess([], 0, "MB_OK READ OTHER B TAG\n")
            with mock.patch.object(subprocess, "run", return_value=result) as call:
                with self.assertRaisesRegex(ValueError, "failed READ"):
                    run.invoke("A", "READ", "B", "TAG")
                self.assertEqual(call.call_args.args[0][:4], ["ssh", "-T", "-oBatchMode=yes", "left"])
                result.stdout = f"MB_OK READ {run.run} B TAG\n"
                self.assertEqual(run.invoke("A", "READ", "B", "TAG"), result.stdout)
                result.returncode = 1
                with self.assertRaisesRegex(ValueError, "failed READ"):
                    run.invoke("A", "READ", "B", "TAG")

    def test_discovery(self):
        line = ("time_ms=201 layer=storage peer=3 unit=7 action=completion "
                "operation=0 request=0/1 status=ok bytes=512 errno=0")
        ack = "time_ms=202 layer=nisca peer=3 action=TRANSMIT_ACKED"
        lines = [line, line.replace("201", "203"), ack]
        self.assertEqual(bench.calibrate(lines, 7, 1024, 100, 300, "READ"), (3, 102))
        for bad in (lines[:-1], [line, ack], lines + [s.replace("peer=3", "peer=4") for s in lines]):
            with self.assertRaises(ValueError):
                bench.calibrate(bad, 7, 1024, 100, 300, "READ")

    def test_report_excludes_zeroing_and_compare(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            edges = folder / "boundaries.tsv"
            edges.write_text("label\tuptime_s\tcpu_ms\trss_kib\n"
                             "X1-P02_START\t1\t10\t512\nX1-P02_END\t2\t60\t516\n")
            lines = ["time_ms=1100 layer=mscp peer=4 action=command opcode=WRITE bytes=36"]
            for i, (action, op) in enumerate([("10", 2), ("14", 5), ("8", 2),
                                              ("8", 2), ("group_write", 2)]):
                t = 1110 + 10 * i
                lines.extend([
                    f"time_ms={t} layer=mscp peer=4 action={action} request=0/1 bytes=512",
                    f"time_ms={t+5} layer=storage peer=4 unit=1 action=completion "
                    f"operation={op} request=0/1 status=ok bytes=512 errno=0",
                ])
            log = folder / "server.log"
            log.write_text("\n".join(lines))
            cmd = [sys.executable, str(TOOLS / "analyze_performance.py"), str(log), str(edges),
                   "--peer-a", "4", "--peer-b", "0", "--clients", "CLIENT1", "X86",
                   "--logical-bytes"]
            out = subprocess.check_output(cmd + ["1536"], text=True)
            row, = csv.DictReader(io.StringIO(out), delimiter="\t")
            self.assertEqual(row["client"], "CLIENT1")
            self.assertEqual(row["backend_bytes"], "1536")
            self.assertEqual(row["cpu_percent"], "5.000")
            self.assertEqual(row["backend_latency_mean_ms"], "5.000")
            err = subprocess.run(cmd + ["2048"], capture_output=True, text=True)
            self.assertNotEqual(err.returncode, 0)
            self.assertIn("check client caching", err.stderr)
            with edges.open("a") as f:
                f.write("X1-P02_END\t2\t60\t516\n")
            with self.assertRaisesRegex(ValueError, "duplicate"):
                analyze.read_boundaries(edges)
