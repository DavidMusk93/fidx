---
doc_id: fidx-id-entropy-fairness-2026-12-08
kind: study
status: archived
authority: evidence
applies_to:
  - fidx-id-point-benchmarks
depends_on: []
supersedes: []
verified_by:
  - results.json
  - entropy.json
  - page-layout.json
  - evidence.tar.gz
---

# Two-column FIDX versus Tide BFI3: entropy and device-hit cost

Full-hash FIDX is faster for the measured sparse hits after correcting the
column mismatch: **15.37x warm for one-hit log IDs and 4.18x for one-hit
device IDs**. It uses **215.817 MB versus BFI3's 70.255 MB**, both now complete
two-column files. The device-hit penalty comes from larger selected Parquet
pages and dictionary dependencies. Device IDs have substantially **lower**
measured entropy than log IDs; high entropy is not the explanation.

Measured on 2026-12-08 using the same preserved three TLB files,
14,051,789 rows, 49 row groups and 113 independent original-ID equality
queries. CF ran scan, full-hash FIDX, tail-eight FIDX and actual Tide BFI3
with three paired trials and cold/warm reopen measurements. All 600 real
and 208 dictionary/plain synthetic records matched exact ordered oracle
rows and digests. The entropy census covers every row of both ID columns.

The earlier [BFI comparison](../tide-bfi/report.md) built six FIDX columns
and two BFI columns. Its total file sizes and build observations were
different-work measurements. Its ID query paths used only the queried column,
but still opened the six-column container and copied its shared page map.
Use this rerun for the cross-index comparison. Historical raw results remain
unchanged.

Both new index files contain exactly `log_id` and `device_id`. FIDX retains
six logical schema positions in its PMAP directory so workload column
ordinals stay stable; the other four positions are empty, with no page
payloads and no source-column reads. The directory overhead is included
in the file totals. FIDX's two ID members are byte-identical to the original
corresponding members, and the BFI3 files are byte-identical to the originals.
All deterministic candidate, compressed-read and decoded-position counters
also match the historical six-column replay.

| Complete two-column files across three sources | Full FIDX | Tail-eight FIDX | Tide BFI3 |
| --- | ---: | ---: | ---: |
| File bytes | 215,817,149 | 215,894,071 | 70,254,784 |
| File size, decimal MB | 215.817 | 215.894 | 70.255 |
| One observed build, summed seconds | 4.370 | 3.324 | 1.237 |
| Indexed source columns | 2 | 2 | 2 |

FIDX is 3.072x the BFI storage in this configuration. These are equal-column
measurements, not equal-capacity measurements: FIDX stores row selections
and page metadata; BFI3 stores row-group membership. Builds read exactly
the same two source-column chunks; FIDX additionally records page locations
and publishes row-selection structures. Build timings are single observations
with fixed build order, not a repeated build-speed experiment.

Each point case below uses the first deterministic manifest representative
of its class per participating source. Within each trial, sum elapsed seconds
across those sources, compute BFI/full, then take the median across three
trials. Ratio-of-medians is not used. Times are medians of source-summed
measurements, not latency percentiles. Batch queries share reads and are
reported separately.

| Point case | Sources | Full warm ms | BFI warm ms | Warm BFI/full | Warm trial range | Cold BFI/full |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| log_id / absent | 3 | 0.946 | 28.340 | 30.82x | 29.78–31.75x | 1.09x |
| log_id / suffix_alias_absent | 3 | 1.091 | 41.356 | 37.06x | 35.04–42.47x | 1.46x |
| log_id / exact_1_hit | 3 | 6.560 | 101.416 | 15.37x | 14.90–17.67x | 2.60x |
| log_id / exact_10_hit | 1 | 4.660 | 29.001 | 6.46x | 6.22–7.66x | 2.00x |
| device_id / absent | 3 | 1.037 | 30.191 | 30.39x | 26.61–31.65x | 1.31x |
| device_id / suffix_alias_absent | 3 | 0.993 | 0.511 | 0.54x | 0.43–0.61x | 0.17x |
| device_id / exact_1_hit | 3 | 15.869 | 65.913 | 4.18x | 3.66–4.65x | 1.36x |
| device_id / exact_10_hit | 3 | 17.798 | 50.171 | 2.82x | 2.47–3.13x | 1.03x |

The independent-point batch has warm BFI/full 18.43x
(18.25–18.74x across trials), and cold 2.10x. Cold device ten-hit trials
range from 0.992x to 1.164x, so the small median advantage is not robust.
Device suffix-sharing misses select no Parquet rows in either full FIDX or
BFI; BFI's cheaper measured open/probe wins. A claim that full-hash FIDX
always beats BFI is contradicted by this case.

