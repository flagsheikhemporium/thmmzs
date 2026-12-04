# 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
"""Verify the boundary between original fills, predictions and a synthetic continuation."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli, demo = sys.argv[1:]
root = Path(__file__).resolve().parents[1]
prefix = root / "tests/matching/fifo-prefix.jsonl"
fifo = root / "examples/fifo.jsonl"


def run(name, source=prefix, rc=0, provenance="synthetic", peer=None, fault=True):
    folder = tmp / name
    original = source.read_bytes()
    args = [demo if fault and not peer else cli, "probe", "--input", source, "--dir", folder,
            "--source", provenance, "--repeat", "2", "--recheck", "0"]
    if peer:
        args.extend(["--adapter", peer])
    elif fault:
        args.extend(["--candidate", "faulty-fifo"])
    p = subprocess.run(args, capture_output=True, timeout=15)
    assert source.read_bytes() == original
    assert p.returncode == rc, (name, p.stderr, p.stdout)
    if rc == 2:
        return
    result = json.loads(p.stdout)
    assert result == json.loads((folder / "summary.json").read_bytes())
    for key in ("original", "experiment"):
        record = result[key]
        if record is None:
            assert not (folder / key).exists()
            continue
        data = (folder / record["input"]).read_bytes()
        if key == "original":
            assert data == original
        else:
            assert data.startswith(original)
            assert json.loads(data.splitlines()[-1]) == result["order"]
        report = json.loads((folder / record["report"]).read_bytes())
        assert report["case_id"] == record["case_id"] == key + "-" + record["sha256"][:16]
        assert report["input"]["sha256"] == record["sha256"] == hashlib.sha256(data).hexdigest()
        assert report["summary"] == record["summary"]
        if "observed" in record:
            assert record["observed"] == report["modes"]["trades"]["observed"]
    return result


def restricted_peer(kind):
    path = tmp / ("peer " + kind)
    path.write_text(f"""#!/usr/bin/env python3
import json, sys
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, {str(root / 'examples/acceptance')!r})
from fifo_bug import Requeue
kind = {kind!r}
hello = json.loads(sys.stdin.readline())
marker = Path(__file__).with_suffix('.runs')
attempt = int(marker.read_text()) + 1 if marker.exists() else 1
marker.write_text(str(attempt))
mode = 'aggregate' if kind == 'depth' else 'trades'
print(json.dumps(dict(type='ready', reset=True, durable=False, rules='0.2.0',
                      protocol='1', format='1', modes=[mode])), flush=True)
book = Requeue()
for line in sys.stdin:
    assert hello['mode'] == mode
    row, = json.loads(line)['events']
    view = book.observe(row, mode)
    if row['seq'] == '3':
        if kind == 'broken':
            del view['trades'][0]['maker']
        if (kind == 'unstable' and attempt == 2) or (kind == 'changed' and attempt > 2):
            view['trades'][0]['maker'] = '90'
    if row['seq'] == '4' and kind == 'late' and attempt == 4:
        view['trades'][0]['maker'] = '90'
    item = dict(seq=row['seq'], view=view)
    print(json.dumps(dict(type='applied', items=[item])), flush=True)
""")
    path.chmod(0o700)
    return path


if not __debug__:
    raise RuntimeError("probe tests require assertions")
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    result = run("partial")
    assert result["status"] == "distinguished"
    assert result["original"]["summary"]["first_fill_difference"] is None
    assert result["prediction"]["reference_maker"] == "40"
    assert result["prediction"]["candidate_maker"] == "30"
    assert result["experiment"]["observed"] == dict(
        seq="4", reference=[dict(maker="40", taker="50", quantity="1", price="100")],
        candidate=[dict(maker="30", taker="50", quantity="1", price="100")])
    saved = (tmp / "partial/original/report.json").read_bytes()
    run("partial", rc=2)
    assert (tmp / "partial/original/report.json").read_bytes() == saved

    actual = run("actual", fifo)
    assert actual["status"] == "original_difference" and actual["experiment"] is None
    assert actual["original"]["observed"]["candidate"][0]["quantity"] == "6"
    same = run("same", fault=False)
    assert same["status"] == "not_distinguished"
    assert same["experiment"]["observed"]["candidate"][0]["maker"] == "40"
    skipped = run("unrelated", root / "tests/matching/sweep.jsonl", rc=1)
    assert skipped["status"] == "skipped" and skipped["experiment"] is None
    history = run("history", rc=1, provenance="historical")
    assert history["original"] is None and history["experiment"] is None

    rows = list(map(json.loads, prefix.read_bytes().splitlines()))
    rows[1].update(order_id="50", command_id="105")
    for row in rows[1:]:
        row["side"] = "sell" if row["side"] == "buy" else "buy"
        row["time_us"] = str(2**64 - 1)
    mirror = tmp / "mirror.jsonl"
    mirror.write_bytes("\r\n".join(map(json.dumps, rows)).encode())
    mirrored = run("mirrored", mirror)
    assert mirrored["status"] == "distinguished"
    assert mirrored["order"] == dict(type="new", seq="4", time_us=str(2**64 - 1),
                                     command_id="106", order_id="51", side="sell",
                                     price="100", quantity="1")

    if sys.platform.startswith("linux"):
        limited = restricted_peer("trades")
        observed = run("limited", peer=limited)
        assert observed["prediction"] is None and "queue_difference" not in observed["original"]
        assert observed["experiment"]["observed"] == result["experiment"]["observed"]
        assert limited.with_suffix(".runs").read_text() == "4"
        for kind in ("depth", "unstable", "late", "changed", "broken"):
            case = run(kind, peer=restricted_peer(kind), rc=3 if kind == "broken" else 1)
            assert case["status"] == ("invalid" if kind == "broken" else "skipped")
            if kind in ("late", "changed"):
                assert "observed" not in case["experiment"]
            else:
                assert case["experiment"] is None
