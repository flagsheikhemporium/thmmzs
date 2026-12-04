# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Verify writer markers and the limits of an unacknowledged protocol 1 command."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli = Path(sys.argv[1]).resolve()
examples = Path(__file__).resolve().parents[1] / "examples"
fifo = examples / "fifo.jsonl"
session = examples / "session.jsonl"


def explain(folder, *options, source=fifo, rc=0):
    original = source.read_bytes()
    p = subprocess.run([cli, "explain-recovery", "--input", source, "--dir", folder, *options],
                       capture_output=True, timeout=12)
    assert p.returncode == rc, (options, p.returncode, p.stderr, p.stdout)
    assert source.read_bytes() == original
    if rc == 2:
        assert not p.stdout
        return
    assert p.stdout == (folder / "report.json").read_bytes()
    report = json.loads(p.stdout)
    assert report["input_sha256"] == hashlib.sha256(original).hexdigest()
    assert (folder / "input.jsonl").read_bytes() == original
    assert (folder / "summary.md").is_file()
    return report


def interrupted(root):
    for stage in ("before-write", "mid-frame", "after-sync", "after-apply", "after-ack",
                  "snapshot-write", "before-rename", "after-rename"):
        folder = root / stage
        options = ["--crash-at", "3", "--stage", stage]
        report = explain(folder, *options)
        legacy = subprocess.check_output([cli, "verify-recovery", "--input", fifo, *options],
                                         timeout=10)
        assert report["verification"] == json.loads(legacy)
        durable = stage not in ("before-write", "mid-frame")
        applied = durable and stage != "after-sync"
        ack = applied and stage != "after-apply"
        assert report["before_crash"] == dict(submitted=True, wal_synced=durable,
                                               applied=applied, ack_received=ack)
        assert report["recovered_before_retry"] is durable
        assert report["command"]["command_id"] == "103"
        assert report["verification"]["duplicate_trades"] == 0
        retry = report["retry"]
        if ack:
            assert retry is None
        else:
            fill = dict(maker="40", taker="20", quantity="4", price="100")
            assert retry["receipt"]["trades"] == [fill]
            assert retry["position_already_recovered"] is durable
            assert retry["receipt"]["replayed"] is durable
            assert retry["new_trades"] == ([] if durable else [fill])
            assert retry["receipt"]["new_trade_count"] == ("0" if durable else "1")
        state = subprocess.check_output([cli, "inspect-recovery", "--dir", folder / "state"])
        assert json.loads(state)["watermark"] == 4

    for stage, new_cancel in (("after-sync", "0"), ("before-write", "6")):
        report = explain(root / ("cancel-" + stage), "--crash-at", "3", "--stage", stage,
                         source=session)
        assert report["retry"]["receipt"]["cancelled"] == "6"
        assert report["retry"]["newly_cancelled"] == new_cancel
    # Missing WAL position 4 repeats command 103 at position 3. Recovery must
    # append a new frame but the business effects are still historical.
    rep = explain(root / "repeated", "--crash-at", "4", "--stage", "mid-frame", source=session)
    assert rep["recovered_before_retry"] is False
    assert rep["retry"]["receipt"]["original_seq"] == "3"
    assert rep["retry"]["receipt"]["replayed"] and rep["retry"]["newly_cancelled"] == "0"
    for at in ("0", "5"):
        explain(root / "invalid", "--crash-at", at, "--stage", "after-sync", rc=2)
        assert not (root / "invalid").exists()
    prior = (root / "after-sync/report.json").read_bytes()
    explain(root / "after-sync", "--crash-at", "1", "--stage", "after-ack", rc=2)
    assert (root / "after-sync/report.json").read_bytes() == prior


def peer(path, phase):
    path.write_text(f"""#!/usr/bin/env python3
import json, sys, time
from pathlib import Path
phase = {phase!r}
with Path(__file__).with_suffix('.log').open('a') as log:
    print("start", file=log, flush=True)
    hello = json.loads(sys.stdin.readline())
    if phase == 'handshake':
        time.sleep(10)
    print(json.dumps(dict(type='ready', protocol='1', format='1', rules='0.2.0',
                          reset=True, durable=False, modes=['trades'])), flush=True)
    for line in sys.stdin:
        row, = json.loads(line)['events']
        seq = row['seq']
        print(seq, file=log, flush=True)
        if seq == '3':
            if phase == 'batch':
                time.sleep(10)
            if phase == 'bad':
                print('{{}}', flush=True)
                break
        item = dict(seq=seq, view=dict(trades=[]))
        print(json.dumps(dict(type='applied', items=[item])), flush=True)
    if phase == 'shutdown':
        time.sleep(10)
""")
    path.chmod(0o700)
    return path


def external(root):
    normal = examples / "acceptance/python_engine.py"
    observed = explain(root / "normal", "--adapter", normal)
    assert observed["status"] == "observed" and observed["applied_replies"] == 4
    assert observed["durability"] == "unknown" and not observed["recovery_verified"]
    limited = explain(root / "limited", "--adapter", peer(root / "limited.py", "ok"), rc=1)
    assert limited["status"] == "incomparable" and limited["phase"] == "handshake"
    assert limited["sent"] == 0 and limited["outstanding"] is None
    for phase, sent, replies in (("handshake", 0, 0), ("batch", 3, 2), ("shutdown", 4, 4),
                                 ("bad", 3, 2)):
        path = peer(root / (phase + ".py"), phase)
        folder = root / phase
        r = explain(folder, "--adapter", path, "--timeout-ms", "500", "--mode", "trades", rc=3)
        assert r["status"] == ("invalid" if phase == "bad" else "timeout")
        assert r["phase"] == ("batch" if phase == "bad" else phase)
        assert r["sent"] == sent and r["applied_replies"] == replies
        assert not r["retried"] and r["durability"] == "unknown"
        assert path.with_suffix(".log").read_text().splitlines() == (
            ["start"] + [str(i + 1) for i in range(sent)])
        if sent > replies:
            assert r["outstanding"]["command"]["seq"] == "3"
            assert not r["outstanding"]["ack_received"]
            assert r["outstanding"]["business_effect"] == r["outstanding"]["applied"] == "unknown"
            assert "**unknown**" in (folder / "summary.md").read_text(encoding="utf-8")
        else:
            assert r["outstanding"] is None
    bad = root / "bad.jsonl"
    bad.write_bytes(fifo.read_bytes() + b"bad suffix\n")
    idle = peer(root / "idle.py", "batch")
    explain(root / "bad-input", "--adapter", idle, source=bad, rc=2)
    explain(root / "mixed", "--adapter", idle, "--stage", "after-sync", rc=2)
    assert not idle.with_suffix(".log").exists()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("recovery checks require assertions")
    with tempfile.TemporaryDirectory() as folder:
        interrupted(Path(folder))
        external(Path(folder))
