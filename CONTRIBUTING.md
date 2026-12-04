# Contributing to MarketReplay

Start with a small synthetic example. Follow the [JSONL format](docs/jsonl.md)
and record the matching rules version. Do not upload production orders, account
identifiers, credentials or proprietary traces.

## Reproduce a discrepancy

1. Record the commit, OS, compiler, CMake version and build type.
2. Include the input or a generator command with its seed and round count.
3. Run the [comparison](docs/compare.md) and include its mode, exit code, first
   differing sequence, expected and actual fields. For a business rule, give
   the hand-calculated result even if both engines agree.

## Before submitting a change

- Use C++20. Keep matching algorithms independent. Shared types and codecs
  belong outside both matching loops. Explain invariants and unusual decisions
  in short comments near the relevant code.
- Format changed C++ lines with clang-format 18 and the root configuration.
  Avoid unrelated formatting changes. With git-clang-format installed, stage
  the edits and inspect `git clang-format --diff --binary clang-format-18`.
- Add a focused regression case. Tests must work with assertions disabled.
  Keep deliberate faults inside the teaching target.
- Run the [Linux test profiles](docs/build.md#linux-test-profiles) or the portable
  CMake steps. Report what was tested and any skipped configurations.
- Document visible changes in the changelog. For performance claims include
  reproducible measurements and verify semantics on the same input first.

Contributions are under the [MIT license](LICENSE). Only submit work you
have permission to distribute under these terms.
