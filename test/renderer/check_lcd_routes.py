"""Compare the physical LCD requests of recordings of the same replay, frame for frame.

Usage: check_lcd_routes.py Classic/lcd-routes.csv Compute/lcd-routes.csv Vulkan/lcd-routes.csv
A single file checks coverage and verdicts. Inputs may be gzip-compressed.
"""

import argparse
from collections import Counter
import csv
import gzip
from itertools import groupby, zip_longest
from pathlib import Path

DEMAND = ("request_engine", "request_source", "request_bank", "request_brightness",
          "enabled", "forced_blank", "vcount_offset")


def capture_demand(row, location, events):
    # Local producer tokens can differ between processes. Compare their first
    # appearances and later references, never local backend slots or handles.
    if row["request_source"] != "4" or row["request_engine"] != "0":
        if row["capture_verdict"] != "0":
            raise ValueError(f"{location}: capture verdict on an unrelated consumer")
        return ()
    requested, selected = (int(row[key]) for key in ("requested_event", "selected_event"))
    origin, actual = (int(row[key]) for key in ("requested_origin_delta", "selected_origin_delta"))
    verdict = int(row["capture_verdict"])
    if verdict == 1:
        valid = row["source"] == "4" and row["verdict"] == "1"
    elif verdict == 2:
        valid = (row["source"] == "6" and row["verdict"] == "2" and row["capture_state"] == "1"
                 and requested != 0 and requested == selected and origin == actual)
    elif verdict == 3:
        # An unknown predecessor is expected on state load. A missing receipt
        # for a known capture requires investigation before this gate can pass.
        valid = not requested and not selected
    else:
        valid = False
    if not valid:
        raise ValueError(f"{location}: unresolved capture authority {row}")
    return (row["capture_state"], events.setdefault(requested, len(events)) if requested else 0, origin)


def frames(path, replacements, capture_authority=False):
    events = {0: 0}
    opener = gzip.open if path.suffix == ".gz" else open
    with opener(path, "rt", newline="", encoding="utf-8") as stream:
        presentation = (r for r in csv.DictReader(stream) if r["phase"] == "1")
        last_frame = None
        for frame, rows in groupby(presentation, lambda r: int(r["frame"])):
            if last_frame is not None and frame != last_frame + 1:
                raise ValueError(f"{path}: frame {frame} follows {last_frame}")
            last_frame = frame
            demands = [[], []]
            for row in rows:
                lcd, first, end = (int(row[k]) for k in ("lcd", "first", "end"))
                location = f"{path}: frame {frame}, LCD {lcd}, rows [{first}, {end})"
                if lcd not in (0, 1) or first != len(demands[lcd]) or not first < end <= 192:
                    raise ValueError(f"{location}: missing, overlapping or out-of-range rows")
                if row["verdict"] not in ("1", "2"):
                    raise ValueError(f"{location}: unresolved route {row}")
                if row["verdict"] == "2":
                    if row["replacement"] == "0":
                        raise ValueError(f"{location}: missing capture replacement reason")
                    replacements[row["replacement"]] += end - first
                demand = tuple(int(row[key]) for key in DEMAND)
                if capture_authority:
                    demand += capture_demand(row, location, events)
                demands[lcd].extend([demand] * (end - first))
            if any(len(lcd) != 192 for lcd in demands):
                raise ValueError(f"{path}: incomplete physical display on frame {frame}")
            yield frame, demands


def compare(paths, capture_authority=False):
    counts = [Counter() for _ in paths]
    total = 0
    for observations in zip_longest(*(frames(p, c, capture_authority) for p, c in zip(paths, counts))):
        if None in observations:
            raise ValueError("recordings contain different numbers of frames")
        frame, reference = observations[0]
        for path, (other_frame, other) in zip(paths[1:], observations[1:]):
            if other_frame != frame:
                raise ValueError(f"{path}: expected frame {frame}, got {other_frame}")
            for lcd in range(2):
                for y, (a, b) in enumerate(zip(reference[lcd], other[lcd])):
                    if a != b:
                        raise ValueError(f"{path}: frame {frame}, LCD {lcd}, row {y}: {a} vs {b}")
        total += 1
    if not total:
        raise ValueError("empty presentation trace")
    return total, counts


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-authority", action="store_true", help="validate Engine A VRAM-display provenance")
    parser.add_argument("traces", nargs="+", type=Path)
    args = parser.parse_args()
    try:
        frames_checked, reasons = compare(args.traces, args.capture_authority)
    except (ValueError, KeyError, OSError) as error:
        parser.exit(1, f"{error}\n")
    print(f"{frames_checked} complete frames per recording")
    for trace, counts in zip(args.traces, reasons):
        print(f"{trace}: capture-dependent rows by replacement reason {dict(counts)}")
