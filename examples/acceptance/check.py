#!/usr/bin/env python3
# 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
"""Exercise an installed CLI using only the files shipped with this example."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
fifo = here.parent / "fifo.jsonl"
good, bad = here / "python_engine.py", here / "fifo_bug.py"


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def run(*args, code=0):
    p = subprocess.run([cli, *args], capture_output=True, timeout=30)
    require(p.returncode == code, (args, p.returncode, p.stderr.decode(errors="replace")))
    return p.stdout


def check():
    versions = json.loads(run("--version", "--json"))
    require(versions["adapter_protocol"] == "1" and versions["format"] == "1"
            and versions["rules"] == "0.2.0", versions)
    print("MarketReplay", versions["version"])
    expected = json.loads((here / "expected.json").read_text())
    for mode, fields in expected.items():
        args = ["compare", "--input", fifo, "--batch-size", "4", "--mode", mode, "--adapter"]
        correct = json.loads(run(*args, good))
        require(correct["status"] == "match" and correct["commands"] == "4", correct)
        observed = json.loads(run(*args, bad, code=0 if mode == "aggregate" else 1))
        require(all(observed[k] == v for k, v in fields.items()), observed)
        print(mode, fields)
    for log in (fifo, here.parent / "session.jsonl"):
        args = ["replay", "--input", log]
        require(run(*args, "--adapter", good) == run(*args), f"replay mismatch for {log.name}")

    # Crash after WAL synchronization but before command 3 was acknowledged.
    with tempfile.TemporaryDirectory() as temp:
        target = Path(temp) / "writer"
        r = json.loads(run("verify-recovery", "--input", fifo, "--dir", target,
                           "--crash-at", "3", "--stage", "after-sync"))
        require(r["status"] == "match" and r["acknowledged"] == 2
                and r["recovered"]["watermark"] == 3 and r["duplicate_deliveries"] == 1
                and r["duplicate_trades"] == 0, r)
        final = json.loads(run("inspect-recovery", "--dir", target))
        require(final["watermark"] == 4, final)
        print("after-sync: recovered 3, final 4, duplicate trades 0")
    print("PASS")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: python3 check.py PATH_TO_MARKETREPLAY")
    cli = Path(sys.argv[1]).resolve(strict=True)
    check()
