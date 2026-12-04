# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Run two verified Release builds sequentially, pinned externally with taskset."""
import hashlib
import json
import subprocess
import sys
from pathlib import Path
from statistics import median

from workloads import generate, profiles


def execute(binary, *args):
    return json.loads(subprocess.check_output([str(binary), *args], text=True))


def summarize(samples):
    for name, *_ in profiles:
        selected = [s for s in samples if s["workload"] == name]
        control = [s["commands_s"] for s in selected if s["phase"] == "control"]
        pairs = [s for s in selected if s["phase"] == "paired"]
        old = [s for s in pairs if s["engine"] == "baseline"]
        new = [s for s in pairs if s["engine"] == "candidate"]
        changes = [100 * (b["commands_s"] / a["commands_s"] - 1)
                   for a, b in zip(old, new)]
        # Same-engine pairs estimate local variation. This is descriptive,
        # not a confidence interval or a threshold for shared CI machines.
        noise = [100 * abs(b / a - 1) for a, b in zip(control[::2], control[1::2])]
        print(name, "median change %.2f%%, positive %d/%d, A/A median abs %.2f%%" %
              (median(changes), sum(x > 0 for x in changes), len(changes), median(noise)))
        for group in (old, new):
            keys = ("commands_s", "trades_s", "p50_ns", "p99_ns", "scalar_new",
                    "peak_rss_kib", "clock_ns", "parse_ns", "encode_ns")
            print(group[0]["engine"], {k: round(median(x[k] for x in group), 1)
                                       for k in keys if group[0][k] is not None})


def run(baseline, candidate, folder):
    folder.mkdir(parents=True, exist_ok=False)
    builds = {"baseline": baseline.resolve(), "candidate": candidate.resolve()}
    manifest = {}
    for name, depth, rounds in profiles:
        meta = generate(name, depth, rounds, folder)
        path = folder / (name + ".jsonl")
        for build in builds.values():
            for mode in ("full", "aggregate"):
                report = execute(build / "marketreplay", "compare", "--mode", mode, "--input", path)
                if report["status"] != "match" or int(report["commands"]) != meta["commands"]:
                    raise RuntimeError(f"{name}: {mode} comparison failed")
        manifest[name] = meta
    (folder / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")

    samples = []
    with (folder / "samples.jsonl").open("x") as out:
        for name, meta in manifest.items():
            path = folder / (name + ".jsonl")
            expected = None
            for pair in range(15):
                # Five baseline/baseline pairs, then five AB and five BA pairs.
                labels = ["baseline", "baseline"] if pair < 5 else list(builds)
                if pair % 2 == 0:
                    labels.reverse()
                for label in labels:
                    row = execute(builds[label] / "marketreplay_bench", path)
                    identity = row["receipt_fnv64"], row["trades"]
                    if expected is None:
                        expected = identity
                    if identity != expected or row["rejects"] or row["commands"] != meta["commands"]:
                        raise RuntimeError(f"{name}: inconsistent benchmark output")
                    row.update(workload=name, engine=label, pair=pair,
                               phase="control" if pair < 5 else "paired")
                    out.write(json.dumps(row, separators=(",", ":")) + "\n")
                    samples.append(row)
            if hashlib.sha256(path.read_bytes()).hexdigest() != meta["sha256"]:
                raise RuntimeError(f"{name}: workload changed")
    summarize(samples)


if __name__ == "__main__":
    if len(sys.argv) == 2:
        summarize([json.loads(line) for line in Path(sys.argv[1]).read_text().splitlines()])
    elif len(sys.argv) == 4:
        run(*map(Path, sys.argv[1:]))
    else:
        sys.exit("usage: run.py BASELINE_BUILD CANDIDATE_BUILD NEW_DIRECTORY | samples.jsonl")
