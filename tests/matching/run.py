# 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
"""Run the six hand-checked cases on Linux. Never generate the oracle from a peer."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FAULT = ROOT / "examples/acceptance/fifo_bug.py"
REVISION = "891f39d0cfe78f8202535da75af9a6b4480eeeaa"
CASES = ("examples/fifo.jsonl", "tests/matching/exhaust-head.jsonl",
         "tests/matching/price-priority.jsonl", "tests/matching/sweep.jsonl",
         "tests/matching/cancel-remainder.jsonl", "tests/matching/mirror.jsonl")


def check(actual, expected, label):
    if actual != expected:
        raise ValueError(f"{label}: expected {expected!r}, got {actual!r}")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def trade_digest(rows):
    # Same canonical JSONL as explain. Include empty effects and preserve array order.
    result = hashlib.sha256()
    for trades in rows:
        view = json.dumps({"trades": trades}, sort_keys=True, separators=(",", ":"))
        result.update((view + "\n").encode())
    return result.hexdigest()


def check_trace(path, inputs, answers):
    """Cross-check raw on_fill arguments independently of the adapter's mapping."""
    lines = [json.loads(line) for line in path.read_bytes().splitlines()]
    check(len(lines), 3 * len(inputs), "trace length including reset headers")
    for attempt in range(3):
        start = attempt * len(inputs)
        check(lines[start], {"header": inputs[0], "liquibook": REVISION}, "reset header")
        for i, row in enumerate(answers, 1):
            entry = lines[start + i]
            where = f"attempt {attempt + 1}, seq {i}"
            check(entry["event"], inputs[i], where + " input")
            ack = "on_cancel" if inputs[i]["type"] == "cancel" else "on_accept"
            check(entry["ack"], ack, where + " acknowledgement")
            callbacks = [dict(order=t["taker"], matched_order=t["maker"],
                              fill_price=t["price"], fill_qty=t["quantity"])
                         for t in row["trades"]]
            check(entry["on_fill"], callbacks, where + " callbacks")


def check_mode(report, name, status, through):
    mode = report["modes"][name]
    check(mode["status"], status, name)
    check(mode["through_seq"], through, name + " endpoint")
    count = {"match": 3, "divergence": 13, "incomparable": 0}[status]
    check(report["repetitions"]["completed"][name], str(count), name + " completed")
    runs = [r for r in report["evidence"]["runs"] if r["mode"] == name]
    check(len(runs), count, name + " observed runs")
    for i, run in enumerate(runs, 1):
        check(run["attempt"], str(i), name + " attempt")
        check(run["through_seq"], through, name + " run endpoint")
        check(run["exit_code"], int(status == "divergence"), name + " comparison exit")
    return runs


def verify(report, suite, case, inputs, answers, stderr):
    summary = report["summary"]
    modes = report["modes"]
    end = str(len(answers))
    check(report["input"]["commands"], end, "command count")
    check(len(inputs), len(answers) + 1, "input length")
    for i, row in enumerate(answers, 1):
        check((row["seq"], inputs[i]["seq"]), (str(i), str(i)), "oracle alignment")
    if suite == "required-full":
        check(report["setup"]["capabilities"], ["trades"], "advertised coverage")
        check(modes["full"]["required"], True, "required queue check")
        check_mode(report, "full", "incomparable", None)
        check(report["evidence"]["runs"], [], "no orders before capability check")
        check(summary["status"], "incomparable", "missing required view")
        check(summary["first_difference"], None, "no invented mismatch")
        check(summary["first_fill_difference"], None, "no invented fill")
        check(summary["reduction_allowed"], False, "incomparable results cannot be reduced")
        return 1

    check(modes["trades"]["required"], True, "required trades")
    expected = [row["trades"] for row in answers]
    queue_bad = suite == "teaching" and case in ("fifo", "mirror", "cancel-remainder")
    fill_bad = suite == "teaching" and case in ("fifo", "mirror")
    if suite == "liquibook":
        check(report["setup"]["capabilities"], ["trades"], "advertised coverage")
        check_trace(stderr, inputs, answers)
        for mode in ("full", "aggregate"):
            check(modes[mode]["required"], False, mode + " optional")
            check_mode(report, mode, "incomparable", None)
    else:
        check_mode(report, "aggregate", "match", end)
        check_mode(report, "full", "divergence" if queue_bad else "match", "3" if queue_bad else end)
        if queue_bad:
            side = "bids" if case == "mirror" else "asks"
            check(modes["full"]["difference"],
                  dict(field=f"{side}[0].order_id", expected="40", actual="30"), "queue fault")
        if fill_bad:
            # Prediction for the injected fault only. Never edit the oracle or an observed row.
            observed = modes["trades"]
            check(observed["reference_trade"], answers[3]["trades"][0], "reference fill")
            wrong = dict(maker="30", taker="10", price="100", quantity="6")
            check(observed["candidate_trade"], wrong, "injected maker change")
            check(observed["difference"], dict(field="trades[0].maker", expected="40", actual="30"),
                  "first trade field")
            expected = expected[:3] + [[wrong]]

    runs = check_mode(report, "trades", "divergence" if fill_bad else "match",
                      "4" if fill_bad else end)
    fingerprint = trade_digest(expected)
    for run in runs:
        check(run["views_sha256"], fingerprint, "ordered trade views")
    check(summary["status"], "divergence" if queue_bad else "match", "overall result")
    check(summary["first_difference"], dict(mode="full", seq="3") if queue_bad else None,
          "first visible difference")
    check(summary["first_fill_difference"], dict(mode="trades", seq="4") if fill_bad else None,
          "first affected fill")
    return int(queue_bad)


