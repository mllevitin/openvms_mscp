#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.


import argparse
import csv
import math
import os
import re
import statistics
import sys
from dataclasses import dataclass, field
from pathlib import Path


SCENARIOS = {
    "P01": (("VAX", "READ"),),
    "P02": (("VAX", "WRITE"),),
    "P03": (("ALPHA", "READ"),),
    "P04": (("ALPHA", "WRITE"),),
    "P05": (("VAX", "READ"), ("ALPHA", "READ")),
    "P06": (("VAX", "WRITE"), ("ALPHA", "WRITE")),
    "P07": (("VAX", "WRITE"), ("ALPHA", "READ")),
    "P08": (("VAX", "READ"), ("ALPHA", "WRITE")),
}

TIME_RE = re.compile(r"^time_ms=(\d+)\s+")
COMMAND_RE = re.compile(
    r"layer=mscp peer=(\d+) action=command opcode=(READ|WRITE)\b"
)
SUBMIT_RE = re.compile(
    r"layer=mscp peer=(\d+) action=(1|8) request=(\d+/\d+) bytes=(\d+)\b"
)
COMPLETION_RE = re.compile(
    r"layer=storage peer=(\d+) unit=(\d+) action=completion operation=(\d+) "
    r"request=(\d+/\d+) status=([^ ]+) bytes=(\d+) errno=(-?\d+)\b"
)
ACK_RE = re.compile(r"layer=nisca peer=(\d+).* action=TRANSMIT_ACKED\b")
RETRANSMIT_RE = re.compile(r"layer=nisca peer=(\d+).* action=RETRANSMIT\b")
TRIAL_RE = re.compile(r"^([A-Z]\d+)-(P\d\d)$")


@dataclass
class Boundary:
    label: str
    scenario: str
    start_ms: int
    end_ms: int
    user_ticks: int
    system_ticks: int
    rss_pages_start: int
    rss_pages_end: int


@dataclass
class Stream:
    client: str
    operation: str
    peer: int
    command_times: list[int] = field(default_factory=list)
    completions: list[tuple[int, int, str, int]] = field(default_factory=list)
    submissions: dict[str, int] = field(default_factory=dict)
    ack_times: list[int] = field(default_factory=list)
    retransmits: int = 0


def percentile(values: list[int], fraction: float) -> float:
    ordered = sorted(values)
    if not ordered:
        return math.nan
    rank = max(1, math.ceil(fraction * len(ordered)))
    return float(ordered[rank - 1])


def read_boundaries(path: Path) -> list[Boundary]:
    pairs: dict[str, dict[str, tuple[float, int, int, int]]] = {}
    with path.open(newline="", encoding="utf-8") as source:
        reader = csv.DictReader(source, delimiter="\t")
        required = {
            "label",
            "uptime_s",
            "utime_ticks",
            "stime_ticks",
            "rss_pages",
        }
        if reader.fieldnames is None or not required.issubset(reader.fieldnames):
            raise ValueError("boundary table has an unexpected header")
        for row in reader:
            label = row["label"]
            if label.endswith("_START"):
                base = label.removesuffix("_START")
                edge = "start"
            elif label.endswith("_END"):
                base = label.removesuffix("_END")
                edge = "end"
            else:
                raise ValueError(f"unexpected boundary label: {label}")
            pairs.setdefault(base, {})[edge] = (
                float(row["uptime_s"]),
                int(row["utime_ticks"]),
                int(row["stime_ticks"]),
                int(row["rss_pages"]),
            )

    result = []
    for label, edges in pairs.items():
        match = TRIAL_RE.match(label)
        if match is None or match.group(2) not in SCENARIOS:
            raise ValueError(f"unexpected trial label: {label}")
        if set(edges) != {"start", "end"}:
            raise ValueError(f"incomplete boundaries for {label}")
        start = edges["start"]
        end = edges["end"]
        result.append(
            Boundary(
                label=label,
                scenario=match.group(2),
                start_ms=round(start[0] * 1000),
                end_ms=round(end[0] * 1000),
                user_ticks=end[1] - start[1],
                system_ticks=end[2] - start[2],
                rss_pages_start=start[3],
                rss_pages_end=end[3],
            )
        )
    result.sort(key=lambda item: item.start_ms)
    for previous, current in zip(result, result[1:]):
        if previous.end_ms > current.start_ms:
            raise ValueError(f"overlapping trials: {previous.label}, {current.label}")
    return result


