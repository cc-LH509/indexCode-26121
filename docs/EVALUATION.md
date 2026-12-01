# Standalone DELI evaluation

新增的 `deli_bench` 支持文件输入、构建与动态更新、GEOS 正确性检查和 CSV 导出。
下面的示例均在 `deliCode` 目录执行，附带的输入文件为人工构造的合成样例。

This evaluator uses the existing core headers. It does not invoke the private
research benchmark, load a commercial platform, or compare competing indexes.
It measures a single DELI instance in one thread with foreground maintenance.

## Quick start

Build the package as described in the README, then run:

```bash
mkdir -p results
./build/deli_bench \
  --data_file examples/input/objects.wkt \
  --query_file examples/input/queries.csv \
  --initial_count 4 --insert_fraction 0.25 --delete_fraction 0.25 \
  --block_size 2 --local_delta_bound 1 \
  --validate_every 1 --export_answers 1 \
  --output_prefix results/staged
```

This loads eight objects, builds over IDs 0–3, queries the initial state,
inserts IDs 4–5, queries again, deletes IDs 0–1, and queries the final state.
The three queries in the example file run at each of the three stages, so
there are nine checked queries, two inserts and two deletes. All query answer
sets are compared with an independent exhaustive GEOS scan by default.

Use `./build/deli_bench --help` for the full option list. Options use the
original project's `--snake_case value` style. Booleans take `0` or `1`.
Unknown, repeated, malformed and missing-valued options fail explicitly.

## Data files and stable IDs

The object loader accepts one of these line-based representations:

```text
POINT (0 0)
LINESTRING (-1 0, 1 0)
```

```csv
id,wkt
100,"POINT (0 0)"
101,"LINESTRING (-1 0, 1 0)"
```

A CSV row must contain exactly one WKT geometry field. Quote that field when
it contains commas, and escape CSV quotes by doubling them. An initial header
containing `wkt` or `geometry` is accepted. Bare WKT is read as a complete line.
Multiline CSV/WKT records and EWKT `SRID=...` prefixes are not supported.
Blank lines, `#` comment lines, a UTF-8 BOM and CRLF endings are accepted.

The evaluator assigns **dense zero-based object IDs in loaded record order**.
An external CSV `id` column is descriptive and does not replace these IDs.
It rejects malformed, empty or topologically invalid geometries with file and
line diagnostics, rather than silently dropping them and shifting later IDs.
`--limit N` reads the first N geometry records; 0 reads the entire file.
All future insertion objects must already be present in this loaded pool.

There is no sampling, CRS conversion or geographic wraparound. The default
Morton grid is origin `(-180,-90)`, cell size `5e-7`. Set `--cell_xmin`,
`--cell_ymin`, and `--cell_size` to match your common object/query coordinates.
The projected coordinates must be finite and in `[0,2^32)`.

## Generating query files

The optional [Java/JTS STRtree generator](../java/jts-query-generator/README.md)
constructs rectangle windows from a supplied WKT object pool. It ships as source
with Maven configuration. Its nine-column output can be read directly by this
evaluator. The Java module is independent of the C++ build.

For synthetic WKT generation, candidate-pool selection/validation and
geometry/MBR/Morton statistics, see [DATA_TOOLS.md](DATA_TOOLS.md). It includes
a complete generation → Java queries → calibration → DELI workflow.

## Query files

