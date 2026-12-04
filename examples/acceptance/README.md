# Verify an installed copy on Linux

Use Python 3.8+ and an executable Linux filesystem. Run from this directory,
passing the path to the regular MarketReplay binary.

```sh
python3 check.py /path/to/bin/marketreplay
```

The check uses only the Python standard library, this directory and the two
JSONL logs one directory up. Keep them together. It runs a local simulation
with synthetic orders. Inspect an adapter before executing it.

## Try the checks separately

```sh
mr=/path/to/bin/marketreplay
"$mr" compare --input ../fifo.jsonl --adapter ./python_engine.py --batch-size 4
"$mr" compare --input ../fifo.jsonl --adapter ./fifo_bug.py
"$mr" compare --input ../fifo.jsonl --adapter ./fifo_bug.py --mode trades
"$mr" compare --input ../fifo.jsonl --adapter ./fifo_bug.py --mode aggregate
"$mr" verify-recovery --input ../fifo.jsonl --stage after-sync --crash-at 3
```

The correct engine exits 0. The teaching peer deliberately moves a partially
filled order to the back of its queue. Full and trades each exit 1. The first
sees order 30 ahead of 40 at sequence 3. The second sees the wrong maker at
sequence 4. Aggregate exits 0 because the level totals still match. Compare
the report fields with [expected.json](expected.json).

The last command tests the built-in Linux writer separately. It terminates
its own test child after the third journal sync, recovers through sequence 3
and retries the unacknowledged command. Expect zero duplicate trades.
`check.py` also inspects the final watermark and removes its temporary files.

## Connect your own implementation

Implement the protocol in an executable that reads one JSON object per line
on stdin and flushes one reply per line on stdout. See [python_engine.py](python_engine.py)
for a complete peer. Pass its replacement to `--adapter`. The CLI launches
it directly, so use an executable path and keep diagnostics on stderr.
If an archive loses permissions, run `chmod +x python_engine.py fifo_bug.py`.
To report a mismatch, include the CLI version, comparison mode, synthetic
log and first difference. Remove any private identifiers before sharing.
