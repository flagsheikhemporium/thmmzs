# Verification report design

## Run an explanation

To generate bounded order streams and check properties while comparing
them, start with [deterministic campaigns](fuzz.md).

For a repeatable difference, [check a baseline build](regress.md) with
the same log and mode before calling it a candidate regression.

If a synthetic log ends with a queue change and fills still agree, the
[one-lot probe](probe.md) can test a continuation in a separate copy.

From the repository root after a [test build](build.md), try the normal
candidate and then the deliberate FIFO fault. The second command returns 1.

```sh
build/release/marketreplay explain --input examples/fifo.jsonl
build/release/marketreplay_demo explain --input examples/fifo.jsonl --candidate faulty-fifo --format markdown
```

The default JSON report requires `full,trades` and supplements them with
`aggregate`. Use `--required trades` for a peer that only exposes fills.
Optional modes default to the remaining modes. Specify an explicit list
or `--optional none` to limit the work. Write to a new file with `--output`.
The command reads and validates the entire log before starting fresh replays.
On Linux, `--adapter PATH` replaces the built-in candidate. The first ready
message declares coverage. Required modes run before optional modes, each
in the order full, trades, aggregate. For a peer that exits on an unsupported
request, require only modes it accepts. A disconnected run is invalid and
does not silently reconnect. The peer must advertise the same capabilities
throughout. Each repetition starts a new process.

### Repeatability

All participating modes start with `--repeat 3` fresh comparisons. A mode
that differs gets `--recheck 10` **additional** comparisons. Set the first
count to 2–1000 and the second to 0–1000. To inspect a single run, use
[`compare`](compare.md). These are finite checks, not a proof of determinism.

With the four-command FIFO demo the default schedule gives the following
results. The three checks have independent stopping points.

| Mode | Comparisons | Through | Observation |
| --- | ---: | ---: | --- |
| full | 13 | 3 | The queue starts with 30 instead of 40. |
| trades | 13 | 4 | Maker 30 receives the six-lot fill expected for maker 40. |
| aggregate | 3 | 4 | Level totals agree. Depth cannot identify the maker. |

Each pass compares candidate observations against the first pass in order.
The first pass uses temporary disk space proportional to its serialized
views. For large resting books this can be much larger than the input log.
The input itself is held in memory. The temporary file closes after each
mode. A read or write failure invalidates the check.

On `unstable`, inspect `modes.<mode>.drift` for the earliest differing
command, both attempt numbers and both candidate views. `through_seq` is
the last command reached by **all** completed passes. Each pass also has
its own endpoint. Only a stable `divergence` sets `reduction_allowed` and
`regression_analysis_allowed` in the summary. These flags guide downstream
tools. This command neither runs the reducer nor assigns blame to a version.

Exit 0 indicates agreement, 1 a difference, unstable result or missing required
coverage, 2 invalid arguments or input, and 3 execution errors. Inspect
`summary.status` and the coverage table before interpreting a result.
An invalid invocation can fail before producing a report.

This report compares one offline candidate with one reference on
one immutable input. Read the [FIFO example](../tests/matching/fifo.report.md)
beside its [JSON representation](../tests/matching/fifo.report.json).
The existing [compare output and exit codes](compatibility.md) stay unchanged.

## Read the first page

1. **Where do the observations first differ?** Give the original command
   number, mode, field, reference value and candidate value.
2. **Which new fill changes first?** Give the maker, taker, price and lots
   on both sides when available. A missing fill is a difference too.
3. **What remains unknown?** Name the missing evidence, including unsupported
   views, unobserved suffixes or repeatability still to be checked.

The JSON `kind` distinguishes a hand-written `expectation` from an
`observation` backed by execution records. In an expectation, even
`difference.actual` predicts what the candidate would return. **Never use
an expectation as CI evidence.** Raw output from a different candidate is
useful context only. A generated probe belongs in a separate report with its
own input digest.

## Choose coverage before execution

Declare at least one required mode before inspecting the candidate. Record
each requested mode once, with a boolean `required`. Start from an empty
session for every mode and repetition. Keep [protocol 1](adapter.md)
unchanged. Never derive a missing candidate view from the reference.

| Question | Required | Supplementary | Limit of the conclusion |
| --- | --- | --- | --- |
| Did a queue change precede a different fill? | full, trades | aggregate | Compare two independent replays of the same commands. |
| Did the adapter report the right new fills? | trades | full, aggregate | A trades-only adapter cannot establish the earlier queue order. |
| Did visible depth change? | aggregate | full, trades | Level totals cannot identify the maker. |

