#!/usr/bin/env python3
"""Sample a small, private fidx query list from a sealed flat Parquet file."""

import argparse
from bisect import bisect_left
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
from itertools import islice, zip_longest
import json
import os
from pathlib import Path
import random
import sys
import tempfile

import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq


COLUMNS = ("domain", "url_uri", "url_path", "client_real_ip")
KEY_COLUMNS = COLUMNS[:2]
SLICE_BYTES = 19
SHORT_BYTES = 8
MAX_SAMPLE_KEY_BYTES = 4096
POOL_PER_GROUP = 8
HOT_POOL = 32
SOFT_HOT_ROWS = 10_000
QUOTAS = {
    "sparse_exact": 5,
    "hot_exact": 1,
    "absent_domain_candidate": 3,
    "absent_uri_candidate": 3,
    "cross_row_candidate": 3,
    "compatible_prefix": 2,
    "short_prefix": 2,
}


class SampleError(Exception):
    pass


@dataclass(frozen=True, repr=False)
class Probe:
    kind: str
    domain: bytes
    uri: bytes
    prefix: bool = False

    def as_json(self):
        result = {"probe_kind": self.kind}
        for name, value in zip(KEY_COLUMNS, (self.domain, self.uri)):
            try:
                result[name] = value.decode("utf-8")
            except UnicodeDecodeError:
                result[name + "_hex"] = value.hex()
        if self.prefix:
            result["uri_op"] = "prefix"
        return result


def check_schema(pf):
    leaves = {pf.schema.column(i).path: pf.schema.column(i) for i in range(len(pf.schema))}
    for name in COLUMNS:
        leaf = leaves.get(name)
        indices = pf.schema_arrow.get_all_field_indices(name)
        if (leaf is None or leaf.physical_type != "BYTE_ARRAY" or leaf.max_repetition_level
                or len(indices) != 1 or pf.schema_arrow.field(indices[0]).type not in (
                    pa.binary(), pa.large_binary(), pa.string(), pa.large_string(),
                )):
            raise SampleError(f"{name}: expected one flat, non-repeated BYTE_ARRAY column")


