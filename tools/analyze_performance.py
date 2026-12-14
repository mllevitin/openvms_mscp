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


def scenarios_for(clients):
    if len(set(clients)) != 2 or "BOTH" in clients:
        raise ValueError("need two distinct client labels other than BOTH")
    names = dict(zip(("VAX", "ALPHA"), clients))
    return {key: tuple((names[role], op) for role, op in pair)
            for key, pair in SCENARIOS.items()}


TIME_RE = re.compile(r"^time_ms=(\d+)\s+")
COMMAND_RE = re.compile(
    r"layer=mscp peer=(\d+) action=command opcode=(READ|WRITE)\b"
)
SUBMIT_RE = re.compile(
    r"layer=mscp peer=(\d+) action=(1|8|10|group_write) request=(\d+/\d+) bytes=(\d+)\b"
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
    cpu_ms: float
    rss_kib_start: int
    rss_kib_end: int
    user_ticks: int | str = ""
    system_ticks: int | str = ""
    rss_pages_start: int | str = ""
    rss_pages_end: int | str = ""


@dataclass
class Stream:
    client: str
    operation: str
    peer: int
    command_times: list[int] = field(default_factory=list)
    completions: list[tuple[int, int, str, int]] = field(default_factory=list)
    submissions: dict[str, tuple[str, int]] = field(default_factory=dict)
    ack_times: list[int] = field(default_factory=list)
    retransmits: int = 0


def percentile(values: list[int], fraction: float) -> float:
    ordered = sorted(values)
    if not ordered:
        return math.nan
    rank = max(1, math.ceil(fraction * len(ordered)))
    return float(ordered[rank - 1])


def read_boundaries(path: Path) -> list[Boundary]:
    pairs = {}
    with path.open(newline="", encoding="utf-8") as source:
        reader = csv.DictReader(source, delimiter="\t")
        fields = set(reader.fieldnames or ())
        common = {"label", "uptime_s"}
        portable = (common | {"cpu_ms", "rss_kib"}) <= fields
        if not portable and not (common | {"utime_ticks", "stime_ticks", "rss_pages"}) <= fields:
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
            if edge in pairs.setdefault(base, {}):
                raise ValueError(f"duplicate boundary: {label}")
            pairs[base][edge] = row

    result = []
    for label, edges in pairs.items():
        match = TRIAL_RE.match(label)
        if match is None or match.group(2) not in SCENARIOS:
            raise ValueError(f"unexpected trial label: {label}")
        if set(edges) != {"start", "end"}:
            raise ValueError(f"incomplete boundaries for {label}")
        start = edges["start"]
        end = edges["end"]
        start_ms = round(float(start["uptime_s"]) * 1000)
        end_ms = round(float(end["uptime_s"]) * 1000)
        if end_ms <= start_ms:
            raise ValueError(f"invalid time interval for {label}")
        if portable:
            boundary = Boundary(label, match[2], start_ms, end_ms,
                                int(end["cpu_ms"]) - int(start["cpu_ms"]),
                                int(start["rss_kib"]), int(end["rss_kib"]))
        else:
            user = int(end["utime_ticks"]) - int(start["utime_ticks"])
            system = int(end["stime_ticks"]) - int(start["stime_ticks"])
            first, last = int(start["rss_pages"]), int(end["rss_pages"])
            page = os.sysconf("SC_PAGE_SIZE")
            boundary = Boundary(label, match[2], start_ms, end_ms,
                                (user + system) * 1000 / os.sysconf("SC_CLK_TCK"),
                                first * page // 1024, last * page // 1024,
                                user, system, first, last)
        if boundary.cpu_ms < 0:
            raise ValueError(f"CPU time went backwards for {label}")
        result.append(boundary)
    if not result:
        raise ValueError("no measurement intervals")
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
    parser.add_argument("--peer-a", "--vax-peer", type=int, required=True)
    parser.add_argument("--peer-b", "--alpha-peer", type=int, required=True)
    parser.add_argument("--logical-bytes", type=int, required=True)
    parser.add_argument("--unit", type=int, default=1)
    parser.add_argument("--clients", nargs=2, default=("VAX", "ALPHA"))
    args = parser.parse_args()

    if args.logical_bytes <= 0:
        parser.error("--logical-bytes must be positive")
    if args.peer_a == args.peer_b:
        parser.error("peer numbers must differ")

    scenarios = scenarios_for(args.clients)
    trials = read_boundaries(args.boundaries)
    peers = dict(zip(args.clients, (args.peer_a, args.peer_b)))
    streams: dict[tuple[str, str], Stream] = {}
    for trial in trials:
        for client, operation in scenarios[trial.scenario]:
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
                for client, _ in scenarios[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer and stream.operation == opcode:
                        stream.command_times.append(time_ms)
                continue

            submit_match = SUBMIT_RE.search(line)
            if submit_match is not None:
                peer = int(submit_match.group(1))
                action = submit_match.group(2)
                request = submit_match.group(3)
                for client, _ in scenarios[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer:
                        stream.submissions[request] = (action, time_ms)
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
                for client, _ in scenarios[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    # COMPARE has its own job. Files-11 can zero newly
                    # allocated blocks using ERASE, which shares WRITE_SYNC.
                    allowed = {0} if stream.operation == "READ" else {2, 4}
                    if stream.peer == peer and operation in allowed:
                        submission = stream.submissions.pop(request, None)
                        if submission is None:
                            raise ValueError(f"{trial.label}/{client}: unmatched storage completion {request}")
                        action, submitted = submission
                        if action == "10":
                            continue
                        expected = {"1"} if operation == 0 else {"8", "group_write"}
                        if action not in expected or time_ms < submitted:
                            raise ValueError(f"{trial.label}/{client}: invalid submission {request}")
                        stream.completions.append((time_ms, byte_count, request, time_ms - submitted))
                        if status != "ok":
                            raise ValueError(
                                f"{trial.label}/{client}: completion status {status}"
                            )
                continue

            ack_match = ACK_RE.search(line)
            if ack_match is not None:
                peer = int(ack_match.group(1))
                for client, _ in scenarios[trial.scenario]:
                    stream = streams[(trial.label, client)]
                    if stream.peer == peer:
                        stream.ack_times.append(time_ms)
                continue

            retransmit_match = RETRANSMIT_RE.search(line)
            if retransmit_match is not None:
                peer = int(retransmit_match.group(1))
                for client, _ in scenarios[trial.scenario]:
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
        for client, _ in scenarios[trial.scenario]:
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
            latencies = [item[3] for item in stream.completions]
            outer_elapsed_ms = trial.end_ms - trial.start_ms
            cpu_percent = trial.cpu_ms * 100 / outer_elapsed_ms
            backend_bytes = sum(item[1] for item in stream.completions)
            if backend_bytes < args.logical_bytes:
                raise ValueError(f"{trial.label}/{client}: only {backend_bytes} backend bytes, "
                                 f"expected at least {args.logical_bytes}, check client caching")
            writer.writerow(
                {
                    "trial": trial.label,
                    "scenario": trial.scenario,
                    "client": client,
                    "operation": stream.operation,
                    "logical_bytes": args.logical_bytes,
                    "commands": len(stream.command_times),
                    "backend_completions": len(stream.completions),
                    "backend_bytes": backend_bytes,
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
                    "rss_kib_start": trial.rss_kib_start,
                    "rss_kib_end": trial.rss_kib_end,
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
