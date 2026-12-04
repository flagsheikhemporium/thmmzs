# One more lot changes the seller

**Result · `distinguished`** · [Summary JSON](summary.json) · [Run the probe](../../docs/probe.md)

This is a recorded run of the **deliberately faulty FIFO demo** on synthetic
orders. The reference and the demo agree on every trade in the input.
They disagree on who is first in line.

## 1. Replay the original three orders

At 100 ticks, seller **#40** posts 10 lots and seller **#30** posts 8.
Order **#20** buys 4. Both engines fill those 4 lots from **#40**.

| What the observer can see | Reference | FIFO demo |
| --- | --- | --- |
| Total asks at 100 | 14 lots | 14 lots |
| Sell queue after command 3 | **#40** × 6 → #30 × 8 | **#30** × 8 → #40 × 6 |
| Predicted next seller | #40 | #30 |

[Original input](original/input.jsonl) · [Queue, fill and depth comparisons](original/report.json)

## 2. Test the prediction in a separate run

MarketReplay copies the input and appends one buy order, **#50**, for one
lot at 100. The new comparison starts from an empty book and checks fills.

| New execution | Reference | FIFO demo |
| --- | --- | --- |
| Seller → buyer | **#40** → #50 | **#30** → #50 |
| Quantity and price | 1 lot at 100 | 1 lot at 100 |

[Extended input](experiment/input.jsonl) · [Observed fills](experiment/report.json)

The seller changed at command 4 on the copy. The original three orders
still show no fill difference. The separate [four-order fixture](../fifo.jsonl)
ends with a six-lot buy and is a different test.

## Reproduce

From the repository root after a [test build](../../docs/build.md), choose
a new output directory.

```sh
./build/release/marketreplay_demo probe --source synthetic --candidate faulty-fifo \
  --input tests/matching/fifo-prefix.jsonl --dir build/next-lot
```

Compare `build/next-lot/summary.json` with the [saved summary](summary.json).
The command exits 0 when the experiment completes. The two phase reports
include build-specific metadata and per-attempt evidence.

Recorded on Linux with GCC 13.3 at [f5fe814](https://github.com/ceeeeb-hao/MarketReplay/commit/f5fe81475247a08debf3eeb375098f1daac1a7cb).
The version string still reads 1.0.0. Use this revision or a newer main
checkout for the probe.
