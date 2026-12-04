# Liquibook trade adapter

Run the upstream [Liquibook order book](https://github.com/enewhuis/liquibook/tree/891f39d0cfe78f8202535da75af9a6b4480eeeaa)
as a [protocol 1](../../docs/adapter.md) process. MarketReplay sends one
command at a time. The adapter returns only the ordered **new fills** from
that command. It has its own CMake project and links no MarketReplay engine.
The normal build needs no Liquibook checkout.

## Build separately

Use CMake 3.20+, C++20, nlohmann/json 3.11+ and Python 3.8+ for tests.
The adapter uses Liquibook's template headers directly. No upstream example
programs or libraries need building. From the MarketReplay root on Linux,
start with a fresh dependency directory.

```sh
rev=891f39d0cfe78f8202535da75af9a6b4480eeeaa
src="$PWD/build/vendor/liquibook"
git clone --no-checkout https://github.com/enewhuis/liquibook.git "$src"
git -C "$src" checkout --detach "$rev"

cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/release --target marketreplay --parallel

cmake -S adapters/liquibook -B build/liquibook -DCMAKE_BUILD_TYPE=Release \
  -DLIQUIBOOK_SOURCE_DIR="$src" -DJSON_INCLUDE_DIR="$PWD/build/release/deps"
cmake --build build/liquibook --parallel
ctest --test-dir build/liquibook --output-on-failure
```

If a nlohmann_json CMake package is installed, omit `-DJSON_INCLUDE_DIR`.
Otherwise point it to the directory containing `nlohmann/json.hpp`.
The command above reuses the [CLI build's fallback header](../../docs/build.md).
For an offline adapter build, supply both source trees locally and skip the
clone and CLI build. Set `-DBUILD_TESTING=OFF` on the adapter to omit Python.
The standalone protocol tests also run on Windows. The MarketReplay process
driver requires Linux.

CMake checks a SHA-256 chain over `license.txt` and the sorted `src/book/*.h`
files against the pinned revision. A changed header or notice fails configuration.
To change revisions, review the callback contract and license before updating
the pin, fingerprint and tests together.

## Check a fill

```sh
mr="$PWD/build/release/marketreplay"
peer="$PWD/build/liquibook/marketreplay_liquibook"
"$mr" compare --adapter "$peer" --mode trades --batch-size 1 --input examples/fifo.jsonl
"$mr" explain --adapter "$peer" --required trades --batch-size 1 \
  --input examples/fifo.jsonl --format markdown
```

In this example order 40 should supply four lots to 20 and then six lots
to 10, both at 100 ticks. A match covers only those observed trade streams,
including the two initial empty arrays. The adapter exposes no queue, receipt,
active IDs or depth. The default `explain` requires full queues and will
report insufficient coverage unless you specify `--required trades`.

Run the [six hand-checked cases](../../tests/matching/README.md) to keep
the original callbacks and compare results alongside the separate Python
teaching fault. The runner also checks the missing required queue view.

## Inspect the original callbacks

For a single pass with synthetic data, opt into a diagnostic stream on stderr.

```sh
MARKETREPLAY_LIQUIBOOK_TRACE=1 "$mr" compare --adapter "$peer" \
  --mode trades --batch-size 1 --input examples/fifo.jsonl \
  2>build/liquibook/fifo-callbacks.jsonl
```

A successful trace starts with the pinned revision and input header, then
records the original command, acknowledgement and ordered `on_fill` arguments
for each response. A fresh process starts another header. On error, stderr
may include diagnostics. Keep traces private if the input is sensitive.

| [OrderListener callback](https://github.com/enewhuis/liquibook/blob/891f39d0cfe78f8202535da75af9a6b4480eeeaa/src/book/order_listener.h) | Protocol field |
| --- | --- |
| `order` (inbound order ID) | `taker` |
| `matched_order` (resting order ID) | `maker` |
| `fill_qty` | `quantity` in lots |
| `fill_price` | `price` in ticks |

The handle points to the original order object for its entire lifetime.
IDs are preserved without renumbering. Only the order listener supplies fills.
Equal-price fills remain separate and in callback order. A cancellation
passes the original handle back to Liquibook. The callback confirms acceptance,
but a trades-only result cannot independently establish the cancelled quantity.
Use a follow-up crossing order to observe its effect.

## Supported subset

Use [random limit-order scenarios](../../docs/fuzz.md) for trade checks.
The [historical replace callback experiment](../../docs/liquibook-32.md)
uses a separate native witness and two older upstream revisions.

- One empty book per process and one instrument per [format 1](../../docs/jsonl.md)
  log, rules 0.2.0, one command per batch. Sequence starts at 1. Time may tie.
- Ordinary buy and sell limit orders. Positive integer ticks and lots up to
  `INT64_MAX`. Unique unsigned 64-bit command IDs and unique new order IDs,
  including across completed and cancelled orders.
- Cancel only a live order's entire remaining quantity. No retries, replace,
  stops, special time-in-force or simulated business rejections.
- Unsupported commands, rejected cancels, protocol errors and callback
  failures terminate the peer without publishing an observation for that
  command. Treat the run as invalid. Only a successful process exchange can
  provide evidence about matching.

## Distribution

The upstream [Liquibook license](https://github.com/enewhuis/liquibook/blob/891f39d0cfe78f8202535da75af9a6b4480eeeaa/license.txt)
belongs to Object Computing, Inc. The adapter build copies the original
notice to `Liquibook-license.txt`. Include it with distributed binaries
alongside `LICENSE` and `THIRD_PARTY_NOTICES.md` from the build directory.
Keep the corresponding JSON library notice if supplying another version.
