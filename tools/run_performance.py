#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.

"""Drive two OpenVMS clients from the machine running mscpd."""

import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import time

from analyze_performance import COMMAND_RE, COMPLETION_RE, SCENARIOS, SUBMIT_RE, TIME_RE


TOOLS = Path(__file__).resolve().parent
ROLES = {"VAX": "A", "ALPHA": "B"}
OTHER = {"A": "B", "B": "A"}


def trials(repeats):
    for i in range(repeats):
        for number in ("12345678", "87654321", "36184527")[i % 3]:
            scenario = "P0" + number
            yield f"X{i+1}-{scenario}", [
                (ROLES[role], op) for role, op in SCENARIOS[scenario]
            ]


def ps_usage(text):
    duration, rss = text.split()
    days, _, duration = duration.rpartition("-")
    seconds = int(days or "0") * 86400
    parts = duration.split(":")
    if len(parts) not in (2, 3):
        raise ValueError(f"unexpected ps time: {duration}")
    seconds += int(parts[-2]) * 60 + float(parts[-1])
    if len(parts) == 3:
        seconds += int(parts[0]) * 3600
    return round(seconds * 1000), int(rss)


def usage(pid):
    if sys.platform.startswith("linux"):
        stat = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        ticks = int(stat[11]) + int(stat[12])
        return (round(ticks * 1000 / os.sysconf("SC_CLK_TCK")),
                int(stat[21]) * os.sysconf("SC_PAGE_SIZE") // 1024)
    return ps_usage(subprocess.check_output(
        ["ps", "-p", str(pid), "-o", "time=", "-o", "rss="],
        env=dict(os.environ, LC_ALL="C"), text=True))


def calibrate(lines, unit, size, start, end, operation):
    """Locate the data stream and its midpoint relative to launching DCL."""
    allowed = (2, 4) if operation == "WRITE" else (0,)
    times = {}
    traced = False
    erases = set()
    totals = {}
    for line in lines:
        if " action=TRANSMIT_ACKED" in line:
            traced = True
        submit = SUBMIT_RE.search(line)
        if submit and submit[2] == "10":
            erases.add((submit[1], submit[3]))
        stamp = TIME_RE.match(line)
        match = COMPLETION_RE.search(line)
        if not match or not stamp or int(match[2]) != unit or int(match[3]) not in allowed:
            continue
        if not start <= int(stamp[1]) <= end or match[5] != "ok":
            raise ValueError("check the server clock and warm-up status")
        if (match[1], match[4]) in erases:
            erases.remove((match[1], match[4]))
            continue
        peer = int(match[1])
        times.setdefault(peer, []).append(int(stamp[1]))
        totals[peer] = totals.get(peer, 0) + int(match[6])
    if not traced:
        raise ValueError("no transport acknowledgements, use a Debug build with frame tracing")
    peers = [p for p, count in totals.items() if count >= size]
    if len(peers) != 1:
        raise ValueError(f"cannot identify peer for unit {unit}, byte counts {totals}")
    peer = peers[0]
    midpoint = (times[peer][0] + times[peer][-1]) // 2
    return peer, midpoint - start


def wait_for_start(log, peer, op, deadline):
    """Cap the estimated lead at the first live command of the leading stream."""
    while time.monotonic() < deadline:
        line = log.readline()
        if not line:
            time.sleep(0.001)
            continue
        command = COMMAND_RE.search(line)
        if command and int(command[1]) == peer and command[2] == op:
            return


class Matrix:
    def __init__(self, args):
        self.args = args
        self.run = secrets.token_hex(4).upper()
        self.hosts = dict(zip("AB", args.hosts))
        self.files = []
        self.volume = None
        self.nodes = {}
        self.peers = {}
        self.centers = {}
        self.delays = {}

    def invoke(self, client, action, producer, tag):
        a = self.args
        path = a.directory.split("[")[0] if action == "IDENT" else a.directory
        command = f"@SYS$LOGIN:MSCP_BENCH.COM {action} {path} {self.run} {producer} {a.records} {tag}"
        transport = [a.adapter] if a.adapter else ["ssh", "-T", "-oBatchMode=yes"]
        result = subprocess.run(transport + [self.hosts[client], command],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=a.timeout, stdin=subprocess.DEVNULL)
        name = f"{client}-{action}-{producer}-{tag}.txt"
        (a.output / name).write_text(result.stdout)
        marker = f"MB_OK {action} {self.run} {producer} {tag}"
        if result.returncode or marker not in result.stdout.splitlines():
            raise ValueError(f"{client} failed {action}, inspect {a.output / name}")
        return result.stdout

    def identify(self):
        a = self.args
        volumes = set()
        for client in "AB":
            text = self.invoke(client, "IDENT", client, "ID")
            node = re.search(r"^MB_NODE +(\S+) +(\S+) +(\S+)", text, re.M)
            volume = re.search(r"^MB_VOLUME +(\S+) +(\d+)", text, re.M)
            if not node or not volume:
                raise ValueError(f"{client}: missing node or volume information")
            self.nodes[client] = node.groups()
            volumes.add(volume[1])
            if int(volume[2]) < (12 * a.repeats + 2) * a.records:
                raise ValueError("insufficient free space even before allocation overhead")
        if self.nodes["A"][0] == self.nodes["B"][0] or len(volumes) != 1:
            raise ValueError("need distinct nodes and the same volume label")
        self.volume = volumes.pop()
        print(self.nodes, "volume", self.volume, flush=True)

    def prepare(self, producer, tag):
        self.invoke(producer, "WRITE", producer, tag)
        self.files.append((producer, tag))

    def warmup(self, log):
        a = self.args
        for op in ("WRITE", "READ"):
            for client in "AB":
                log.seek(0, os.SEEK_END)
                start = int(time.monotonic() * 1000)
                if op == "WRITE":
                    self.prepare(client, "WARM")
                else:
                    self.invoke(client, op, OTHER[client], "WARM")
                end = int(time.monotonic() * 1000)
                peer, center = calibrate(log, a.unit, a.records * 512, start, end, op)
                if self.peers.setdefault(client, peer) != peer:
                    raise ValueError(f"{client}: peer changed during warm-up")
                self.centers[client, op] = center
            if self.peers["A"] == self.peers["B"]:
                raise ValueError("both clients used the same MSCP peer")
        for client in "AB":
            self.invoke(client, "VERIFY", OTHER[client], "WARM")
        print("MSCP peers", self.peers, flush=True)

    def measure(self, pool, table, log):
        def edge(label):
            cpu, rss = usage(self.args.pid)
            print(label, f"{time.monotonic():.6f}", cpu, rss, sep="\t", file=table, flush=True)

        for trial, streams in trials(self.args.repeats):
            print(trial, flush=True)
            calls = []
            for client, op in streams:
                producer = client if op == "WRITE" else OTHER[client]
                tag = trial.replace("-", "") + op[0]
                if op == "READ":
                    self.prepare(producer, tag)
                else:
                    self.files.append((producer, tag))
                calls.append((client, op, producer, tag))
            # Leave a full log clock tick on both sides of the measured interval.
            time.sleep(0.01)
            log.seek(0, os.SEEK_END)
            edge(trial + "_START")
            # Align estimated stream midpoints, then check actual overlap
            # independently in the summary. Only the launch times change.
            calls.sort(key=lambda c: self.centers[c[:2]], reverse=True)
            base = self.centers[calls[0][:2]]
            launched = time.monotonic()
            jobs = []
            self.delays[trial] = {}
            for call in calls:
                delay = base - self.centers[call[:2]]
                if delay:
                    leader, op = calls[0][:2]
                    wait_for_start(log, self.peers[leader], op, launched + delay / 1000)
                self.delays[trial][call[0]] = round((time.monotonic() - launched) * 1000)
                jobs.append(pool.submit(self.invoke, *call))
            for job in jobs:
                job.result()
            edge(trial + "_END")
            time.sleep(0.01)

    def execute(self):
        a = self.args
        usage(a.pid)
        a.output.mkdir(mode=0o700)
        print("Run", self.run, flush=True)
        with a.log.open() as log, concurrent.futures.ThreadPoolExecutor(2) as pool:
            self.identify()
            for role in "AB":
                jobs = [pool.submit(self.invoke, client, "BUILD", role, "REF") for client in "AB"]
                for job in jobs:
                    job.result()
            self.warmup(log)
            meta = dict(run=self.run, volume=self.volume, nodes=self.nodes, peers=self.peers, unit=a.unit,
                        records=a.records, repeats=a.repeats, directory=a.directory,
                        server=os.uname().sysname, release=os.uname().release)
            (a.output / "run.json").write_text(json.dumps(meta, indent=2) + "\n")
            offset = log.seek(0, os.SEEK_END)
            with (a.output / "boundaries.tsv").open("w") as table:
                print("label\tuptime_s\tcpu_ms\trss_kib", file=table)
                self.measure(pool, table, log)
            meta["launch_delays_ms"] = self.delays
            (a.output / "run.json").write_text(json.dumps(meta, indent=2) + "\n")
            log.seek(offset)
            with (a.output / "runtime.log").open("w") as snapshot:
                for line in log:
                    if any(part in line for part in (" layer=mscp ", " layer=storage ",
                                                     " action=TRANSMIT_ACKED", " action=RETRANSMIT")):
                        snapshot.write(line)
            print("Verifying files from the opposite node", flush=True)
            for producer, tag in self.files:
                if tag != "WARM":
                    self.invoke(OTHER[producer], "VERIFY", producer, tag)
        meta["verified_files"] = len(self.files)
        (a.output / "run.json").write_text(json.dumps(meta, indent=2) + "\n")
        report(a.output)


def report(directory):
    meta = json.loads((directory / "run.json").read_text())
    if meta.get("verified_files") != 12 * meta["repeats"] + 2:
        raise ValueError("incomplete cross-verification")
    clients = ["--clients"] + [meta["nodes"][role][0] for role in "AB"]
    steps = [
        ("analyze", "streams", ["runtime.log", "boundaries.tsv", "--unit", str(meta["unit"]),
                               "--logical-bytes", str(meta["records"] * 512),
                               "--peer-a", str(meta["peers"]["A"]),
                               "--peer-b", str(meta["peers"]["B"])]),
        ("summarize", "summary", ["streams.tsv", "--expected-repeats", str(meta["repeats"]),
                                  "--no-link-limits"]),
    ]
    for script, output, options in steps:
        result = subprocess.check_output(
            [sys.executable, str(TOOLS / (script + "_performance.py")), *options, *clients],
            cwd=directory)
        (directory / (output + ".tsv")).write_bytes(result)
    print("Validated", directory / "summary.tsv")


def main():
    if sys.argv[1:2] == ["--report-only"]:
        replay = argparse.ArgumentParser(description="Rebuild tables from a verified run")
        replay.add_argument("--report-only", type=Path, required=True)
        report(replay.parse_args().report_only)
        return
    parser = argparse.ArgumentParser(description=__doc__, epilog="Replay with --report-only DIRECTORY.")
    parser.add_argument("output", type=Path, help="new results directory")
    parser.add_argument("--hosts", nargs=2, required=True, metavar=("A", "B"))
    parser.add_argument("--adapter", help="executable accepting HOST and one DCL command")
    parser.add_argument("--directory", type=str.upper, required=True, help="shared DEVICE:[DIR]")
    parser.add_argument("--unit", type=int, required=True, help="mscpd unit number")
    parser.add_argument("--pid", type=int, required=True, help="local mscpd PID")
    parser.add_argument("--log", type=Path, required=True, help="live debug stdout file")
    parser.add_argument("--records", type=int, default=1876)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=int, default=300)
    a = parser.parse_args()
    if not re.fullmatch(r"[A-Z0-9$_]+:\[[A-Z0-9$_-]+(?:\.[A-Z0-9$_-]+)*\]", a.directory):
        parser.error("use a device and explicit directory without wildcards")
    if any(not host or host.startswith("-") for host in a.hosts):
        parser.error("invalid client name")
    if not (1 <= a.records <= 99999999 and 1 <= a.repeats <= 9999
            and a.pid > 0 and a.timeout > 0 and a.unit >= 0):
        parser.error("check numeric arguments")
    Matrix(a).execute()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f"error: {error}")
