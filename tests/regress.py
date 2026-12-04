# free signals: https://194-242-56-10.sslip.io/m/gh
"""Linux black-box checks for candidate-first version attribution."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli = Path(sys.argv[1]).resolve()
examples = Path(__file__).resolve().parents[1] / "examples"
candidate = examples / "acceptance/fifo_bug.py"
correct = examples / "acceptance/python_engine.py"
fifo = examples / "fifo.jsonl"


def peer(folder, kind):
    """A fresh process per attempt. A side file lets an old build alternate results."""
    path = folder / ("peer " + kind)
    path.write_text(f"""#!/usr/bin/env python3
import json, sys
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, {str(correct.parent)!r})
from python_engine import Book, serve
from fifo_bug import Requeue
kind = {kind!r}
marker = Path(__file__).with_suffix('.runs')
attempt = int(marker.read_text()) + 1 if marker.exists() else 1
marker.write_text(str(attempt))
if kind in ('limited', 'rules'):
    json.loads(sys.stdin.readline())
    print(json.dumps(dict(type='ready', protocol='1', format='1', reset=True, durable=False,
        modes=['trades'] if kind == 'limited' else ['full'],
        rules='0.2.0' if kind == 'limited' else 'other')), flush=True)
elif kind == 'alternating':
    serve(Book() if attempt % 2 else Requeue())
elif kind == 'other':
    class Other(Book):
        def observe(self, row, mode):
            view = super().observe(row, mode)
            if row['seq'] == '2':
                view['asks'].reverse()
            return view
    serve(Other())
elif kind == 'exit':
    serve(Requeue())
    sys.exit(17)
elif kind == 'same-file':
    serve(Requeue() if attempt <= 3 else Book())
else:
    serve(Requeue())
""")
    path.chmod(0o700)
    return path


def run(folder, name, old, expected, new=candidate, mode="full", source=fifo, rc=1):
    directory = folder / name
    raw = source.read_bytes()
    args = [cli, "regress", "--input", source, "--mode", mode, "--dir", directory,
            "--adapter", new, "--baseline", old, "--repeat", "2", "--recheck", "1",
            "--batch-size", "2"]
    proc = subprocess.run(args, capture_output=True, timeout=15)
    assert proc.returncode == rc, (name, proc.returncode, proc.stderr, proc.stdout)
    assert proc.stdout == (directory / "summary.json").read_bytes()
    summary = json.loads(proc.stdout)
    assert summary["status"] == expected, (name, summary)
    assert expected in (directory / "summary.md").read_text(encoding="utf-8")
    assert summary["input_sha256"] == hashlib.sha256(raw).hexdigest()
    assert (directory / "input.jsonl").read_bytes() == raw == source.read_bytes()
    for key, path in (("candidate", new), ("baseline", old)):
        row = summary[key]
        report = directory / (key + ".json")
        if row is None:
            assert key == "baseline" and not report.exists()
            continue
        data = json.loads(report.read_bytes())
        assert row["status"] == data["summary"]["status"]
        assert data["input"]["sha256"] == summary["input_sha256"]
        if row["status"] != "invalid":
            assert list(data["modes"]) == [mode] and data["modes"][mode]["required"]
            assert data["setup"]["batch_size"] == "2"
            assert row["adapter_sha256"] == hashlib.sha256(path.read_bytes()).hexdigest()
    return summary


def exercise(folder):
    added = run(folder, "new", correct, "candidate_regression")
    assert added["candidate"]["through_seq"] == "3"
    assert added["candidate"]["difference"] == {
        "field": "asks[0].order_id", "expected": "40", "actual": "30"}
    assert added["candidate"]["completed"] == "3"
    assert added["baseline"]["completed"] == "2" and added["baseline"]["through_seq"] == "4"
    fills = run(folder, "fills", correct, "candidate_regression", mode="trades")
    assert fills["candidate"]["through_seq"] == "4"
    assert fills["candidate"]["difference"]["field"] == "trades[0].maker"
    both = run(folder, "both", peer(folder, "existing"), "both_diverge")
    assert both["same_first_report"] is True
    other = run(folder, "different", peer(folder, "other"), "both_diverge")
    assert other["same_first_report"] is False and other["baseline"]["through_seq"] == "2"
    for kind in ("limited", "rules"):
        missing = run(folder, kind, peer(folder, kind), "incomparable")
        assert missing["baseline"]["completed"] == "0"
    unstable = peer(folder, "alternating")
    drift = run(folder, "drift", unstable, "unstable")
    assert drift["baseline"]["difference"] is None
    evidence = json.loads((folder / "drift/baseline.json").read_bytes())
    assert evidence["modes"]["full"]["drift"]["seq"] == "3"
    same = peer(folder, "same-file")
    run(folder, "identity", same, "inconclusive", new=same)
    broken = peer(folder, "exit")
    run(folder, "bad-old", broken, "invalid", rc=3)

    # A candidate that has no verified difference must never start the old peer.
    idle = peer(folder, "idle")
    for name, new, mode, status, rc in [
        ("ok", correct, "full", "candidate_match", 0),
        ("depth", candidate, "aggregate", "candidate_match", 0),
        ("drifts", unstable, "full", "unstable", 1),
        ("bad", broken, "full", "invalid", 3),
        ("unsupported", folder / "peer limited", "full", "incomparable", 1),
    ]:
        assert run(folder, name, idle, status, new, mode, rc=rc)["baseline"] is None
    invalid = folder / "invalid.jsonl"
    invalid.write_bytes(fifo.read_bytes() + b"invalid suffix\n")
    run(folder, "malformed", idle, "invalid", source=invalid, rc=2)
    assert not idle.with_suffix(".runs").exists()
    args = [cli, "regress", "--input", fifo, "--adapter", candidate, "--baseline", correct]
    previous = (folder / "new/summary.json").read_bytes()
    for mode, target in [("full", "new"), ("full,trades", "unused")]:
        assert subprocess.run(args + ["--mode", mode, "--dir", folder / target],
                              capture_output=True, timeout=5).returncode == 2
    assert (folder / "new/summary.json").read_bytes() == previous
    assert not (folder / "unused").exists()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("regression tests require assertions")
    with tempfile.TemporaryDirectory() as tmp:
        exercise(Path(tmp))
