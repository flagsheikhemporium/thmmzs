# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Move a case to an empty directory, then check preflight and semantic failures."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


cli = Path(sys.argv[1]).resolve()
root = Path(__file__).resolve().parents[1]
peer = root / "examples/acceptance/fifo_bug.py"
helper = peer.with_name("python_engine.py")


def invoke(*args, error=None):
    proc = subprocess.run([sys.executable, "-I", script, *args], cwd=empty,
                          capture_output=True, timeout=35)
    if error:
        assert proc.returncode != 0 and error in proc.stderr, (args, proc.stderr, proc.stdout)
        assert b"Traceback" not in proc.stderr
    else:
        assert proc.returncode == 0, (proc.stderr, proc.stdout)
        return json.loads(proc.stdout)


def exercise(mode):
    prefix = mode == "full"
    source = root / ("tests/matching/fifo-prefix.jsonl" if prefix else "examples/fifo.jsonl")
    case = tmp / mode
    out = tmp / (mode + " case")
    subprocess.run([cli, "shrink", "--input", source, "--dir", case, "--adapter", peer,
                    "--mode", mode, "--batch-size", "1" if prefix else "4", "--max-runs", "0"],
                   check=True, timeout=20, stdout=subprocess.DEVNULL)
    # No command text from the original reduction should be copied or run.
    manifest = case / "manifest.json"
    m = json.loads(manifest.read_bytes())
    m["replay"] = "touch SHOULD_NOT_RUN"
    pack = ["pack", "--reduced", case, "--source-log", source, "--bundle", out,
            "--cli", cli, "--adapter", peer, "--dependency", helper]
    if prefix:
        pack.append("--synthetic-probe")
        manifest.write_text(json.dumps(dict(m, original_seq=[1, 1, 3])))
        invoke(*pack, error=b"sequence mapping")
        wrong = tmp / "wrong.jsonl"
        wrong.write_bytes(source.read_bytes().replace(b'"40"', b'"41"'))
        manifest.write_text(json.dumps(m))
        invoke(*pack, "--source-log", wrong, error=b"wrong source row")
        assert not out.exists()
    manifest.write_text(json.dumps(m))
    pin = invoke(*pack)["manifest_sha256"]
    invoke(*pack, error=b"new bundle")
    shutil.rmtree(case)
    bundle = empty / mode
    out.rename(bundle)
    index = bundle / "manifest.json"
    payload = json.loads(index.read_bytes())
    assert pin == hashlib.sha256(index.read_bytes()).hexdigest()
    assert "replay" not in payload["reduction"]
    assert (bundle / "probe").exists() == prefix
    for f in bundle.rglob("*"):
        if f.is_file():
            assert str(tmp).encode() not in f.read_bytes()
            assert str(root).encode() not in f.read_bytes()
    check = ["verify", "--bundle", bundle, "--cli", copied_cli, "--adapter", copied_peer,
             "--dependency", copied_helper, "--sha256", pin]
    assert invoke(*check)["status"] == "reproduced"
    assert not (empty / "SHOULD_NOT_RUN").exists()
    if not prefix:
        return
    invoke(*check, "--sha256", "0" * 64, error=b"manifest digest mismatch")
    sentinel = tmp / "started"
    other = tmp / "other"
    other.write_text(f"#!/bin/sh\ntouch '{sentinel}'\n")
    other.chmod(0o700)
    for flag in ("--adapter", "--cli", "--dependency"):
        changed = check.copy()
        changed[changed.index(flag) + 1] = other
        invoke(*changed, error=b"digest mismatch")
    assert not sentinel.exists()
    for name in payload["files"]:
        path = bundle / name
        data = path.read_bytes()
        path.write_bytes(data + b" ")
        invoke(*check, error=b"digest mismatch")
        path.write_bytes(data)
    link = bundle / "unexpected"
    link.symlink_to(other)
    invoke(*check, error=b"unexpected file or link")
    link.unlink()

    # Even a newly pinned, internally consistent index cannot bless false evidence.
    name = "probe/experiment/report.json"
    (bundle / name).write_bytes(b"{}\n")
    payload["files"][name] = hashlib.sha256(b"{}\n").hexdigest()
    index.write_text(json.dumps(payload))
    invoke(*check, "--sha256", hashlib.sha256(index.read_bytes()).hexdigest(),
           error=b"replay mismatch")


if not __debug__:
    raise RuntimeError("repro tests require assertions")
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    empty = tmp / "clean workspace"
    empty.mkdir()
    trusted = tmp / "trusted tools"
    trusted.mkdir()
    script, copied_cli, copied_peer, copied_helper = [
        Path(shutil.copy2(path, trusted)) for path in
        (root / "scripts/repro.py", cli, peer, helper)]
    exercise("full")
    exercise("trades")
    print("Relocated full/probe and trades cases reproduced. Negative controls passed.")
