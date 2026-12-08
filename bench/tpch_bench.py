#!/usr/bin/env python3
"""Generate real TPC-H SF1 Parquet tables and benchmark final-stage FIDX v1."""

import argparse
import ctypes as ct
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import time

import duckdb
import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

FIDX_OK = 0
FIDX_UNAVAILABLE = 1
FIDX_EQ = 1
FIDX_OPEN_FAST = 0
FIDX_OPEN_VERIFY = 1


class FidxBinaryBatch(ct.Structure):
    _fields_ = [
        ("count", ct.c_uint32),
        ("offsets", ct.c_void_p),
        ("offsets_size", ct.c_size_t),
        ("offset_width", ct.c_uint),
        ("data", ct.c_void_p),
        ("data_size", ct.c_size_t),
        ("validity", ct.c_void_p),
        ("validity_size", ct.c_size_t),
        ("start", ct.c_uint32),
    ]


class FidxRows(ct.Structure):
    _fields_ = [("rows", ct.POINTER(ct.c_uint32)), ("count", ct.c_uint32)]


class FidxTerm(ct.Structure):
    _fields_ = [
        ("index", ct.c_void_p),
        ("predicate", ct.c_int),
        ("key", ct.c_void_p),
        ("key_size", ct.c_size_t),
    ]


def load_lib(path: Path):
    lib = ct.CDLL(str(path))
    lib.fidx_parquet_identity.argtypes = [ct.c_char_p, ct.c_char_p]
    lib.fidx_parquet_identity.restype = ct.c_int
    lib.fidx_col_writer_open.argtypes = [
        ct.POINTER(ct.c_void_p), ct.c_char_p, ct.c_char_p, ct.c_uint64,
        ct.c_uint32, ct.POINTER(ct.c_uint32),
    ]
    lib.fidx_col_writer_open.restype = ct.c_int
    lib.fidx_col_writer_begin.argtypes = [ct.c_void_p]
    lib.fidx_col_writer_begin.restype = ct.c_int
    lib.fidx_col_writer_skip.argtypes = [ct.c_void_p]
    lib.fidx_col_writer_skip.restype = ct.c_int
    lib.fidx_col_writer_batch.argtypes = [ct.c_void_p, ct.POINTER(FidxBinaryBatch)]
    lib.fidx_col_writer_batch.restype = ct.c_int
    lib.fidx_col_writer_end.argtypes = [ct.c_void_p]
    lib.fidx_col_writer_end.restype = ct.c_int
    lib.fidx_col_writer_close.argtypes = [ct.c_void_p]
    lib.fidx_publish.argtypes = [
        ct.c_char_p, ct.c_char_p, ct.POINTER(ct.c_void_p), ct.c_size_t,
        ct.c_void_p, ct.c_size_t,
    ]
    lib.fidx_publish.restype = ct.c_int
    lib.fidx_verify_file.argtypes = [ct.c_char_p]
    lib.fidx_verify_file.restype = ct.c_int
    lib.fidx_open.argtypes = [ct.POINTER(ct.c_void_p), ct.c_char_p, ct.c_char_p, ct.c_int]
    lib.fidx_open.restype = ct.c_int
    lib.fidx_close.argtypes = [ct.c_void_p]
    lib.fidx_column.argtypes = [ct.c_void_p, ct.c_char_p, ct.POINTER(ct.c_void_p)]
    lib.fidx_column.restype = ct.c_int
    lib.fidx_reader_close.argtypes = [ct.c_void_p]
    lib.fidx_lookup_blocks.argtypes = [
        ct.c_void_p, ct.c_uint32, ct.c_uint32, ct.c_int,
        ct.c_void_p, ct.c_size_t, ct.POINTER(ct.c_uint64),
    ]
    lib.fidx_lookup_blocks.restype = ct.c_int
    lib.fidx_and_blocks.argtypes = [
        ct.c_uint32, ct.c_uint32, ct.POINTER(FidxTerm), ct.c_size_t,
        ct.POINTER(ct.c_uint64),
    ]
    lib.fidx_and_blocks.restype = ct.c_int
    lib.fidx_block_row_range.argtypes = [
        ct.c_uint32, ct.c_uint32, ct.POINTER(ct.c_uint32), ct.POINTER(ct.c_uint32),
    ]
    lib.fidx_block_row_range.restype = None
    return lib


