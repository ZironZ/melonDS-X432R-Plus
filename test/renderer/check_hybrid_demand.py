"""Compare matched shadow traces at the same physical LCD, engine and scanline."""
import argparse
from collections import Counter
import csv
import gzip
from itertools import groupby, zip_longest
import json
from pathlib import Path


def frames(path):
    opener = gzip.open if path.suffix == ".gz" else open
    with opener(path, "rt", newline="") as source:
        rows = ({key: int(value) for key, value in row.items()} for row in csv.DictReader(source))
        for key, group in groupby(rows, lambda r: (r["frame"], r["lcd"])):
            lines = list(group)
            y = 0
            for row in lines:
                if row["first"] != y or not y < row["end"] <= 192:
                    raise ValueError(f"{path}: invalid row range at {key}, line {y}")
                y = row["end"]
            if y != 192:
                raise ValueError(f"{path}: incomplete LCD at {key}")
            yield key, lines


def summarize(rows, stats):
    demand = offered = checked = diag = 0
    for r in rows:
        count = r["end"] - r["first"]
        need = r["presentation"]
        missing = need & r["checked"] & ~r["offered"]
        if missing:
            stats[f"unmatched_product_rows_mask_{missing}"] += count
        stats[f"route_{r['route']}_rows"] += count
        if r["guest_capture"]:
            stats["guest_capture_rows"] += count
        if r["ordinary"]:
            stats[f"ordinary_source_{r['ordinary']}_rows"] += count
        if r["history_write"]:
            stats["history_write_rows"] += count
        demand |= need
        offered |= r["offered"]
        checked |= r["checked"]
        diag |= r["diagnostic"]
    # Count an entire producer LCD only if every live row is the proven case.
    # This excludes presentation replacements and unrelated engine products.
    if offered & 8 and not (demand | diag) & 8 and all(
        r["requested"] == r["effective"] == 3 and r["route"] == 3 and r["legacy_wins_base"]
        and r["checked"] & 8 for r in rows
    ):
        stats["clean_legacy_foreground_offered_lcd_frames"] += 1
    stats["lcd_frames"] += 1
    for bit, name in ((1, "black"), (2, "white"), (4, "fallback"), (8, "foreground"),
                      (16, "base"), (32, "previous_presentation")):
        if demand & bit:
            stats[f"{name}_requested_lcd_frames"] += 1
        if offered & checked & bit and not (demand | diag) & bit:
            stats[f"{name}_offered_without_observed_consumer_lcd_frames"] += 1


def compare(paths):
    names = ("Classic", "Compute", "Vulkan")
    stats = {name: Counter() for name in names}
    pairs = {"Classic/Compute": Counter(), "Classic/Vulkan": Counter(), "Compute/Vulkan": Counter()}
    prev = None
    for groups in zip_longest(*(frames(p) for p in paths)):
        if None in groups or len({entry[0] for entry in groups}) != 1:
            raise ValueError("Unmatched frame or physical LCD")
        key = groups[0][0]
        if (prev is None and key[1] != 0) or (prev and key != (prev[0] + prev[1], 1 - prev[1])):
            raise ValueError(f"Unordered frame/LCD {key} after {prev}")
        prev = key
        lines = [entry[1] for entry in groups]
        for name, rows in zip(names, lines):
            summarize(rows, stats[name])
        indices = [0, 0, 0]
        y = 0
        while y < 192:
            rows = [line[i] for line, i in zip(lines, indices)]
            if len({(r["engine"], r["requested"], r["guest_capture"]) for r in rows}) != 1:
                raise ValueError(f"Different guest requests at {key}, row {y}")
            end = min(r["end"] for r in rows)
            for (a, b), counter in zip(((0, 1), (0, 2), (1, 2)), pairs.values()):
                l, r = rows[a], rows[b]
                # Candidates belong to the live engine selector or its direct row exits, before master brightness.
                # A retained LCD or another engine path has a different product identity.
                if not (l["effective"] == r["effective"] == l["requested"] == 3 and
                        l["route"] == r["route"] and l["route"] in (2, 3, 4, 5)):
                    counter["other_or_unobserved"] += end - y
                elif l["presentation"] != r["presentation"]:
                    counter["different_candidate_masks"] += end - y
                else:
                    counter["same_candidate_mask"] += end - y
                    if l["presentation"] & 16:
                        counter["base_reachable"] += end - y
                    if l["route"] == 3 and all(x["legacy_wins_base"] and x["base_enabled"] for x in (l, r)):
                        counter["legacy_excludes_base"] += end - y
            indices = [i + int(row["end"] == end) for i, row in zip(indices, rows)]
            y = end
    if prev is None or prev[1] != 1:
        raise ValueError("Incomplete frame sequence")
    return {"backends": stats, "matched": pairs}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", nargs=3, type=Path, metavar="TRACE",
                        help="Classic, Compute, Vulkan (plain CSV or gzip)")
    print(json.dumps(compare(parser.parse_args().trace), indent=2))
