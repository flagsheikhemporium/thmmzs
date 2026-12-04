# Who gets the next lot?

Two engines can agree on every fill so far and still disagree on the next
maker. `marketreplay probe` replays a synthetic log as received. If it ends
at the supported three-command prefix, a separate run submits one additional
lot. The two inputs, observations and digests stay separate.

## Try the teaching fault

From the repository root after a [test build](build.md), run the following
commands with fresh output directories. The demo deliberately moves a
partially filled maker behind its peers.

```sh
demo=./build/release/marketreplay_demo
"$demo" probe --source synthetic --candidate faulty-fifo \
  --input examples/fifo.jsonl --dir build/recorded
"$demo" probe --source synthetic --candidate faulty-fifo \
  --input tests/matching/fifo-prefix.jsonl --dir build/next-lot
```

Read `summary.md` in each directory. Both inputs begin with the same two
sell orders at 100 ticks. The first buy consumes four lots from order 40.
The continuations below are alternatives. They never run back to back on
the same book.

| Evidence | Reference | Teaching peer |
| --- | --- | --- |
| Recorded fill at command 3 | 40 → 20, four lots | 40 → 20, four lots |
| Observed queue head after command 3 | 40 | 30 |
| Command 4 in the four-command input | 40 → 10, six lots | 30 → 10, six lots |
| Synthetic command 4 on the prefix copy | 40 → 50, one lot | 30 → 50, one lot |

The four-command input already contains a fill difference. Its report has
no synthetic order. With only the first three commands, the queue heads
support a **prediction**. The trades in the extended copy are **observations
from another run**. Neither changes the evidence for the original three.

## Run an external peer on Linux

Use a trusted [protocol 1 process](adapter.md) with no external side effects.
The executable must support reset, the same rules and trades with maker IDs.
For example, build the [optional Liquibook adapter](../adapters/liquibook/README.md).

```sh
./build/release/marketreplay probe --source synthetic \
  --input tests/matching/fifo-prefix.jsonl --dir build/next-liquibook \
  --adapter "$PWD/build/liquibook/marketreplay_liquibook"
```

A trades-only peer can show who receives the new fill. It cannot establish
how the peer queued either order. The prediction is null without two
observed queue heads. On this fixture, Liquibook and the reference both
fill one lot from 40. This result covers this continuation only.

To work from [a reduced case](shrink.md#reduce-an-external-comparison-on-linux),
pass the reduced `input.jsonl` as input with the same trusted peer. Choose a
different directory for the experiment. Keep the original sequence mapping
from the reduction. The probe uses sequence numbers in the supplied file.
To share a reduced failure and its synthetic continuation together,
[pack the case](repro.md) with `--synthetic-probe`.

## Eligibility and limits

- Declare the provenance explicitly. Format 1 has no historical-data flag.
  Only use `--source synthetic` for synthetic order commands.
  `--source historical` skips the experiment before sending any input to a peer.
- The original replay requires trades and checks queues and depth when
  available. A recorded fill difference takes precedence. The tool never
  truncates the source to manufacture a prefix.
- The prefix must have exactly three valid new orders with distinct order
  IDs and command IDs at one price. Two orders rest on the same side.
  The opposite order partially fills the first. Buy and sell mirrors work.
  A queue prediction requires the two observed orders to swap positions at
  command 3 with their prices and remaining lots intact.
- The copy preserves the original bytes, adding a line separator if needed.
  The single new order takes the side and timestamp of command 3. Sequence
  4 breaks the timestamp tie. Order ID and command ID start at 50 and 105
  respectively, skipping IDs used in the prefix.
- Every mode and repetition starts empty. The extended log is checked in
  trades mode only, from command 1. Batch size is 1. As in
  [explain](verification-report.md), defaults are `--repeat 3 --recheck 10`.
  Rechecks repeat the **same** one-lot input. No further orders are added.
- Incompatible or unstable observations block a conclusion. A change in
  the engine setup or a new difference before command 4 cannot be attributed
  to the appended order. Inspect the raw reports for details.

## Read the output

The output directory must be new. `summary.json` matches stdout.
`original/` and, when attempted, `experiment/` each hold `input.jsonl`
and `report.json`. Each case has a distinct ID and full SHA-256 digest.
The preserved session label alone cannot identify the input. In a trades
report, `observed` records both arrays at the comparison endpoint from
the first attempt. Use the summary to check repeatability before interpreting
either array.

| Exit | Status | Interpretation |
| --- | --- | --- |
| 0 | `original_difference` | The original log already shows differing fills. |
| 0 | `distinguished` | A new fill difference appears at synthetic command 4. |
| 0 | `not_distinguished` | This one-lot experiment produced matching fills. |
| 1 | `skipped` | No supported experiment or no reliable conclusion. Read `reason`. |
| 2 | Invalid invocation or input | Correct the options or command log. |
| 3 | Execution error | Check diagnostics, peer responses and files. |

Exit 0 indicates a completed investigation. For a verification gate, use
the original [verification report](verification-report.md) for the required
modes.


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
