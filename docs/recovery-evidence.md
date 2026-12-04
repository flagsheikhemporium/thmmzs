# Did the retry trade again?

On Linux, `explain-recovery` runs the [single-writer crash experiment](recovery.md)
and records the selected command before the crash, after restart and on
redelivery. For an external protocol 1 peer it can only observe the exchange
of messages. These are separate experiments.

## Follow a buy through a crash

From a [Release build](build.md), use a new directory for each experiment.

```sh
mr=./build/release/marketreplay
"$mr" explain-recovery --input examples/fifo.jsonl --crash-at 3 \
  --stage after-sync --dir build/buy-synced
cat build/buy-synced/summary.md
```

The writer syncs the WAL before applying the order in memory. In this
example, command 103 buys four lots at 100 from order 40. The child stops
after sync. The parent has received two acknowledgements. Recovery loads
three commands before the parent retries position 3.

| Evidence | What it shows |
| --- | --- |
| `before_crash` | The child entered delivery and completed WAL sync. It had not applied this command in memory. The parent had no ACK for position 3. |
| `verification.recovered.watermark` | The independent reader found position 3 on disk before any retry. |
| `retry.receipt.trades` | The reply contains the original fill from maker 40 to taker 20. |
| `retry.new_trades` | The retry produced no new fills. |
| `verification.duplicate_trades` | Zero duplicate trade identities over the entire experiment. |

The parent observes ordered pipe markers from the target delivery and the
writer hooks. It stops the child with SIGKILL at the selected boundary.
This harness has one outstanding command and no real network client.
The recovery reader obtains its checkpoint from the journal and snapshots.
It checks the recovered prefix, resumes the log, then recovers a second
time and compares the final state with uninterrupted execution.

### Vary the crash point

Keep the four-command FIFO input and position 3 fixed. Change the stage
and output directory. The table lists the target buy's effects on retry.

| Stage | ACK through | Recovered through | New fills on retry |
| --- | ---: | ---: | --- |
| before-write or mid-frame | 2 | 2 | One four-lot fill |
| after-sync or after-apply | 2 | 3 | Zero |
| after-ack or any snapshot stage | 3 | 3 | No retry |

A new fill after a torn frame is expected here. The recovered prefix
does not include that buy. For snapshot timing and storage assumptions
see the [crash matrix](recovery.md#crash-matrix).

### Distinguish a repeated command from a repeated log position

```sh
"$mr" explain-recovery --input examples/session.jsonl --crash-at 4 \
  --stage mid-frame --dir build/repeated-cancel
```

Position 4 repeats the cancel at position 3 with the same command ID.
The restart discards the incomplete frame at position 4. Redelivery
appends the missing position, so `retry.position_already_recovered` is
false. The command ID is already cached, so `retry.receipt.replayed`
is true. The receipt still lists six cancelled lots. The retry cancels
zero additional lots. This distinction also matters for historical fills.

## Observe a protocol 1 peer

```sh
"$mr" explain-recovery --input examples/fifo.jsonl --dir build/peer-evidence \
  --adapter "$PWD/examples/acceptance/python_engine.py" --mode full --timeout-ms 5000
```

Supply a trusted, offline [adapter](adapter.md). Choose `full` (default)
or `trades`. The driver validates the entire log, then sends one command
per batch to a fresh peer. It never reconnects or retries. There is no
crash injection, correctness comparison or WAL reader for this mode.

- `sent` counts complete command frames written to the local socket.
  `applied_replies` counts structurally valid, sequenced responses.
  Even a valid reply supplies no persistence evidence.
- A timeout during the third command after two replies leaves that
  command's application and business effects unknown. Inspect
  `outstanding.command`. Never treat a missing response as proof of loss.
- A handshake timeout has no sent command. A shutdown timeout after
  all replies has no outstanding command. Both fail the run.
- `durability` remains `unknown` and `recovery_verified` remains false
  even when every response arrives. The [automated checks](../tests/recovery_explain.py)
  exercise each timeout location and a malformed acknowledgement.

## Output and exit status

The new directory contains the original bytes in `input.jsonl`,
`report.json` (also stdout) and `summary.md`. Local runs additionally
retain the **final** journal under `state/`. Use `inspect-recovery` on
that subdirectory. The JSON field `verification` contains the original
`verify-recovery` result, including the earlier pre-retry snapshot.
When the parent already received the ACK, `retry` is null.

Exit 0 means a local verification matched or an external observation
completed. Exit 1 indicates a recovery mismatch or incompatible external
coverage. Invalid arguments or input return 2. Transport, protocol and
other execution errors return 3. Reports for adapter timeouts and invalid
responses retain partial evidence. For failures before report generation,
check stderr and use a new directory for the next run. These experiments
cover process interruption only and give no power-loss or replication guarantee.


---

📡 free trading signals — daily picks → [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
