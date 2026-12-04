# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Run a scheduled load or compare two Linux builds against a fresh A/A baseline."""
import argparse
import gzip
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import sys

from metrics import compare, describe, paired_tails, tails


def plan(profile, rate, size):
    if profile == "fixed":
        parts = [("steady", size, 1)]
    elif profile == "step":
        q = size // 4
        parts = [("base", q, 1), ("rise", q, 2), ("peak", q, 4), ("cool", size - 3*q, 1)]
    else:
        q = size // 3
        parts = [("base", q, 1), ("burst", q, 8), ("cool", size - 2*q, 1)]
    if any(count < 1 or not 1 <= rate * scale <= 100_000_000 for _, count, scale in parts):
        raise ValueError("each phase needs at least one command and 1..100000000 commands/s")
    return [dict(name=name, count=count, rate=rate * scale) for name, count, scale in parts]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def machine():
    model = next((s.partition(":")[2].strip() for s in Path("/proc/cpuinfo").read_text().splitlines()
                  if s.startswith("model name")), platform.machine())
    return dict(cpu=model, kernel=platform.release(), arch=platform.machine(),
                allowed_cpus=sorted(os.sched_getaffinity(0)), python=platform.python_version())


def storage(path):
    # Describe the trace filesystems without publishing host paths or serials.
    device = path.stat().st_dev
    key = f"{os.major(device)}:{os.minor(device)}"
    block = Path("/sys/dev/block") / key
    return dict(device=key, block=block.resolve().name if block.exists() else None)


def build_info(build):
    flags = {}
    cache = build / "CMakeCache.txt"
    if cache.exists():
        for s in cache.read_text().splitlines():
            if s.startswith(("CMAKE_CXX_FLAGS", "CMAKE_BUILD_TYPE:", "MARKETREPLAY_CACHE_LEVEL:")):
                flags[s.split(":")[0]] = s.partition("=")[2]
    return dict(binary_sha256=digest(build / "marketreplay_load"), cmake=flags)


