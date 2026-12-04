"""Black-box tests for the Linux external reducer, including misleading candidates."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

cli = Path(sys.argv[1]).resolve()
examples = Path(__file__).resolve().parents[1] / "examples"
fifo = examples / "fifo.jsonl"
teaching = examples / "acceptance/fifo_bug.py"


def reduce(source, folder, peer, *options, mode="trades", rc=0):
    args = [cli, "shrink", "--input", source, "--dir", folder, "--adapter", peer,
            "--mode", mode, *options]
    proc = subprocess.run(args, capture_output=True, timeout=45)
    assert proc.returncode == rc, (args, proc.returncode, proc.stderr, proc.stdout)
    if rc:
        assert not folder.exists()
        return json.loads(proc.stdout) if rc == 1 else proc.stderr
    result = json.loads(proc.stdout)
    assert result == json.loads((folder / "manifest.json").read_bytes())
    assert result["adapter"]["sha256"] == hashlib.sha256(peer.read_bytes()).hexdigest()
    assert str(peer) not in json.dumps(result)
    assert result["candidate_version"] is None
    return result


def independent(root):
    source = root / "long.jsonl"
    source.write_bytes(subprocess.check_output([sys.executable, examples / "noisy_fifo.py"]))
    original = list(map(json.loads, source.read_bytes().splitlines()))
    for mode in ("trades", "full"):
        case = root / mode
        manifest = reduce(source, case, teaching, "--batch-size", "8", mode=mode)
        signature = manifest["signature"]
        assert manifest["minimality"] == "one_minimal"
        assert manifest["original_count"] == 1004
        assert manifest["reduced_count"] < 10
        assert signature["original_seq"] == (804 if mode == "trades" else 603)
        if mode == "trades":
            assert signature["candidate_trades"] == [
                dict(maker="30", taker="10", price="100", quantity="6")]
        kept = manifest["original_seq"]
        rows = list(map(json.loads, (case / "input.jsonl").read_bytes().splitlines()))
        assert rows == [original[0]] + [dict(original[n], seq=str(i))
                                        for i, n in enumerate(kept, 1)]
        assert kept[manifest["trigger_seq"] - 1] == signature["original_seq"]
    source.unlink()
    for mode in ("trades", "full"):
        folder = (root / mode).rename(root / (mode + " moved"))
        p = subprocess.run([cli, "compare", "--mode", mode, "--adapter", teaching,
                            "--input", "input.jsonl", "--batch-size", "8"],
                           cwd=folder, capture_output=True, timeout=10)
        assert p.returncode == 1 and json.loads(p.stdout) == json.loads((folder / "result.json").read_bytes())
        # For this fixture every single deletion must make the mismatch disappear.
        header, *rows = map(json.loads, (folder / "input.jsonl").read_bytes().splitlines())
        for i in range(len(rows)):
            subset = rows[:i] + rows[i + 1:]
            trial = [header] + [dict(row, seq=str(j)) for j, row in enumerate(subset, 1)]
            path = root / "single.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in trial))
            subprocess.run([cli, "compare", "--adapter", teaching, "--mode", mode,
                            "--input", path, "--batch-size", "8"],
                           check=True, capture_output=True, timeout=10)
    assert reduce(fifo, root / "depth", teaching, mode="aggregate", rc=1)["status"] == "no_failure"
    reduce(fifo, root / "bad", teaching, "--candidate", "indexed", rc=2)
    reduce(fifo, root / "bad", teaching, "--batch-size", "65", rc=2)
    reduce(fifo, root / "bad", teaching, "--stage", "after-sync", "--crash-at", "2", rc=2)


def peer_for(root, fault):
    peer = root / ("peer " + fault)
    peer.write_text(f"""#!/usr/bin/env python3
import json, sys, time
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, {str(teaching.parent)!r})
from fifo_bug import Requeue, serve
fault = {fault!r}
marker = Path(__file__).with_suffix('.count')
attempt = int(marker.read_text()) + 1 if marker.exists() else 1
marker.write_text(str(attempt))

class TestBook(Requeue):
    def observe(self, row, mode):
        view = super().observe(row, mode)
        if fault == 'subset' and attempt == 15 and row['command_id'] == '103':
            view['asks'][0]['quantity'] = '7'
        if fault == 'retry' and row['command_id'] == '103' and row['seq'] != '1':
            if getattr(self, 'seen', False):
                view['trades'] = [dict(maker='1', taker='2', price='100', quantity='1')]
            self.seen = True
        if row['command_id'] == '104' and view['trades']:
            trade = view['trades'][0]
            # Keep the first differing maker identical while changing a later field.
            if fault == 'other-fill' and '999' not in self.open:
                trade['quantity'] = '5'
            if fault == 'unstable' and attempt % 2 == 0:
                trade['price'] = '101'
            if fault == 'late' and attempt == 14:
                trade['quantity'] = '5'
        return view

if attempt == 14 and fault == 'timeout':
    time.sleep(5)
if attempt == 14 and fault == 'broken':
    print('not json', flush=True)
    sys.exit(0)
if attempt == 14 and fault == 'capability':
    sys.stdin.buffer.readline()
    print(json.dumps(dict(type='ready', protocol='1', format='1', rules='0.2.0',
                          modes=['full'], reset=True, durable=False)), flush=True)
    sys.exit(0)
serve(TestBook())
if fault == 'bad-exit':
    sys.exit(7)
""")
    peer.chmod(0o700)
    return peer


def controls(root):
    header, *core = map(json.loads, fifo.read_bytes().splitlines())
    noise = dict(core[0], order_id="999", command_id="999", price="200")
    source = root / "noise.jsonl"
    rows = [header, noise] + [dict(row, seq=str(i)) for i, row in enumerate(core, 2)]
    source.write_text("".join(json.dumps(row) + "\n" for row in rows))
    r = reduce(source, root / "other", peer_for(root, "other-fill"))
    assert r["original_seq"] == [1, 2, 3, 4, 5]
    assert r["signature"]["candidate_trades"][0]["quantity"] == "6"
    r = reduce(examples / "session.jsonl", root / "retry", peer_for(root, "retry"))
    assert r["original_seq"] == [1, 3, 4] and r["signature"]["trigger"]["replayed"]
    for fault, key in (("broken", "invalid_trials"), ("timeout", "timeouts"),
                       ("capability", "invalid_trials"), ("subset", "unstable_trials")):
        peer = peer_for(root, fault)
        limit = "2" if fault == "subset" else "1"
        r = reduce(fifo, root / fault, peer, "--max-runs", limit, "--timeout-ms", "500", mode="full")
        assert r["original_seq"] == [1, 2, 3, 4] and r[key] == 1
        assert r["minimality"] == "best_found"
        assert int(peer.with_suffix(".count").read_text()) == 13 + r["attempts"] + 2
    assert reduce(fifo, root / "drift", peer_for(root, "unstable"), rc=1)["status"] == "unstable"
    assert b"original observation changed" in reduce(
        fifo, root / "late", peer_for(root, "late"), "--budget-ms", "0", rc=3)
    assert b"unsuccessful adapter exit" in reduce(fifo, root / "exit", peer_for(root, "bad-exit"), rc=3)
    r = reduce(fifo, root / "limit", teaching, "--max-runs", "1", mode="full")
    assert r["minimality"] == "best_found" and r["budget_exhausted"]
    assert r["original_seq"] == [1, 2, 3, 4]  # No budget for confirmation.


if not __debug__:
    raise RuntimeError("external shrink tests require assertions")
with tempfile.TemporaryDirectory() as tmp:
    independent(Path(tmp))
    controls(Path(tmp))
