# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Black-box protocol checks. Expected trades are independent of MarketReplay."""
import json
import os
import subprocess
import sys
import unittest

peer = sys.argv.pop(1)
header = dict(type="header", format="1", rules="0.2.0", session="peer", instrument="TEST",
              price_unit="tick", quantity_unit="lot")
hello = dict(type="hello", protocol="1", mode="trades", header=header)
ready = dict(type="ready", protocol="1", format="1", rules="0.2.0",
             reset=True, durable=False, modes=["trades"])


def order(seq, oid, side, price, qty):
    return dict(type="new", seq=str(seq), command_id=str(seq + 100), time_us="0",
                order_id=str(oid), side=side, price=str(price), quantity=str(qty))


def cancel(seq, oid):
    return dict(type="cancel", seq=str(seq), command_id=str(seq + 100),
                time_us="0", order_id=str(oid))


def batch(*events):
    return dict(type="batch", events=events)


class Protocol(unittest.TestCase):
    def exchange(self, *frames, rc=0, trace=False):
        wire = "".join(json.dumps(frame) + "\n" for frame in frames)
        env = dict(os.environ, MARKETREPLAY_LIQUIBOOK_TRACE="1" if trace else "0")
        proc = subprocess.run([peer], input=wire, text=True, env=env, capture_output=True, timeout=5)
        self.assertEqual(proc.returncode, rc, proc.stderr)
        replies = [json.loads(line) for line in proc.stdout.splitlines()]
        if rc:
            self.assertIn("liquibook:", proc.stderr)
        elif not trace:
            self.assertEqual(proc.stderr, "")
        return replies, proc.stderr

    def test_callback_mapping_and_reset(self):
        # A worse price arrives first. Skip it, exhaust two makers at one
        # price in FIFO order, then consume one lot at the worse price.
        large = 2**64 - 1
        events = [order(1, 9, "sell", 101, 4), order(2, large, "sell", 100, 2),
                  order(3, 2, "sell", 100, 3), order(4, 0, "buy", 110, 6),
                  cancel(5, 9), order(6, 3, "buy", 101, 2), order(7, 4, "sell", 99, 1)]
        frames = [hello] + [batch(row) for row in events]
        replies, log = self.exchange(*frames, trace=True)
        self.assertEqual(replies, self.exchange(*frames)[0])
        self.assertEqual(replies[0], ready)
        expected = [[], [], [], [
            dict(maker=str(large), taker="0", price="100", quantity="2"),
            dict(maker="2", taker="0", price="100", quantity="3"),
            dict(maker="9", taker="0", price="101", quantity="1")],
            [], [], [dict(maker="3", taker="4", price="101", quantity="1")]]
        self.assertEqual(replies[1:], [
            dict(type="applied", items=[dict(seq=str(i), view=dict(trades=fills))])
            for i, fills in enumerate(expected, 1)])
        raw = [json.loads(line) for line in log.splitlines()]
        self.assertEqual(raw[0]["header"], header)
        self.assertEqual(raw[0]["liquibook"], "891f39d0cfe78f8202535da75af9a6b4480eeeaa")
        self.assertEqual([entry["event"] for entry in raw[1:]], events)
        self.assertEqual(raw[5]["ack"], "on_cancel")
        self.assertEqual(raw[4]["on_fill"], [
            dict(order="0", matched_order=str(large), fill_qty="2", fill_price="100"),
            dict(order="0", matched_order="2", fill_qty="3", fill_price="100"),
            dict(order="0", matched_order="9", fill_qty="1", fill_price="101")])

    def test_handshake(self):
        for mode in ("aggregate", "full", "trades"):
            self.assertEqual(self.exchange(dict(hello, mode=mode))[0], [ready])
        for key in ("format", "rules", "quantity_unit", "price_unit"):
            bad = dict(header, **{key: "unsupported"})
            self.assertEqual(self.exchange(dict(hello, header=bad), rc=2)[0], [])
        metadata = dict(header, generator="1", scenario="fifo", seed="123", rounds="1")
        self.assertEqual(self.exchange(dict(hello, header=metadata))[0], [ready])
        extra = dict(header, auction="true")
        self.assertEqual(self.exchange(dict(hello, header=extra), rc=2)[0], [])

    def test_invalid_inputs_emit_no_view(self):
        first = order(1, 7, "buy", 99, 3)
        for bad in (batch(), batch(first, first), batch(cancel(1, 7)),
                    batch(dict(first, type="replace")), batch(dict(first, price="0")),
                    batch(dict(first, quantity="-1")), batch(dict(first, price=str(2**63))),
                    batch(dict(first, order_id=str(2**64))), batch(dict(first, seq="2")),
                    batch(dict(first, side="short")), batch(dict(first, tif="IOC"))):
            with self.subTest(bad=bad):
                self.assertEqual(self.exchange(hello, bad, rc=2)[0], [ready])

        fill = order(2, 8, "sell", 99, 3)
        for tail in ([dict(fill, command_id="101")], [dict(fill, order_id="7")],
                     [cancel(2, 7), cancel(3, 7)], [fill, cancel(3, 7)],
                     [fill, order(3, 8, "sell", 99, 1)]):
            with self.subTest(tail=tail):
                replies, _ = self.exchange(hello, batch(first), *map(batch, tail), rc=2)
                self.assertEqual(len(replies), 1 + len(tail))


if __name__ == "__main__":
    unittest.main()
