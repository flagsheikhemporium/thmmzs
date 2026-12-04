# Command logs and results · format 1

## Input

Use UTF-8 JSON Lines, one flat object per line. LF and CRLF work. A complete
last object may omit the final newline. Every field is a nonempty string.
Use canonical decimal integers (no plus, leading zeros, negative zero, fractions
or exponents). Keep the quotes even for small numbers so all 64 bits survive
a round trip through tools that use floating-point JSON numbers.

```jsonl
{"type":"header","format":"1","rules":"0.2.0","session":"sample","instrument":"TEST","price_unit":"tick","quantity_unit":"lot"}
{"type":"new","seq":"1","time_us":"0","command_id":"101","order_id":"40","side":"sell","price":"100","quantity":"10"}
{"type":"cancel","seq":"2","time_us":"1000","command_id":"102","order_id":"40"}
```

Use the header above with your own session and instrument labels. Each file
starts a fresh session. Format 1 uses matching rules 0.2.0 throughout [CLI 1.x](compatibility.md).
Keep the original command file for reproduction. It is separate from engine
persistence and contains no proof that a command was committed.

| Field | Meaning |
| --- | --- |
| seq | Unsigned 64-bit input position, from 1 with no gaps or repeats |
| time_us | Unsigned 64-bit logical microseconds, nondecreasing. Ties follow seq |
| command_id | Unsigned 64-bit request ID. Reuse with the same payload for a retry |
| order_id | Unsigned 64-bit order ID, also used to target a cancellation |
| type | new or cancel |
| side, price, quantity | Required only for new. buy or sell, signed 64-bit ticks and lots. Nonpositive values reach the engine as invalid orders |

With `--speed max` (default), the logical clock advances without sleeping.
With `--speed N` for a positive integer N, target elapsed wall time is the
logical offset from the first command divided by N, rounded down to microseconds.
Paced runs reject target offsets beyond 24 hours. Scheduling can run late.
No wall-clock measurement enters the results.

## Output

Replay and generate write JSONL to stdout or a new file named by `--output`.
[Compare](compare.md) reads the same log and writes one JSON report.
Diagnostics go to stderr. Blank lines, malformed objects, missing, extra or
duplicate fields, incompatible versions and invalid sequences stop replay with
a line number and nonzero exit. Discard any partial output on failure. Business
rejections produce receipts and replay continues.

- **results** echoes the input header with its type changed.
- **receipt** carries the current seq, time_us, command_id and order_id.
  The frozen response includes original_seq, outcome, remaining, cancelled
  and an ordered trades array. Each trade carries maker and taker order IDs,
  price and quantity. Its identity within the log is the session label,
  original_seq and zero-based array position. Use distinct session labels
  when combining runs.
- **replayed** is a boolean. On retry the receipt retains historical trades
  and cancelled lots. Only new_trade_count and newly_cancelled describe fresh
  effects, both zero for retries. See the [session rules](session.md#session-rules-020).
- **book** ends a successful run with the watermark and two arrays, bids and
  asks, each best price first and FIFO within a price. Quantity is the remainder.

## Synthetic workloads

`generate --scenario NAME [--seed N] [--rounds N]` uses an unsigned 64-bit
seed (default 1) and 1 to 1,000,000 rounds (default 1). Every round starts
and ends with an empty book. Commands share a timestamp within each round.
Rounds start 1,000 logical microseconds apart.

| Scenario | Commands per round | Behavior |
| --- | ---: | --- |
| fifo | 10 | Queue eight sells, partially fill the first, then clear the queue |
| sweep | 4 | Post three asks out of price order and cross all three |
| cancel | 4 | Post two sells at one price and cancel both |
| retry | 5 | Retry a fill and a cancellation using the original command IDs |

The generated header adds generator version "1", scenario, seed and rounds
together. These describe provenance. Replay executes the actual rows.
Keep the generated file and the stderr summary with the command count and
FNV-1a 64-bit fingerprint of the generated UTF-8 bytes including LF endings.
This fingerprint detects accidental changes and provides no authentication.


---

📡 free trading signals — daily picks → [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