## What entropy measures

Let \(X\) be the complete original ID and \(T=X[-8:]\) its last eight
bytes. Choose a non-null row uniformly within a row group \(g\), and let
\(p_g(x)\) be its exact observed value frequency. The finite-corpus entropy is

\[
H(X\mid G=g)=-\sum_x p_g(x)\log_2 p_g(x).
\]

The pooled conditional entropy weights row-group entropies by non-null row
count. It is not an entropy computed from merging distinct values across
all files. Because the suffix is deterministic given the full value,

\[
H(X\mid T,G)=H(X\mid G)-H(T\mid G).
\]

This is the average identifying information removed by slicing, in bits
per observed non-null row. All real ID values are non-null; empty byte
strings are valid distinct symbols and are included. Distinct counts below
sum per-row-group cardinalities, so a value repeated across groups can be
counted more than once.

| Exact aggregate | log_id | device_id |
| --- | ---: | ---: |
| Non-null positions | 14,051,789 | 14,051,789 |
| Sum of full-value RG cardinalities | 13,831,272 | 6,380,328 |
| Sum of tail-eight RG cardinalities | 13,817,870 | 6,373,111 |
| Mean full-value byte length | 34.531 | 8.472 |
| One-byte positions | 43,115 | 6,947,183 |
| Empty positions | 4,690 | 17,369 |
| \(H(X\mid G)\), bits | 18.105031 | 9.547477 |
| \(H(T\mid G)\), bits | 18.100221 | 9.546371 |
| \(H(X\mid T,G)\), bits lost | 0.004810 | 0.001106 |
| Additional same-suffix pair probability | 2.537e-7 | 4.388e-9 |

The pair probability chooses two distinct row positions within the same
group, weighting groups by their number of possible ordered pairs:

\[
A=\frac{\sum_g\left[\sum_t n_g(t)(n_g(t)-1)
                 -\sum_x n_g(x)(n_g(x)-1)\right]}
        {\sum_g N_g(N_g-1)}.
\]

It excludes pairs whose full values are already equal. It is not a hash
false-positive probability, nor a rate over the deliberately selected
query panel. Device IDs have a strong head and a large rare-value tail:
49.44% of positions have a one-byte value, while the sum of RG
cardinalities still exceeds 6.38 million. Low average entropy does not
mean there are few distinct rare IDs.

