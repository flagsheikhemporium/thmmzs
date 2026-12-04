# Generate short matching scenarios

Run a deterministic campaign against the indexed engine or a Linux
[protocol 1 adapter](adapter.md). Each scenario starts empty. Only the
first non-matching case stops the campaign. Inputs are synthetic and the
exercise measures correctness, not throughput.

## Start with an empty output directory

From a [Release build](build.md), select a new directory for each run.

```sh
mr=./build/release/marketreplay
"$mr" fuzz --dir build/random --profile retry --seed 42 --scenarios 100 --max-events 64
```

For the [optional Liquibook peer](../adapters/liquibook/README.md), use
ordinary limit commands and request only the fills it exposes.

```sh
"$mr" fuzz --adapter "$PWD/build/liquibook/marketreplay_liquibook" \
  --mode trades --profile limit --seed 42 --scenarios 20 --dir build/lb-random
```

The [Liquibook replace callback case](liquibook-32.md) is a separate
historical experiment outside this command vocabulary.

## Find and reduce a teaching fault

On Linux, the following command should exit 1. Its peer deliberately
moves partially filled orders to the end of their queue.

```sh
"$mr" fuzz --seed 42 --mode trades --adapter "$PWD/examples/acceptance/fifo_bug.py" \
  --dir build/teaching --shrink
```

Read `summary.json` and `failure.json`. For seed 42 and the default event
limit, order 10000 still has three lots after command 3. Command 4 buys
one more lot. The teaching peer fills it from 9999. In full mode the queue
already differs at command 3.

With `--shrink`, the [reducer](shrink.md) must first reproduce the same
raw difference. A successful reduction goes to `reduced/`. The original
JSONL stays intact. Use the saved case as `--source-log` and the reduced
directory as `--reduced` when [packing an external failure](repro.md).
Use [regress](regress.md) for a baseline comparison.

## Reproducibility

- Defaults are `--seed 42 --scenarios 10 --max-events 32 --profile limit --mode full`.
  Request 1–100000 scenarios and 6–512 events per scenario as an upper bound.
  Each case has 6 to that many commands. Budget disk space for one file per case.
- Case i uses unsigned 64-bit seed `seed + i - 1` with wraparound. Replay
  that single case with its recorded seed, profile and event limit and
  `--scenarios 1`. To bypass regeneration, run `explain` on its saved JSONL.
  The saved bytes and digest identify the input even if a generator changes.
- Generator `fuzz-v1` uses MT19937-64. The seed modulo three rotates the
  starting pattern through partial fill followed by another fill, partial
  fill followed by cancellation, and a sweep across two prices. The first
  four events tie in time. Sides, lots, ticks, length and subsequent events
  vary. Order IDs descend to expose accidental ID-based sorting.
- The random tail includes buys, sells and cancellations of resting sells
  reserved above the crossing range. The retry profile also repeats the
  fourth command and can retry earlier commands with unchanged payloads.
  Use it only with peers that support replayed command IDs.
- These are biased, bounded tests. They do not sample arbitrary malformed
  input, historical market data, every rejection or every order type.

## Evidence and scope

Each case uses [repeatability checks](verification-report.md) in a single
required mode, with three initial passes and ten additional checks on
difference. The external batch size is one. The driver saves the original
bytes before execution. The first pass also feeds a separate flat ledger
that consumes the candidate's observations without calling either engine.

| Evidence | Checks |
| --- | --- |
| Both modes | Best eligible price, arrival priority among equals, maker price, taker, fill quantity, no overfill or missed crossing, no new fills on cancellation or retry |
| Full only | Outstanding lots and queue order after every command, cancellation quantity, retry receipt and no repeated effects |

In trades mode the ledger assumes the generated valid commands took effect.
It can reject fills inconsistent with that history, but cannot establish
hidden queue state, actual cancellation quantity or acknowledgements.
Aggregate depth lacks maker IDs and is rejected for this campaign.

The summary mirrors stdout. `events_checked` counts first-pass ledger
checks, excluding replays. `checked` stops at the first property violation
or comparison endpoint. A divergence may have no property violation, for
example when only the active ID index differs. Conversely, a shared engine
error can yield `property_failure` even with matching views.

Exit 0 means every scenario matched within scope. Exit 1 signals a
difference, property failure, instability or missing capability. Inspect
the campaign status before interpreting individual observations. Only
stable differential failures qualify for reduction. Invalid arguments
return 2 and execution errors return 3. A reduction failure leaves the
original witness available. Keep runtime dependencies and revision IDs
alongside any archived case.
