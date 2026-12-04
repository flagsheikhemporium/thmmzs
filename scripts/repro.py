#!/usr/bin/env python3
"""Pack or verify a Linux external matching failure using explicitly trusted tools."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


BASE = {"README.md", "input.jsonl", "result.json", "verification.json"}
EXTRA = {"probe/summary.json", "probe/summary.md", "probe/original/input.jsonl",
         "probe/original/report.json", "probe/experiment/input.jsonl", "probe/experiment/report.json"}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def encode(value):
    return (json.dumps(value, sort_keys=True, indent=2, allow_nan=False) + "\n").encode()


def read(path):
    require(not path.is_symlink() and path.is_file(), f"expected a regular file: {path}")
    return path.read_bytes()


def tools(args):
    dependencies = {p.name: digest(read(p.resolve())) for p in args.dependency}
    require(len(dependencies) == len(args.dependency), "duplicate dependency name")
    return {"cli": digest(read(args.cli)), "adapter": digest(read(args.adapter)),
            "dependencies": dependencies}


def validate(case, data, result, source=None):
    """Check provenance while the long log is available. Only its digest travels."""
    m = case["reduction"]
    sig, adapter = m["signature"], m["adapter"]
    require(m["platform"] == "Linux" and m["status"] == "reproduced" and sig["kind"] == "comparison"
            and sig["candidate"] == "external" and adapter["protocol"] == "1"
            and adapter["original_rechecked"] and adapter["reduced_rechecked"],
            "expected a confirmed external comparison")
    mode = sig["mode"]
    require(mode in ("full", "trades", "aggregate") and mode in adapter["capabilities"],
            "invalid comparison mode")
    require(adapter["sha256"] == case["tools"]["adapter"], "reducer adapter mismatch")
    for value, limit in ((adapter["batch_size"], 64), (m["timeout_ms"], 60000)):
        require(type(value) is int and 1 <= value <= limit, "invalid replay setting")

    header, *rows = map(json.loads, data.splitlines())
    mapping, pos = m["original_seq"], m["trigger_seq"]
    require(len(mapping) == len(rows) == m["reduced_count"]
            and all(type(i) is int and 1 <= i <= m["original_count"] for i in mapping)
            and mapping == sorted(set(mapping)), "invalid sequence mapping")
    require(type(pos) is int and 1 <= pos <= len(rows)
            and sig["original_seq"] == mapping[pos - 1], "invalid trigger position")
    if source is not None:
        original, *commands = map(json.loads, source.splitlines())
        require(header == original and len(commands) == m["original_count"],
                "original header or length changed")
        for i, (seq, row) in enumerate(zip(mapping, rows), 1):
            old = commands[seq - 1]
            require(old["seq"] == str(seq) and row == dict(old, seq=str(i)),
                    f"wrong source row at reduced sequence {i}")

    trigger = sig["trigger"]
    row = rows[pos - 1]
    require(row["command_id"] == trigger["command_id"] and row["order_id"] == trigger["order_id"]
            and row["type"] == trigger["operation"], "trigger identity changed")
    require(result["status"] == "divergence" and result["mode"] == mode
            and result["seq"] == str(pos) and result["candidate"] == "external"
            and result["header"] == header and header["rules"] == m["rules"] == sig["rules"]
            and result["difference"] == sig["difference"], "inconsistent reduced result")
    if mode != "aggregate":
        for side in ("reference", "candidate"):
            view = result[side + "_view"]
            effects = view["receipt"] if mode == "full" else view
            require(effects["trades"] == sig[side + "_trades"], f"{side} fills changed")


def run(args, work, reduction, action, *options):
    # No shell, PATH lookup, command templates or filenames supplied by a bundle.
    command = [args.cli, action, "--adapter", args.adapter, "--input", "input.jsonl",
               "--timeout-ms", str(reduction["timeout_ms"]), *options]
    proc = subprocess.run(command, cwd=work, capture_output=True)
    expected = 1 if action == "explain" else 0
    require(proc.returncode == expected, f"{action} exited {proc.returncode}, expected {expected}")
    return json.loads(proc.stdout)


def normalized(report):
    # Path relocation is allowed. Both executable digests must still match.
    report["setup"]["candidate"] = "external"
    return encode(report)


def replay(args, case, data, result):
    m = case["reduction"]
    adapter, mode = m["adapter"], m["signature"]["mode"]
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        (work / "input.jsonl").write_bytes(data)
        report = run(args, work, m, "explain", "--required", mode, "--optional", "none",
                     "--batch-size", str(adapter["batch_size"]))
        setup = report["setup"]
        require(report["summary"]["status"] == "divergence"
                and report["summary"]["reduction_allowed"]
                and report["input"]["sha256"] == digest(data)
                and report["evidence"]["runs"][0]["report"] == result,
                "stable reduced difference did not reproduce")
        require(setup["protocol"] == adapter["protocol"] and setup["reset"]
                and setup["adapter_sha256"] == adapter["sha256"]
                and setup["binary_sha256"] == case["tools"]["cli"]
                and setup["version"] == m["reference_version"]
                and setup["compiler"] == m["compiler"] and setup["level_cache"] == m["level_cache"]
                and sorted(setup["capabilities"]) == sorted(adapter["capabilities"]),
                "verification setup differs from reduction")
        files = {"verification.json": normalized(report)}
        if case["synthetic_probe"]:
            summary = run(args, work, m, "probe", "--source", "synthetic", "--dir", "probe")
            require(summary["status"] in ("distinguished", "not_distinguished"),
                    "no supported synthetic continuation")
            root = work / "probe"
            require(read(root / "original/input.jsonl") == data, "probe prefix changed")
            original = json.loads(read(root / "original/report.json"))
            first = next(r for r in original["evidence"]["runs"] if r["mode"] == mode)
            require(first["report"] == result, "probe changed the original observation")
            experiment = json.loads(read(root / "experiment/report.json"))
            files["probe/summary.json"] = encode(summary)
            files["probe/original/input.jsonl"] = data
            files["probe/experiment/input.jsonl"] = read(root / "experiment/input.jsonl")
            files["probe/original/report.json"] = normalized(original)
            files["probe/experiment/report.json"] = normalized(experiment)
            files["probe/summary.md"] = read(root / "summary.md")
        require(tools(args) == case["tools"], "tools changed during replay")
        return files


def instructions(case):
    m = case["reduction"]
    s = m["signature"]
    detail = json.dumps(s["difference"], sort_keys=True, ensure_ascii=True)
    extra = ("See the separate [synthetic continuation](probe/summary.md). "
             "Its last order has no original sequence." if case["synthetic_probe"]
             else "No synthetic order was requested.")
    flags = " --dependency FILE" * len(case["tools"]["dependencies"])
    return f"""# Reproduce the {s['mode']} difference