def check(rc, msg):
    if rc != FIDX_OK:
        raise RuntimeError(f"{msg} failed with status {rc}")


def evict(path: Path):
    with path.open("rb", buffering=0) as f:
        os.posix_fadvise(f.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)


def pct(samples, q):
    s = sorted(samples)
    return s[max(0, math.ceil(q * len(s)) - 1)]


def generate_tpch(out_dir: Path, sf: float, row_group_size: int):
    out_dir.mkdir(parents=True, exist_ok=True)
    orders_p = out_dir / "orders.parquet"
    lineitem_p = out_dir / "lineitem.parquet"
    if orders_p.exists() and lineitem_p.exists():
        return orders_p, lineitem_p
    t0 = time.perf_counter()
    con = duckdb.connect()
    con.execute("INSTALL tpch; LOAD tpch;")
    con.execute(f"CALL dbgen(sf={sf});")
    con.execute(f"""
        COPY (
            SELECT
                CAST(o_orderkey AS VARCHAR) AS o_orderkey,
                CAST(o_custkey AS VARCHAR) AS o_custkey,
                o_orderstatus,
                o_totalprice,
                CAST(o_orderdate AS VARCHAR) AS o_orderdate,
                o_orderpriority,
                o_clerk,
                o_comment
            FROM orders
        ) TO '{orders_p}' (FORMAT PARQUET, COMPRESSION ZSTD, ROW_GROUP_SIZE {row_group_size});
    """)
    con.execute(f"""
        COPY (
            SELECT
                CAST(l_orderkey AS VARCHAR) AS l_orderkey,
                CAST(l_partkey AS VARCHAR) AS l_partkey,
                CAST(l_suppkey AS VARCHAR) AS l_suppkey,
                l_linenumber,
                l_quantity,
                l_extendedprice,
                CAST(l_shipdate AS VARCHAR) AS l_shipdate,
                l_shipmode,
                l_comment
            FROM lineitem
        ) TO '{lineitem_p}' (FORMAT PARQUET, COMPRESSION ZSTD, ROW_GROUP_SIZE {row_group_size});
    """)
    con.close()
    print(f"Generated TPC-H SF={sf} Parquet in {time.perf_counter() - t0:.2f}s "
          f"(orders={orders_p.stat().st_size / 1e6:.1f} MB, lineitem={lineitem_p.stat().st_size / 1e6:.1f} MB)")
    return orders_p, lineitem_p


