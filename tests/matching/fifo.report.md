# FIFO verification · Who gets the next fill?

**Hand-written expectation · Teaching fault · No runs recorded**

[JSON example](fifo.report.json) · [Report design](../../docs/verification-report.md)

**First visible difference — command 3.** Order #20 buys 4 lots from #40 at
100. Both books have 14 lots left at that price. The reference keeps #40 at
the front. The teaching peer puts #30 first.

**First affected fill — command 4.** In the original input, #10 buys 6 lots
at 100. The expected maker is #40. The teaching peer would fill #30 instead.
Both books still show 8 lots at 100.

**What remains unknown.** Depth alone cannot tell us who traded.
The comparisons locate the symptom but cannot identify the responsible
source line. Repeatability has not been measured.

## Expected results by mode

| Mode | Required | Through command | Expected result |
| --- | --- | ---: | --- |
| `full` | Yes | 3 of 4 | `asks[0].order_id` differs · #40 vs #30 |
| `trades` | Yes | 4 of 4 | `trades[0].maker` differs · #40 vs #30 |
| `aggregate` | No | 4 of 4 | All price levels agree |

The expected verdict is **divergence**. A depth match cannot cancel either
required difference. Each mode starts with an empty book. The fourth
command belongs to the trades comparison, beyond the full comparison's
stopping point.

| After command 3 | First ask | Second ask | New trade |
| --- | --- | --- | --- |
| Reference | #40 × 6 | #30 × 8 | #40 → #20, 4 @ 100 |
| Teaching peer | #30 × 8 | #40 × 6 | #40 → #20, 4 @ 100 |

If the input ends at the [three-command prefix](fifo-prefix.jsonl), the
trades still agree. The one-lot probe in the [case notes](README.md) is a
separate experiment and contributes nothing to this verdict.

## Inputs and evidence

| Item | Value |
| --- | --- |
| Input | [fifo.jsonl](../../examples/fifo.jsonl) · 4 commands · session `fifo` · instrument `TEST` |
| SHA-256 | `548a44c1d93bfa6d24b1cf4050537991e63d33721f90750e94a4f10b5360442f` |
| Contract | Format 1 · rules 0.2.0 · ticks and lots · price-time priority |
| Source revision | `a91497ef61951422afc4ee598a61ae7353bdf802` · no binary fingerprint recorded |
| Pair | Built-in reference vs [Python teaching peer](../../examples/acceptance/fifo_bug.py) using [python_engine.py](../../examples/acceptance/python_engine.py) |
| Planned setup | Linux · protocol 1 · fresh process per mode and repetition · batch size 1 · no durability claim |
| Declared capabilities | full, trades, aggregate |
| Repetitions per mode | 3 planned, 0 completed · 10 additional runs planned if a difference appears |

The [hand calculations](expected.json) establish the reference answers.
The [Python peer expectations](../../examples/acceptance/expected.json)
identify the two differing fields. The [archived queue report](../history/fifo.diff.json)
illustrates the same queue error in the **built-in** teaching engine.
It is historical context only. No raw Python run artifacts accompany this example.


---

📡 free trading signals — daily picks → [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
