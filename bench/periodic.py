"""Reproduce the same-build holdout and sender/worker delay controls on Linux."""
import json
from pathlib import Path
from statistics import median
import subprocess
import sys


def run(build, cpus, out):
    out.mkdir(parents=True, exist_ok=False)
    path = out / "retry.jsonl"
    subprocess.check_call([build / "marketreplay", "generate", "--scenario", "retry",
                           "--seed", "42", "--rounds", "1000", "--output", path])
    lines = ["# Scheduled load controls", "",
             "One executable, 5,000 commands, 200,000/s, six calibration and six held-out "
             "pairs per case. Columns show candidate medians. Each link opens a paired report.",
             "", "| Case | Commands/s | P99 (µs) | Peak outstanding | Pending at end of schedule "
             "| Verdict | Suspect | Recurring stage, offset + k × period (runs) |",
             "| --- | ---: | ---: | ---: | ---: | --- | --- | --- |"]
    for name, options in [
            ("holdout", []),
            ("sender", ["--sender-us", "12"]),
            ("engine", ["--service-us", "12"]),
            ("sender-periodic", ["--sender-us", "120", "--delay-every", "100"]),
            ("engine-periodic", ["--service-us", "120", "--delay-every", "100"]),
            ("engine-rare", ["--service-us", "50", "--delay-every", "1000"])]:
        folder = out / name
        cmd = [sys.executable, "-B", Path(__file__).with_name("load.py"), "--build", build,
               "--candidate", build, "--pairs", "6", "--cpus", cpus, "--input", path,
               "--dir", folder, "--rate", "200000", "--tail-us", "30", *options]
        result = json.loads(subprocess.check_output(cmd))
        rows = [json.loads(s) for s in (folder / "runs.jsonl").read_text().splitlines()]
        if any(r["meta"]["build"] != "Release" for r in rows):
            raise ValueError("controls require a Release build")
        candidates = [r for r in rows if r["label"] == "B"]
        speed = median(r["commands_s"] for r in candidates)
        peak = median(r["peak_outstanding"] for r in candidates)
        pending = median(r["phases"][0]["pending_at_end"] for r in candidates)
        p99 = pattern = "incomplete"
        if result["verdict"] != "incomplete":
            ns = median(r["latency_ns"]["end_to_end"]["p99"] for r in candidates)
            p99 = f"{ns / 1000:.2f}"
            pattern = ", ".join(f"{p['stage']} {p['offset']} + k × {p['period']} ({p['runs']}/6)"
                                for p in result["tails"]["recurring"]) or "none"
        line = (f"| [{name}]({name}/report.json) | {speed:,.0f} | {p99} | {peak:g} | {pending:g} "
                f"| {result['verdict']} | {result['suspect']} | {pattern} |")
        print(line, flush=True)
        lines.append(line)
    lines += ["", "A recurring stage can be a downstream effect. Check the per-run episode "
              "starts in each runs.jsonl and the associated CSV before assigning a cause."]
    (out / "summary.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: periodic.py RELEASE_BUILD SENDER_CPU,ENGINE_CPU NEW_DIR")
    run(Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3]))
