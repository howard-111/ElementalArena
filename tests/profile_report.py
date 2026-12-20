#!/usr/bin/env python3
"""Align Server simulation/publication batches with the measured load-test stages."""

import argparse
import csv
import math
from statistics import fmean
from pathlib import Path

IO_PHASES = ("cleanup_ms", "socket_setup_ms", "recv_dispatch_ms", "send_ms", "accept_ms")
TICK_PHASES = ("session_lookup_ms", "game_simulation_ms", "snapshot_build_ms",
               "serialization_ms", "queue_frame_ms", "snapshot_cleanup_ms", "room_state_ms")
PHASES = ("select_wait_ms",) + IO_PHASES + TICK_PHASES


def percentile(values, quantile):
    ordered = sorted(values)
    return ordered[max(0, math.ceil(quantile * len(ordered)) - 1)]


def read_profiles(path):
    with open(path, newline="") as file:
        rows = csv.DictReader(file)
        required = {"tick", "cycle_start_unix_ns", "cycle_end_unix_ns", "cycle_ms",
                    "tick_interval_ms", "tick_late_ms", "tick_work_ms", "playing_rooms",
                    "players", "snapshot_frames", "recv_bytes", "sent_bytes", *PHASES}
        if not required.issubset(rows.fieldnames or []):
            raise ValueError("Server CSV is missing the profiler columns")
        profiles = []
        for row in rows:
            # A forcibly terminated process can leave an incomplete final row.
            if any(value is None for value in row.values()):
                continue
            profiles.append(row)
        return profiles


def aligned_samples(profiles, stage):
    start = int(stage["measurement_start_unix_ns"])
    end = int(stage["measurement_end_unix_ns"])
    # Discard boundary-crossing ticks so login, warmup and teardown never enter
    # the measured interval. Do not filter by player count: losses are measurable.
    return [sample for sample in profiles
            if start <= int(sample["cycle_start_unix_ns"])
            and int(sample["cycle_end_unix_ns"]) <= end]


