from argparse import ArgumentParser
from itertools import combinations
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "cpu_migration_restart"))
from verify import checkpoint, compare


def read_arm(directory, binary_sha, expected_steps):
    frames = {}
    for folder in sorted((directory / "output").glob("*_chk_*.collection")):
        frame = checkpoint(folder, binary_sha)
        step = int(frame["meta"]["step"])
        if step in frames:
            raise ValueError(f"duplicate step {step} in {directory}")
        frames[step] = frame
    if sorted(frames) != expected_steps:
        raise ValueError(f"unexpected steps in {directory}: {sorted(frames)}")
    return frames


def main():
    parser = ArgumentParser(description="Compare four MPI checkpoint sequences bit for bit.")
    parser.add_argument("run_root", type=Path)
    parser.add_argument("binary_sha256", help="SHA-256 of the instrumented executable")
    args = parser.parse_args()
    arms = {}
    for name in ("control", "fault", "resume-control", "resume-fault"):
        expected = list(range(4 if name.startswith("resume-") else 0, 13, 2))
        arms[name] = read_arm(args.run_root / name, args.binary_sha256, expected)
    count = 0
    for left, right in combinations(arms, 2):
        for step in sorted(arms[left].keys() & arms[right].keys()):
            compare(arms[left][step], arms[right][step], (left, right, step))
            count += 1
    if count != 32:
        raise ValueError(f"expected 32 comparisons, got {count}")
    print(f"{count}/32 checkpoint comparisons passed")


if __name__ == "__main__":
    main()
