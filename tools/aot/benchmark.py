#!/usr/bin/env python3
"""Measure the offline compiler or summarize stamped device benchmark intervals."""
import argparse
import hashlib
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import time

SCENARIOS = ("jit-cold", "jit-warm", "persistent", "hybrid")
MARKER = re.compile(r"\[translation-bench\] ([\w-]+) ([\w-]+) ([\w-]+) (start|end) (.+)$")


def write_fixture(path, count):
    words = " ".join(["10000201", "f9400022"] + ["91000400"] * 29 + ["b4000063"])
    with Path(path).open("w", encoding="ascii") as stream:
        print("HENGEPROFILE 1 1 1 1", file=stream)
        for i in range(count):
            va = 0x100000 + i * 0x4000
            print(f"{va:016x} {va:016x} {va + 136:016x} {count - i} {i + 1} 7 32 {words}", file=stream)


def measure_offline(args):
    with tempfile.TemporaryDirectory(prefix="henge-bench-") as directory:
        path = Path(directory)
        profile, output = path / "sample.hengeprofile", path / "result.hengeaot"
        write_fixture(profile, args.blocks)
        sig = None
        for jobs in sorted({1, args.jobs}):
            durations = []
            for i in range(args.runs + 1):
                start = time.perf_counter()
                subprocess.run([args.compiler, "profile", profile, output, "--jobs", str(jobs)],
                               check=True, stdout=subprocess.DEVNULL)
                if i:
                    durations.append(time.perf_counter() - start)
                data = output.read_bytes()
                digest = hashlib.sha256(data).hexdigest()
                if sig is None:
                    sig = digest
                if digest != sig:
                    raise SystemExit("Output changed across repeated builds or job counts.")
            print(f"{args.blocks} blocks, {jobs} worker(s), {args.runs} measured runs, "
                  f"median {statistics.median(durations):.4f} s, "
                  f"range {min(durations):.4f}–{max(durations):.4f} s, {len(data)} bytes")


def measure_device(args):
    intervals = {}
    for path in args.logs:
        starts = {}
        for line in path.read_text(errors="replace").splitlines():
            match = MARKER.search(line)
            if not match:
                continue
            scenario, trial, metric, phase, values = match.groups()
            if scenario not in SCENARIOS:
                raise SystemExit(f"Unknown scenario {scenario!r} in {path}")
            fields = values.split()
            if len(fields) != 8:
                raise SystemExit(f"Incomplete benchmark marker in {path}: {line}")
            stamp, boot, jit, aot, load, cpu = map(float, fields[:6])
            hits, probes = map(int, fields[6:])
            key = scenario, trial, metric
            if phase == "start":
                if key in starts:
                    raise SystemExit(f"Duplicate start in {path}: {key}")
                starts[key] = stamp
                continue
            earlier = starts.pop(key, None)
            if earlier is None or stamp < earlier:
                raise SystemExit(f"End without an earlier start in {path}: {key}")
            intervals.setdefault((scenario, metric), []).append((stamp - earlier, boot, jit, aot, load, cpu, hits, probes))
        if starts:
            raise SystemExit(f"Unfinished benchmark intervals in {path}: {', '.join(map(str, starts))}")
    if not intervals:
        raise SystemExit("No completed device benchmark intervals found.")
    print("scenario,metric,trials,median_wall_s,median_guest_el0_boot_s,median_jit_s,"
          "median_aot_import_s,median_aot_load_s,median_host_cpu_percent,aot_hit_rate")
    for (scenario, metric), rows in sorted(intervals.items()):
        elapsed, boot, jit, aot, load, cpu, hits, probes = zip(*rows)
        boot_times = [t for t in boot if t > 0]
        boot_value = f"{statistics.median(boot_times):.3f}" if boot_times else ""
        hit_rate = f"{sum(hits) / sum(probes):.5f}" if sum(probes) else ""
        print(f"{scenario},{metric},{len(rows)},{statistics.median(elapsed):.3f},{boot_value},"
              f"{statistics.median(jit):.3f},{statistics.median(aot):.3f},{statistics.median(load):.3f},"
              f"{statistics.median(cpu):.1f},{hit_rate}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subcommands = parser.add_subparsers(required=True)
    offline = subcommands.add_parser("offline")
    offline.add_argument("--compiler", type=Path, default=Path("build/aot/henge-aot"))
    offline.add_argument("--blocks", type=int, default=8192, choices=range(1, 8193), metavar="1–8192")
    offline.add_argument("--jobs", type=int, default=8, choices=range(1, 65), metavar="1–64")
    offline.add_argument("--runs", type=int, default=5)
    offline.set_defaults(run=measure_offline)
    device = subcommands.add_parser("device")
    device.add_argument("logs", type=Path, nargs="+")
    device.set_defaults(run=measure_device)
    args = parser.parse_args()
    if hasattr(args, "runs") and args.runs < 1:
        parser.error("--runs must be positive")
    args.run(args)


if __name__ == "__main__":
    main()
