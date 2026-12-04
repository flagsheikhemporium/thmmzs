# Liquibook #32 · quantities after a partial fill

[Issue 32](https://github.com/enewhuis/liquibook/issues/32) concerns an order
replace after a partial fill. The [upstream change](https://github.com/enewhuis/liquibook/commit/871176a7f2b4ca8831b608268fc07300947cf0ca)
changes the two quantities passed to the order book's virtual
`on_replace` hook. The experiment compares that commit with its
[direct parent](https://github.com/enewhuis/liquibook/commit/2427613b32f1667abae68a01df6af9ba8270f8e7).

## Reproduce

From the MarketReplay root on Linux, use a trusted full clone, Git, Bash,
tar, a C++20 compiler and Python 3. The experiment does not need a built
MarketReplay binary.

```sh
git clone https://github.com/enewhuis/liquibook.git build/liquibook-history
bash tests/history/liquibook32.sh build/liquibook-history
```

The [runner](../tests/history/liquibook32.sh) checks the parent relationship
and extracts only the two pinned header trees into a temporary directory.
It compiles the [same witness](../tests/history/liquibook32.cpp) twice.
No upstream source is patched. Every row starts with an empty book.

| Step | Action | Open sell lots |
| --- | --- | ---: |
| 1 | Post a sell for 10 at 100 | 10 |
| 2 | Buy 4 at 100 | 6 |
| 3 | Reduce the sell by 2 without changing its price | 4 |

The maker object retains its original quantity of 10. The expected callback
uses the six lots still open immediately before the replace.

| Actions included | Mask | Parent callback | Fixed callback |
| --- | ---: | --- | --- |
| Post and reduce | 5 | 10 → 8 | 10 → 8 |
| Post, fill and reduce | 7 | 10 → 8 | 6 → 4 |

The mask uses bits 1, 2 and 4 for post, buy and replace. The runner checks
the fill count in lots, number of replace callbacks, and both quantities
for all eight order-preserving subsets. Only mask 7 distinguishes the
revisions. The other subsets include negative controls such as replacing
an absent order. This establishes minimality under deletion for these
three actions only.

The observation is limited to the **callback arguments**. It does not
establish an extra fill or an incorrect internal balance. Format 1 has
no replace command and the [trades adapter](../adapters/liquibook/README.md)
does not expose this hook. Consequently this is an opt-in native experiment,
separate from the random campaign and protocol 1 regression checks.


---

📡 daily picks: [https://194-242-56-10.sslip.io/m/gh](https://194-242-56-10.sslip.io/m/gh)