def verify(build, path):
    count = None
    for mode in ("full", "aggregate"):
        response = json.loads(subprocess.check_output(
            [build / "marketreplay", "compare", "--mode", mode, "--input", path]))
        if response["status"] != "match":
            raise ValueError("preflight mismatch")
        count = int(response["commands"])
    return count


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def experiment(args):
    if not (1 <= args.capacity <= 2_000_000 and 0 <= args.drain_ms <= 60000
            and 0 < args.timeout_us <= 3_600_000_000 and 3 <= args.pairs <= 100
            and 0 <= args.service_us <= 100000 and 0 <= args.sender_us <= 100000
            and 1 <= args.delay_every <= 2_000_000
            and (args.tail_us is None or 1 <= args.tail_us <= 3_600_000_000)
            and math.isfinite(args.impact_pct) and args.impact_pct > 0):
        raise ValueError("invalid capacity, budget, delay, pair count or impact threshold")
    if args.delay_every > 1 and not (args.sender_us or args.service_us):
        raise ValueError("--delay-every requires --sender-us or --service-us")
    cpus = [None, None]
    if args.cpus:
        cpus = [int(s) for s in args.cpus.split(",")]
        if len(cpus) != 2 or len(set(cpus)) != 2 or not set(cpus) <= os.sched_getaffinity(0):
            raise ValueError("choose two distinct allowed CPUs")
    path = args.input
    fingerprint = digest(path)
    builds = {"A": args.build}
    if args.candidate:
        builds["B"] = args.candidate
    sizes = {verify(b, path) for b in set(builds.values())}
    if len(sizes) != 1:
        raise ValueError("inconsistent log length")
    size = sizes.pop()
    if args.delay_every > size:
        raise ValueError("delay interval exceeds log length")
    config = dict(phases=plan(args.profile, args.rate, size), capacity=args.capacity,
                  drain_ms=args.drain_ms, sender_cpu=cpus[0], engine_cpu=cpus[1])
    info = {label: build_info(build) for label, build in builds.items()}
    out = args.dir
    out.mkdir(parents=True, exist_ok=False)
    manifest = dict(schema=1, machine=machine(), input_sha256=fingerprint, builds=info,
                    config=config, timeout_us=args.timeout_us, impact_pct=args.impact_pct,
                    pairs=args.pairs if args.candidate else 0, service_us=args.service_us,
                    sender_us=args.sender_us, delay_every=args.delay_every, tail_us=args.tail_us,
                    workload=dict(clients=1, workers=1, admission_batch=1, storage="volatile",
                                  input_fs=storage(path), output_fs=storage(out)),
                    preflight=["full", "aggregate"], warmup="one complete pass, then fresh engine")
    save(out / "manifest.json", manifest)
    index = 0
    contract = None

    def trial(label, phase, pair):
        nonlocal index, contract
        # Delay only the measured side. A/A controls never include an injection.
        inject = label == "B" or phase == "single"
        settings = dict(config, service_us=args.service_us if inject else 0,
                        sender_us=args.sender_us if inject else 0,
                        delay_every=args.delay_every if inject else 1)
        if digest(path) != fingerprint:
            raise ValueError("input changed")
        binary = builds[label] / "marketreplay_load"
        if digest(binary) != info[label]["binary_sha256"]:
            raise ValueError("build changed")
        raw = subprocess.check_output([binary, path, json.dumps(settings)], timeout=3750)
        header, csv = raw.split(b"\n", 1)
        meta = json.loads(header)
        if meta.get("delay_every", 1) != settings["delay_every"]:
            raise ValueError("load binary does not support requested delay interval")
        identity = tuple(meta[k] for k in ("rules", "ack", "clock", "warmup_commands", "duration_ns"))
        if contract is not None and contract != identity:
            raise ValueError("incompatible measurement contracts")
        contract = identity
        name = f"{index:03d}-{label}.csv.gz"
        with gzip.open(out / name, "wb", compresslevel=1) as samples:
            samples.write(b"seq,planned,entered,start,finish,ack,trades,rejected\n")
            samples.write(csv)
        rows = [tuple(map(int, line.split(b","))) for line in csv.splitlines()]
        report = describe(rows, meta, config, args.timeout_us)
        if args.tail_us is not None:
            report["tail_us"] = args.tail_us
            report["tails"] = tails(rows, args.capacity, args.tail_us * 1000)
        record = dict(index=index, label=label, phase=phase, pair=pair, raw=name,
                      meta=meta, **report)
        index += 1
        with (out / "runs.jsonl").open("a") as log:
            log.write(json.dumps(record, separators=(",", ":")) + "\n")
        return record

    if args.candidate:
        controls = [(trial("A", "control", i), trial("A", "control", i)) for i in range(args.pairs)]
        pairs = []
        for i in range(args.pairs):
            # Alternate AB and BA, preserving A as the denominator.
            runs = {key: trial(key, "paired", i) for key in ("AB" if i % 2 == 0 else "BA")}
            pairs.append((runs["A"], runs["B"]))
        summary = compare(controls, pairs, args.impact_pct)
        if args.tail_us is not None:
            summary.update(tail_us=args.tail_us, tails=paired_tails(controls, pairs))
    else:
        summary = trial("A", "single", 0)
    if digest(path) != fingerprint:
        raise ValueError("input changed")
    save(out / "report.json", summary)
    print(json.dumps(summary, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="baseline CMake build directory")
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--dir", type=Path, required=True, help="new output directory")
    parser.add_argument("--candidate", type=Path, help="second build enables paired trials")
    parser.add_argument("--pairs", type=int, default=5, help="3..100 per group (A/A then A/B)")
    parser.add_argument("--impact-pct", type=float, default=5, help="minimum practical change")
    parser.add_argument("--profile", choices=("fixed", "step", "burst"), default="fixed")
    parser.add_argument("--rate", type=int, default=100000, help="base commands per second")
    parser.add_argument("--capacity", type=int, default=256, help="max outstanding commands")
    parser.add_argument("--cpus", help="sender,engine CPU numbers for process affinity")
    parser.add_argument("--drain-ms", type=int, default=1000, help="extra time after scheduled load")
    parser.add_argument("--timeout-us", type=int, default=1000, help="planned arrival to ack budget")
    parser.add_argument("--service-us", type=int, default=0, help="inject extra service time")
    parser.add_argument("--sender-us", type=int, default=0, help="inject minimum send spacing")
    parser.add_argument("--delay-every", type=int, default=1,
                        help="apply selected delays only at multiples of this sequence interval")
    parser.add_argument("--tail-us", type=int,
                        help="analyze consecutive delays at or above this threshold in microseconds")
    try:
        experiment(parser.parse_args())
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
