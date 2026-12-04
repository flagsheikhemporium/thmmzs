# Finding and reducing failures

Version 0.7.0 adds two commands. Use `matrix` to exercise a set of Linux
writer crash points and `shrink` to turn one observed mismatch into a
standalone case. Both use the existing [JSONL input format](jsonl.md).

## A queue error in 1,004 commands

Build with tests enabled for the teaching executable. Run from the repo root
with the [Release build](build.md). Use fresh directories
each time. These shell examples assume Python 3.

```sh
python3 examples/noisy_fifo.py > build/noisy.jsonl
./build/release/marketreplay_demo shrink --input build/noisy.jsonl --candidate faulty-fifo --mode full --dir build/queue-case
./build/release/marketreplay_demo shrink --input build/noisy.jsonl --candidate faulty-fifo --mode trades --dir build/trade-case
```

The generator interleaves the four FIFO commands with 500 posts and
500 cancellations at another price. All times are logical. Here is the
result of reducing the same input under two visibility contracts.

| Mode | First observed failure | Retained original sequences | Search trials |
| --- | --- | --- | ---: |
| full | asks[0].order_id | 201, 402, 603 | 59 |
| trades | trades[0].maker | 201, 402, 603, 804 | 97 |

Order 40 loses its queue position after the first buy. Full mode can stop
there. Trades mode needs the second buy to observe the wrong seller.
Aggregate mode sees no failure in this case, so it produces no bundle.

Reproduce from the small file alone. The comparison should exit 1.

```sh
./build/release/marketreplay_demo compare --candidate faulty-fifo --mode full --input build/queue-case/input.jsonl
```

The regular CLI defaults to the indexed candidate and supports the same
search if the built-in engines disagree. Only the teaching executable
accepts deliberately faulty candidates or `--fault`.

## Reduce an external comparison on Linux

Use a trusted, resettable [protocol 1 adapter](adapter.md). Start with a
single observation mode. Check repeatability with [explain](verification-report.md)
if you need to inspect a drifting peer. The example below uses the separate
[Python teaching fault](../examples/acceptance/fifo_bug.py). It moves a
partially filled maker behind its peers. No Liquibook code is involved.

```sh
export PATH="$PWD/build/release:$PATH"
export ADAPTER="$PWD/examples/acceptance/fifo_bug.py"
python3 examples/noisy_fifo.py > build/noisy.jsonl
marketreplay shrink --input build/noisy.jsonl --adapter "$ADAPTER" \
  --mode trades --batch-size 1 --dir build/external-trades
(
  cd build/external-trades
  marketreplay compare --adapter "$ADAPTER" --mode trades --input input.jsonl
)
```

Successful reduction returns 0. Replaying the mismatch returns 1. Compare
the JSON with `result.json`. Original command 804 should still show maker
40 versus 30, taker 10, six lots at 100. Switch to `--mode full` with a
fresh directory to locate the earlier queue difference. A trades-only
adapter such as [Liquibook](../adapters/liquibook/README.md) cannot establish
that queue difference. The requested mode must be available.

If the reduced full-mode case ends at the three-command FIFO prefix, run
the [one-lot experiment](probe.md) in a separate directory. Keep the reduced
case and its original sequence mapping intact.

Each trial uses a fresh process with a single deadline covering handshake,
batch exchanges and shutdown. A differing prefix must also end with a clean
peer exit. There is no transparent restart. Choose a batch size from 1 to 64
and a timeout from 1 to 60000 ms. Batch size 1 stops at the exact command.
The adapter option excludes `--candidate` and recovery options.

- The original input runs three times and gets ten more checks if the first
  run differs. At the first sign of drift the command stops. For identical
  input, matching rows equal the deterministic reference by construction.
  The first differing row is compared in full across repetitions.
- Each deletion must preserve the first differing field and values, original
  trigger and reference relationship. In trades and full modes the signature
  also pins **both** reported trade arrays in order, including maker, taker,
  ticks and lots. A full receipt can contain historical trades on a retry.
  Aggregate mode provides no candidate trade identities.
- A promising deletion needs a second identical observation. Both processes
  count towards `--max-runs`. Failed trials, changed capabilities, timeouts
  or inconsistent confirmations reject that deletion and limit the result
  to `best_found`. Inspect `invalid_trials`, `timeouts` and `unstable_trials`.
  Different valid signatures simply fail to preserve the target.
- The initial checks, a final replay of the original, and a final replay of
  the retained input are outside the search budget. Both final observations
  must match their respective earlier runs. The adapter file must still hash
  to the same SHA-256. The manifest records protocol, capabilities, batch
  size and executable digest. Supply the executable explicitly as `ADAPTER`
  when reproducing. Check its interpreter, libraries and configuration
  separately. The manifest does not infer a third-party version.

