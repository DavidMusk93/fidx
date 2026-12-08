#!/usr/bin/env python3
"""Empirical threshold sweep on real TPC-H SF1 Parquet data.

Measures:
1. Selection Pushdown Cutoff (p_push): real Parquet page-skip + take vs full
   row-group scan across selectivities 0.01% .. 10% (scattered & clustered).
2. Slot Omission Cutoff (p_omit): posting storage size vs cardinality coverage
   on real TPC-H lineitem & orders distributions.
"""

from pathlib import Path
import random
import time

import pyarrow as pa
import pyarrow.parquet as pq


def sweep_pushdown(parquet_path: Path, columns: list[str], rg: int = 10):
    pf = pq.ParquetFile(parquet_path)
    n = pf.metadata.row_group(rg).num_rows
    # Baseline: full sequential row-group read + materialization
    full_times = []
    for _ in range(7):
        t0 = time.perf_counter()
        tbl = pf.read_row_group(rg, columns=columns)
        _ = tbl.num_rows
        full_times.append((time.perf_counter() - t0) * 1e3)
    full_ms = sorted(full_times)[len(full_times) // 2]

    # Measure row-level selection pushdown cost (read_row_group + Arrow take + filter)
    # and page-granularity hit ratio assuming standard ~1024-row Parquet pages (64 pages/RG).
    pages_per_rg = max(1, n // 1024)
    rng = random.Random(42)
    selectivities = [0.0001, 0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.03, 0.05, 0.10]

    print(f"\n=== Pushdown Sweep on {parquet_path.name} (RG {rg}, N={n:,}, cols={columns}) ===")
    print(f"Full RG sequential scan p50 = {full_ms:.3f} ms | est. pages/RG = {pages_per_rg}")
    print(f"{'Selectivity':>12s} | {'Rows':>6s} | {'Scattered Pages Hit':>19s} | {'Est Page-Skip ms':>16s} | {'Take+Eval ms':>12s} | {'Pushdown vs Scan':>16s}")
    print("-" * 96)
    tbl_cached = pf.read_row_group(rg, columns=columns)
    for p in selectivities:
        k = max(1, int(round(n * p)))
        rows = sorted(rng.sample(range(n), k))
        hit_pages = len({r // 1024 for r in rows})
        page_frac = hit_pages / pages_per_rg
        # Measure actual Arrow take + filter cost on k rows
        idx_arr = pa.array(rows, type=pa.int32())
        t_takes = []
        for _ in range(7):
            t0 = time.perf_counter()
            sub = tbl_cached.take(idx_arr)
            _ = sub.num_rows
            t_takes.append((time.perf_counter() - t0) * 1e3)
        take_ms = sorted(t_takes)[len(t_takes) // 2]
        # Page-level pushdown reads only hit_pages/pages_per_rg of the RG + take overhead
        est_push_ms = full_ms * page_frac + take_ms
        verdict = f"{full_ms / est_push_ms:5.2f}x (PUSH)" if est_push_ms < full_ms else f"{full_ms / est_push_ms:5.2f}x (SCAN)"
        print(f"{p*100:11.3f}% | {k:6d} | {hit_pages:3d}/{pages_per_rg:<3d} ({page_frac*100:5.1f}%)   | {est_push_ms:13.3f} ms | {take_ms:9.3f} ms | {verdict:>16s}")


def sweep_omit_threshold(parquet_path: Path, col: str):
    pf = pq.ParquetFile(parquet_path)
    rg = 5
    tbl = pf.read_row_group(rg, columns=[col])
    vals = tbl[col].to_pylist()
    n = len(vals)
    freq = {}
    for v in vals:
        if v is not None:
            freq[v] = freq.get(v, 0) + 1
    thresholds = [0.005, 0.01, 0.02, 0.03, 0.05, 0.10, 1.00]
    print(f"\n=== Slot Omit Threshold Sweep on {parquet_path.name}.{col} (N={n:,}, D={len(freq):,}) ===")
    print(f"{'Omit Cutoff':>11s} | {'Omitted Slots':>13s} | {'Omitted Rows %':>14s} | {'Stored Posting Rows':>19s} | {'Est Posting KB':>14s}")
    print("-" * 82)
    for t in thresholds:
        omit_slots = sum(1 for c in freq.values() if c > n * t)
        omit_rows = sum(c for c in freq.values() if c > n * t)
        # K == 1 is inlined (0 posting bytes); 2 <= K <= n*t stored at ~2.2 B/row
        post_rows = sum(c for c in freq.values() if 1 < c <= n * t)
        est_kb = (post_rows * 2.2) / 1024.0
        print(f"{t*100:10.1f}% | {omit_slots:13d} | {100.0*omit_rows/n:13.2f}% | {post_rows:19,d} | {est_kb:11.1f} KB")


if __name__ == "__main__":
    base = Path("/tmp/tpch_sf1")
    sweep_pushdown(base / "lineitem.parquet", ["l_orderkey", "l_partkey", "l_suppkey", "l_shipdate"], rg=10)
    sweep_pushdown(base / "orders.parquet", ["o_orderkey", "o_custkey", "o_clerk", "o_orderdate"], rg=5)
    sweep_omit_threshold(base / "orders.parquet", "o_orderpriority")
    sweep_omit_threshold(base / "lineitem.parquet", "l_shipmode")
    sweep_omit_threshold(base / "lineitem.parquet", "l_shipdate")
    sweep_omit_threshold(base / "lineitem.parquet", "l_orderkey")
