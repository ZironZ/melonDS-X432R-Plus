"""Check first-row LCD routing reported by GL replay diagnostics."""
import argparse
import csv
import gzip
from pathlib import Path


def check(path):
    open_csv = gzip.open if path.suffix == ".gz" else open
    checked = 0
    with open_csv(path, "rt", newline="") as stream:
        for row in csv.DictReader(stream):
            mode = int(row["final_disp_mode_a"])
            tracked = int(row["final_aux0_vramcap"]) != -1 or int(row["final_vram_display_replacement_eligible"])
            main = (0, 1, 3 if tracked else 4, 5)[mode]
            if int(row["final_invalid_capture_reseed"]):
                main = 6
            sub = 2 if int(row["final_disp_mode_b"]) else 0
            expected = (main, sub) if int(row["final_screen_swap"]) else (sub, main)
            observed = (int(row["final_top_source"]), int(row["final_bottom_source"]))
            if observed != expected:
                raise ValueError(f"{path} frame {row['frame']} top/bottom {observed}, expected {expected}")
            checked += 1
    return checked


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path, help="Renderer-details CSV or CSV.gz")
    count = sum(check(path) for path in parser.parse_args().files)
    if not count:
        raise SystemExit("No GL routing observations")
    print(f"{count} first-row routing observations matched")
