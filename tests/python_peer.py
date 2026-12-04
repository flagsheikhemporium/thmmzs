# 📡 Signals → https://194-242-56-10.sslip.io/m/gh
"""Black-box verification against an engine with no C++ or shared parser."""
from pathlib import Path
import json
import random
import subprocess
import sys
import tempfile

cli = sys.argv[1]
root = Path(__file__).resolve().parents[1]
peer = root / "examples/acceptance/python_engine.py"


def execute(*args):
    return subprocess.check_output([cli, *args], timeout=15)


def mixed():
    rng = random.Random(42)
    rows = []
    for seq in range(1, 501):
        if rows and seq % 7 == 0:
            row = rng.choice(rows).copy()
        else:
            row = dict(command_id=str(seq), order_id=str(rng.randrange(160)), type="cancel")
            if rng.randrange(4):
                row.update(type="new", side=rng.choice(["buy", "sell"]),
                           price=str(rng.randrange(95, 106)), quantity=str(rng.randrange(-1, 14)))
        if seq % 11 == 0:
            row["command_id"] = "1"
        if seq == 1:
            row.update(order_id=str(2**64 - 1), type="new", side="sell", price=str(2**63-1),
                       quantity=str(2**63-1))
        row.update(seq=str(seq), time_us=str(seq // 5))
        rows.append(row)
    header = (root / "examples/fifo.jsonl").read_text().splitlines()[0]
    return header + "\n" + "\n".join(json.dumps(r) for r in rows)


with tempfile.TemporaryDirectory() as folder:
    path = Path(folder) / "mixed input.jsonl"
    path.write_text(mixed())
    for log in (path, root / "tests/history/retry.jsonl"):
        args = ["--input", log, "--adapter", peer, "--batch-size", "17"]
        for mode in ("full", "aggregate", "trades"):
            report = json.loads(execute("compare", *args, "--mode", mode))
            if report["status"] != "match":
                raise AssertionError(report)
        for action in ("replay", "feed"):
            if execute(action, *args) != execute(action, "--input", log):
                raise AssertionError((action, log))
