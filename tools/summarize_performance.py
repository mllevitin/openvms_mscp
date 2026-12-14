#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Created by mlevitin & Codex.


import argparse
import csv
import statistics
import sys
from collections import defaultdict
from pathlib import Path

from analyze_performance import SCENARIOS, scenarios_for


REQUIRED_FIELDS = {
    "trial",
    "scenario",
    "client",
    "operation",
    "logical_bytes",
    "stream_start_ms",
    "stream_end_ms",
    "kib_per_s",
    "kbit_per_s",
    "backend_latency_mean_ms",
    "backend_latency_p95_ms",
    "backend_latency_max_ms",
    "outer_elapsed_ms",
    "user_ticks",
    "system_ticks",
    "cpu_percent",
    "rss_kib_start",
    "rss_kib_end",
    "retransmits",
}


def median(values: list[float]) -> float:
    if not values:
        raise ValueError("cannot summarize an empty value set")
    return float(statistics.median(values))


def load_rows(path: Path) -> list[dict[str, str]]:
    with path.open(newline="", encoding="utf-8") as source:
        reader = csv.DictReader(source, delimiter="\t")
        if reader.fieldnames is None or not REQUIRED_FIELDS.issubset(reader.fieldnames):
            raise ValueError("performance table has an unexpected header")
        rows = list(reader)
    if not rows:
        raise ValueError("performance table is empty")
    return rows


def validate_rows(rows: list[dict[str, str]], expected_repeats: int, scenarios=SCENARIOS) -> None:
    by_scenario: dict[str, list[dict[str, str]]] = defaultdict(list)
    by_trial: dict[str, list[dict[str, str]]] = defaultdict(list)
    for row in rows:
        scenario = row["scenario"]
        if scenario not in scenarios:
            raise ValueError(f"unknown scenario: {scenario}")
        if (row["client"], row["operation"]) not in scenarios[scenario]:
            raise ValueError(f"unexpected stream: {row['trial']}/{row['client']}")
        by_scenario[scenario].append(row)
        by_trial[row["trial"]].append(row)

    for scenario, expected_streams in scenarios.items():
        expected = expected_repeats * len(expected_streams)
        if len(by_scenario[scenario]) != expected:
            raise ValueError(
                f"{scenario}: expected {expected} stream rows, got {len(by_scenario[scenario])}"
            )
    for trial, trial_rows in by_trial.items():
        scenario = trial_rows[0]["scenario"]
        if any(row["scenario"] != scenario for row in trial_rows):
            raise ValueError(f"{trial}: inconsistent scenario")
        if len(trial_rows) != len(scenarios[scenario]):
            raise ValueError(f"{trial}: incomplete stream set")
        identities = {(row["client"], row["operation"]) for row in trial_rows}
        if identities != set(scenarios[scenario]):
            raise ValueError(f"{trial}: duplicate or missing stream identity")


def scenario_cpu(rows: list[dict[str, str]]) -> tuple[float, float]:
    by_trial: dict[str, dict[str, str]] = {}
    for row in rows:
        by_trial.setdefault(row["trial"], row)
    cpu = [float(row["cpu_percent"]) for row in by_trial.values()]
    rss = [
        float(max(int(row["rss_kib_start"]), int(row["rss_kib_end"])))
        for row in by_trial.values()
    ]
    return median(cpu), max(rss)


def stream_summaries(
    rows: list[dict[str, str]], phy_kbit: float, nisca_kbit: float, scenarios=SCENARIOS
) -> list[dict[str, str]]:
    grouped: dict[tuple[str, str, str], list[dict[str, str]]] = defaultdict(list)
    baseline_values: dict[tuple[str, str], float] = {}
    for row in rows:
        grouped[(row["scenario"], row["client"], row["operation"])].append(row)
    for scenario, streams in scenarios.items():
        if len(streams) != 1:
            continue
        identity = streams[0]
        values = [float(row["kbit_per_s"]) for row in grouped[(scenario, *identity)]]
        baseline_values[identity] = median(values)

    result = []
    for (scenario, client, operation), group in sorted(grouped.items()):
        kib = [float(row["kib_per_s"]) for row in group]
        kbit = [float(row["kbit_per_s"]) for row in group]
        mean_latency = [float(row["backend_latency_mean_ms"]) for row in group]
        p95_latency = [float(row["backend_latency_p95_ms"]) for row in group]
        maximum_latency = [float(row["backend_latency_max_ms"]) for row in group]
        cpu_median, rss_max = scenario_cpu(group)
        baseline = baseline_values[(client, operation)]
        result.append(
            {
                "kind": "stream",
                "scenario": scenario,
                "client": client,
                "operation": operation,
                "repeats": str(len(group)),
                "kib_s_median": f"{median(kib):.3f}",
                "kib_s_min": f"{min(kib):.3f}",
                "kib_s_max": f"{max(kib):.3f}",
                "kbit_s_median": f"{median(kbit):.3f}",
                "kbit_s_min": f"{min(kbit):.3f}",
                "kbit_s_max": f"{max(kbit):.3f}",
                "phy_percent_median": f"{median(kbit) * 100 / phy_kbit:.3f}",
                "nisca_percent_median": f"{median(kbit) * 100 / nisca_kbit:.3f}",
                "single_baseline_percent": f"{median(kbit) * 100 / baseline:.3f}",
                "backend_mean_ms_median": f"{median(mean_latency):.3f}",
                "backend_p95_ms_median": f"{median(p95_latency):.3f}",
                "backend_max_ms_max": f"{max(maximum_latency):.3f}",
                "cpu_percent_median": f"{cpu_median:.3f}",
                "rss_kib_max": f"{rss_max:.0f}",
                "retransmits": str(sum(int(row["retransmits"]) for row in group)),
                "overlap_ms_median": "NA",
                "overlap_ms_min": "NA",
                "aggregate_kib_s_median": "NA",
                "aggregate_kbit_s_median": "NA",
                "aggregate_phy_percent": "NA",
                "aggregate_nisca_percent": "NA",
            }
        )
    return result