def build_sidecar(lib, parquet_path: Path, sidecar_path: Path, columns: list[str]):
    t_id0 = time.perf_counter()
    source_id = ct.create_string_buffer(32)
    check(lib.fidx_parquet_identity(str(parquet_path).encode(), source_id), "parquet_identity")
    id_ms = (time.perf_counter() - t_id0) * 1e3

    pf = pq.ParquetFile(parquet_path)
    counts = [pf.metadata.row_group(g).num_rows for g in range(pf.num_row_groups)]
    c_counts = (ct.c_uint32 * len(counts))(*counts)

    writers = []
    for col in columns:
        w = ct.c_void_p()
        check(lib.fidx_col_writer_open(ct.byref(w), col.encode(), b"h(r)", 1729, len(counts), c_counts), f"open {col}")
        writers.append(w)

    # Single-pass multi-column ingest + embedded page metadata JSON
    t_wall0 = time.perf_counter()
    c_ns = 0
    input_bytes = 0
    page_map = {"parquet": parquet_path.name, "groups": len(counts), "columns": {}}
    for col in columns:
        page_map["columns"][col] = []

    for g, nrows in enumerate(counts):
        rg = pf.metadata.row_group(g)
        for ci, col in enumerate(columns):
            idx = pf.schema_arrow.get_field_index(col)
            cc = rg.column(idx)
            page_map["columns"][col].append({
                "g": g, "off": cc.data_page_offset, "sz": cc.total_compressed_size, "rows": nrows
            })
        if nrows < 1024:
            for w in writers:
                check(lib.fidx_col_writer_skip(w), "skip")
            continue
        tbl = pf.read_row_group(g, columns=columns)
        t_c0 = time.perf_counter_ns()
        for ci, col in enumerate(columns):
            w = writers[ci]
            check(lib.fidx_col_writer_begin(w), "begin")
            arr = tbl[col].combine_chunks().cast(pa.binary())
            bufs = arr.buffers()
            val_buf, off_buf, dat_buf = bufs[0], bufs[1], bufs[2]
            batch = FidxBinaryBatch(
                count=len(arr),
                offsets=off_buf.address,
                offsets_size=off_buf.size,
                offset_width=4,
                data=dat_buf.address if dat_buf is not None else 0,
                data_size=dat_buf.size if dat_buf is not None else 0,
                validity=val_buf.address if val_buf is not None else 0,
                validity_size=val_buf.size if val_buf is not None else 0,
                start=arr.offset,
            )
            input_bytes += batch.data_size + batch.offsets_size + batch.validity_size
            check(lib.fidx_col_writer_batch(w, ct.byref(batch)), "batch")
            check(lib.fidx_col_writer_end(w), "end")
        c_ns += time.perf_counter_ns() - t_c0

    pmap_bytes = json.dumps(page_map, separators=(",", ":")).encode()
    c_writers = (ct.c_void_p * len(writers))(*writers)
    t_c0 = time.perf_counter_ns()
    check(lib.fidx_publish(str(sidecar_path).encode(), source_id, c_writers, len(writers),
                           pmap_bytes, len(pmap_bytes)), "publish")
    c_ns += time.perf_counter_ns() - t_c0
    wall_s = time.perf_counter() - t_wall0

    for w in writers:
        lib.fidx_col_writer_close(w)
    check(lib.fidx_verify_file(str(sidecar_path).encode()), "verify_file")

    return {
        "source_id": source_id.raw,
        "groups": len(counts),
        "rows": sum(counts),
        "counts": counts,
        "parquet_bytes": parquet_path.stat().st_size,
        "sidecar_bytes": sidecar_path.stat().st_size,
        "id_ms": id_ms,
        "wall_s": wall_s,
        "c_s": c_ns / 1e9,
        "c_gbps": (input_bytes / 1e9) / (c_ns / 1e9),
    }