An optional mode ruled out before execution stays in the report as
`incomparable` with a reason and zero runs. Omit it from the overall
verdict. A required mode cannot be silently downgraded. Once an optional mode runs, keep
any error, drift or difference in the verdict. Never turn an observed
failure into a skip.

## Decide the result

Apply the following rows in order, first per mode, then across all
participating modes. Keep the individual outcomes, even when a higher
priority result determines `summary.status`. Only a complete observed
`match` can pass a verification gate.

| Status | Decision rule | Evidence and action |
| --- | --- | --- |
| `invalid` | Input error, timeout, malformed response, or missing execution evidence | Preserve failing stage, stderr and original exit code. Discard partial views. |
| `incomparable` | Capability unavailable or rules, units or model settings differ | Identify the unmet condition. No claim about the matching algorithm. |
| `unstable` | Identical runs yield different ordered candidate observations | Link two witnesses, first drift and occurrence counts. Suspend reduction and regression attribution. |
| `divergence` | Comparable runs consistently differ from the reference at the same observation | Show both values and the checked prefix. Check the adapter and the reference before blaming the candidate. |
| `match` | Every participating mode agrees through clean EOF | List covered modes and input count. Claims stop at those fields and commands. |

Distinguish a known unsupported capability **before execution** from a
broken promise. A trades-only declaration cannot satisfy a required queue
check. A peer advertising trades and then omitting a maker ID has produced
an invalid response.

Compare the candidate's ordered views across fresh runs, including empty
effects. Equal exit codes alone cannot establish repeatability. The example schedules three initial runs
per mode and ten additional runs for a mode showing a difference. Preserve
any drift even when later repetitions agree. A single run may show a raw
`compare` difference, but cannot establish reproducibility. Until the
requested repetitions finish, keep the report provisional and out of CI
decisions. Interrupted verification is `invalid`.

## Map raw results to the summary

- Use decimal strings for sequence numbers, IDs, quantities and counts.
  Order by numeric `seq`, including timestamp ties. `through_seq` counts
  the last compared command, including a differing row. Use `"0"` for an
  empty completed input and null when no comparison was possible.
- Copy the [first difference](compare.md) without changing JSON types.
  On divergence, `through_seq` is the raw `seq`. On a match, use raw
  `commands`. Never use the physical line number or batch size as a sequence.
- `first_difference` points to the earliest valid differing mode and
  sequence. For equal sequences use full, trades, then aggregate. Derive
  `first_fill_difference` only from the new-fill comparison in trades mode.
  A historical fill returned on retry is not a new effect.
- A null pointer with a completed matching mode means no such difference
  was found. When coverage is absent or incomplete, add the specific gap to
  `unknown`. For invalid, incomparable or unstable overall results, leave
  both pointers null and retain individual observations for diagnosis.
- The summary and Markdown must agree. When the log stops at command 3
  in the [prefix example](../tests/matching/fifo-prefix.jsonl), full still
  differs at 3, trades matches through 3, and the first fill difference is
  null. With only trades available on the **four-command** input, the first
  observable difference is at 4. Do not infer a queue change at 3.

## Preserve the evidence

The sample paths resolve from the repository root. Identify input by
SHA-256 over the original bytes. The full and truncated logs share a
session name. Record the rule and format versions, units, source revision,
executable fingerprints, runtime, adapter dependencies, declared modes,
batch size, model settings and any seed or fault schedule used.

The JSON observation keeps an inline record per comparison attempt under
`evidence.runs`. Each completed record identifies its mode, attempt, last
sequence and comparison exit code. The first occurrence includes the raw
`report`. For repeats, `report_attempt` points to the earlier attempt in
the same mode. Failures carry an error instead. A comparison exit code is
distinct from the exit status of a child process. Capture adapter stderr
separately and record source revision, dependencies and runtime options
when archiving results. The binary hashes only identify the files read.

`views_sha256` covers the compact JSON of each candidate view in sequence
with sorted object keys, original array order and a single LF after every
view, including empty effects. `frequencies` maps these digests to counts.
Drift detection compares actual rows. If comparison stopped at the first
differing row, repeatability only covers that prefix. Keep private logs
out of published examples.


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