def pair_summaries(
    rows: list[dict[str, str]], phy_kbit: float, nisca_kbit: float
) -> list[dict[str, str]]:
    by_trial: dict[str, list[dict[str, str]]] = defaultdict(list)
    for row in rows:
        if len(SCENARIOS[row["scenario"]]) == 2:
            by_trial[row["trial"]].append(row)
    grouped: dict[str, list[dict[str, float]]] = defaultdict(list)
    for trial, trial_rows in by_trial.items():
        if len(trial_rows) != 2:
            raise ValueError(f"{trial}: pair does not contain two streams")
        starts = [int(row["stream_start_ms"]) for row in trial_rows]
        ends = [int(row["stream_end_ms"]) for row in trial_rows]
        span_ms = max(ends) - min(starts)
        overlap_ms = max(0, min(ends) - max(starts))
        logical_bytes = sum(int(row["logical_bytes"]) for row in trial_rows)
        if span_ms <= 0 or overlap_ms <= 0:
            raise ValueError(f"{trial}: streams did not overlap")
        grouped[trial_rows[0]["scenario"]].append(
            {
                "span_ms": float(span_ms),
                "overlap_ms": float(overlap_ms),
                "aggregate_kib": logical_bytes * 1000 / span_ms / 1024,
                "aggregate_kbit": logical_bytes * 8 / span_ms,
                "cpu": float(trial_rows[0]["cpu_percent"]),
                "rss": float(
                    max(
                        int(trial_rows[0]["rss_kib_start"]),
                        int(trial_rows[0]["rss_kib_end"]),
                    )
                ),
                "retransmits": float(sum(int(row["retransmits"]) for row in trial_rows)),
            }
        )

    result = []
    for scenario, trials in sorted(grouped.items()):
        overlap = [trial["overlap_ms"] for trial in trials]
        aggregate_kib = [trial["aggregate_kib"] for trial in trials]
        aggregate_kbit = [trial["aggregate_kbit"] for trial in trials]
        cpu = [trial["cpu"] for trial in trials]
        result.append(
            {
                "kind": "pair",
                "scenario": scenario,
                "client": "BOTH",
                "operation": "+".join(operation for _, operation in SCENARIOS[scenario]),
                "repeats": str(len(trials)),
                "kib_s_median": "NA",
                "kib_s_min": "NA",
                "kib_s_max": "NA",
                "kbit_s_median": "NA",
                "kbit_s_min": "NA",
                "kbit_s_max": "NA",
                "phy_percent_median": "NA",
                "nisca_percent_median": "NA",
                "single_baseline_percent": "NA",
                "backend_mean_ms_median": "NA",
                "backend_p95_ms_median": "NA",
                "backend_max_ms_max": "NA",
                "cpu_percent_median": f"{median(cpu):.3f}",
                "rss_kib_max": f"{max(trial['rss'] for trial in trials):.0f}",
                "retransmits": str(int(sum(trial["retransmits"] for trial in trials))),
                "overlap_ms_median": f"{median(overlap):.3f}",
                "overlap_ms_min": f"{min(overlap):.3f}",
                "aggregate_kib_s_median": f"{median(aggregate_kib):.3f}",
                "aggregate_kbit_s_median": f"{median(aggregate_kbit):.3f}",
                "aggregate_phy_percent": f"{median(aggregate_kbit) * 100 / (2 * phy_kbit):.3f}",
                "aggregate_nisca_percent": f"{median(aggregate_kbit) * 100 / (2 * nisca_kbit):.3f}",
            }
        )
    return result


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("results", type=Path)
    parser.add_argument("--expected-repeats", type=int, default=3)
    parser.add_argument("--phy-kbit", type=float, default=10000.0)
    parser.add_argument("--nisca-kbit", type=float, default=9272.0)
    parser.add_argument("--clients", nargs=2, default=("VAX", "ALPHA"))
    parser.add_argument("--no-link-limits", action="store_true")
    args = parser.parse_args()
    scenarios = scenarios_for(args.clients)
    if args.expected_repeats <= 0 or args.phy_kbit <= 0 or args.nisca_kbit <= 0:
        parser.error("repeat and link limits must be positive")

    rows = load_rows(args.results)
    validate_rows(rows, args.expected_repeats, scenarios)
    summaries = stream_summaries(rows, args.phy_kbit, args.nisca_kbit, scenarios)
    summaries.extend(pair_summaries(rows, args.phy_kbit, args.nisca_kbit))
    if args.no_link_limits:
        for row in summaries:
            for field in ("phy_percent_median", "nisca_percent_median",
                          "aggregate_phy_percent", "aggregate_nisca_percent"):
                row[field] = "NA"
    fieldnames = list(summaries[0])
    writer = csv.DictWriter(
        sys.stdout, fieldnames=fieldnames, delimiter="\t", lineterminator="\n"
    )
    writer.writeheader()
    writer.writerows(summaries)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        raise SystemExit(1)
