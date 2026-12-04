# 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
"""Correctness tests only. Shared CI hosts have no performance threshold."""
import gzip
import json
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "bench"))
from load import plan
from metrics import compare, describe, distribution, paired_tails, slow_episodes, tails

build, case = sys.argv[1:]
fifo = root / "examples/fifo.jsonl"


def run(name, *options, path=fifo, error=False):
    out = temp / name
    p = subprocess.run([sys.executable, "-B", root / "bench/load.py", "--build", build,
                        "--input", path, "--dir", out, *options], capture_output=True, timeout=30)
    if error:
        assert p.returncode != 0, p.stdout
        return
    assert p.returncode == 0, p.stderr
    report = json.loads((out / "report.json").read_text())
    assert json.loads(p.stdout) == report
    return report


def stats(speed=100, sender=10, engine=10, unfinished=0):
    return dict(commands_s=speed, latency_ns=dict(end_to_end=dict(p99=50),
                service=dict(mean=engine)), sender_extra_ns=dict(mean=sender),
                counts=dict(input=5, trades=2, rejected=0, timed_out=0, unfinished=unfinished))


def test_patterns():
    # The sender waits on the previous ACK when capacity is one. Its raw lag
    # includes that wait, but the extra delay should remain zero.
    rows = [(1, 0, 0, 0, 500, 500, 0, 0), (2, 10, 500, 500, 505, 510, 0, 0),
            (3, 20, 610, 620, 625, -1, 0, 0), (4, 30, -1, -1, -1, -1, 0, 0)]
    result = tails(rows, 1, 100)
    assert result["sender_extra"]["first_starts"] == [3]
    assert result["service"]["worst"] == dict(seq=1, ns=500)
    assert result["end_to_end"]["observed"] == 2
    assert result["ack_lag"]["slow"] == 0
    assert result["queue"]["observed"] == 3

    def detect(starts):
        return slow_episodes((100 if i in starts else 0 for i in range(1, 81)), 100)

    # Several slow commands can be one backlog. Skip one occurrence and
    # include an unrelated spike to ensure the entire trace is considered.
    spikes = {3, 4, 5, 13, 23, 43, 53, 63, 73, 78}
    detected = detect(spikes)
    assert detected["pattern"] == dict(period=10, offset=3, hits=7, slots=8)
    assert detected["slow"] == 10 and detected["episodes"] == 8
    # Two background stalls split one gap and precede another. The five
    # regular positions still cover the full run, despite only 3/6 equal gaps.
    rare = detect({4, 16, 32, 48, 61, 64, 80})
    assert rare["pattern"] == dict(period=16, offset=16, hits=5, slots=5)
    assert detect({4, 7, 16, 32, 48, 61, 64, 80})["pattern"] is None
    # Equal support for gaps of five and ten cannot select a unique period.
    assert detect({10, 20, 25, 30, 40, 50, 55, 60, 70})["pattern"] is None
    for negative in [set(), set(range(1, 81)), {1, 3, 5, 7}, {2, 13, 25, 41, 60}, {10, 40, 70}]:
        assert detect(negative)["pattern"] is None

    def sample(starts):
        return dict(counts=dict(unfinished=0), tails={"service": detect(starts)})
    quiet, noisy = sample(set()), sample(spikes)
    aa = [(quiet, quiet)] * 3
    ab = [(quiet, noisy)] * 2 + [(quiet, quiet)]
    assert paired_tails(aa, ab)["recurring"] == [
        dict(stage="service", period=10, offset=3, runs=2)]
    assert not paired_tails(ab, ab)["recurring"]
    assert not paired_tails(aa, ab[1:] + [(quiet, quiet)])["recurring"]
    assert not paired_tails(aa, ab + [(noisy, noisy)])["recurring"]
    noisy["counts"]["unfinished"] = 1
    assert paired_tails(aa, ab) == dict(status="incomplete", recurring=[])


def test_periodic_driver():
    run("zero", "--tail-us", "0", error=True)
    run("noop", "--delay-every", "3", error=True)
    run("outside", "--delay-every", "5", "--sender-us", "10", error=True)
    report = run("periodic", "--tail-us", "30", "--delay-every", "2", "--service-us", "50",
                 "--sender-us", "80", "--candidate", build, "--pairs", "3")
    assert report["tails"]["status"] == "complete" and report["tail_us"] == 30
    folder = temp / "periodic"
    manifest = json.loads((folder / "manifest.json").read_text())
    assert manifest["workload"]["admission_batch"] == 1
    assert manifest["delay_every"] == 2 and manifest["preflight"] == ["full", "aggregate"]
    for line in (folder / "runs.jsonl").read_text().splitlines():
        trial = json.loads(line)
        with gzip.open(folder / trial["raw"], "rt") as raw:
            next(raw)
            rows = [tuple(map(int, row.split(","))) for row in raw]
        assert trial["tails"] == tails(rows, manifest["config"]["capacity"], 30000)
        if trial["label"] == "A":
            assert trial["meta"]["delay_every"] == 1
        else:
            assert trial["meta"]["delay_every"] == 2
            # Only check deliberate minimum durations. Never cap CI host noise.
            for i in (1, 3):
                assert rows[i][2] - rows[i-1][2] >= 80000
                assert rows[i][4] - rows[i][3] >= 50000


