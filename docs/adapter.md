# Connect an external matching engine

Use a trusted local executable on Linux. A process can implement the wire
format in any language. The driver owns input order, validation, the reference
engine and comparison. The [C++ peer](../examples/adapter.cpp) wraps the
indexed engine and shares its parser. The [Python peer](../examples/acceptance/python_engine.py)
implements matching independently. Both support all three modes. Use the
[installed verification exercise](../examples/acceptance/README.md) for a
known difference and expected results.

To check a third-party book, build the optional
[Liquibook trade adapter](../adapters/liquibook/README.md) separately.
It supports ordinary limit orders and live cancellations at batch size 1.
Use `compare --mode trades` or `explain --required trades` with this peer.

After [building](build.md), run these commands from the repository root.

```sh
mr=./build/release/marketreplay
peer=./build/release/marketreplay_adapter
$mr compare --adapter "$peer" --input examples/fifo.jsonl --batch-size 4
$mr replay --adapter "$peer" --input examples/session.jsonl
$mr feed --adapter "$peer" --input examples/fifo.jsonl --drop-at 2
```

- `compare` accepts [full, trades and aggregate](compare.md). Use `--adapter`
  in place of `--candidate`. Exit codes are 0 for agreement, 1 for divergence,
  2 for invalid input and 3 for a runtime or protocol failure.
- [`shrink`](shrink.md#reduce-an-external-comparison-on-linux) repeats a
  single-mode failure on fresh peers and writes a reduced, replayable input.
- `replay` uses full comparisons and maximum speed. Omit `--engine`. It emits
  the normal [results stream](jsonl.md) with a single final book.
- `feed` verifies aggregate levels before computing updates. Both replay and
  feed fail on a mismatch. Discard partial output after any unsuccessful run.
- Only use resettable simulations with no external side effects. The driver
  invokes the exact path without a shell, with the caller's privileges.
  There is no sandbox, TCP listener or persistent order submission.

## Protocol 1

Read UTF-8 JSON objects from stdin, one per LF-terminated line. Write one
response to stdout per request and flush it. Put diagnostics on stderr.
Use unique keys, JSON booleans and canonical decimal **strings** for IDs,
prices, lots, sequence numbers and logical times. Close cleanly on EOF with
exit status zero. The examples below form one conversation.

### 1. Open an empty session

The driver passes the original [header](jsonl.md) and required mode.

```json
{"type":"hello","protocol":"1","mode":"aggregate","header":{"type":"header","format":"1","rules":"0.2.0","session":"fifo","instrument":"TEST","price_unit":"tick","quantity_unit":"lot"}}
```

The peer checks the header and starts from empty state before replying.

```json
{"type":"ready","protocol":"1","format":"1","rules":"0.2.0","reset":true,"durable":false,"modes":["full","trades","aggregate"]}
```

List only supported modes. The requested mode must be present to send orders.
An adapter can answer an unsupported request with its actual modes and exit
before receiving any orders. [Explain](verification-report.md) can then
report the missing capability. The version, format, rules, reset and durability
fields must match exactly. A new process
is the reset boundary. A failed handshake stops the run before any batch.

### 2. Apply in file order

```json
{"type":"batch","events":[{"type":"new","seq":"1","time_us":"0","command_id":"101","order_id":"40","side":"sell","price":"100","quantity":"10"}]}
```

Capture a distinct view **after each command**, including retries and
rejections. Return exactly one item per command, in order.

```json
{"type":"applied","items":[{"seq":"1","view":{"bids":[],"asks":[{"price":"100","quantity":"10"}]}}]}
```

| Mode | Required fields of each view |
| --- | --- |
| `aggregate` | `bids`, `asks` as arrays of price and total quantity, best first. Fail if a level exceeds signed 64-bit lots. |
| `trades` | `trades` as an ordered array of new fills with maker, taker, price and quantity. A retry produces an empty array. |
| `full` | `receipt` as the [complete receipt](../tests/fifo.expected.jsonl), `active_ids` sorted numerically, `bids` and `asks` in price-time order. Queue entries contain order_id, price and quantity. |

The driver validates the envelope, sequence, nested fields, decimal types
and replay flag. A malformed observation stops comparison with exit 3
and the sequence being checked. A valid but different observation exits 1.
The driver
compares the entire view, including any extra fields. Object key order is
irrelevant. Array order matters. A received frame alone confirms nothing.
An `applied` response reports in-memory execution. It provides no durability
guarantee. The driver publishes results only after checking the response.

### 3. Bound work and handle disconnects

- One batch can be outstanding. `--batch-size` defaults to 1 and accepts 1–64.
  With larger batches, a later invalid row in the batch can fail validation
  before an earlier difference is reported. Use 1 for strict stop-at-first behavior.
- Each frame is limited to 8 MiB including LF. Reduce the batch size for large
  queues. The driver accumulates partial reads and writes under a single
  per-exchange I/O deadline (`--timeout-ms` defaults to 5000, range 1–60000).
  A slow consumer blocks further batches. The deadline also bounds peer shutdown.
- `explain` and `shrink` treat a broken connection as an invalid attempt. For
  `compare`, `replay` and `feed`, a disconnect during a batch triggers one
  fresh process. The driver negotiates again, reopens the original file and reapplies the
  confirmed prefix. Keep the input file unchanged. A rolling FNV-1a 64
  fingerprint of the canonical input and output arrays checks for accidental
  drift. Rebuilding costs time proportional to the prefix and its serialized views.
- After the prefix matches, the driver resends the interrupted batch. Only its
  complete response can reach the consumer. A second disconnect, a changed
  prefix, a timeout or a malformed reply fails the run. The fingerprint is
  non-cryptographic. This design cannot guarantee exactly-once effects in
  another system. See [writer recovery](recovery.md) for separate WAL tests.

## Market data

Run `./build/release/marketreplay feed --input examples/fifo.jsonl --drop-at 2`
on any supported CLI platform. The optional adapter requires Linux.

```jsonl
{"asks":[],"bids":[],"seq":"0","type":"snapshot"}
{"changes":[{"price":"100","quantity":"10","side":"sell"}],"seq":"1","type":"delta"}
{"asks":[{"price":"100","quantity":"14"}],"bids":[],"seq":"3","type":"snapshot"}
{"changes":[{"price":"100","quantity":"8","side":"sell"}],"seq":"4","type":"delta"}
```

Start with the empty snapshot. Each delta replaces quantities at named
side/price pairs. Zero deletes a level. An empty delta advances the sequence.
Ignore duplicates. A jump means the local view is stale. Suppress the
gap-crossing delta and replace **both** sides with the verified snapshot at
the new sequence. Continue at the next sequence. In this simulation the
publisher already holds the complete level view at every step. EOF also
checks the final watermark, so dropping the last update yields a final snapshot.
Omit `--drop-at` for the uninterrupted stream.


---

[📡 free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
