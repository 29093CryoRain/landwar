"""Summarize CSV output from the production swamp_calibration executable."""

import argparse
import csv
import io
import json
import math
import statistics
from collections import defaultdict
from pathlib import Path


def read_rows(path):
    text = path.read_text(encoding="utf-8-sig")
    start = text.index("version,tiling,")
    return list(csv.DictReader(io.StringIO(text[start:])))


def percentile(values, q):
    values = sorted(values)
    offset = (len(values) - 1) * q
    low = math.floor(offset)
    high = math.ceil(offset)
    return values[low] + (values[high] - values[low]) * (offset - low)


def summarize(rows):
    result = {
        "samples": len(rows),
        "zero_swamp": sum(int(row["swamp"]) == 0 for row in rows),
        "zero_mountain": sum(int(row["mountain"]) == 0 for row in rows),
    }
    for key in ("swamp_per_mountain", "patch_area_ratio", "isolated", "small_share",
                "typical_area", "mountain_typical_area"):
        values = [float(row[key]) for row in rows if row[key] != ""
                  and (key not in ("isolated", "small_share") or int(row["swamp"]) > 0)]
        if values:
            result[key] = {
                "n": len(values), "median": statistics.median(values),
                "p10": percentile(values, 0.1), "p90": percentile(values, 0.9),
            }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows = read_rows(args.csv)
    report = {"source": str(args.csv), "overall": summarize(rows)}
    for fields in (("density",), ("tiling", "density"),
                   ("width", "height", "sea_ratio", "force_coast")):
        groups = defaultdict(list)
        for row in rows:
            groups[tuple(row[field] for field in fields)].append(row)
        name = "+".join(fields)
        report[name] = [dict(zip(fields, key), **summarize(group))
                        for key, group in sorted(groups.items())]
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report["overall"], ensure_ascii=False))
    for group in report["density"]:
        print(group["density"], "n=", group["samples"], "zero=", group["zero_swamp"],
              "count=", group.get("swamp_per_mountain"), "area=", group.get("patch_area_ratio"))


if __name__ == "__main__":
    main()
