# v0.6.0 · Can an acknowledged order survive a writer crash?

On Linux, `verify-recovery` starts a single writer, kills it at a chosen
command boundary, reconstructs state from disk, retries any outstanding
request and checks the final state against uninterrupted execution. This is
a local verification harness for synthetic inputs. It does not implement a
production exchange, replication or power-loss testing.

For a per-command timeline and a breakdown of historical fills versus
new effects, see [Explain a recovery](recovery-evidence.md). The same
tool can also record what remains unknown after an adapter timeout.

## Run an experiment

Use a fresh directory for each run. Omit `--dir` to use temporary storage.
The input uses the existing [format 1](jsonl.md).

```sh
./build/release/marketreplay verify-recovery --input examples/fifo.jsonl --crash-at 3 --stage after-sync --dir build/crash-demo
./build/release/marketreplay inspect-recovery --dir build/crash-demo
```

The first command stops after syncing the first buy. The parent observed
two acknowledgements. The recovered prefix has three commands and the
sell queue is still 40 × 6 followed by 30 × 8. The parent retries command
3 with its original input position, obtains the previous result without
repeating the fill, then submits command 4. Selected report fields:

```json
{
  "acknowledged": 2,
  "crash_at": 3,
  "duplicate_deliveries": 1,
  "duplicate_trades": 0,
  "final_watermark": 4,
  "retried": true,
  "stage": "after-sync",
  "status": "match",
  "trades": 2
}
```

`recovered` describes the state **before** retries. It includes the selected
snapshot sequence, number of commands applied from the WAL, incomplete tail
byte count, rejected snapshots, cache size, closed order count and both
queues. The directory retained on success contains the **final** journal.
The second command reads that directory without opening the original input
or changing any files. It reports watermark 4 and just one ask, ID 30 × 8.
Use an offline, trusted directory with no other writers. Inspection alone
cannot tell how many acknowledgements a client received.

Both commands write JSON to stdout or a new `--output FILE`. Success exits
0. An invalid scenario, storage error or failed check exits 1 with diagnostics
on stderr. Discard partial output. The worker's expected SIGKILL is part of
the test, not a failing command.

## Crash matrix

`--crash-at N` names the one-based input sequence. A checkpoint is published
in slot 0 at K = floor(N/2) when K is positive. Snapshot stages attempt a
new checkpoint in slot 1 after acknowledging N. K = 0 means start empty.

| Stage | Last observed ACK | Recovered sequence | Snapshot cutoff |
| --- | ---: | ---: | ---: |
| before-write | N−1 | N−1 | K |
| mid-frame | N−1 | N−1 | K |
| after-sync | N−1 | N | K |
| after-apply | N−1 | N | K |
| after-ack | N | N | K |
| snapshot-write | N | N | K |
| before-rename | N | N | K |
| after-rename | N | N | N |

The child sends one acknowledgement byte per completed command over a pipe.
Only one request can be outstanding. At the requested boundary it signals
the parent and pauses. The parent sends SIGKILL and verifies the exit status.
The after-rename case is before the directory sync. A live kernel still sees
the rename after process death. There is no corresponding power-loss claim.

## Checks and retry semantics

1. Run the indexed engine without failure and check every receipt against
   the linear reference. Save the expected prefix and final state separately
   from the journal.
2. Recover a fresh indexed engine using only the journal directory. Check
   the exact prefix before allowing a retry. Checkpoint equality includes
   FIFO order, remaining lots, closed IDs with reasons, cached command
   payloads and original results, ordered trades and the sequence watermark.
3. If N was not acknowledged, retry that transport delivery. A complete
   record at N must match its sequence, command ID and payload. Return its
   historical result without advancing the watermark. An incomplete frame
   is truncated and synced before the command is appended again. Ordinary
   JSONL retries at a **new** sequence retain the existing session rules.
4. Continue the suffix, compare final checkpoints, then reopen the files
   and check again. Verify final queues, price totals and live IDs against
   the reference. Trade identity is session, original sequence and zero-based
   fill index. The report counts committed positions redelivered by the
   harness separately from duplicate trade effects. The harness does not
   model a message broker. External consumers still need idempotent handling.

## Disk format and limits

All files use a 24-byte little-endian frame header followed by at most
64 MiB of UTF-8 JSON. The private storage codec reads integer values directly
in C++. The public command log keeps its decimal strings.

| Offset | Bytes | Field |
| ---: | ---: | --- |
| 0 | 4 | MRW1 for WAL or MRS1 for snapshot |
| 4 | 4 | Payload length |
| 8 | 8 | Command sequence or snapshot cutoff |
| 16 | 4 | CRC-32 of payload |
| 20 | 4 | CRC-32 of header bytes 0 through 19 |

- **WAL.** Frame zero stores session metadata and rule version. Each subsequent
  frame stores a command ID and payload. Logical pacing is irrelevant to the
  matching state. Write loops handle short writes and EINTR. Sync precedes
  apply, which precedes ACK. A failed sync leaves the write outcome uncertain.
  Stop using that writer. A complete visible command may be recovered even
  if the client never received an ACK.
- **Snapshots.** Serialize value state, rules and the WAL prefix CRC. Sync
  and verify the temporary file, rename it within the same directory and
  sync the directory. Restore by rebuilding the live index and level totals
  from FIFO rows, never by submitting the snapshot as fresh orders.
- **Recovery.** Retain and validate the entire WAL. Only a recognizable
  incomplete last frame is ignored. A checksum error, gap, version mismatch
  in the WAL or intact checkpoint ahead of the log stops recovery. Choose
  the newest usable snapshot bound to this prefix and apply only later
  commands. A bad snapshot may fall back to another slot or the complete
  WAL. Temporary snapshots are ignored. CRCs detect accidental changes and
  provide no authentication.

The experiment reads the complete input and WAL into memory. The log is
never compacted. A valid prefix by itself cannot prove that no complete
records were lost after its last known checkpoint. That check requires
independent evidence such as the parent's ACK history. The harness makes
no guarantees for disk loss, malicious files, concurrent writers or network
filesystems. Prefer local temporary storage on a lab node.

Run the focused suite with
`ctest --test-dir build/release -R '^recovery[.]' --output-on-failure`.
The tests include a fresh inspection after deleting the source log,
truncated frames, checksum damage, missing sequences, fallback between
snapshots, retry conflicts, numeric limits and test-only write/fsync faults.


---

[📡 free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