def bench_table(lib, name: str, parquet_path: Path, sidecar_path: Path, columns: list[str],
                queries: list[dict], build_info: dict):
    pf = pq.ParquetFile(parquet_path)
    counts = build_info["counts"]
    src_id = build_info["source_id"]

    # 1. Pure-C index lookup benchmark (cold + warm)
    cold_us, warm_us = {}, {}
    out_mask = ct.c_uint64(0)

    def run_index_query(readers, q):
        hits = []
        if len(q["terms"]) == 1:
            col, val = q["terms"][0]
            kb = val.encode()
            r = readers[col]
            for g, nr in enumerate(counts):
                rc = lib.fidx_lookup_blocks(r, g, nr, FIDX_EQ, kb, len(kb), ct.byref(out_mask))
                if rc in (FIDX_OK, FIDX_UNAVAILABLE) and out_mask.value:
                    hits.append((g, out_mask.value))
        else:
            t_arr = (FidxTerm * len(q["terms"]))()
            kbufs = []
            for ti, (col, val) in enumerate(q["terms"]):
                kb = ct.create_string_buffer(val.encode())
                kbufs.append(kb)
                t_arr[ti] = FidxTerm(readers[col], FIDX_EQ, ct.addressof(kb), len(val))
            for g, nr in enumerate(counts):
                rc = lib.fidx_and_blocks(g, nr, t_arr, len(q["terms"]), ct.byref(out_mask))
                if rc in (FIDX_OK, FIDX_UNAVAILABLE) and out_mask.value:
                    hits.append((g, out_mask.value))
        return hits

    # Cold index queries
    for q in queries:
        evict(sidecar_path)
        t0 = time.perf_counter_ns()
        ff = ct.c_void_p()
        check(lib.fidx_open(ct.byref(ff), str(sidecar_path).encode(), src_id, FIDX_OPEN_FAST), "open")
        readers = {}
        for col in columns:
            r = ct.c_void_p()
            check(lib.fidx_column(ff, col.encode(), ct.byref(r)), "col")
            readers[col] = r
        run_index_query(readers, q)
        dt = (time.perf_counter_ns() - t0) / 1e3
        cold_us.setdefault(q["kind"], []).append(dt)
        for r in readers.values():
            lib.fidx_reader_close(r)
        lib.fidx_close(ff)

    # Warm index queries (reused mmap + scratch)
    ff = ct.c_void_p()
    check(lib.fidx_open(ct.byref(ff), str(sidecar_path).encode(), src_id, FIDX_OPEN_FAST), "open")
    readers = {}
    for col in columns:
        r = ct.c_void_p()
        check(lib.fidx_column(ff, col.encode(), ct.byref(r)), "col")
        readers[col] = r
    for _ in range(5):
        for q in queries:
            t0 = time.perf_counter_ns()
            run_index_query(readers, q)
            warm_us.setdefault(q["kind"], []).append((time.perf_counter_ns() - t0) / 1e3)

    # 2. End-to-End Parquet Replay vs Full Parquet Scan with exact digest parity
    e2e_scan_ms, e2e_fidx_ms = {}, {}
    rg_skipped_total, rg_total = 0, 0
    for q in queries:
        qcols = [c for c, _ in q["terms"]]
        # Full scan oracle
        t0 = time.perf_counter()
        oracle_rows = []
        for g in range(len(counts)):
            tbl = pf.read_row_group(g, columns=qcols)
            mask = None
            for col, val in q["terms"]:
                m = pc.equal(tbl[col], pa.scalar(val, pa.string()))
                mask = m if mask is None else pc.and_(mask, m)
            idxs = pc.indices_nonzero(mask).to_pylist()
            for r in idxs:
                oracle_rows.append((g, r))
        scan_ms = (time.perf_counter() - t0) * 1e3

        # Indexed replay: read ONLY candidate row groups + verify candidate rows
        t0 = time.perf_counter()
        cand_groups = run_index_query(readers, q)
        rg_total += len(counts)
        rg_skipped_total += len(counts) - len(cand_groups)
        fidx_rows = []
        s_row, e_row = ct.c_uint32(0), ct.c_uint32(0)
        for g, bmask in cand_groups:
            tbl = pf.read_row_group(g, columns=qcols)
            nr = counts[g]
            if bmask.bit_count() > 8:
                mask = None
                for col, val in q["terms"]:
                    cm = pc.equal(tbl[col], pa.scalar(val, pa.string()))
                    mask = cm if mask is None else pc.and_(mask, cm)
                for local_i in pc.indices_nonzero(mask).to_pylist():
                    fidx_rows.append((g, local_i))
                continue
            m = bmask
            while m:
                b = (m & -m).bit_length() - 1
                m &= m - 1
                lib.fidx_block_row_range(nr, b, ct.byref(s_row), ct.byref(e_row))
                sub = tbl.slice(s_row.value, e_row.value - s_row.value)
                mask = None
                for col, val in q["terms"]:
                    cm = pc.equal(sub[col], pa.scalar(val, pa.string()))
                    mask = cm if mask is None else pc.and_(mask, cm)
                for local_i in pc.indices_nonzero(mask).to_pylist():
                    fidx_rows.append((g, s_row.value + local_i))
        fidx_ms = (time.perf_counter() - t0) * 1e3

        if fidx_rows != oracle_rows:
            raise AssertionError(f"Parity mismatch on {name} {q}: fidx={len(fidx_rows)} oracle={len(oracle_rows)}")
        e2e_scan_ms.setdefault(q["kind"], []).append(scan_ms)
        e2e_fidx_ms.setdefault(q["kind"], []).append(fidx_ms)

    for r in readers.values():
        lib.fidx_reader_close(r)
    lib.fidx_close(ff)

    return {
        "table": name,
        "build": build_info,
        "cold_index_us": {k: {"p50": round(pct(v, 0.5), 1), "p95": round(pct(v, 0.95), 1)} for k, v in cold_us.items()},
        "warm_index_us": {k: {"p50": round(pct(v, 0.5), 1), "p95": round(pct(v, 0.95), 1)} for k, v in warm_us.items()},
        "e2e_ms": {
            k: {
                "scan_p50": round(pct(e2e_scan_ms[k], 0.5), 2),
                "fidx_p50": round(pct(e2e_fidx_ms[k], 0.5), 2),
                "speedup": round(pct(e2e_scan_ms[k], 0.5) / max(1e-6, pct(e2e_fidx_ms[k], 0.5)), 1),
            }
            for k in e2e_scan_ms
        },
        "rg_skip_pct": round(100.0 * rg_skipped_total / max(1, rg_total), 2),
        "parity": "EXACT_MATCH",
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sf", type=float, default=1.0)
    ap.add_argument("--rg-size", type=int, default=65536)
    ap.add_argument("--work-dir", type=Path, default=Path("/tmp/tpch_sf1"))
    ap.add_argument("--lib", type=Path, default=Path("build/libfidx.so"))
    args = ap.parse_args()

    lib = load_lib(args.lib)
    orders_p, lineitem_p = generate_tpch(args.work_dir, args.sf, args.rg_size)

    # Sample real keys from generated Parquet files
    o_tbl = pq.ParquetFile(orders_p).read_row_group(5, columns=["o_orderkey", "o_custkey", "o_clerk", "o_orderdate"])
    l_tbl = pq.ParquetFile(lineitem_p).read_row_group(20, columns=["l_orderkey", "l_partkey", "l_suppkey", "l_shipdate"])

    orders_cols = ["o_orderkey", "o_custkey", "o_clerk", "o_orderdate"]
    lineitem_cols = ["l_orderkey", "l_partkey", "l_suppkey", "l_shipdate"]

    o_fidx = args.work_dir / "orders.fidx"
    l_fidx = args.work_dir / "lineitem.fidx"

    o_build = build_sidecar(lib, orders_p, o_fidx, orders_cols)
    l_build = build_sidecar(lib, lineitem_p, l_fidx, lineitem_cols)

    o_queries = [
        *[{"kind": "0-hit", "terms": [("o_orderkey", f"99999999{i}")]} for i in range(6)],
        *[{"kind": "1-hit (inline)", "terms": [("o_orderkey", o_tbl["o_orderkey"][i * 100].as_py())]} for i in range(6)],
        *[{"kind": "multi-hit", "terms": [("o_custkey", o_tbl["o_custkey"][i * 100].as_py())]} for i in range(6)],
        *[{"kind": "AND 2-col", "terms": [
            ("o_clerk", o_tbl["o_clerk"][i * 100].as_py()),
            ("o_orderdate", o_tbl["o_orderdate"][i * 100].as_py()),
        ]} for i in range(6)],
    ]
    l_queries = [
        *[{"kind": "0-hit", "terms": [("l_orderkey", f"99999999{i}")]} for i in range(6)],
        *[{"kind": "multi-hit", "terms": [("l_orderkey", l_tbl["l_orderkey"][i * 100].as_py())]} for i in range(6)],
        *[{"kind": "AND 2-col", "terms": [
            ("l_orderkey", l_tbl["l_orderkey"][i * 100].as_py()),
            ("l_suppkey", l_tbl["l_suppkey"][i * 100].as_py()),
        ]} for i in range(6)],
    ]

    o_res = bench_table(lib, "tpch.orders", orders_p, o_fidx, orders_cols, o_queries, o_build)
    l_res = bench_table(lib, "tpch.lineitem", lineitem_p, l_fidx, lineitem_cols, l_queries, l_build)

    for res in (o_res, l_res):
        b = res["build"]
        print(f"\n=== {res['table']} ({b['rows']:,} rows, {b['groups']} row groups) ===")
        print(f"  Parquet: {b['parquet_bytes']/1e6:.2f} MB | Sidecar: {b['sidecar_bytes']/1e6:.2f} MB "
              f"({100*b['sidecar_bytes']/b['parquet_bytes']:.1f}%) | EOF ID: {b['id_ms']:.2f} ms")
        print(f"  Build:   wall={b['wall_s']:.2f}s | pure-C={b['c_s']:.2f}s ({b['c_gbps']:.2f} GB/s)")
        print(f"  Row-Group Skip Rate: {res['rg_skip_pct']}% | Oracle Parity: {res['parity']}")
        print("  Latency (index cold/warm µs | e2e scan vs fidx ms):")
        for k in res["e2e_ms"]:
            ci = res["cold_index_us"][k]["p50"]
            wi = res["warm_index_us"][k]["p50"]
            e = res["e2e_ms"][k]
            print(f"    {k:16s} | idx cold={ci:7.1f} µs  warm={wi:6.1f} µs | "
                  f"e2e scan={e['scan_p50']:7.2f} ms  fidx={e['fidx_p50']:6.2f} ms ({e['speedup']:6.1f}x)")


if __name__ == "__main__":
    main()