def pick_groups(groups, limit):
    limit = min(limit, len(groups))
    if not limit:
        return []
    if limit == 1:
        return [groups[len(groups) // 2]]
    return [groups[i * (len(groups) - 1) // (limit - 1)] for i in range(limit)]


def sample_group(pf, group, rows, count, seed, batch_size):
    rng = random.Random(f"{seed}:{group}")
    count = min(count, rows)
    positions = [rng.randrange(i * rows // count, (i + 1) * rows // count)
                 for i in range(count)]
    start = used = 0
    pairs, domain_keys, uri_keys = Counter(), set(), set()
    for batch in pf.iter_batches(row_groups=[group], columns=list(KEY_COLUMNS),
                                 batch_size=batch_size, use_threads=False):
        stop = start + len(batch)
        end = bisect_left(positions, stop, lo=used)
        if end > used:
            take = pa.array([row - start for row in positions[used:end]], type=pa.int32())
            domains, uris = (batch[name].take(take).cast(pa.binary()).to_pylist()
                             for name in KEY_COLUMNS)
            for domain, uri in zip(domains, uris):
                domain_ok = domain is not None and len(domain) <= MAX_SAMPLE_KEY_BYTES
                uri_ok = uri is not None and len(uri) <= MAX_SAMPLE_KEY_BYTES
                if domain_ok:
                    domain_keys.add(domain)
                if uri_ok:
                    uri_keys.add(uri)
                if domain_ok and uri_ok:
                    pairs[domain, uri] += 1
        used, start = end, stop
        if used == count:
            break
    if used != count:
        raise SampleError("a row group ended before its sampled positions")
    return pairs, domain_keys, uri_keys, count


def distinct(values):
    return iter(dict.fromkeys(values))


def spread(pools):
    if pools:
        yield from distinct(item for row in zip_longest(*pools) for item in row if item is not None)


def cross_pairs(anchors, donors, pairs):
    uris = list(distinct(uri for _, uri in donors))
    for domain in distinct(domain for domain, _ in anchors):
        for uri in uris:
            if (domain, uri) not in pairs:
                yield Probe("cross_row_candidate", domain, uri)
                break


def missing_key(kind, seed, ordinal, occupied, leading, trailing=b""):
    for i in range(len(occupied) + 1):
        token = hashlib.sha256(f"{kind}:{seed}:{ordinal}:{i}".encode()).hexdigest()[:32].encode()
        key = leading + token + trailing
        if key not in occupied:
            return key
    raise SampleError("could not construct a distinct sampled-miss candidate")


class PositiveCounts:
    """Count only a fixed shortlist; optionally saturate after the guard threshold."""

    def __init__(self, probes, cap=None):
        self.exact = defaultdict(list)
        self.prefixes = defaultdict(list)
        self.domains = set()
        self.counts = Counter()
        self.cap = cap
        for probe in probes:
            self.domains.add(probe.domain)
            if probe.prefix:
                self.prefixes[probe.domain].append(probe)
            else:
                self.exact[probe.domain, probe.uri].append(probe)

    def add(self, domain, uri, n=1):
        for probe in self.exact.get((domain, uri), ()):
            self.bump(probe, n)
        for probe in self.prefixes.get(domain, ()):
            if uri.startswith(probe.uri):
                self.bump(probe, n)

    def bump(self, probe, n):
        value = self.counts[probe] + n
        self.counts[probe] = value if self.cap is None else min(self.cap + 1, value)


def guard_counts(pf, tally, batch_size):
    if not tally.domains:
        return
    keys = pa.array(sorted(tally.domains), type=pa.binary())
    for batch in pf.iter_batches(columns=list(KEY_COLUMNS), batch_size=batch_size, use_threads=False):
        domain = batch["domain"].cast(pa.binary())
        keep = pc.is_in(domain, value_set=keys)
        if not pc.any(keep).as_py():
            continue
        uri = batch["url_uri"].cast(pa.binary())
        for d, u in zip(pc.filter(domain, keep).to_pylist(), pc.filter(uri, keep).to_pylist()):
            if u is not None:
                tally.add(d, u)


def positive_pools(groups, counts, average_weight, hot_limit):
    pools = {kind: [] for kind in ("sparse_exact", "compatible_prefix", "short_prefix")}
    for ordered in groups:
        pools["sparse_exact"].append(list(islice(
            (Probe("sparse_exact", d, u) for d, u in ordered if counts[d, u] == 1),
            POOL_PER_GROUP,
        )))
        for kind, size in (("compatible_prefix", SLICE_BYTES), ("short_prefix", SHORT_BYTES)):
            probes = (Probe(kind, d, u[:min(size, len(u) - 1)], True)
                      for d, u in ordered
                      if len(u) > (size if kind == "compatible_prefix" else 1))
            pools[kind].append(list(islice(distinct(probes), POOL_PER_GROUP)))

    def hot_rank(pair):
        n = counts[pair]
        within = n * average_weight <= hot_limit
        return (not within, -n if within else n, pair)

    hot = sorted((pair for pair, n in counts.items() if n > 1), key=hot_rank)[:HOT_POOL]
    pools["hot_exact"] = [[Probe("hot_exact", d, u) for d, u in hot]]
    frequencies = Counter()
    for (d, _), n in counts.items():
        frequencies[d] += n
    common = sorted(((d, u) for (d, u), n in counts.items() if n == 1 and frequencies[d] > 1),
                    key=lambda pair: -frequencies[pair[0]])[:HOT_POOL]
    pools["common_domain_exact"] = [[Probe("common_domain_exact", d, u) for d, u in common]]
    return pools


def choose_positives(pools, counts, cap):
    def within_cap(probe):
        return cap is None or counts[probe] <= cap

    hot = pools["hot_exact"][0]
    if cap is not None:
        hot.sort(key=counts.__getitem__, reverse=True)
    common = pools["common_domain_exact"][0]
    selected_hot = next((p for p in hot if within_cap(p)), None)
    if selected_hot is None:
        selected_hot = next((p for p in common if within_cap(p)), None)
    selected = {"hot_exact": [selected_hot] if selected_hot is not None else []}
    for kind in ("sparse_exact", "compatible_prefix", "short_prefix"):
        for pool in pools[kind]:
            pool.sort(key=counts.__getitem__)
        choices = (p for p in spread(pools[kind]) if within_cap(p)
                   and not (kind == "sparse_exact" and selected_hot is not None
                            and (p.domain, p.uri) == (selected_hot.domain, selected_hot.uri)))
        selected[kind] = list(islice(choices, QUOTAS[kind]))
    return selected


def build_probes(pf, args):
    all_rows = [pf.metadata.row_group(g).num_rows for g in range(pf.num_row_groups)]
    groups = pick_groups([g for g, n in enumerate(all_rows) if n], args.max_groups)
    samples, counts, domain_keys, uri_keys = [], Counter(), set(), set()
    drawn = 0
    for g in groups:
        keys, domains, uris, n = sample_group(
            pf, g, all_rows[g], args.sample_per_group, args.seed, args.batch_size,
        )
        counts.update(keys)
        samples.append(keys)
        domain_keys.update(domains)
        uri_keys.update(uris)
        drawn += n
    if not counts:
        raise SampleError("sample contained no eligible non-null domain/URI pairs")

    # Stable sort puts rare pairs first, retaining row order on ties.
    ordered_groups = [sorted(keys, key=counts.__getitem__) for keys in samples]
    cap = args.max_positive_hits
    pools = positive_pools(ordered_groups, counts, sum(all_rows) / drawn, cap or SOFT_HOT_ROWS)
    shortlist = [p for group_pools in pools.values() for p in spread(group_pools)]
    tally = PositiveCounts(shortlist, cap)
    if cap is not None:
        guard_counts(pf, tally, args.batch_size)
        if any(tally.counts[p] == 0 for p in shortlist):
            raise SampleError("a sampled positive did not match during the guard pass")
    else:
        for (d, u), n in counts.items():
            tally.add(d, u, n)

    selected = choose_positives(pools, tally.counts, cap)
    if not any(selected.values()):
        raise SampleError("no positive probe fit the requested hit cap")
    anchors = list(islice(
        spread([pairs[:POOL_PER_GROUP] for pairs in ordered_groups]),
        max(QUOTAS["absent_domain_candidate"], QUOTAS["absent_uri_candidate"]),
    ))
    selected["absent_domain_candidate"] = [
        Probe("absent_domain_candidate",
              missing_key("domain", args.seed, i, domain_keys, b"fidx-probe-", b".invalid"), u)
        for i, (_, u) in enumerate(anchors[:QUOTAS["absent_domain_candidate"]])
    ]
    selected["absent_uri_candidate"] = [
        Probe("absent_uri_candidate", d,
              missing_key("uri", args.seed, i, uri_keys, u[:SLICE_BYTES] + b"/fidx-probe-"))
        for i, (d, u) in enumerate(anchors[:QUOTAS["absent_uri_candidate"]])
    ]
    cross = spread([list(islice(cross_pairs(pairs, pairs, counts), POOL_PER_GROUP))
                    for pairs in ordered_groups])
    quota = QUOTAS["cross_row_candidate"]
    selected["cross_row_candidate"] = list(islice(cross, quota))
    if len(selected["cross_row_candidate"]) < quota:
        all_pairs = list(counts)
        cross = cross_pairs(all_pairs, all_pairs, counts)
        selected["cross_row_candidate"] = list(islice(
            distinct([*selected["cross_row_candidate"], *islice(cross, 2 * quota)]), quota,
        ))
    probes = [p for kind in QUOTAS for p in selected[kind]]
    return probes, len(groups), drawn


def snapshot(path):
    st = path.stat()
    return st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns


def write_private(path, queries):
    # Publish atomically without replacing an existing result or following a symlink.
    with tempfile.NamedTemporaryFile(mode="w", encoding="ascii", dir=path.parent,
                                     prefix=".queries-", delete=False) as output:
        temporary = Path(output.name)
        try:
            json.dump(queries, output, ensure_ascii=True, indent=2)
            output.write("\n")
            output.close()
            os.link(temporary, path)
        finally:
            temporary.unlink()


def bounded_int(low, high):
    def parse(value):
        n = int(value)
        if not low <= n <= high:
            raise argparse.ArgumentTypeError(f"expected integer in [{low}, {high}]")
        return n
    return parse


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--parquet", required=True, type=Path)
    parser.add_argument("--queries", required=True, type=Path, help="new private output file")
    parser.add_argument("--seed", type=int, default=1729)
    parser.add_argument("--max-groups", type=bounded_int(1, 16), default=6)
    parser.add_argument("--sample-per-group", type=bounded_int(1, 4096), default=2048)
    parser.add_argument("--batch-size", type=bounded_int(1, 65536), default=32768)
    parser.add_argument("--max-positive-hits", type=bounded_int(1, 2**31 - 1),
                        help="optional full-file count-only preflight for positive probes")
    args = parser.parse_args()
    try:
        if os.path.lexists(args.queries):
            raise SampleError("output already exists; choose a new --queries path")
        before = snapshot(args.parquet)
        with pq.ParquetFile(args.parquet, pre_buffer=False) as pf:
            check_schema(pf)
            probes, groups, drawn = build_probes(pf, args)
        if before != snapshot(args.parquet):
            raise SampleError("Parquet snapshot changed during sampling")
        queries = [p.as_json() for p in probes]
        write_private(args.queries, queries)
    except SampleError as exc:
        parser.exit(2, f"sampling failed: {exc}\n")
    except (OSError, pa.ArrowException, ValueError, OverflowError, MemoryError) as exc:
        # Arrow diagnostics may include source values, so expose only the type.
        parser.exit(2, f"sampling failed: {type(exc).__name__}\n")

    stats = Counter(p.kind for p in probes)
    print(json.dumps({
        "queries": len(probes),
        "groups_sampled": groups,
        "rows_sampled": drawn,
        "queries_requiring_hex": sum("domain_hex" in q or "url_uri_hex" in q for q in queries),
        "max_positive_hits": args.max_positive_hits,
        "probe_counts": {kind: stats[kind] for kind in (*QUOTAS, "common_domain_exact")},
        "underfilled": [kind for kind, quota in QUOTAS.items() if stats[kind] < quota],
    }, sort_keys=True), file=sys.stderr)


if __name__ == "__main__":
    main()
