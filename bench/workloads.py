# 📡 Signals → https://194-242-56-10.sslip.io/m/gh
"""Create deterministic format-1 logs and print their input manifest."""
import hashlib
import json
import random
import sys
from pathlib import Path

profiles = [("cancel", 256, 16), ("dense", 64, 64),
            ("sparse", 64, 64), ("sweep", 32, 256)]


def generate(name, depth, rounds, destination):
    rng = random.Random(42)
    rows = [dict(type="header", format="1", rules="0.2.0", session=name,
                 instrument="TEST", price_unit="tick", quantity_unit="lot")]
    cancels = 0

    def send(oid, **fields):
        seq = str(len(rows))
        rows.append(dict(seq=seq, time_us=seq, command_id=seq, order_id=str(oid), **fields))

    for _ in range(rounds):
        first = len(rows)
        # Identical arrival and cancellation permutations for dense and sparse.
        order = list(range(depth))
        rng.shuffle(order)
        for i, slot in enumerate(order):
            price = {"cancel": 100, "dense": 100 + slot % 8,
                     "sparse": 100 + slot * 1009, "sweep": 100 + slot}[name]
            send(first + i, type="new", side="sell", price=str(price), quantity="1")
        if name == "sweep":
            send(len(rows), type="new", side="buy", price=str(99 + depth), quantity=str(depth))
        else:
            rng.shuffle(order)
            for offset in order:
                send(first + offset, type="cancel")
                cancels += 1

    data = "".join(json.dumps(row, separators=(",", ":")) + "\n" for row in rows).encode()
    (destination / (name + ".jsonl")).write_bytes(data)
    return dict(depth=depth, commands=len(rows) - 1, cancels=cancels,
                orders=len(rows) - 1 - cancels, sha256=hashlib.sha256(data).hexdigest())


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    folder.mkdir(parents=True, exist_ok=True)
    print(json.dumps({name: generate(name, depth, count, folder)
                      for name, depth, count in profiles}, indent=2))
