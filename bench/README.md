# v0.5.0 · Is a cached price level worth its space?

**Decision: keep the existing index by default.** The optional index improved
both multi-level cancellation workloads in all ten pairs. On the single-price
queue it lost throughput in seven pairs. The sweep result was mixed and its
P99 rose. These are measurements on one host and synthetic workloads.

## What changed

The baseline maps a live order ID to a FIFO iterator. A cancellation then
finds the price level in the ordered map. The candidate stores that level's
iterator alongside the order iterator. Each resting order now carries one
extra iterator, even when it will trade without a cancellation. Map and list
iterators survive unrelated erases. Both must be retired before their
respective nodes are erased.

Configure with `-DMARKETREPLAY_CACHE_LEVEL=ON` to opt in, or set
`CACHE_LEVEL=ON` for the Linux test script. The reference engine is unchanged.
The baseline source is [v0.4.1](https://github.com/ceeeeb-hao/MarketReplay/blob/v0.4.1/src/indexed/engine.cpp),
identical to v0.4.0 for this file. Both builds use the v0.5.0 driver and tests.

## Reproduce on Linux

Use a clone with both tags, Git, tar, util-linux, Python 3.12 and the
[Linux build dependencies](../docs/build.md#linux-test-profiles). From the root,
choose a permitted CPU and a new output directory. The script leaves the
checkout intact and builds two separate trees.

```sh
git fetch --tags
taskset -pc $$
JOBS=4 bash bench/reproduce.sh 4 build/experiment-050
python3 -B bench/run.py build/experiment-050/results/samples.jsonl
```

To inspect the published run without building, run
`python3 -B bench/run.py bench/results/samples.jsonl`. The
[manifest](results/manifest.json) includes complete SHA-256 digests of the
generated inputs. Verify those before comparing results across machines.
[Raw samples](results/samples.jsonl) include every batch duration and each
process's summary. Never use these numbers as CI thresholds.

## Inputs

Each log uses one instrument, one continuous session and seed 42. Every round
starts and ends with an empty book. Command history persists between rounds.
Resting orders are one-lot asks. Peak depth counts live orders, not levels.

| Workload | Rounds | Orders | Cancels | Cancel share | Peak depth | Levels |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cancel | 16 | 4,096 | 4,096 | 50% | 256 | 1 |
| dense | 64 | 4,096 | 4,096 | 50% | 64 | 8 |
| sparse | 64 | 4,096 | 4,096 | 50% | 64 | 64 |
| sweep | 256 | 8,448 | 0 | 0% | 32 | 32 |

The first three profiles cancel every resting order in shuffled order.
Dense and sparse share insertion and cancellation permutations. Sparse prices
are 1,009 ticks apart. Sweep inserts 32 prices in shuffled order and buys
all 32 lots in one command, producing 8,192 trades across the run.

## Results on 2026-12-16

CloudLab, Intel Xeon D-1548, Ubuntu 24.04.5 x86-64, Linux 6.8.0-149,
GCC 13.3.0, libstdc++6 14.2, CMake 3.28.3, nlohmann/json 3.11.3,
Python 3.12.3. Release flags included `-O3 -DNDEBUG -std=c++20`.
The driver and children ran on logical CPU 4 with the schedutil governor.
SMT was enabled. The sibling CPU and clock frequency were not isolated.

Throughput is millions of commands per second. Each column shows the median
of ten process summaries per implementation. Change is the median of **paired
ratios** minus one, so it can differ from the ratio of displayed medians.
A/A is the median absolute relative difference of five baseline pairs.

| Input | Baseline | Cached | Change | Faster pairs | A/A |
| --- | ---: | ---: | ---: | ---: | ---: |
| cancel | 4.348 | 3.971 | −9.13% | 3/10 | 1.84% |
| dense | 3.775 | 4.000 | +6.16% | 10/10 | 0.22% |
| sparse | 2.962 | 3.210 | +8.38% | 10/10 | 0.89% |
| sweep | 2.071 | 2.072 | −2.51% | 5/10 | 1.15% |

Sweep delivered 2.008 vs 2.009 million trades/s. The other inputs produced
no trades. A single level gives little search work to eliminate. Extra index
storage is a plausible cost, but this experiment does not isolate cache misses.
A/A is a noise indicator, not a confidence interval.

The following columns show baseline / cached. Latencies are the medians of
per-process nearest-rank percentiles. Each sample covers 8,192 commands
(8,448 for sweep). The median back-to-back clock reading was 23 ns in all
groups. It has not been subtracted.

| Input | P50 ns | P99 ns | Scalar new calls | Peak RSS KiB |
| --- | ---: | ---: | ---: | ---: |
| cancel | 225 / 233 | 357 / 385.5 | 20,520 / 20,520 | 19,266 / 19,278 |
| dense | 245.5 / 230.5 | 385 / 376 | 21,015 / 21,015 | 19,246 / 19,268 |
| sparse | 312.5 / 286.5 | 505.5 / 485.5 | 24,599 / 24,599 | 19,244 / 19,282 |
| sweep | 284 / 274 | 5,819 / 6,597 | 43,287 / 43,287 | 24,162 / 24,264 |

| Input | Parse complete log, ms | Encode all receipts, ms |
| --- | ---: | ---: |
| cancel | 36.78 / 36.94 | 51.33 / 52.48 |
| dense | 36.67 / 36.75 | 52.17 / 52.43 |
| sparse | 37.10 / 36.89 | 51.92 / 52.61 |
| sweep | 46.27 / 46.68 | 71.75 / 73.96 |

## Measurement boundaries

1. Both builds passed 26 tests. Each log passed full and aggregate comparison
   against the reference before timing. All 120 process summaries had zero
   rejects and agreed on trade count and receipt fingerprint per input.
   The digest covers concatenated receipt JSON. It excludes the final book
   and cannot replace the per-command comparisons.
2. For each input, five A/A pairs precede ten alternating AB/BA pairs.
   Each process reads the file into memory, warms the parser and engine
   with one full pass and exercises receipt encoding. Parse time includes
   validation and storing commands and original JSON rows.
3. Seven independent batches each use a fresh engine. Commands/s uses the
   median elapsed time. This includes virtual dispatch, matching, history,
   receipt creation and destruction. Engine construction and destruction,
   file I/O, comparison, per-command timing and JSON are outside the batch.
   A separate fresh pass records latency. This is a closed-loop microbenchmark.
4. A final pass retains receipts for encoding. On supported 64-bit Linux
   static builds, the linker wraps scalar operator new in linked objects.
   Counts cover this apply pass only and exclude shared-library internals,
   aligned allocation and direct malloc. The wrapper is also present in
   timed builds. Encoding measures JSON strings in memory without file writes.
   Linux VmHWM includes the whole process, input, stored receipts and output.
   Missing counters are JSON null. No engine-only memory claim is implied.