def summarize(stage, samples):
    if not samples:
        raise ValueError(f"No complete profile ticks for stage {stage['requested']} players")

    def series(key):
        return [float(sample[key]) for sample in samples]

    cycles = series("cycle_ms")
    tick_intervals = series("tick_interval_ms")
    tick_work = series("tick_work_ms")
    lateness = series("tick_late_ms")
    # Older profiler CSV files recorded exactly one simulation step per row.
    steps = [int(sample.get("simulation_steps", 1)) for sample in samples]
    skipped = [int(sample.get("skipped_deadlines", 0)) for sample in samples]
    publications = sum(float(sample["snapshot_frames"]) > 0 for sample in samples)
    elapsed_ms = sum(tick_intervals)
    phase_times = {phase: series(phase) for phase in PHASES}
    io_work = []
    tick_other = []
    cycle_other = []
    busy = []

    for index, cycle in enumerate(cycles):
        wait = phase_times["select_wait_ms"][index]
        io = sum(phase_times[phase][index] for phase in IO_PHASES)
        game = sum(phase_times[phase][index] for phase in TICK_PHASES)
        # Phases are exclusive except for the enclosing tick and cycle totals.
        # CSV rounding can introduce a few microseconds of error.
        if game > tick_work[index] + 0.01 or wait + io + tick_work[index] > cycle + 0.01:
            raise ValueError(f"Overlapping timing phases on server tick {samples[index]['tick']}")
        io_work.append(io)
        tick_other.append(max(0, tick_work[index] - game))
        cycle_other.append(max(0, cycle - wait - io - tick_work[index]))
        busy.append(max(0, cycle - wait))

    means = {phase: fmean(values) for phase, values in phase_times.items()}
    measured_phase = max(IO_PHASES + TICK_PHASES, key=lambda phase: means[phase])
    result = {
        "requested": int(stage["requested"]),
        "playing_start": int(stage["playing_start"]),
        "playing_end": int(stage["playing_end"]),
        "profile_rooms_min": int(min(series("playing_rooms"))),
        "profile_rooms_max": int(max(series("playing_rooms"))),
        "profile_players_min": int(min(series("players"))),
        "profile_players_max": int(max(series("players"))),
        "profile_ticks": len(samples),
        "coverage_pct": sum(cycles) / (1000 * float(stage["duration_s"])) * 100,
        "server_tick_hz": 1000 * sum(steps) / elapsed_ms,
        "batch_hz": 1000 * len(samples) / elapsed_ms,
        "publication_batch_hz": 1000 * publications / elapsed_ms,
        "simulation_steps": sum(steps),
        "catch_up_steps": sum(step - 1 for step in steps),
        "skipped_deadlines": sum(skipped),
        "mean_tick_interval_ms": fmean(tick_intervals),
        "p95_tick_interval_ms": percentile(tick_intervals, .95),
        "p99_tick_interval_ms": percentile(tick_intervals, .99),
        "mean_tick_late_ms": fmean(lateness),
        "p95_tick_late_ms": percentile(lateness, .95),
        "mean_tick_work_ms": fmean(tick_work),
        "p95_tick_work_ms": percentile(tick_work, .95),
        "p99_tick_work_ms": percentile(tick_work, .99),
        "ticks_over_50ms_pct": 100 * sum(value > 50 for value in tick_work) / len(samples),
        "mean_io_work_ms": fmean(io_work),
        "mean_tick_other_ms": fmean(tick_other),
        "mean_cycle_other_ms": fmean(cycle_other),
        "mean_busy_wall_ms": fmean(busy),
        "busy_wall_pct": sum(busy) / sum(cycles) * 100,
        "mean_snapshot_frames": fmean(series("snapshot_frames")),
        "recv_mib_s": sum(series("recv_bytes")) * 1000 / sum(cycles) / 1024 ** 2,
        "sent_mib_s": sum(series("sent_bytes")) * 1000 / sum(cycles) / 1024 ** 2,
        "largest_measured_phase": measured_phase,
    }
    for phase, values in phase_times.items():
        result["mean_" + phase] = means[phase]
        result["p95_" + phase] = percentile(values, .95)
    return result


def display(results):
    fields = (("requested", "requested"), ("profile_ticks", "batches"), ("coverage_pct", "coverage%"),
              ("server_tick_hz", "sim Hz"), ("publication_batch_hz", "publish Hz"),
              ("catch_up_steps", "catch-up steps"), ("skipped_deadlines", "skipped"),
              ("mean_tick_work_ms", "batch ms"),
              ("p95_tick_work_ms", "batch p95 ms"), ("mean_select_wait_ms", "wait ms"),
              ("mean_recv_dispatch_ms", "recv ms"), ("mean_send_ms", "send ms"),
              ("mean_game_simulation_ms", "sim ms"), ("mean_snapshot_build_ms", "JSON build ms"),
              ("mean_serialization_ms", "serialize ms"), ("mean_snapshot_cleanup_ms", "JSON cleanup ms"))
    print(" | ".join(label for _, label in fields))
    for result in results:
        print(" | ".join(f"{result[key]:.2f}" if isinstance(result[key], float)
                         else str(result[key]) for key, _ in fields))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("load_csv")
    parser.add_argument("profile_csv")
    parser.add_argument("--csv", help="Write all phase statistics as CSV")
    args = parser.parse_args()
    if args.csv and Path(args.csv).resolve() in {
        Path(args.load_csv).resolve(), Path(args.profile_csv).resolve()
    }:
        parser.error("summary CSV must differ from both input files")
    profiles = read_profiles(args.profile_csv)
    with open(args.load_csv, newline="") as file:
        stages = list(csv.DictReader(file))
    results = [summarize(stage, aligned_samples(profiles, stage)) for stage in stages]
    if not results:
        parser.error("load CSV contains no measurement stages")
    display(results)
    if args.csv:
        with open(args.csv, "w", newline="") as output:
            writer = csv.DictWriter(output, fieldnames=results[0].keys())
            writer.writeheader()
            writer.writerows(results)


if __name__ == "__main__":
    main()