Rectangle CSV accepts the original six-column layout or the five-column form
without `source_geometry_id`. Additional fields after the sixth column
(such as the original query pools' `selectivity,k,mode`) are accepted and ignored:

```csv
query_id,xmin,ymin,xmax,ymax,source_geometry_id
100,-2,-2,2,2,0
101,9,9,11,11,1
```

Query IDs are preserved and must be unique. Bounds must be finite with
`xmin < xmax` and `ymin < ymax`; degenerate rectangles are rejected. The optional
source ID is metadata and is not used to route or select objects.
`--query_count N` limits evaluation to the first N query records; 0 reads all.

General query geometries can be bare WKT (IDs assigned 0,1,...) or CSV:

```csv
query_id,wkt
42,"POLYGON ((-2 -2, 4 -2, -2 4, -2 -2))"
```

General queries use the same conservative access filters and GEOS refinement.
Rectangle-only positive shortcuts are disabled for nonrectangular queries.
The paper workload and cost model use rectangular queries.

Optional calibration is separate:

```bash
./build/deli_bench \
  --data_file examples/input/objects.wkt \
  --query_file examples/input/queries.csv \
  --partition_training_query_file examples/input/calibration.csv \
  --initial_count 4 --insert_fraction 0.25 --delete_fraction 0.25 \
  --block_size 2 --local_delta_bound 1 \
  --cost_partition_min_block_size 1 --cost_partition_max_block_size 4 \
  --cost_partition_step 1 --output_prefix results/calibrated
```

All calibration rows are loaded; the core samples at most
`--cost_partition_query_sample` of them. Identical calibration/evaluation
query geometries are rejected, including identical rectangles with different
IDs. Spatial overlap between distinct queries is allowed. Without calibration,
or without an admissible DP partition, the core uses fixed blocks. Very small
synthetic block sizes should supply explicit partition bounds as above;
the source defaults include minimums intended for larger blocks.

## Workload modes

`--workload_mode staged` is the default. It performs:

1. Bulk loading over the first `floor(N * initial_fraction)` objects (default
   fraction 0.5); `--initial_count N` overrides that fraction, including 0.
2. One pass over all evaluation queries.
3. Insertion of the next `floor(N * insert_fraction)` fresh IDs (default 0.2).
4. Another full query pass.
5. Deletion of the first `floor(N * delete_fraction)` IDs (default 0.1).
6. A final full query pass.

Fractions use the entire loaded pool as the denominator. Impossible counts
are rejected before output files are opened. Zero insert/delete counts are
allowed; their summary rows have count and latency values of zero.

For an interleaved workload:

```bash
./build/deli_bench \
  --data_file examples/input/objects.wkt \
  --query_file examples/input/queries.csv \
  --initial_count 4 --workload_mode mixed --mixed_operations 12 \
  --mixed_query_ratio 0.8 --mixed_insert_ratio 0.1 --mixed_delete_ratio 0.1 \
  --seed 42 --block_size 2 --local_delta_bound 1 \
  --output_prefix results/mixed
```

Nonnegative operation shares are normalized. The seeded generator selects query
IDs uniformly, inserts fresh objects in pool order, and deletes uniformly from
the live IDs. It precomputes the entire trace and fails if fresh or live objects
run out; it does not resample operations or silently reduce the update fraction.
Use enough objects and a suitable initial population for longer runs. Seed
reproducibility refers to the same executable/toolchain and input order.

For exact manual replay:

```csv
operation,id
query,100
insert,4
delete,0
insert,5
query,101
delete,1
query,101
```

```bash
./build/deli_bench \
  --data_file examples/input/objects.wkt \
  --query_file examples/input/queries.csv \
  --initial_count 4 --workload_mode replay \
  --operations_file examples/input/operations.csv \
  --export_answers 1 --output_prefix results/replay
```

`insert`/`delete` refer to dense object IDs; `query` refers to the file's query
ID. No implicit query pass is added in replay mode. Repeated live inserts,
reinsertion of deleted IDs, dead deletes, unknown IDs and malformed trace rows
are rejected during preflight. Replacement is a delete followed by a fresh-ID
insert. An empty trace is a valid build-only run. Staged fractions and mixed
operation counts do not control replay; mixed shares may still inform the
configured core cost policy. `operations_file` is only accepted in replay mode.

## Correctness and timing

`--check_correctness 1` checks every query against an independent GEOS scan of
an evaluator-owned visibility array. It compares **answer ID sets**, reports
missing and extra IDs per query, and returns a nonzero status on mismatches.
`--correctness_every_n N` checks the first query and then every N-th query in
execution order. `--check_correctness 0` disables the oracle. A zero checked
count is explicitly reported as `unchecked`, never as a passed check.

The index is structurally validated after building and at the end of a run.
`--validate_every N` adds a validation after every N updates; 0 disables these
intermediate validations. The full object pool and its immutable metadata
outlive the index, including deleted objects.

Operation latency uses an outer `std::chrono::steady_clock` around the index
call, including any foreground compaction/split. Query latency includes exact
GEOS refinement needed by DELI. It excludes the exhaustive correctness oracle,
structural validation, workload generation, aggregation and file export.
Build latency includes index construction and bulk loading, and excludes input
loading, geometry validity checking, metadata preparation and trace preflight.
Input loading and metadata preparation are reported separately. Cached query
projection is not substituted for the core's normal query computation.

The oracle and output work can still affect cache and system conditions between
operations. For performance-only runs, disable the oracle and use appropriate
repeats and warm-up protocols externally. All statistics cover this run's full
operation stream; this tool does not implement the paper's checkpoint/final-10K
reporting protocol or compare original published timings directly.

## Exports

The prefix's parent directory must already exist. A valid run replaces existing
result files at that prefix; use a separate prefix per experiment/repetition.
Input/output aliases, symlinks and existing hardlinks are checked to prevent
input overwrite. These path checks target the Linux C++14 environment used by
the package. Invalid inputs/traces are rejected before any result is truncated.
A runtime failure can leave incomplete output; require successful exit status.

| File | Contents |
| --- | --- |
| `PREFIX.summary.csv` | Rows for build/query/insert/delete and all non-build operations; counts, total/mean/P50/P95/P99/max latency, service rates, correctness coverage and core counters |
| `PREFIX.operations.csv` | Build as operation 0, then one row per executed operation with phase, ID, latency, live count, query work and missing/extra ID counts |
| `PREFIX.config.csv` | All core and evaluator options, normalized shares, loaded sizes, actual initial count, planned count and completion/check totals |
| `PREFIX.answers.csv` | Optional (`--export_answers 1`): sorted object ID rows per query; a blank object ID represents an empty result |

`index_service_ops_per_second = count * 1e9 / total_ns`. It uses summed index
call times, rather than total process wall time; the `all` row excludes build.
Per-operation counters aggregate into the summary. Final block/dead/Delta and
maintenance counts describe the same final index state on each summary row.
`geos_exact_ns` is the core's nested refinement counter and is distinct from
the outer operation timer. No process-memory or original-paper memory metric
is claimed by this evaluator.

Percentiles use the nearest-rank definition: sort N durations and select index
`ceil(p*N)-1`. Empty groups report zero. `matched` means every executed query in that group was checked and matched.
`sampled_matched` means only a subset was checked and those checks matched;
inspect `checked_queries` for the exact coverage.
Unchecked samples have `correctness_checked=0` in the operation file. Durations
are nanoseconds. When answer export is disabled, the tool does not modify an
older answers sidecar; use a new prefix or consult `export_answers` in config.

Exit status is 0 for a completed run without detected mismatches, 1 for invalid
input/configuration, invariant or I/O failure, and 3 for detected answer-set
mismatches. A run with checking disabled can return 0; its coverage remains zero.
The exported operation log is a measurement table; the replay input format is
the separate two-column `operation,id` format shown above.