The [Stanford information-theory notes](https://web.stanford.edu/class/ee376a/files/lecture_notes.pdf)
explain entropy, conditional entropy and lossless coding. For a discrete
nondegenerate symbol source with its codebook available, Shannon's bound and optimal
binary Huffman coding give \(H\leq L_{\mathrm{Huffman}}<H+1\).
That bounds average symbol-code length under that model. It does not
bound total Parquet or index bytes without the dictionary, key strings,
metadata, random-access structure and correlation model. Whole-value
frequency entropy also differs from byte entropy and sequence entropy rate:
shared textual structure can compress log strings even when most complete
strings are unique.

## Why a small average loss can hurt a particular point query

The suffix transform merges values before hashing. For a query \(q\),
the relevant loss is the number and physical locations of rows sharing
its suffix, not the corpus-wide mean entropy loss:

\[
C_T(q,g)=\sum_x n_g(x)\,\mathbf{1}[x[-8:]=q[-8:]],\qquad
C_X(q,g)=n_g(q).
\]

A full-value hash preserves the distinctions until hash/fingerprint
collisions; exact equality is still checked against Parquet. Hashing a
suffix cannot recover information already discarded. Increasing hash
width or bucket count cannot distinguish values with the same suffix.

| Representative class, pooled | Exact rows | Full candidates | Tail candidates | Full compressed bytes | Tail compressed bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| log_id / one hit | 3 | 3 | 128 | 395,778 | 2,450,653 |
| device_id / one hit | 3 | 3 | 3 | 1,698,442 | 1,698,442 |
| log_id / suffix-sharing miss | 0 | 0 | 6 | 0 | 501,872 |
| device_id / suffix-sharing miss | 0 | 0 | 4 | 0 | 2,080,055 |

Source-01's one-hit log representative has 1 full-value row and 126
same-suffix rows. The small average log entropy loss hides this query's
large conditional collision class. Selected device hit candidates and
reads are identical between full and tail hashing; their device-hit cost
cannot be attributed to suffix entropy loss. Constructed suffix-sharing
misses test a known failure class, not the natural production query mix.

## Why device hits decode more

All 49 log chunks use plain data pages, with 517 pages in total and
no dictionaries. Device chunks contain 172 data pages; 47 of 49 chunks
have dictionary pages, and 45 contain both dictionary and plain data
pages. Two dictionary-only chunks and two dictionary-free chunks complete
the census. Device dictionary pages total 20,107,504 compressed bytes.

The observed device skew permits compressed dictionary/RLE indices to
represent many rows in a page. The rare-value tail also leaves many
distinct dictionary entries; the actual writer falls back to plain
encoding in most chunks. The census establishes this layout, without
claiming the writer chose it from a computed Shannon entropy.

| Source, first RG one-hit page | Plain log positions | Device positions | Device dictionary bytes | Device data-page bytes | Full device bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| 01 | 28,672 | 98,304 | 447,669 | 124,526 | 572,195 |
| 02 | 28,672 | 176,128 | 433,976 | 128,356 | 562,332 |
| 03 | 28,672 | 102,400 | 439,562 | 124,353 | 563,915 |

Each representative selects one actual matching row per source and one
data page. The three device queries decode 376,832 positions versus
86,016 for log IDs: **4.381x** as many. They read 1,698,442 versus
395,778 compressed bytes: **4.291x** as many. The dictionary dependencies
alone contribute 1,321,207 bytes, **77.79%** of those device reads.
Source-01's dictionary contains 55,131 entries and 1,090,718 bytes of
uncompressed dictionary payload; exact decoding needs that dictionary
even though only one row is ultimately retained.

The archived page extractor records actual page spans. An independent
validator maps exact oracle positions to those pages and dictionary
dependencies. Its predicted compressed bytes and decoded positions match
every full-hash representative, including zero-read misses. This explains
the extra physical work. It does not measure isolated dictionary CPU,
decompression CPU or a counterfactual faster decoder.

For dictionary-only chunks, the current replay first scans the dictionary
to reject absent values; a surviving dictionary-encoded page then needs
the dictionary again in its gathered stream. The three one-hit cases
above are mixed-encoding chunks and incur no such prefilter read.
Do not assume that every dictionary page can reject a value absent from
its dictionary: a later plain page may contain it.

For \(K\) uniformly scattered candidate positions, a useful occupancy
model is

\[
\mathbb{E}[\text{pages touched}]
 =\sum_p\left[1-\left(1-\frac{r_p}{N}\right)^K\right].
\]

This assumes independent draws with replacement; real candidate positions
and exact page spans are preferable. Large \(r_p\) makes page-level
pruning saturate sooner. The illustrative 1,000-row page assumption in
older format discussions does not describe this corpus: the measured
one-hit pages contain 28,672–176,128 positions. Low source entropy can
help whole-chunk compression while leaving a costly random-access decode
floor for rare hits.

```text
+----------------------------------------+
| Layer 1: device frequency skew         |
+----------------------------------------+
                    |
                    v
+----------------------------------------+
| Layer 2: large pages and dictionaries  |
+----------------------------------------+
                    |
                    v
+----------------------------------------+
| Layer 3: exact point-query recheck     |
+----------------------------------------+
                    |
                    v
+----------------------------------------+
| Layer 4: more read and decode work     |
+----------------------------------------+
```

## Why FIDX full hash wins many sparse cases

Full hashing is only one part of the explanation. FIDX returns candidate
row ordinals, then the page map limits original-value rechecks to
selected pages. BFI3 returns candidate row groups; this measured adapter
decodes the complete requested column chunk of each selected group.
Both recheck the same original full-ID equality through the same native
Parquet decoder. Candidate granularity, false-positive groups and page
layout determine the saved work.

| One-hit representatives | Full / BFI candidates | Full / BFI decoded positions | Full / BFI compressed bytes |
| --- | ---: | ---: | ---: |
| log_id | 3 / 2,100,000 | 86,016 / 2,100,000 | 395,778 / 8,849,183 |
| device_id | 3 / 1,800,000 | 376,832 / 1,800,000 | 1,698,442 / 8,064,525 |

BFI3's measured policy uses one hash and
`AutoHashBucketCount(max_row_group_rows)`, with a power-of-two ceiling
targeting ten bits per row. For a genuinely absent key and \(D\) distinct
indexed full values in a group with \(m\) buckets, independent uniform
hashing predicts

\[
P(\text{group retained})=1-\left(1-\frac1m\right)^D
 \approx 1-e^{-D/m}.
\]

Repeated rows do not add independent occupied buckets; use distinct
cardinality \(D\), not row count \(N\) or \(2^H\), in this model.
It is a model, not a validation of uniformity for these selected keys.
The measured ordinary misses retain 600,000 log or 900,000 device
candidate positions, while the chosen device suffix-sharing misses
retain none. Query-specific BFI collisions remain important even when
device average entropy is lower.

FIDX's fixed fingerprints and reference slots also are not an entropy
code. `fx_bucket_count_for` sizes the table from distinct hashes, subject
to load and power-of-two boundaries. Slicing away a few distinct values
need not cross a capacity boundary; merged postings can grow instead.
Full and tail ID tables have the same tag/ref byte totals on this corpus,
and the tail files are 76,922 bytes larger. Raw input byte length does
not determine hash-table storage.

## Verification, limitations and next experiments

The compiled FIDX core library is unchanged and shared between variants.
The benchmark adapter now publishes only two members. FIDX full and tail
workload libraries differ only in the two ID pipeline literals.
The common replay and transitive header hashes are pinned separately
from CF's explicit executable-source manifest.

The CF environment is the original pinned Arrow/Parquet 8 Tide fork,
GCC 8.3.0, Release `-O3 -DNDEBUG`, OpenSSL 1.1 and an explicit 20-DSO
loader closure. Actual Tide BFI3 code is supplied by
`libfringedb_common.a` from source revision
`40547f42b157158fbe78597a7c032623e292e0e5`, hash
`53cccee1d49f3227c97a89f58eda16a410016813d1333e15d6cd10b45cd9fce5`.

The replay timer includes source/footer/metadata, sidecar open/probe,
compressed reads and original-value recheck. It excludes workload/oracle
loading, eviction advice and final result comparison. CPU 8 is pinned
on a shared Xeon Platinum 8457C host, with a two-CPU container quota,
4 GiB limit and default NUMA policy. Arms rotate by trial/source/scope.
Cold means eviction advice and reopening; warm means another reopen
without advice, not a persistent production reader. Kernel read counters
are retained; eviction is advisory.

Entropy and page extraction finished before the timing campaign. They
use Arrow 20 for offline measurement of the same immutable Parquet
bytes; the timed comparison consistently uses the CF Arrow 8 fork.
Page-span and compressed-byte reconciliation ties the offline layout to
the actual timed reads.

| Verification | Result | Boundary |
| --- | --- | --- |
| Every build file and build-read scope | Two columns; exact ID payloads and original BFI bytes | PMAP has six logical directory slots, two populated columns |
| Real and synthetic exact results | 600 + 208 records passed | Same original corpus and selected representatives |
| Historical deterministic work | All real scopes match | Fresh timings differ and are retained separately |
| Entropy census | 98 chunks; exact frequencies, query-count oracle reconciliation | Finite corpus; no estimate of future source entropy |
| Page attribution | All 98 chunk byte totals and all representative full-hash reads reconcile | No per-stage CPU attribution |
| Native and C++ verification | Receipts in archive | Changed benchmark code; core library unchanged |
| Production Tide planner, BFI5, equal-capacity choice | Unmeasured | Local BFI3 group adapter only |

Use full-ID hashing as the next default-change candidate, with the same
exact oracle and fallback checks; this report does not change the
committed tail-eight default. For device performance, separately test
smaller Parquet pages, dictionary reuse and a reader that consumes only
selected row positions. Account for extra page headers, dictionary
storage, build cost and repeated hot IDs. BFI may also benefit from a
production page/dictionary-aware reader; that is a new comparison.

Do not adopt Huffman coding of tags or row references solely because
device entropy is low: it may reduce serialized bytes while increasing
random-access, rank or decoding cost. Measure an actual implementation.
Broaden keys and sources, add the frequent one-byte value class, and
measure equal-capacity BFI configurations before generalizing this
sparse-query result.

[results.json](results.json) contains fresh raw timings, storage breakdown,
paired trial ranges, CF receipts and oracle/page validation.
[entropy.json](entropy.json) contains exact per-RG aggregates and
key-free query frequency counts. [page-layout.json](page-layout.json)
contains page spans and dictionary sizes.
[evidence.tar.gz](evidence.tar.gz) preserves source snapshots, the scoped
patch, locks, manifests, independent validator and logs.
[reproduce.md](reproduce.md) describes rerunning from FIDX without Flowkit.
No original IDs, Parquet data, workload/oracle files or private Tide
sources/providers are included.

The durable [nmem analysis](nowledgemem://memory/47349bf6-9f13-4e00-a188-a01ea3d7eefb)
records the metric definitions, entropy boundaries and device decode mechanism,
and supports the earlier full-key/Parquet-decoding learning.
