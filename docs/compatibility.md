# MarketReplay 1.x compatibility

For an integration, start with the executable and its files. You can replace
the matching engine without linking against a MarketReplay library. The
[Linux acceptance kit](../examples/acceptance/README.md) works with an
installed CLI and Python 3.8+.

## Discover versions

```sh
marketreplay --version
marketreplay --version --json
```

```json
{"adapter_protocol":"1","format":"1","rules":"0.2.0","version":"1.0.0"}
```

The fields are independent. `version` identifies the executable. The file
format and rule set belong in log headers. The adapter protocol belongs in
the handshake. On platforms without process adapters, `adapter_protocol`
is JSON null. In particular, **keep existing format-1 headers unchanged**.

## Stable interfaces

Within 1.x we will keep accepting valid format-1 logs with rules 0.2.0 and
retain the documented meanings and types below. New opt-in formats or modes
must have distinct names or versions. Ignore new informational fields in
reports and discovery output. Ordering of JSON object keys, spacing,
diagnostic prose and CLI help layout can change. Array order is significant.

| Interface | Contract |
| --- | --- |
| [Command logs](jsonl.md) | UTF-8 JSONL header and consecutive commands. Closed set of input fields, canonical decimal strings. |
| [Matching rules](session.md) | One instrument per session, integer ticks and lots, price-time priority, resting price, retries by command ID. |
| [Replay results](jsonl.md#output) | Results header, one receipt per command, then the final book. Historical fills are preserved on retry. Only new effects contribute to trade and cancellation counts. |
| [Comparison](compare.md) | Modes full, trades and aggregate. The top-level status determines whether to read commands or the first difference. |
| [Price-level feed](adapter.md#market-data) | Ordered snapshots and absolute deltas, zero deletes a level. An empty update still advances sequence. |
| [Linux adapter protocol 1](adapter.md) | One resettable process per session, hello/ready, ordered batch/applied, and per-mode views. Extra view fields participate in equality. |
| [Exit codes](#exit-codes) | The meanings below are part of the CLI contract. |

### Receipts and comparisons

Receipt `outcome` is one of `accepted`, `invalid_order`, `duplicate_order`,
`unknown_order`, `already_filled`, `already_cancelled` or `command_conflict`.
`replayed` is a JSON boolean. Order IDs, original and current sequence
numbers, logical times, counts and amounts are decimal strings. A changed
payload under an existing command ID is a fresh conflict at the current
sequence. It does not replace the saved result. See the
[annotated session rules](session.md#session-rules-020) and the
[retry fixture](../tests/history/retry.expected.jsonl).

A comparison returns one JSON object with `header`, `reference`, `candidate`,
`mode`, `scope` and `status`. Use `mode` for automation. The human-readable
`scope` can be reworded.

- `match` includes `commands` as a decimal string, including zero for an empty session.
- `divergence` includes decimal strings `seq` and `line`, an input `context`
  array ending at the trigger, `reference_view`, `candidate_view` and a
  `difference` object. Its `field` uses dots and zero-based bracket indexes.
  `expected` and `actual` retain JSON types. An absent array element is null.
  A structural mismatch can report the enclosing object. See the
  [historical FIFO report](../tests/history/fifo.diff.json).

### Exit codes

| Command | 0 | 1 | 2 | 3 |
| --- | --- | --- | --- | --- |
| compare | Match | Valid difference | Invalid invocation or log | I/O, execution or adapter protocol error |
| shrink | Case exported | No qualifying failure | Invalid invocation or log | Execution error |
| matrix (Linux) | All trials passed | One or more trials failed | Invalid invocation or log | Driver error |
| replay, generate, feed | Success | Failure | — | — |
| verify-recovery, inspect-recovery (Linux) | Success | Failure or mismatch | — | — |
| --help, --version | Success | Output failure where detected | Invalid invocation | — |

A missing or unknown subcommand returns 2. Only use commands available on
the host. A business rejection is a normal receipt. An existing output path
is invalid. Discard partial files or streams after errors. Capture stderr
separately from JSON. The comparison report for exit 1 is intentional.

## Upgrading from 0.x

| Existing artifact | Action |
| --- | --- |
| v0.1 or v0.2 in-memory examples | These releases predate JSONL. Express orders as format-1 rows with a fresh session, command IDs, sequences and logical time. |
| v0.3–v0.9 format-1 logs and replay fixtures | Replay the original command file unchanged. A results file is output and will fail header validation if supplied as input. |
| v0.4 comparison report | Re-run the original input with the same mode. Context alone may omit earlier commands. |
| v0.7 shrink bundle | Preserve the input and order IDs. Reproduce with the recorded version for exact search details. The reduced JSONL remains valid input. |
| v0.8 process adapter | Keep protocol 1. Missing nested fields, unquoted or noncanonical numbers and non-boolean replay flags are protocol errors in 1.0. Correct the encoder if a former divergence now exits 3. |
| v0.9 load report | Preserve the recorded binary hashes, settings, input and environment. Recalibrate on a new host or after a build change. |

Unknown format, rule or generator versions fail at line 1. Missing commands
and backward timestamps fail at the offending row. Do not relabel an
unrecognized file to bypass a version check. Re-export from the original
source or use the matching tagged reader.

## Outside the stability guarantee

The new verification commands on main have their own result and exit
semantics. See [explain](verification-report.md), [probe](probe.md),
[regress](regress.md), [fuzz](fuzz.md) and [explain-recovery](recovery-evidence.md).
For example, a successful probe can **distinguish** two engines and exit 0.
Use the matching command's status field. Pin the source commit or executable
digest for these reports while main and the v1.0.0 tag share a version number.

The internal C++ API and ABI, WAL bytes, snapshots, benchmark output,
search heuristics, bundle metadata, crash diagnostics and teaching faults
can evolve. Keep original command logs. Recovery directories are local
experiments tied to their writer version. There is no live venue connectivity,
exchange certification, distributed recovery or durable delivery contract.

Run `ctest --test-dir build/release -R '^contract[.]' --output-on-failure`
to check [historical files](../tests/history/README.md). On Linux this also
exercises an installed copy and a Python engine using a separate matching
implementation. Automated checks do not establish independent human usability.


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
