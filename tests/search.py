# 📡 Signals → https://194-242-56-10.sslip.io/m/gh
"""Exercise exported repros with no access to their original input."""
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

cli, demo, case = sys.argv[1:]
examples = Path(__file__).resolve().parents[1] / "examples"
fifo = examples / "fifo.jsonl"
session = examples / "session.jsonl"


def run(*args, rc=0, cwd=None):
    proc = subprocess.run(args, capture_output=True, text=True, cwd=cwd, timeout=60)
    if proc.returncode != rc:
        raise AssertionError((args, proc.returncode, proc.stdout, proc.stderr))
    if rc == 2:
        assert not proc.stdout and proc.stderr
        return
    return json.loads(proc.stdout) if proc.stdout else proc.stderr


def shrink(path, folder, *flags):
    summary = run(demo, "shrink", "--input", path, "--dir", folder, *flags)
    assert summary == json.loads((folder / "manifest.json").read_text())
    assert sorted(p.name for p in folder.iterdir()) == [
        "README.md", "input.jsonl", "manifest.json", "result.json"]
    assert str(path) not in (folder / "manifest.json").read_text()
    return summary


def noisy(root):
    log = root / "long.jsonl"
    log.write_bytes(subprocess.check_output([sys.executable, examples / "noisy_fifo.py"]))
    for mode, size in [("full", 3), ("trades", 4)]:
        manifest = shrink(log, root / mode, "--candidate", "faulty-fifo", "--mode", mode)
        assert manifest["original_count"] == 1004
        assert manifest["original_seq"] == [201, 402, 603, 804][:size]
        assert manifest["reduced_count"] == size
        assert manifest["minimality"] == "one_minimal"
        assert manifest["signature"]["trigger"]["outcome"] == "accepted"
    log.unlink()
    for mode in ("full", "trades"):
        folder = (root / mode).rename(root / (mode + "-moved"))
        args = shlex.split(json.loads((folder / "manifest.json").read_text())["replay"])
        assert args[0] == "marketreplay_demo"
        replay = run(demo, *args[1:], rc=1, cwd=folder)
        assert replay == json.loads((folder / "result.json").read_text())
        # Independently challenge the minimality claim by removing every row.
        header, *rows = map(json.loads, (folder / "input.jsonl").read_text().splitlines())
        for index in range(len(rows)):
            trial = rows[:index] + rows[index + 1:]
            data = [header] + [dict(r, seq=str(i)) for i, r in enumerate(trial, 1)]
            (folder / "input.jsonl").write_text("".join(json.dumps(r) + "\n" for r in data))
            assert run(demo, *args[1:], cwd=folder)["status"] == "match"


def budgets(root):
    for limit in ("--budget-ms", "--max-runs"):
        r = shrink(fifo, root / limit, "--candidate", "faulty-fifo", limit, "0")
        assert r["attempts"] == 0 and r["minimality"] == "best_found" and r["budget_exhausted"]
        assert r["original_seq"] == [1, 2, 3, 4]
    r = shrink(fifo, root / "limited", "--candidate", "faulty-fifo", "--max-runs", "1")
    assert r["reduced_count"] == 3 and r["attempts"] == 1 and r["minimality"] == "best_found"
    args = ["shrink", "--input", fifo, "--dir", root / "absent"]
    assert run(cli, *args, rc=1)["status"] == "no_failure"
    assert run(demo, *args, "--candidate", "faulty-fifo", "--mode", "aggregate", rc=1)["status"] == "no_failure"
    assert not (root / "absent").exists()
    run(cli, *args, "--candidate", "faulty-fifo", rc=2)
    run(cli, *args, "--dir", root, rc=2)


def matrix(root):
    args = ["matrix", "--input", fifo, "--at", "1,3", "--stages", "mid-frame,after-sync",
            "--repeat", "2", "--seed", "17"]
    report = run(cli, *args)
    assert report["seed"] == "17" and report["failures"] == 0 and len(report["cases"]) == 4
    assert report == run(cli, *args)
    for point in report["cases"]:
        assert len(point["runs"]) == 2 and point["failure_rate"] == 0
        assert all(r["exit_code"] == 0 and r["status"] == "match" for r in point["runs"])
    run(cli, *args, "--fault", "truncate", rc=2)
    run(cli, "matrix", "--input", fifo, "--at", "5", rc=2)
    run(cli, "matrix", "--input", fifo, "--stages", "unknown", rc=2)
    r = run(demo, "matrix", "--input", fifo, "--at", "3", "--stages", "after-sync",
            "--fault", "stall", "--timeout-ms", "100", rc=1)
    assert r["timeouts"] == 1 and r["cases"][0]["runs"][0]["status"] == "timeout"


def recovery(root):
    args = ["--stage", "after-sync", "--fault", "truncate"]
    r = run(demo, "matrix", "--input", fifo, "--at", "3", "--stages", "after-sync",
            "--repeat", "2", "--fault", "truncate", rc=1)
    assert r["cases"][0]["failure_counts"] == {"recovered watermark mismatch": 2}
    assert r["cases"][0]["failure_rate"] == 1 and r["failures"] == 2
    folder = root / "pack"
    manifest = shrink(fifo, folder, "--crash-at", "3", *args)
    assert manifest["original_seq"] == [1, 3] and manifest["trigger_seq"] == 2
    assert manifest["signature"]["stage"] == "after-sync"
    report = json.loads((folder / "result.json").read_text())
    assert report["expected"] == "2" and report["actual"] == "1"
    replay = shlex.split(manifest["replay"])
    assert report["check"] in run(demo, *replay[1:], cwd=folder, rc=1)
    assert run(cli, "shrink", "--input", fifo, "--dir", root / "clean",
               "--stage", "after-sync", "--crash-at", "3", rc=1)["status"] == "no_failure"


def identity(root):
    # The fourth delivery retries an earlier cancel. Losing either its
    # original command or the order creation must invalidate a reduction.
    r = shrink(session, root / "retry", "--stage", "after-sync", "--crash-at", "4",
               "--fault", "truncate")
    assert r["original_seq"] == [1, 3, 4] and r["signature"]["trigger"]["replayed"]
    r = shrink(session, root / "index", "--candidate", "faulty-index")
    assert r["original_seq"] == [1, 3]
    assert r["signature"]["difference"]["field"] == "active_ids[0]"


if not __debug__:
    raise RuntimeError("search tests require Python assertions")
with tempfile.TemporaryDirectory() as directory:
    globals()[case](Path(directory))