No directory is exported for `no_failure`, `incomparable` (missing capability
or incompatible rules) or `unstable` during screening. These return 1.
An invalid invocation or input returns 2. A failed mandatory run or failed
final confirmation returns 3. Use a new directory on every invocation.

## Linux crash matrix

```sh
./build/release/marketreplay matrix --input examples/fifo.jsonl --at 1,3 --stages mid-frame,after-sync --repeat 3 --seed 42 --timeout-ms 5000 --output build/matrix.json
```

This runs 12 trials. Omitting both selectors tests every input position
against all [eight stages](recovery.md#crash-matrix). Start with small
logs. Work grows as positions × stages × repetitions, and each trial
executes the log and syncs WAL records. The default is one repetition.
The seed (default 42) shuffles the execution order of the cases without
changing the log. The report records the actual order and source header.

A supervisor forks a verifier in a fresh temporary directory for each run.
The verifier kills its own writer at the selected boundary. The exit code
and signal in the report refer to the verifier. The expected writer kill
is part of a successful check. Each case includes individual outcomes,
total failures, failure rate and counts grouped by failing check or status.
Timeouts and unexpected signals count as failed trials and are explicitly
identified. These rates describe only the requested repetitions.

## Reproduce a recovery failure

For a deterministic exercise, the demo can truncate one byte of its private
trial WAL after the writer exits. The input log is untouched. This deliberately
adds storage corruption to the [process-exit experiment](recovery.md).

```sh
./build/release/marketreplay_demo matrix --input examples/fifo.jsonl --at 3 --stages after-sync --fault truncate --repeat 2
./build/release/marketreplay_demo shrink --input examples/fifo.jsonl --crash-at 3 --stage after-sync --fault truncate --dir build/wal-case
```

The matrix exits 1. The shrink command exits 0. Original command 3 still
buys from order 40 but now occupies position 2. The shortened verifier
expects watermark 2 and observes 1. Run the command from the exported
README to confirm the mismatch. For a timeout exercise, use the demo's
matrix-only `--fault stall --timeout-ms 100`.

## What the reducer guarantees

1. Validate the whole source, identify the first mismatch, and pin the
   original trigger. Comparison identity includes candidate, mode, field,
   expected and actual values. Recovery identity includes stage, check,
   fault and the signed watermark error where applicable. Both preserve
   trigger command and order IDs, operation, reference outcome, replay flag
   and fills with counterparties. Only observed comparison differences or
   recovery invariant failures qualify. Infrastructure errors cannot stand
   in for a matching failure.
2. Try dropping the suffix. Then try deleting contiguous chunks with
   dependent rows. A retry or conflicting ID reuse must retain the first
   request. A reference to an earlier accepted order must retain its creator.
   Existing unknown-order requests remain legal. Renumber input positions
   only, preserving timestamps, relative order and all business IDs.
3. Restart single-row checks after each successful deletion. `one_minimal`
   means no **legal single-row deletion** preserved this signature. It
   does not claim global minimality. Search defaults to `--max-runs 200`
   and `--budget-ms 30000`. A budget stop or timed-out trial yields
   `best_found`. Zero search budget keeps the initial witness.
4. Initial detection and a fresh final confirmation are mandatory and
   outside the search budget. `--timeout-ms` defaults to 5000 per run.
   Recovery trials have a process watchdog. Comparison checks time between
   commands. Search budgets are cooperative and can overrun during input
   preparation, individual operations or cleanup. A failed confirmation
   prevents export.

## Sharing a case

For external matching, [pack a verified reproduction](repro.md) to bind
the rows below to the source positions and exact tools, optionally include
a separate one-lot probe, and replay the case from a clean directory.

| File | Contents |
| --- | --- |
| input.jsonl | Reduced commands with consecutive sequences and original header |
| manifest.json | One-based original sequence for each surviving row, trigger, signature, counts, limits, compiler, platform, versions and replay command |
| result.json | Confirmed comparison report or verifier mismatch on the reduced input |
| README.md | Replay command relative to the bundle and expected exit status |

The original header describes provenance. Its generator arguments may
describe a longer input. Use the bundled rows to reproduce. Review retained
order IDs and header fields before sharing. No executable or original file
path is required in the bundle. Use the matching MarketReplay version and
build options.

`shrink` returns 0 for an exported case and 1 for no observed failure.
`matrix` returns 0 when every trial passes and 1 otherwise. Both return 2
for invalid options or input and 3 for execution errors. A matrix trial
error appears in its report. Use a new `--dir` for each bundle and optionally
`--output FILE` for the JSON summary.


---

[📡 free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
