"""Black-box recovery tests. Every verify invocation kills a real writer."""
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

cli, case = sys.argv[1:]
examples = Path(__file__).resolve().parents[1] / "examples"


def run(*args, error=None):
    p = subprocess.run([cli, *args], capture_output=True, text=True, timeout=20)
    if error is not None:
        if p.returncode != 1 or p.stdout or error not in p.stderr:
            raise AssertionError((args, p.returncode, p.stderr, p.stdout))
        return
    if p.returncode or p.stderr:
        raise AssertionError((args, p.returncode, p.stderr))
    return json.loads(p.stdout)


def verify(stage, at=3, source=examples / "fifo.jsonl", *extra):
    result = run("verify-recovery", "--input", source, "--stage", stage,
                 "--crash-at", str(at), *extra)
    prefix = result["recovered"]
    early = stage in ("before-write", "mid-frame")
    retry = early or stage in ("after-sync", "after-apply")
    assert result["status"] == "match" and result["stage"] == stage
    assert result["acknowledged"] == at - retry
    assert prefix["watermark"] == at - early
    assert (prefix["tail_bytes"] > 0) == (stage == "mid-frame")
    assert prefix["snapshot_seq"] == (at if stage == "after-rename" else at // 2)
    assert result["duplicate_deliveries"] == int(retry and not early)
    assert result["retried"] == retry and not result["duplicate_trades"]
    return result


def inspect(folder, error=None):
    return run("inspect-recovery", "--dir", folder, error=error)


def corruption(root):
    target = root / "run"
    log = root / "source.jsonl"
    log.write_bytes((examples / "fifo.jsonl").read_bytes())
    verify("after-rename", 4, log, "--dir", target)
    log.unlink()  # Inspection must need only the journal directory.
    assert inspect(target)["snapshot_seq"] == 4
    wal = target / "journal.wal"
    data = wal.read_bytes()
    wal.write_bytes(data[:-1])
    inspect(target, "snapshot ahead")
    wal.write_bytes(data)
    (target / "snapshot.1").write_bytes(b"broken")
    fallback = inspect(target)
    assert fallback["snapshot_seq"] == 2 and fallback["wal_replayed"] == 2
    assert fallback["rejected_snapshots"] == 1
    (target / "snapshot.0").write_bytes(b"broken")
    assert inspect(target)["snapshot_seq"] == 0
    offsets = [0]
    while offsets[-1] < len(data):
        start = offsets[-1]
        length, seq = struct.unpack_from("<IQ", data, start + 4)
        assert seq == len(offsets) - 1
        offsets.append(start + 24 + length)
    assert len(offsets) == 6 and offsets[-1] == len(data)
    for position, reason in [(3, "version"), (offsets[2] + 4, "header checksum"),
                             (offsets[2] + 25, "payload checksum"), (-1, "payload checksum")]:
        bad = bytearray(data)
        bad[position] ^= 1
        wal.write_bytes(bad)
        inspect(target, reason)
        assert wal.read_bytes() == bad
    wal.write_bytes(data[:offsets[2]] + data[offsets[3]:])
    inspect(target, "nonconsecutive")
    for size in (1, 12, 24, len(data) - offsets[-2] - 1):
        partial = data[:offsets[-2] + size]
        wal.write_bytes(partial)
        state = inspect(target)
        assert state["watermark"] == 3 and state["tail_bytes"] == size
        assert wal.read_bytes() == partial


def identities(root):
    log = root / "ids.jsonl"
    rows = [json.loads(line) for line in (examples / "session.jsonl").read_text().splitlines()]
    rows += [dict(rows[1], seq="6", command_id="102", time_us="3000"),
             dict(rows[2], seq="7", command_id="102", time_us="3000"),
             dict(rows[1], seq="8", command_id="105", quantity="-1", time_us="3000"),
             dict(rows[1], seq="9", command_id="106", order_id=str(2**64 - 1),
                  quantity=str(2**63 - 1), time_us="3000")]
    log.write_text("".join(json.dumps(row) + "\n" for row in rows))
    for at in range(1, 10):
        r = verify("after-sync", at, log)
        assert r["trades"] == 1 and r["final_watermark"] == 9
    r = verify("after-rename", 9, log)
    assert r["recovered"]["closed_orders"] == 2
    assert r["recovered"]["asks"][0]["order_id"] == str(2**64 - 1)


if not __debug__:
    raise RuntimeError("recovery tests require Python assertions")
with tempfile.TemporaryDirectory() as tmp:
    if case == "corruption":
        corruption(Path(tmp))
    elif case == "identities":
        identities(Path(tmp))
    else:
        r = verify(case)
        assert r["trades"] == 2 and r["final_watermark"] == 4
        assert [o["order_id"] for o in r["recovered"]["asks"]] == ["40", "30"]
        assert r["recovered"]["asks"][0]["quantity"] == (
            "10" if case in ("before-write", "mid-frame") else "6")
        verify(case, 1)
        assert verify(case, 3, examples / "session.jsonl")["trades"] == 1