Reduced command {m['trigger_seq']} maps to original command {s['original_seq']}.
The first observed difference is shown below.

    {detail}

[Both views](result.json) · [Repeated observations](verification.json) · [Mapping and build](manifest.json)

{extra}

Use a trusted copy of scripts/repro.py with Python 3.8+ on Linux.
Obtain the manifest SHA-256 independently. Supply the exact CLI, adapter and
each dependency listed under tools in manifest.json from trusted sources.
Run from an empty working directory with absolute paths.

    python3 -I /trusted/repro.py verify --bundle /data/case --sha256 DIGEST --cli CLI --adapter PEER{flags}

Success means the same difference reproduced under this observation mode.
The original log is omitted. Its mapping was checked on export. The verifier
does not repeat the reduction, identify the root cause or test other inputs.
Review data before sharing. Hashes do not establish authorship or sandbox a peer.
""".encode()


def pack(args, pinned):
    require(not args.bundle.exists(), "choose a new bundle directory")
    m = json.loads(read(args.reduced / "manifest.json"))
    m.pop("replay", None)
    source = read(args.source_log)
    case = {"schema": "matching-repro-1", "tools": pinned, "source_sha256": digest(source),
            "reduction": m, "synthetic_probe": args.synthetic_probe}
    data, raw = read(args.reduced / "input.jsonl"), read(args.reduced / "result.json")
    result = json.loads(raw)
    validate(case, data, result, source)
    files = replay(args, case, data, result)
    files.update({"input.jsonl": data, "result.json": raw, "README.md": instructions(case)})
    case["files"] = {name: digest(content) for name, content in files.items()}
    manifest = encode(case)
    args.bundle.mkdir()
    for name, content in files.items():
        path = args.bundle / name
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(content)
    # Publish the index last. An interrupted export cannot pass preflight.
    with (args.bundle / "manifest.json").open("xb") as stream:
        stream.write(manifest)
    return case, digest(manifest)


def verify(args, pinned):
    root = args.bundle
    require(root.is_dir() and not root.is_symlink(), "expected a bundle directory")
    raw = read(root / "manifest.json")
    require(digest(raw) == args.sha256, "manifest digest mismatch")
    case = json.loads(raw)
    require(case["schema"] == "matching-repro-1" and type(case["synthetic_probe"]) is bool,
            "unknown bundle format")
    require(case["tools"] == pinned, "tool or dependency digest mismatch")

    # Only a fixed inventory is accepted. Never follow paths from the index.
    names = BASE | EXTRA if case["synthetic_probe"] else BASE
    require(set(case["files"]) == names, "unexpected manifest entries")
    expected = names | {"manifest.json"} | {str(p) for n in names for p in Path(n).parents
                                           if str(p) != "."}
    for path in root.rglob("*"):
        require(not path.is_symlink() and str(path.relative_to(root)) in expected,
                "unexpected file or link")
    files = {name: read(root / name) for name in names}
    for name, content in files.items():
        require(digest(content) == case["files"][name], f"digest mismatch: {name}")
    data, result = files["input.jsonl"], json.loads(files["result.json"])
    validate(case, data, result)
    require(instructions(case) == files["README.md"], "inconsistent instructions")
    # Rebuild the continuation from the verified prefix, never from supplied scripts.
    for name, content in replay(args, case, data, result).items():
        require(content == files[name], f"replay mismatch: {name}")
    return case, args.sha256


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("pack", help="export a confirmed external shrink case")
    export.add_argument("--source-log", type=Path, required=True)
    export.add_argument("--reduced", type=Path, required=True)
    export.add_argument("--synthetic-probe", action="store_true",
                        help="declare a synthetic prefix and require a separate one-lot probe")
    check = commands.add_parser("verify", help="rerun an externally pinned bundle")
    check.add_argument("--sha256", required=True, help="trusted manifest SHA-256")
    for child in (export, check):
        child.add_argument("--cli", type=Path, required=True)
        child.add_argument("--adapter", type=Path, required=True)
        child.add_argument("--dependency", type=Path, action="append", default=[])
        child.add_argument("--bundle", type=Path, required=True)
    args = parser.parse_args()
    args.cli, args.adapter = args.cli.resolve(), args.adapter.resolve()
    for path in (args.cli, args.adapter, *(p.resolve() for p in args.dependency)):
        require(args.bundle.resolve() not in path.parents, "supply trusted tools outside the bundle")
    require(os.access(args.cli, os.X_OK) and os.access(args.adapter, os.X_OK),
            "both tools must be executable")
    action = pack if args.command == "pack" else verify
    case, sha = action(args, tools(args))
    print(json.dumps({"status": "packed" if action is pack else "reproduced",
                      "manifest_sha256": sha, "mode": case["reduction"]["signature"]["mode"],
                      "synthetic_probe": case["synthetic_probe"]}))


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, IndexError, TypeError, StopIteration,
            AttributeError, RecursionError) as exc:
        sys.exit(f"repro: {exc}")