with tempfile.TemporaryDirectory() as folder:
    temp = Path(folder)
    if case == "schedule":
        for profile, expected in (("fixed", [0, 1000000, 2000000, 3000000]),
                                  ("step", [0, 1000000, 1500000, 1750000]),
                                  ("burst", [0, 1000000, 1125000, 2125000])):
            report = run(profile, "--rate", "1000", "--profile", profile)
            with gzip.open(temp / profile / report["raw"], "rt") as raw:
                next(raw)
                assert [int(line.split(",")[1]) for line in raw] == expected
            assert report["counts"]["trades"] == 2
            assert report["counts"]["completed"] == 4
            assert report["latency_ns"]["end_to_end"]["n"] == 4
            assert report["meta"]["warmup_commands"] == 4
        run("invalid", "--profile", "burst", "--rate", "0", error=True)
        run("fixed", error=True)  # an existing report must never be overwritten
        run("bad_cpu", "--cpus", "0,0", error=True)

    elif case == "accounting":
        session = run("rejections", path=root / "examples/session.jsonl")
        assert session["counts"]["rejected"] == 1 and session["counts"]["trades"] == 1
        log = temp / "retry.jsonl"
        subprocess.check_call([Path(build) / "marketreplay", "generate", "--scenario", "retry",
                               "--rounds", "3", "--output", log])
        retry = run("retry", path=log)
        assert retry["counts"]["trades"] == 3 and retry["counts"]["completed"] == 15
        assert distribution(range(1, 101))["p99"] == 99
        # One late ack, one processed but unconfirmed, one in service,
        # one waiting for the engine and one still waiting for admission.
        rows = [(1, 0, 0, 100, 400, 1500, 1, 0), (2, 1000, 1000, 1100, 1800, -1, 0, 0),
                (3, 2000, 2000, 2100, -1, -1, 0, 0), (4, 3000, 3000, -1, -1, -1, 0, 0),
                (5, 4000, -1, -1, -1, -1, 0, 0)]
        result = describe(rows, dict(duration_ns=5000, cutoff_ns=5000),
                          dict(phases=plan("fixed", 1000000, 5), capacity=3), 1)
        assert result["counts"] == dict(input=5, admitted=4, finished=2, completed=1,
            rejected=0, trades=1, timed_out=4, unfinished=4, unsent=1, queued=1,
            in_service=1, unconfirmed=1)
        assert result["latency_ns"]["end_to_end"]["p99"] == 1500
        assert result["commands_s"] == result["trades_s"] == 200000

    elif case == "overload":
        # The first service alone is longer than the entire observation window.
        result = run("overload", "--drain-ms", "0", "--capacity", "1", "--service-us", "20000",
                     "--rate", "1000", "--timeout-us", "10")
        assert result["counts"]["unfinished"] == 4
        assert result["counts"]["unsent"] >= 3 and result["counts"]["timed_out"] == 4
        assert result["commands_s"] == 0
        assert result["latency_ns"]["end_to_end"]["p99"] is None

    elif case == "periodic":
        test_patterns()
        test_periodic_driver()

    elif case == "regression":
        controls = [(stats(), stats(102))] * 3
        for slower, suspect in [(stats(75, sender=20), "sender"), (stats(80, engine=30), "engine"),
                                 (stats(80, 20, 20), "insufficient_evidence")]:
            r = compare(controls, [(stats(), slower)] * 3, 5)
            assert r["verdict"] == "regression" and r["suspect"] == suspect
        assert compare(controls, controls, 5)["verdict"] == "no_alarm"
        assert compare(controls, [(stats(), stats(unfinished=2))] * 3, 5)["verdict"] == "incomplete"
        run("pairs", "--candidate", build, "--pairs", "3")
        records = [json.loads(s) for s in (temp / "pairs/runs.jsonl").read_text().splitlines()]
        assert "".join(r["label"] for r in records) == "AAAAAAABBAAB"
    else:
        raise AssertionError(case)
