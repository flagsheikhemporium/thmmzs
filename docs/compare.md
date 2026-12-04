# Comparing matching engines

Use [explain](verification-report.md) to combine independent queue, fill
and depth checks in one report. The single-mode command below retains
the original JSON contract.

Run from the repository root after following the [build instructions](build.md).

```sh
./build/release/marketreplay compare --reference reference --candidate indexed --mode full --input examples/fifo.jsonl
```

The input uses the existing [command log format](jsonl.md). Both engines start
empty and receive the same immutable command in file order. Comparison runs
without sleeping and still validates logical time. Every input position counts,
including a replayed response or business rejection. There is no sampling.

## What a match covers

| Mode | Checked after every command | Outside the comparison |
| --- | --- | --- |
| full (default) | Receipt including historical trades and new effects, bids and asks in price-time order, sorted active order IDs | Cached level totals, inactive order history and index pointer validity |
| trades | Newly emitted trades in execution order, including maker, taker, price and lots | Historical fills on retries, rejections, cancellations and resting state |
| aggregate | All occupied prices and total resting lots per level, best first | Order identity, FIFO, receipts and fills |

A match means no difference was observed for this input in this mode. Two
engines can agree on the same mistake. Hand-checked examples and invariants
remain necessary. Use aggregate as a separate check on cached totals. If any
level exceeds signed 64-bit lots, aggregate stops with code 3. Full and trades
can still compare individual orders or trades.

## Reading a report

The command writes one JSON object to stdout or a new file passed via
`--output`. Errors go to stderr. Check the exit code before consuming output.

| Exit | Meaning |
| --- | --- |
| 0 | Match through clean EOF. `commands` counts compared rows. |
| 1 | First observed divergence. External adapters may have processed later commands within the same batch. |
| 2 | Invalid options or malformed input. Log errors include a physical line number. |
| 3 | File I/O, engine or observation failure. A mid-run failure reports the last matched sequence. |

The header, mode, scope and engine names identify the run. On a divergence,
`seq` starts at one and `line` includes the header. `difference` names one
differing field, its reference value and candidate value. Receipt differences
take precedence. Array indexes start at zero and a missing element appears as
JSON null. `context` holds up to four commands ending with the triggering row.
`reference_view` and `candidate_view` contain the compared fields at that row.
Keep the original log to reproduce an issue. Earlier commands outside the
context may be needed to rebuild state.

## Teaching variants

Only the test executable accepts these candidate names. The production CLI
rejects them even in a build with tests enabled.

| Candidate | Input | full | trades | aggregate |
| --- | --- | --- | --- | --- |
| faulty-fifo | examples/fifo.jsonl | seq 3, asks[0].order_id | seq 4, trades[0].maker | match |
| faulty-price | sweep below | seq 4, receipt.trades[0].price | seq 4, trades[0].price | match |
| faulty-index | examples/session.jsonl | seq 3, active_ids[0] | match | match |

```sh
./build/release/marketreplay generate --scenario sweep --seed 42 --output sweep-case.jsonl
./build/release/marketreplay_demo compare --candidate faulty-price --input sweep-case.jsonl
./build/release/marketreplay_demo compare --candidate faulty-index --input examples/session.jsonl
```

The price variant fills at the incoming limit. A test needs distinct resting
and incoming prices to expose it. The index variant retains a closed ID with
an empty iterator so the example never needs to dereference stale memory.

## Adapter contract

The [C++ interface](../include/marketreplay/engine.hpp) is experimental.
Both built-ins implement all five visibility flags. The comparator checks
capabilities before processing commands and never silently narrows a mode.

| Capability | reference | indexed |
| --- | --- | --- |
| Receipts and new trades | Session over a linear book | Separate command cache and closed-order history |
| Queues | Stable sort of a snapshot | Price maps with a FIFO list at each level |
| Levels | Sum adjacent equal prices in the snapshot | Incrementally maintained level totals |
| Active IDs | Derived from the resting orders | Keys of the live iterator index |

A new adapter must implement reset, apply, visibility and the observation
methods. Snapshots own their data. Keep the driver single-threaded, discard
state after an execution failure and reset before the next run. Linux users can
also connect a [standalone executable](adapter.md). The shared parser and serializer
are covered by the earlier replay fixtures. Comparison includes snapshot
and JSON construction costs and is unsuitable for benchmarking engine latency.


---

[📡 free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
