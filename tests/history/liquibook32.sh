#!/usr/bin/env bash
# Supply a trusted upstream clone. No network or changes to the checkout.
set -euo pipefail
repo=${1:?expected a local Liquibook clone}
root=$(cd "$(dirname "$0")" && pwd)
old=2427613b32f1667abae68a01df6af9ba8270f8e7
fix=871176a7f2b4ca8831b608268fc07300947cf0ca
test "$(git -C "$repo" rev-parse "$fix^")" = "$old"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
for rev in "$old" "$fix"; do
    mkdir "$tmp/$rev"
    git -C "$repo" archive "$rev" src/book | tar -xf - -C "$tmp/$rev"
    "${CXX:-c++}" -std=c++20 -I"$tmp/$rev/src" "$root/liquibook32.cpp" -o "$tmp/check"
    "$tmp/check" > "$tmp/$rev.txt"
    echo "$rev  mask filled callbacks before after"
    cat "$tmp/$rev.txt"
done
python3 - "$tmp/$old.txt" "$tmp/$fix.txt" <<'PY'
import sys
from pathlib import Path
for name, pair in zip(sys.argv[1:], [(10, 8), (6, 4)]):
    rows = Path(name).read_text().splitlines()
    expected = []
    for mask in range(8):
        filled = 4 if mask & 3 == 3 else 0
        replaced = int(mask & 5 == 5)
        before, after = pair if mask == 7 else (10, 8) if replaced else (0, 0)
        expected.append(f"{mask} {filled} {replaced} {before} {after}")
    if rows != expected:
        sys.exit(f"unexpected callback trace for {name}: {rows}")
print("PASS: only the three-action sequence distinguishes the callbacks")
PY
