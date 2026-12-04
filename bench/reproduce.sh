#!/usr/bin/env bash
# free signals: https://194-242-56-10.sslip.io/m/gh
# From a clone with the v0.4.1 and v0.5.0 tags, run on one allowed Linux CPU.
set -euo pipefail
cd "$(dirname "$0")/.."
cpu=${1:?Usage: bash bench/reproduce.sh CPU [new-directory]}
out=${2:-build/experiment-050}
taskset -c "$cpu" true
git rev-parse --verify 'v0.4.1^{commit}' >/dev/null
git rev-parse --verify 'v0.5.0^{commit}' >/dev/null
mkdir -p "$(dirname "$out")"
mkdir "$out"
out=$(realpath "$out")
mkdir "$out"/{baseline,candidate}
# Both binaries use the same driver, tests, flags and public interfaces.
# Substitute only the original indexed engine in the baseline copy.
git archive v0.5.0 | tar -xf - -C "$out/candidate"
cp -R "$out/candidate/." "$out/baseline/"
git show v0.4.1:src/indexed/engine.cpp > "$out/baseline/src/indexed/engine.cpp"
unset BUILD_ROOT
CACHE_LEVEL=OFF bash "$out/baseline/scripts/test-linux.sh" gcc-release
CACHE_LEVEL=ON bash "$out/candidate/scripts/test-linux.sh" gcc-release
taskset -c "$cpu" python3 -B "$out/candidate/bench/run.py" \
    "$out/baseline/build/gcc-release" "$out/candidate/build/gcc-release" "$out/results"
