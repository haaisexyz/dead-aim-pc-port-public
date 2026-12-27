"""Measure successful Present calls during confirmed rifle bursts, separately from game ticks."""
import argparse
import csv
from dataclasses import dataclass
import math
from pathlib import Path
import re
from statistics import median


@dataclass(frozen=True)
class Burst:
    player: str
    room: str
    start: int
    end: int
    rounds: int
    intervals: tuple

    def __str__(self):
        dt = self.intervals
        p99 = sorted(dt)[math.ceil(len(dt) * .99) - 1]
        return (f"{self.player} {self.room} v{self.start}-{self.end} rounds={self.rounds} "
                f"samples={len(dt)} presents_per_s={1000*len(dt)/sum(dt):.2f} "
                f"median={median(dt):.2f}ms p99={p99:.2f}ms max={max(dt):.2f}ms "
                f"over25ms={sum(t > 25 for t in dt)}")


def measure(folder, player):
    log = (folder / "rda_jogo.log").read_text(encoding="utf-8", errors="replace")
    hits = re.findall(r"\[rifle\] v(\d+) player=(\w+) room=(\d+/\d+) spent=(\d+)", log)
    bursts = []
    for v, who, room, spent in hits:
        if who != player:
            continue
        v = int(v)
        if not bursts or bursts[-1][2] != room or v - bursts[-1][1] > 15:
            bursts.append([v, v, room, 0])
        bursts[-1][1] = v
        bursts[-1][3] += int(spent)
    with (folder / "frames.csv").open() as f:
        rows = csv.reader(f)
        label, freq = next(rows)
        hz = int(freq)
        if label != "frequency" or hz <= 0:
            raise ValueError("Invalid QPC frequency")
        frames = [(int(t), int(v)) for t, v in rows]
    # frames.csv records production. apresenta.csv covers UI stalls and failed presents.
    with (folder / "apresenta.csv").open() as f:
        presents = [int(row["qpc"]) for row in csv.DictReader(f) if row["resultado"] == "1"]
    for start, end, room, rounds in bursts:
        if end == start:
            continue
        # Include the last shot's effects and the boundary intervals, even if the
        # window missed the first or last delivery of this burst.
        before = [q for q, v in frames if v < start]
        after = [q for q, v in frames if v > end + 7]
        if not before or not after:
            raise ValueError("Incomplete frame trace")
        dt = tuple((b-a)*1000/hz for a, b in zip(presents, presents[1:])
                   if before[-1] < b and a < after[0])
        if (not dt or min(dt) <= 0 or presents[0] > before[-1]
                or presents[-1] < after[0]):
            raise ValueError("Incomplete presentation trace")
        yield Burst(player, room, start, end, rounds, dt)


def check(folder, player, results):
    expected = [48, 47] if player == "Fongling" else [43, 43]
    room = "1/13" if player == "Fongling" else "1/2"
    observed = [burst.rounds for burst in results]
    if observed != expected or any(burst.room != room for burst in results):
        raise ValueError(f"Expected {expected} spent rounds in room {room}, see log")
    if "[teste] fim" not in (folder / "rda_jogo.log").read_text(errors="replace"):
        raise ValueError("Test did not finish")
    if any(max(burst.intervals) > 25 for burst in results):
        raise ValueError("At least one presentation interval exceeded 25 ms")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path)
    parser.add_argument("--player", choices=["Bruce", "Fongling"], default="Fongling")
    parser.add_argument("--check-scenario", action="store_true",
                        help="Require both full bursts, a clean exit, and no interval over 25 ms")
    args = parser.parse_args()
    try:
        results = list(measure(args.logs, args.player))
        if not results:
            raise ValueError(f"No confirmed bursts for {args.player}")
        print(*results, sep="\n")
        if args.check_scenario:
            check(args.logs, args.player, results)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
