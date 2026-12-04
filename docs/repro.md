# Share an external matching failure

Can a second person reproduce the same first difference without your
source tree or the long log? The Linux tool `scripts/repro.py` packages a
confirmed external `shrink` result and verifies it in a fresh working
directory. It uses Python 3.8+ and the standard library. The CLI, adapter
and their runtime dependencies must be available separately.

After reproducing the failure, [compare two builds](regress.md) using the
reduced log and the original observation mode.

## Export a case

Run from the repository root with the Release CLI. Use new directories.
This teaching peer deliberately changes the priority of a partially filled
order. It imports `python_engine.py` from its own directory.

```sh
cli="$PWD/build/release/marketreplay"
tool="$PWD/scripts/repro.py"
peer="$PWD/examples/acceptance/fifo_bug.py"
helper="$PWD/examples/acceptance/python_engine.py"
bundle="$PWD/build/queue-repro"
python3 examples/noisy_fifo.py > build/noisy.jsonl
"$cli" shrink --adapter "$peer" --mode full --input build/noisy.jsonl \
  --dir build/queue-reduced
python3 -I "$tool" pack --cli "$cli" --adapter "$peer" --dependency "$helper" \
  --source-log build/noisy.jsonl --reduced build/queue-reduced \
  --bundle "$bundle" --synthetic-probe
```

In the three-command reduction, original command 603 exposes order 30
at the head instead of 40. Both engines assign the recorded four-lot fill
to order 40. In the **separate synthetic experiment**, the extra lot goes to
40 in the reference and 30 in the teaching peer. See `probe/summary.md`.

Only pass `--synthetic-probe` for a known synthetic three-command prefix.
It requires a successful new probe at batch size one. An unsupported
prefix or a difference already visible in the recorded fills stops this
export. To keep the actual six-lot fill at original command 804 instead,
repeat the example in fresh directories with `--mode trades` and omit
`--synthetic-probe`. No orders are appended by default.

## Verify from an empty directory

Send the data directory and communicate the **manifest_sha256** printed
by the exporter through a trusted channel. Review the retained data,
including session names and order IDs, before sharing. Obtain trusted
tools independently. Never run a script or adapter from a received case.

For a local trial, use the variables above and paste the printed digest
when prompted. For another machine, set the five variables to absolute
paths to the transferred bundle and trusted files. The installed verifier
is also available under `share/marketreplay/scripts/repro.py`.

```sh
printf 'Trusted manifest SHA-256? '
read -r pin
(
  work=$(mktemp -d) || exit 1
  cd "$work" || exit 1
  python3 -I "$tool" verify --bundle "$bundle" --sha256 "$pin" \
    --cli "$cli" --adapter "$peer" --dependency "$helper"
)
```

Expect exit 0 and status `reproduced` for the same stable **difference**.
A changed result, missing file, changed tool or failed run exits nonzero.
The verifier writes JSON to stdout and diagnostics to stderr. It does
not modify the bundle. Use a trusted offline peer with no side effects.

## Evidence and limits

| File | What to inspect |
| --- | --- |
| `manifest.json` | SHA-256 of the source log, tools, declared dependencies and payloads. Under `reduction`, position i in `original_seq` gives the one-based source sequence for reduced row i. Includes the trigger, signature, rules, compiler, build settings and search limits. |
| `input.jsonl`, `result.json` | Reduced bytes and the confirmed first difference with both observed views. |
| `verification.json` | Fresh required-mode observations at the recorded batch size and timeout. The adapter path is replaced by `external`. |
| `probe/` (optional) | Separate original and extended logs, reports and summaries. The new row has no source sequence. |
| `README.md` | Case-specific instructions and scope. |

Export checks the source header, length, positions and every retained
row, permitting only sequence renumbering. The long log stays with the
sender. The recipient cannot independently establish the history of
omitted rows or the minimality of the case from this package alone.

Before starting the CLI, verification checks the pinned manifest,
fixed inventory, payload hashes, exact executable hashes and each named
dependency. It rejects links and extra files. It builds argument lists
locally and ignores the reducer's shell recipe. It then runs `explain`
on the verified bytes (three initial runs and ten rechecks on difference),
checks the first differing report and compares the newly generated
evidence. If requested, it regenerates the continuation from the prefix
and compares the extended bytes and reports too.

Repeat `--dependency PATH` for additional files with distinct basenames.
The tool checks the specified files, but cannot enforce which libraries
an adapter loads. Supply a compatible interpreter, system libraries and
configuration. Even a rebuild with the same version may have a different
hash. Pinning establishes byte identity only. It provides neither a
signature nor a sandbox. The tool covers external comparison failures,
excluding recovery cases and comparisons that found no difference.


---

📡 Signals: [free trading signals — daily picks](https://194-242-56-10.sslip.io/m/gh)
