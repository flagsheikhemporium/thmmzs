# Did this difference appear in the candidate?

On Linux, `marketreplay regress` checks an external candidate against
MarketReplay's reference. Only a repeatable difference triggers a second
check of the baseline against that same reference. Both peers consume the
same saved format-1 bytes in the same observation mode.

## Try the FIFO example

Use a [Release build](build.md) and run from the source root. The included
Python peers model two builds of the same engine. The candidate deliberately
moves a partially filled order to the back of its price level.

```sh
./build/release/marketreplay regress --input examples/fifo.jsonl \
  --adapter "$PWD/examples/acceptance/fifo_bug.py" \
  --baseline "$PWD/examples/acceptance/python_engine.py" \
  --mode full --dir build/version-full
```

Expect exit 1 and `candidate_regression`. Open `build/version-full/summary.md`.
Try the other modes in new directories.

| Mode | Candidate against reference | Baseline against reference |
| --- | --- | --- |
| full | At command 3 the first ask is 30 instead of 40 | Matches all four commands |
| trades | At command 4 maker 30 receives six lots instead of 40 | Matches all four commands |
| aggregate | Depth matches throughout | Skipped |

Compare with the [hand-worked orders](../tests/matching/README.md).
Aggregate depth alone cannot establish who got the trade. For an existing
[reproduction package](repro.md), supply its reduced `input.jsonl` and
use the mode recorded in the manifest. Sequences refer to that file.
Look up the original trigger in the reduction mapping. A synthetic probe
is a separate input.

## Read the result

| Exit | Status | Interpretation |
| --- | --- | --- |
| 0 | `candidate_match` | The candidate matched on this input and mode. No baseline was run. |
| 1 | `candidate_regression` | The candidate differed consistently and the baseline matched. Check the engine, adapter and reference before assigning blame. |
| 1 | `both_diverge` | Both differ from the reference. Inspect both first differences. |
| 1 | `incomparable` | A peer cannot provide the requested mode or uses different rules or format. |
| 1 | `unstable` | Repetitions disagree. Inspect the drift witness and frequencies for that peer. |
| 1 | `inconclusive` | Version attribution is unsupported, for example when identical adapter bytes give conflicting verdicts. |
| 2 | Invalid request or input | Check arguments and the entire command log. |
| 3 | Execution failure | Inspect stderr and any reports for malformed responses, timeouts or failed exits. |

The output directory must be new. `summary.json` mirrors stdout.
`candidate.json` and, when attempted, `baseline.json` each contain an
[observation report](verification-report.md) with executable hashes, run
counts and raw views. Within each report, `candidate_view` refers to that
report's peer. A null baseline means skipped. `same_first_report` is only
set when both diverge. It compares the complete first mismatch reports,
including trigger and both views. The two versions may stop at different
commands. Even identical reports cannot establish a shared cause.

Pass trusted [protocol 1 executables](adapter.md) independently via
`--adapter` and `--baseline`. Each attempt starts with an empty book.
Choose exactly one mode. Both roles share `--batch-size` (default 1),
`--timeout-ms` (5000), `--repeat` (3) and `--recheck` (10 additional
runs on difference). A failing peer must exit cleanly after its last batch.
Repeatability covers only the observed prefix. The tool does not discover
source revisions or pin external libraries. Record commit IDs, configuration
and dependencies separately. Keep private inputs and executable paths out
of public artifacts.


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
