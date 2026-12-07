#!/usr/bin/env python3
"""Aggregate C lookup JSONL from one or more files of the same layout."""

import argparse
from collections import defaultdict
import json
from math import ceil
from pathlib import Path


def summarize(paths):
    groups = defaultdict(list)
    for path in paths:
        with path.open() as file:
            for line in file:
                sample = json.loads(line)
                terms, hits = sample["terms"], sample["hits"]
                case = f"{hits}-hit" if terms == 1 else f"and-{terms}"
                groups[sample["cache"], case].append(sample)
    for (cache, case), samples in sorted(groups.items()):
        times = sorted(sample["ns"] for sample in samples)
        n = len(times)
        sums = {}
        for name in ("allocs", "preads", "logical_bytes", "kernel_bytes", "fallback_groups"):
            values = [sample[name] for sample in samples]
            sums[name] = sum(values) / n if all(v is not None for v in values) else None
        yield {"cache": cache, "case": case, "n": n,
               **{f"p{p}_us": times[ceil(n * p / 100) - 1] / 1000 for p in (50, 95, 99)},
               **sums}


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("jsonl", nargs="+", type=Path)
    for group in summarize(p.parse_args().jsonl):
        print(json.dumps(group))
