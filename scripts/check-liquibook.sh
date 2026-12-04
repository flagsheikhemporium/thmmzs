#!/usr/bin/env bash
# 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
# Optional Linux integration. Read pinned objects without changing the caller's checkout.
set -euo pipefail
if [[ $# != 3 ]]; then
    echo "usage: bash scripts/check-liquibook.sh CLI_BUILD LIQUIBOOK_CLONE NEW_DIR" >&2
    exit 2
fi
build=$(realpath -e "$1")
upstream=$(realpath -e "$2")
mr="$build/marketreplay"
test -x "$mr"
mkdir -- "$3"
out=$(realpath -e "$3")
cd "$(dirname "$0")/.."
revision=891f39d0cfe78f8202535da75af9a6b4480eeeaa
src=$(mktemp -d)
trap 'rm -rf -- "$src"' EXIT
git -C "$upstream" archive "$revision" license.txt src/book | tar -xf - -C "$src"

cmake -S adapters/liquibook -B "$src/build" -DCMAKE_BUILD_TYPE=Release \
    -DLIQUIBOOK_SOURCE_DIR="$src" -DJSON_INCLUDE_DIR="$build/deps"
cmake --build "$src/build" --parallel 2
ctest --test-dir "$src/build" --output-on-failure --no-tests=error
peer="$src/build/marketreplay_liquibook"
python3 -B tests/matching/run.py --cli "$mr" --liquibook "$peer" --output "$out/matching"

# Trades alone can distinguish the continuation but cannot reveal queue order.
"$mr" probe --source synthetic --input tests/matching/fifo-prefix.jsonl \
    --dir "$out/probe" --adapter "$peer" > "$out/probe.json"
python3 - "$out/probe.json" <<'PY'
import json, sys
from pathlib import Path
result = json.loads(Path(sys.argv[1]).read_bytes())
fill = [{"maker": "40", "taker": "50", "quantity": "1", "price": "100"}]
if (result["status"] != "not_distinguished" or result["prediction"] is not None or
        result["experiment"]["observed"] != dict(seq="4", reference=fill, candidate=fill)):
    sys.exit("unexpected Liquibook one-lot observation")
PY
"$mr" fuzz --adapter "$peer" --mode trades --profile limit --seed 42 \
    --scenarios 20 --dir "$out/random" > "$out/random.json"
bash tests/history/liquibook32.sh "$upstream" | tee "$out/replace.log"
echo "Passed Liquibook integration at $revision and historical replace checks"
