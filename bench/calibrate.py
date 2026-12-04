# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Reproduce the v0.9 experiment from Release builds with level cache OFF and ON."""
import json
from pathlib import Path
import subprocess
import sys

from workloads import generate


def run(base, cached, cpus, out, extended):
    out.mkdir(parents=True, exist_ok=False)
    retry = out / "retry.jsonl"
    subprocess.check_call([base / "marketreplay", "generate", "--scenario", "retry",
                           "--rounds", "1000", "--seed", "42", "--output", retry])
    for workload, depth, rounds in (("cancel", 256, 16), ("sparse", 64, 64)):
        generate(workload, depth, rounds * (8 if extended else 1), out)

    # Retain compact per-run measurements in Git. Full timestamp traces and
    # verbose reports stay in the caller's new directory.
    evidence = {}
    def measure(name, path, rate, *args, candidate=None):
        folder = out / name
        cmd = [sys.executable, "-B", Path(__file__).with_name("load.py"), "--build", base,
               "--cpus", cpus, "--input", path, "--dir", folder, "--rate", str(rate), *args]
        if candidate:
            cmd.extend(["--candidate", candidate, "--pairs", "10" if extended else "6"])
        result = json.loads(subprocess.check_output(cmd))
        manifest = json.loads((folder / "manifest.json").read_text())
        rows = [json.loads(s) for s in (folder / "runs.jsonl").read_text().splitlines()]
        for row in rows:
            if row["meta"]["level_cache"] != (row["label"] == "B" and candidate == cached):
                raise ValueError("build baseline with cache OFF and candidate with cache ON")
            if row["meta"]["build"] != "Release":
                raise ValueError("calibration requires Release builds")
        if not evidence:
            evidence.update(machine=manifest["machine"], baseline=manifest["builds"]["A"],
                            columns=["label", "commands_s", "end_to_end_p99_ns", "service_mean_ns",
                                     "sender_extra_mean_ns", "timed_out", "unfinished"],
                            cases={})
        if candidate == cached:
            evidence["candidate"] = manifest["builds"]["B"]
        del manifest["machine"], manifest["builds"]
        if candidate:
            print(name, result["verdict"], result["suspect"],
                  result.get("metrics", {}).get("throughput"), flush=True)
        else:
            print(name, result["counts"], [p["pending_at_end"] for p in result["phases"]], flush=True)
        evidence["cases"][name] = dict(
            manifest=manifest, report=result,
            rows=[[r["label"], r["commands_s"], r["latency_ns"]["end_to_end"]["p99"],
                   r["latency_ns"]["service"]["mean"], r["sender_extra_ns"]["mean"],
                   r["counts"]["timed_out"], r["counts"]["unfinished"]] for r in rows])

    if not extended:
        measure("holdout", retry, 200000, candidate=base)
        measure("sender", retry, 200000, "--sender-us", "12", candidate=base)
        measure("engine", retry, 200000, "--service-us", "12", candidate=base)
        measure("burst", retry, 50000, "--profile", "burst", "--service-us", "6")
        measure("overload", retry, 200000, "--drain-ms", "0", "--service-us", "12")
    for name in ("cancel", "sparse"):
        measure(name, out / (name + ".jsonl"), 5000000, candidate=cached)
    (out / "evidence.json").write_text(json.dumps(evidence, indent=2) + "\n")


if __name__ == "__main__":
    if len(sys.argv) != 5 and not (len(sys.argv) == 6 and sys.argv[5] == "--extended"):
        sys.exit("usage: calibrate.py BASE_BUILD CACHED_BUILD SENDER_CPU,ENGINE_CPU NEW_DIR [--extended]")
    run(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4]), len(sys.argv) == 6)