def run_case(cli, peer, suite, source, answers, output):
    case = Path(source).stem
    folder = output / suite / case
    folder.mkdir(parents=True)
    required = "full" if suite == "required-full" else "trades"
    args = [cli, "explain", "--adapter", peer, "--input", source, "--batch-size", "1",
            "--required", required, "--repeat", "3", "--recheck", "10"]
    if suite == "required-full":
        args.extend(["--optional", "none"])
    env = dict(os.environ, MARKETREPLAY_LIQUIBOOK_TRACE="1" if suite == "liquibook" else "0")
    stdout = folder / "report.json"
    stderr = folder / ("callbacks.jsonl" if suite == "liquibook" else "stderr.log")
    result = dict(suite=suite, case=case, input=source, report=stdout.relative_to(output).as_posix(),
                  stderr=stderr.relative_to(output).as_posix(), passed=False)
    # Save the original streams even when validation fails or a process times out.
    try:
        with stdout.open("wb") as out, stderr.open("wb") as err:
            p = subprocess.run(args, cwd=ROOT, env=env, stdout=out, stderr=err, timeout=60)
        result["exit_code"] = p.returncode
        report = json.loads(stdout.read_bytes())
        result["status"] = report["summary"]["status"]
        result["first_difference"] = report["summary"]["first_difference"]
        result["first_fill_difference"] = report["summary"]["first_fill_difference"]
        result["modes"] = {name: mode["status"] for name, mode in report["modes"].items()}
        data = (ROOT / source).read_bytes()
        check(report["input"]["sha256"], hashlib.sha256(data).hexdigest(), "input digest")
        check(report["setup"]["adapter_sha256"], digest(peer), "peer digest")
        inputs = [json.loads(line) for line in data.splitlines()]
        expected_exit = verify(report, suite, case, inputs, answers, stderr)
        check(p.returncode, expected_exit, "explain exit")
        result["passed"] = True
    except (OSError, subprocess.TimeoutExpired, ValueError, LookupError, TypeError) as error:
        result["error"] = str(error)
    return result


def write_index(output, results):
    """Show the observed verdict and the test outcome separately."""
    table = {(row["suite"], row["case"]): row for row in results}

    def cell(suite, case):
        row = table.get((suite, case))
        if row is None:
            return "Not run"
        label = row.get("status", "no report") if row["passed"] else "FAILED"
        for key in ("first_difference", "first_fill_difference"):
            point = row.get(key)
            if point:
                label += f" · {point['mode']} #{point['seq']}"
        link = f"[{label}]({row['report']})"
        if suite == "liquibook":
            link += f" · [callbacks]({row['stderr']})"
        return link

    lines = ["# Matching checks", "",
             "Each link opens the original report. FAILED means the check missed its expectation.",
             "", "| Case | Liquibook · trades only | Python · injected FIFO fault |",
             "| --- | --- | --- |"]
    for source in CASES:
        case = Path(source).stem
        lines.append(f"| {case} | {cell('liquibook', case)} | {cell('teaching', case)} |")
    if ("required-full", "fifo") in table:
        lines.extend(["", "Require full queues from the trades-only peer · " +
                      cell("required-full", "fifo")])
    if ("teaching", "fifo") in table:
        lines.extend(["", "Only fifo_bug.py changes priority after a partial fill. "
                      "A queue difference need not change a later trade."])
    lines.extend(["", "[Check results and file paths](summary.json)", ""])
    (output / "summary.md").write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--liquibook", type=Path, help="unmodified Liquibook peer executable")
    parser.add_argument("--suite", choices=("all", "liquibook", "teaching"), default="all")
    parser.add_argument("--output", type=Path, required=True, help="new evidence directory")
    args = parser.parse_args()
    if args.suite != "teaching" and not args.liquibook:
        parser.error("--liquibook is required for the real-engine checks")
    cases = []
    if args.suite != "teaching":
        cases.extend([("liquibook", args.liquibook.resolve(), CASES),
                      ("required-full", args.liquibook.resolve(), CASES[:1])])
    if args.suite != "liquibook":
        cases.append(("teaching", FAULT, CASES))
    oracle = HERE / "expected.json"
    answers = json.loads(oracle.read_bytes())
    output = args.output.resolve()
    try:
        output.mkdir(parents=True)
    except OSError as error:
        parser.error(str(error))
    results = []
    summary = dict(oracle_sha256=digest(oracle), runner_sha256=digest(Path(__file__)), results=results)
    if args.suite != "teaching":
        summary["liquibook"] = dict(expected_revision=REVISION)
    if args.suite != "liquibook":
        summary["teaching"] = dict(injection="fifo_bug.py: Requeue.partial_fill resets priority",
                                   dependency_sha256=digest(FAULT.with_name("python_engine.py")))
    for suite, peer, sources in cases:
        for source in sources:
            row = run_case(args.cli.resolve(), peer, suite, source, answers[source], output)
            results.append(row)
            print(suite, row["case"], row.get("status", "no report"),
                  "OK" if row["passed"] else "FAILED: " + row["error"], flush=True)
    summary["passed"] = all(r["passed"] for r in results)
    (output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    write_index(output, results)
    return 0 if summary["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
