#!/usr/bin/env python3
"""Protocol 1 peer using only the Python standard library and validated driver input."""
import json
import sys


class Book:
    def __init__(self):
        self.open = {}
        self.closed = {}
        self.history = {}

    def queue(self, side):
        # Sort by numeric price and input sequence, never by the string ID.
        sign = 1 if side == "sell" else -1
        orders = (o for o in self.open.values() if o["side"] == side)
        return sorted(orders, key=lambda o: (sign * o["price"], o["priority"]))

    def partial_fill(self, maker, seq):
        pass  # Remaining quantity retains its original place.

    def apply(self, row):
        oid = row["order_id"]
        if row["type"] == "cancel":
            order = self.open.pop(oid, None)
            if order is None:
                return self.closed.get(oid, "unknown_order"), 0, 0, []
            self.closed[oid] = "already_cancelled"
            return "accepted", 0, order["quantity"], []

        price, remaining = int(row["price"]), int(row["quantity"])
        if price <= 0 or remaining <= 0:
            return "invalid_order", 0, 0, []
        if oid in self.open or oid in self.closed:
            return "duplicate_order", 0, 0, []

        trades = []
        buying = row["side"] == "buy"
        for maker in self.queue("sell" if buying else "buy"):
            limit = maker["price"]
            if (buying and price < limit) or (not buying and price > limit):
                break
            size = min(remaining, maker["quantity"])
            mid = maker["order_id"]
            trades.append(dict(maker=mid, taker=oid, quantity=str(size), price=str(limit)))
            remaining -= size
            maker["quantity"] -= size
            if maker["quantity"]:
                self.partial_fill(maker, int(row["seq"]))
            else:
                del self.open[mid]
                self.closed[mid] = "already_filled"
            if not remaining:
                break
        if remaining:
            self.open[oid] = dict(order_id=oid, side=row["side"], price=price,
                                  quantity=remaining, priority=int(row["seq"]))
        else:
            self.closed[oid] = "already_filled"
        return "accepted", remaining, 0, trades

    def process(self, row):
        key = row["command_id"]
        command = {k: v for k, v in row.items() if k not in ("seq", "command_id", "time_us")}
        original = row["seq"]
        replayed = False
        if key not in self.history:
            result = self.apply(row)
            self.history[key] = command, original, result
        elif command == self.history[key][0]:
            _, original, result = self.history[key]
            replayed = True
        else:
            result = ("command_conflict", 0, 0, [])
        outcome, remaining, cancelled, trades = result
        return dict(type="receipt", seq=row["seq"], time_us=row["time_us"], command_id=key,
                    order_id=row["order_id"], original_seq=original, outcome=outcome,
                    replayed=replayed, remaining=str(remaining), cancelled=str(cancelled),
                    trades=trades, new_trade_count=str(0 if replayed else len(trades)),
                    newly_cancelled=str(0 if replayed else cancelled))

    def snapshot(self, side, aggregate):
        orders = self.queue(side)
        if not aggregate:
            # Copy values so a later event in this batch cannot mutate an earlier view.
            return [dict(order_id=o["order_id"], price=str(o["price"]), quantity=str(o["quantity"]))
                    for o in orders]
        totals = {}
        for o in orders:
            p = o["price"]
            totals[p] = totals.get(p, 0) + o["quantity"]
            if totals[p] > 2**63 - 1:
                raise OverflowError("level total exceeds signed 64-bit range")
        return [dict(price=str(p), quantity=str(q)) for p, q in totals.items()]

    def observe(self, row, mode):
        receipt = self.process(row)
        if mode == "trades":
            return dict(trades=[] if receipt["replayed"] else receipt["trades"])
        view = dict(bids=self.snapshot("buy", mode == "aggregate"),
                    asks=self.snapshot("sell", mode == "aggregate"))
        if mode == "full":
            view.update(receipt=receipt, active_ids=sorted(self.open, key=int))
        return view


def serve(book):
    # One process per session. MarketReplay validates the format-1 commands.
    hello = json.loads(sys.stdin.buffer.readline())
    modes = ["full", "trades", "aggregate"]
    header, mode = hello["header"], hello["mode"]
    if (hello["type"] != "hello" or hello["protocol"] != "1" or mode not in modes
            or header["format"] != "1" or header["rules"] != "0.2.0"
            or header["price_unit"] != "tick" or header["quantity_unit"] != "lot"):
        sys.exit("unsupported contract")
    print(json.dumps(dict(type="ready", protocol="1", format="1", rules="0.2.0",
                          reset=True, durable=False, modes=modes)), flush=True)
    seq = 0
    for line in sys.stdin.buffer:
        batch = json.loads(line)
        if batch["type"] != "batch" or not 1 <= len(batch["events"]) <= 64:
            sys.exit("invalid batch")
        items = []
        for row in batch["events"]:
            seq += 1
            if row["seq"] != str(seq):
                sys.exit("sequence gap")
            items.append(dict(seq=row["seq"], view=book.observe(row, mode)))
        print(json.dumps(dict(type="applied", items=items), separators=(",", ":")), flush=True)


if __name__ == "__main__":
    serve(Book())
