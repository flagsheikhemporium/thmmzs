# Frozen compatibility cases

The opt-in [Liquibook #32 witness](../../docs/liquibook-32.md) checks
upstream revisions separately. It is outside the frozen CLI fixtures.

The [CTest check](../history.cmake) pins these inputs and outputs by SHA-256.
It runs without Git history or network access. JSONL output is tested byte
for byte. The comparison report is checked as a JSON value.

| Origin | Artifact | What a change would break |
| --- | --- | --- |
| [v0.3.0](https://github.com/ceeeeb-hao/MarketReplay/tree/v0.3.0) | Existing [FIFO](../../examples/fifo.jsonl) and [session](../../examples/session.jsonl) logs with their [FIFO](../fifo.expected.jsonl) and [session](../session.expected.jsonl) results | Price-time priority, cancellation and retry semantics |
| v0.3.0 | [retry.jsonl](retry.jsonl), [retry.expected.jsonl](retry.expected.jsonl) | Generator 1, original fills versus fresh effects |
| [v0.4.0](https://github.com/ceeeeb-hao/MarketReplay/tree/v0.4.0) | [fifo.diff.json](fifo.diff.json) | First divergent queue entry and report structure |
| [v0.8.0](https://github.com/ceeeeb-hao/MarketReplay/tree/v0.8.0) | [depth.jsonl](depth.jsonl) | Discarding a gap-crossing update and resuming after a snapshot |

The four files here were produced by the tagged programs on Linux. To
reproduce them from a clone with tags, run the following in Bash from the
repository root. Use a local filesystem and CMake with C++20 support.

```sh
set -eu
out=$(mktemp -d)
for v in v0.3.0 v0.4.0 v0.8.0; do
  mkdir "$out/$v"
  git archive "$v" | tar xf - -C "$out/$v"
  cmake -S "$out/$v" -B "$out/$v/build" -DCMAKE_BUILD_TYPE=Release
  cmake --build "$out/$v/build" --parallel 2
done
"$out/v0.3.0/build/marketreplay" generate --scenario retry --seed 42 --rounds 2 > "$out/retry.jsonl"
"$out/v0.3.0/build/marketreplay" replay --input "$out/retry.jsonl" > "$out/retry.expected.jsonl"
rc=0
"$out/v0.4.0/build/marketreplay_demo" compare --candidate faulty-fifo \
  --input "$out/v0.4.0/examples/fifo.jsonl" > "$out/fifo.diff.json" || rc=$?
test "$rc" = 1
"$out/v0.8.0/build/marketreplay" feed --input "$out/v0.8.0/examples/fifo.jsonl" \
  --drop-at 2 > "$out/depth.jsonl"
for f in retry.jsonl retry.expected.jsonl fifo.diff.json depth.jsonl; do
  cmp "$out/$f" "tests/history/$f"
done
```

Do not refresh the historical files with the current implementation. Add
a new fixture when introducing a new contract.
