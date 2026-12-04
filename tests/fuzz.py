# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Exercise reproducible inputs, visible properties and reduction gates."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, demo = map(lambda p: Path(p).resolve(), sys.argv[1:])
examples = Path(__file__).resolve().parents[1] / "examples/acceptance"


def run(folder, *flags, tool=cli, rc=0):
    proc = subprocess.run([tool, "fuzz", "--dir", folder, *flags],
                          capture_output=True, timeout=60)
    assert proc.returncode == rc, (flags, proc.returncode, proc.stderr, proc.stdout[-600:])
    if rc == 2:
        return
    assert proc.stdout == (folder / "summary.json").read_bytes()
    summary = json.loads(proc.stdout)
    for entry in summary["cases"]:
        raw = (folder / entry["input"]).read_bytes()
        assert entry["sha256"] == hashlib.sha256(raw).hexdigest()
        header, *events = map(json.loads, raw.splitlines())
        assert header["scenario"] == "fuzz-v1-" + summary["profile"]
        assert header["seed"] == entry["seed"]
        assert 6 <= len(events) <= summary["max_events"]
        assert all(e["seq"] == str(i) for i, e in enumerate(events, 1))
    return summary


def portable(root):
    good = run(root / "retry", "--profile", "retry", "--scenarios", "18")
    assert good["status"] == "match" and good["scenarios"] == 18
    assert all(row["violation"] is None for row in good["cases"])
    # Pin a whole log including order IDs, same-time commands and a duplicate.
    assert good["cases"][0]["sha256"] == (
        "88e8ffbf03ac511133e125a21c54e1353d6e970232afe169505685891e76daae")
    one = run(root / "one", "--seed", "43", "--profile", "retry", "--scenarios", "1")
    assert one["cases"][0]["sha256"] == good["cases"][1]["sha256"]
    assert (root / "one/case-1.jsonl").read_bytes() == (root / "retry/case-2.jsonl").read_bytes()
    cancel = list(map(json.loads, (root / "one/case-1.jsonl").read_bytes().splitlines()))
    assert cancel[4]["type"] == "cancel" and cancel[4]["command_id"] == cancel[5]["command_id"]
    end = run(root / "wrap", "--seed", str(2**64 - 1), "--scenarios", "2", "--max-events", "6")
    assert end["cases"][1]["seed"] == "0" and end["events_checked"] == 12
    for mode, prop, pos in [("full", "queue_order_or_quantity", "3"),
                            ("trades", "price_time_priority", "4")]:
        result = run(root / mode, "--candidate", "faulty-fifo", "--shrink",
                     "--mode", mode, tool=demo, rc=1)
        assert result["scenarios"] == 1 and result["status"] == "divergence"
        violation = result["cases"][0]["violation"]
        assert violation["seq"] == pos and violation["property"] == prop
        assert ("resting_queue" in result["unobserved"]) == (mode == "trades")
        assert result["reduction"]["status"] == "reproduced"
        assert result["reduction"]["signature"]["original_seq"] == int(pos)
    for extra in [("--mode", "aggregate"), ("--scenarios", "0"), ("--max-events", "5"),
                  ("--profile", "unknown"), ("--shrink", "--shrink")]:
        run(root / "unused", *extra, rc=2)
        assert not (root / "unused").exists()
    previous = (root / "retry/summary.json").read_bytes()
    run(root / "retry", rc=2)
    assert previous == (root / "retry/summary.json").read_bytes()


def external(root):
    result = run(root / "python", "--adapter", examples / "python_engine.py",
                 "--profile", "retry", "--scenarios", "3")
    assert result["status"] == "match"
    reduced = run(root / "external", "--adapter", examples / "fifo_bug.py",
                  "--shrink", "--mode", "trades", "--max-events", "6", rc=1)
    assert reduced["reduction"]["original_seq"] == [1, 2, 3, 4]
    for kind in ("unstable", "changed"):
        path = root / (kind + ".py")
        path.write_text(f"""#!/usr/bin/env python3
import sys
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, {str(examples)!r})
from python_engine import Book, serve
from fifo_bug import Requeue
p = Path(__file__).with_suffix(".count")
n = int(p.read_text()) + 1 if p.exists() else 1
p.write_text(str(n))
fault = n % 2 if {kind!r} == 'unstable' else n <= 13
serve(Requeue() if fault else Book())
""")
        path.chmod(0o700)
        summary = run(root / kind, "--adapter", path, "--shrink", rc=1)
        assert summary["status"] == "unstable" and not (root / kind / "reduced").exists()
        assert (summary["reduction"] is None) == (kind == "unstable")


if not __debug__:
    raise RuntimeError("fuzz checks require assertions")
with tempfile.TemporaryDirectory() as folder:
    portable(Path(folder))
    if sys.platform.startswith("linux"):
        external(Path(folder))
