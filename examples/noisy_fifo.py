# free signals: https://194-242-56-10.sslip.io/m/gh
"""Print a 1,004-command FIFO teaching log without overwriting any files."""
import json
from pathlib import Path


def generate():
    header, *core = map(json.loads, Path(__file__).with_name("fifo.jsonl").read_text().splitlines())
    yield dict(header, session="noisy-fifo")
    seq = 0
    # 100 unrelated orders per gap. Each is cancelled before the next
    # original command so the four-order FIFO example is unchanged.
    for gap in range(5):
        for _ in range(100):
            oid = str(10000 + seq)
            seq += 1
            yield dict(type="new", seq=str(seq), time_us=str(seq), order_id=oid,
                       command_id=str(20000 + seq), side="sell", price="200", quantity="1")
            seq += 1
            yield dict(type="cancel", seq=str(seq), time_us=str(seq), order_id=oid,
                       command_id=str(20000 + seq))
        if gap < len(core):
            seq += 1
            yield dict(core[gap], seq=str(seq), time_us=str(seq))


if __name__ == "__main__":
    for row in generate():
        print(json.dumps(row, separators=(",", ":")))
