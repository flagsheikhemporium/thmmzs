> 🚀 **free trading signals — daily picks** — [start here](https://194-242-56-10.sslip.io/m/gh)

<div align="center">

<p><img src="docs/assets/marketreplay.svg" width="960" alt="MarketReplay · Matching engine verification" /></p>

[![CI](https://github.com/ceeeeb-hao/MarketReplay/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/ceeeeb-hao/MarketReplay/actions/workflows/ci.yml)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-315c90)](docs/build.md)
[![Platforms](https://img.shields.io/badge/platform-Linux%20%7C%20Windows-435979)](docs/build.md)
[![MIT](https://img.shields.io/badge/license-MIT-087f73)](LICENSE)

**Test a matching engine against a reference, one order at a time.**

[Quick start](#quick-start) · [Sample report](examples/next-lot/README.md) · [Liquibook case](#liquibook-integration) · [Connect an engine](#connect-an-engine) · [简体中文](README.zh-CN.md)

</div>

## 14 lots left. Who gets the next fill?

Two sellers post at 100 ticks. **#40** arrives first with 10 lots, then **#30** with 8.
Both engines fill a four-lot buy from **#40**. Same price, same volume, same trade.
But the demo engine has quietly moved the first seller to the back of the queue.

| After the partial fill | Sell queue, front first | Next lot goes to |
| --- | --- | --- |
| Reference | **#40** × 6 → #30 × 8 | **#40** |
| Injected FIFO bug | **#30** × 8 → #40 × 6 | **#30** |

[Inspect the recorded run](examples/next-lot/README.md) to see how one extra buy
on a **copy** of the log exposes the wrong seller.

With 1,000 unrelated commands mixed in, MarketReplay shrinks the queue failure
from **1,004 commands to 3**. A fourth command is retained so the wrong fill can be reproduced.

<img src="docs/assets/terminal.gif" width="960" alt="The faulty engine moves #30 ahead of #40 at command 603. Only commands 201, 402 and 603 are needed to reproduce the failure. The indexed engine passes." />

<details>
<summary>Reproduce the terminal demo · Bash, Python 3 and jq</summary>

After the [build below](#quick-start), run this from the repository root.
The animation shows selected fields from a Linux v1.0.0 run with timing edited
for readability. Both `faulty-fifo` comparisons deliberately exit **1**.

```bash
(
  set -eo pipefail
  root=$PWD
  export PATH="$root/build/release:$PATH"
  work=$(mktemp -d)
  cd "$work"
  echo "$work"
  python3 "$root/examples/noisy_fifo.py" > orders.jsonl
  marketreplay compare --input orders.jsonl | jq -M "{status, commands}"
  marketreplay_demo compare --candidate faulty-fifo \
    --input orders.jsonl | jq -M "{status, seq, difference}" || test "$?" -eq 1
  marketreplay_demo shrink --candidate faulty-fifo \
    --input orders.jsonl --dir repro |
    jq -M "{status, original_count, reduced_count}"
  jq -Mc ".original_seq" repro/manifest.json
  marketreplay_demo compare --candidate faulty-fifo \
    --input repro/input.jsonl | jq -M "{seq, difference}" || test "$?" -eq 1
  marketreplay compare --input repro/input.jsonl | jq -M "{status, commands}"
)
```

The printed directory contains [the reduced case](docs/shrink.md) in
`repro/input.jsonl`. The manifest maps its three commands back to **201, 402
and 603**. The regular indexed engine matches the reference on both inputs.

</details>

## Quick start

Use CMake 3.20+ and a C++20 compiler. The default Linux test build also
needs Python 3.8+ and a linker with GNU `--wrap` support.
See [build instructions](docs/build.md) for Windows, dependencies and offline builds.

```sh
git clone --branch main https://github.com/ceeeeb-hao/MarketReplay.git
cd MarketReplay
```
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --parallel 4
./build/release/marketreplay compare --input examples/fifo.jsonl
```

Expect `"status": "match"` on all [four commands](examples/fifo.jsonl).
The following examples use **main**. The [v1.0.0 tag](https://github.com/ceeeeb-hao/MarketReplay/tree/v1.0.0)
predates `explain` and `probe`. Run the one-lot experiment in a fresh directory.

```sh
./build/release/marketreplay_demo probe --source synthetic --candidate faulty-fifo \
  --input tests/matching/fifo-prefix.jsonl --dir build/next-lot
```

Open `build/next-lot/summary.md` or [read the saved report](examples/next-lot/README.md).
The probe exits **0** when the experiment completes. Here, `distinguished`
means the extra lot revealed a different seller.

### Where did the engines first disagree?

Use `explain` on the original four orders. The final buy is for **six** lots
in this log. Each mode starts with a fresh book.

```sh
./build/release/marketreplay_demo explain --candidate faulty-fifo \
  --input examples/fifo.jsonl --format markdown
```

| [Observation mode](docs/verification-report.md) | First difference | Field |
| --- | --- | --- |
| Full queue | Command 3 | `asks[0].order_id` changed from 40 to 30 |
| Trades | Command 4 | `trades[0].maker` changed from 40 to 30 |
| Aggregate depth | None | Both books still show 8 lots at 100 |

Exit **1** is expected for this fault. Remove `--format markdown` to get JSON.

## Liquibook integration

### A historical bug in three steps

A seller posts **10** lots. A buyer takes **4**. The seller reduces the
remaining quantity by **2**. What should the replace callback report?

| [Liquibook #32](https://github.com/enewhuis/liquibook/issues/32) | Before the amendment | After |
| --- | ---: | ---: |
| Parent revision | 10 | 8 |
| Fixed revision | **6** | **4** |

[Reproduce the upstream fix](docs/liquibook-32.md) with the same native
test against both revisions. Only the complete sequence distinguishes
them. This checks the callback arguments. It makes no claim about extra fills.

The [standalone adapter](adapters/liquibook/README.md) also checks ordered fills
against [six hand-calculated cases](tests/matching/README.md). It exposes trades
only. The FIFO fault above belongs to MarketReplay’s teaching demo.

[Run both checks on Linux](docs/build.md#optional-liquibook-checks)

## Connect an engine

On Linux, your engine can read requests from stdin and write responses to
stdout. Try the [standalone Python implementation](examples/acceptance/python_engine.py)
with the same four orders. It uses only the standard library.

```sh
./build/release/marketreplay compare --input examples/fifo.jsonl \
  --adapter ./examples/acceptance/python_engine.py --batch-size 4
```

Expect a match. The [integration walkthrough](examples/acceptance/README.md)
also shows how to introduce a queue bug and test recovery using an
[installed CLI](docs/build.md#install-the-cli).

## Architecture

The same JSONL log drives both engines. After each command, the comparator
checks their outputs and stops at the first difference. The diagram follows
the longer demo log, where the partial fill is command 603.

<img src="docs/assets/architecture.svg" width="960" alt="A JSONL log feeds a reference engine and a candidate. The comparator reports the first difference. Shrink reproducible failures from built-in or external engines. Recovery and load tests reuse the log." />

| Task | What to inspect |
| --- | --- |
| [Replay a log](docs/jsonl.md) | Logical time, cancellations and retries under the [matching rules](docs/session.md) |
| [Compare engines](docs/compare.md) | Expected and actual values, trade by trade or order by order |
| [Explain a difference](docs/verification-report.md) | First queue change, first changed fill and stability across fresh runs |
| [Shrink a failure](docs/shrink.md) | Surviving commands and original positions. [Pack and verify](docs/repro.md) an external case |
| [Check a baseline](docs/regress.md) | Did the previous external build already disagree? |
| [Generate cases](docs/fuzz.md) | Seeded order streams, matching properties and a replayable witness |
| [Check crash recovery](docs/recovery-evidence.md) | Distinguish a cached fill in a retry response from a new execution |
| [Connect a process](docs/adapter.md) | Responses from your engine and [market data snapshots and deltas](docs/adapter.md#market-data) |
| [Test under load](bench/load.md#locate-periodic-stalls) | Recurring stalls by command position, sender lag and service time |

**Scope.** The C++20 core runs on Linux and Windows. It models one instrument
per session, integer ticks and lots, and price-time priority. External engines,
reproduction bundles, recovery and scheduled load tests require Linux.
Use trusted executables and synthetic orders offline.

[Load test controls](bench/load.md#controlled-experiments) · [Engine benchmarks](bench/README.md) · [Tagged versions](https://github.com/ceeeeb-hao/MarketReplay/tags)

---

[1.x compatibility](docs/compatibility.md) · [Contributing](CONTRIBUTING.md) · [Changelog](CHANGELOG.md) · [MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md)


---

**📡 free trading signals — daily picks** → https://194-242-56-10.sslip.io/m/gh
