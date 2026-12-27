"""Compare game ticks, deliveries and successful DXGI presentations in rifle bursts."""
import argparse
import csv
from pathlib import Path
from medir_rajadas import measure


def report(folder, player):
    with (folder / "frames.csv").open() as source:
        reader = csv.reader(source)
        key, value = next(reader)
        hz = int(value)
        if key != "frequency" or hz <= 0:
            raise ValueError("Invalid QPC frequency")
        samples = [(int(q), int(v)) for q, v in reader]
    with (folder / "apresenta.csv").open() as source:
        presents = [int(r["qpc"]) for r in csv.DictReader(source) if r["resultado"] == "1"]
    for burst in measure(folder, player):
        # Half-open interval between first deliveries at two tick boundaries.
        start, stop = burst.start, burst.end + 1
        first = next(i for i, (_, v) in enumerate(samples) if v >= start)
        last = next(i for i, (_, v) in enumerate(samples) if v >= stop)
        a, v0 = samples[first]
        b, v1 = samples[last]
        if b <= a or v1 <= v0:
            raise ValueError("Invalid frame interval")
        seconds = (b - a) / hz
        count = sum(a <= q < b for q in presents)
        print(f"{player} v{v0}..{v1-1} rounds={burst.rounds} "
              f"ticks/s={(v1-v0)/seconds:.2f} deliveries/s={(last-first)/seconds:.2f} "
              f"presents/s={count/seconds:.2f} max_ms={max(burst.intervals):.2f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path)
    parser.add_argument("--player", choices=["Bruce", "Fongling"], default="Fongling")
    args = parser.parse_args()
    report(args.logs, args.player)