def select_trial(trials: list[Boundary], time_ms: int, cursor: int) -> tuple[int, Boundary | None]:
    while cursor < len(trials) and time_ms > trials[cursor].end_ms:
        cursor += 1
    if cursor == len(trials):
        return cursor, None
    trial = trials[cursor]
    if time_ms < trial.start_ms:
        return cursor, None
    return cursor, trial


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime_log", type=Path)
    parser.add_argument("boundaries", type=Path)
    parser.add_argument("--vax-peer", type=int, required=True)
    parser.add_argument("--alpha-peer", type=int, required=True)
    parser.add_argument("--logical-bytes", type=int, required=True)
    parser.add_argument("--unit", type=int, default=1)
    args = parser.parse_args()

    if args.logical_bytes <= 0:
        parser.error("--logical-bytes must be positive")
    if args.vax_peer == args.alpha_peer:
        parser.error("peer numbers must differ")

    clock_ticks = os.sysconf("SC_CLK_TCK")
    page_size = os.sysconf("SC_PAGE_SIZE")
    if clock_ticks <= 0 or page_size <= 0:
        raise ValueError("invalid host clock tick or page size")

    trials = read_boundaries(args.boundaries)
    peers = {"VAX": args.vax_peer, "ALPHA": args.alpha_peer}
    streams: dict[tuple[str, str], Stream] = {}
    for trial in trials:
        for client, operation in SCENARIOS[trial.scenario]:
            streams[(trial.label, client)] = Stream(client, operation, peers[client])

    cursor = 0
    with args.runtime_log.open(encoding="utf-8", errors="strict") as source:
        for line in source:
            time_match = TIME_RE.match(line)
            if time_match is None:
                continue
            time_ms = int(time_match.group(1))
            cursor, trial = select_trial(trials, time_ms, cursor)
            if trial is None:
                continue

            command_match = COMMAND_RE.search(line)
            if command_match is not None:
                peer = int(command_match.group(1))
                opcode = command_match.group(2)
                for client, _ in SCENARIOS[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer and stream.operation == opcode:
                        stream.command_times.append(time_ms)
                continue

            submit_match = SUBMIT_RE.search(line)
            if submit_match is not None:
                peer = int(submit_match.group(1))
                action = submit_match.group(2)
                request = submit_match.group(3)
                for client, _ in SCENARIOS[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    expected_action = "1" if stream.operation == "READ" else "8"
                    if stream.peer == peer and action == expected_action:
                        stream.submissions[request] = time_ms
                continue

            completion_match = COMPLETION_RE.search(line)
            if completion_match is not None:
                peer = int(completion_match.group(1))
                unit = int(completion_match.group(2))
                operation = int(completion_match.group(3))
                request = completion_match.group(4)
                status = completion_match.group(5)
                byte_count = int(completion_match.group(6))
                if unit != args.unit:
                    continue
                for client, _ in SCENARIOS[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    allowed = {0, 5} if stream.operation == "READ" else {2, 4}
                    if stream.peer == peer and operation in allowed:
                        stream.completions.append((time_ms, byte_count, request, operation))
                        if status != "ok":
                            raise ValueError(
                                f"{trial.label}/{client}: completion status {status}"
                            )
                continue

            ack_match = ACK_RE.search(line)
            if ack_match is not None:
                peer = int(ack_match.group(1))
                for client, _ in SCENARIOS[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer:
                        stream.ack_times.append(time_ms)
                continue

            retransmit_match = RETRANSMIT_RE.search(line)
            if retransmit_match is not None:
                peer = int(retransmit_match.group(1))
                for client, _ in SCENARIOS[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer:
                        stream.retransmits += 1

    fieldnames = [
        "trial",
        "scenario",
        "client",
        "operation",
        "logical_bytes",
        "commands",
        "backend_completions",
        "backend_bytes",
        "stream_start_ms",
        "stream_end_ms",
        "elapsed_ms",
        "kib_per_s",
        "kbit_per_s",
        "mbit_per_s",
        "backend_latency_mean_ms",
        "backend_latency_p50_ms",
        "backend_latency_p95_ms",
        "backend_latency_max_ms",
        "outer_elapsed_ms",
        "user_ticks",
        "system_ticks",
        "cpu_percent",
        "rss_pages_start",
        "rss_pages_end",
        "rss_kib_start",
        "rss_kib_end",
        "retransmits",
    ]
    writer = csv.DictWriter(sys.stdout, fieldnames=fieldnames, delimiter="\t", lineterminator="\n")
    writer.writeheader()

    for trial in trials:
        for client, _ in SCENARIOS[trial.scenario]:
            stream = streams[(trial.label, client)]
            if not stream.command_times or not stream.completions:
                raise ValueError(f"{trial.label}/{client}: no measured I/O")
            first_ms = min(stream.command_times)
            last_completion_ms = max(item[0] for item in stream.completions)
            end_ms = last_completion_ms
            if stream.operation == "READ":
                following_acks = [
                    value
                    for value in stream.ack_times
                    if last_completion_ms <= value <= last_completion_ms + 250
                ]
                if following_acks:
                    end_ms = min(following_acks)
            elapsed_ms = end_ms - first_ms
            if elapsed_ms <= 0:
                raise ValueError(f"{trial.label}/{client}: non-positive elapsed time")
            latencies = [
                completed_ms - stream.submissions[request]
                for completed_ms, _, request, _ in stream.completions
                if request in stream.submissions
            ]
            if len(latencies) != len(stream.completions):
                raise ValueError(f"{trial.label}/{client}: unmatched storage completion")
            outer_elapsed_ms = trial.end_ms - trial.start_ms
            cpu_percent = (
                (trial.user_ticks + trial.system_ticks)
                * 100000
                / clock_ticks
                / outer_elapsed_ms
            )
            writer.writerow(
                {
                    "trial": trial.label,
                    "scenario": trial.scenario,
                    "client": client,
                    "operation": stream.operation,
                    "logical_bytes": args.logical_bytes,
                    "commands": len(stream.command_times),
                    "backend_completions": len(stream.completions),
                    "backend_bytes": sum(item[1] for item in stream.completions),
                    "stream_start_ms": first_ms,
                    "stream_end_ms": end_ms,
                    "elapsed_ms": elapsed_ms,
                    "kib_per_s": f"{args.logical_bytes * 1000 / elapsed_ms / 1024:.3f}",
                    "kbit_per_s": f"{args.logical_bytes * 8 / elapsed_ms:.3f}",
                    "mbit_per_s": f"{args.logical_bytes * 8 / elapsed_ms / 1000:.3f}",
                    "backend_latency_mean_ms": f"{statistics.fmean(latencies):.3f}",
                    "backend_latency_p50_ms": f"{percentile(latencies, 0.50):.3f}",
                    "backend_latency_p95_ms": f"{percentile(latencies, 0.95):.3f}",
                    "backend_latency_max_ms": max(latencies),
                    "outer_elapsed_ms": outer_elapsed_ms,
                    "user_ticks": trial.user_ticks,
                    "system_ticks": trial.system_ticks,
                    "cpu_percent": f"{cpu_percent:.3f}",
                    "rss_pages_start": trial.rss_pages_start,
                    "rss_pages_end": trial.rss_pages_end,
                    "rss_kib_start": trial.rss_pages_start * page_size // 1024,
                    "rss_kib_end": trial.rss_pages_end * page_size // 1024,
                    "retransmits": stream.retransmits,
                }
            )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        raise SystemExit(1)
