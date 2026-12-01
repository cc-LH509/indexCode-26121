# Public data preparation and characterization / 数据准备与特征统计

本包提供独立工具，供评审生成数据、筛选校准查询、校验查询池和统计数据特征。
以下命令从 `deliCode` 执行，无需原研究仓库或研究数据。Python 工具仅需
Python 3.8+ 标准库；统计工具复用 C++14/GEOS；查询构造使用可选 Java/JTS 模块。

## Generate synthetic WKT

```bash
python3 scripts/generate_synthetic.py \
  --dist uniform --num 1000 --seed 42 --output_file results/uniform.wkt
python3 scripts/generate_synthetic.py \
  --dist diagonal --num 1000 --seed 42 --diagonal_noise 0.01 \
  --output_file results/diagonal.wkt
python3 scripts/generate_synthetic.py \
  --dist mixed_fat --num 1000 --seed 42 --fat_fraction 0.1 \
  --output_file results/mixed.wkt
```

Outputs are plain one-rectangle-per-line WKT, readable by Java and DELI.
Parents are created automatically; existing files require `--overwrite`.
Generation failure does not replace an existing output. Stdout is a JSON
record containing all parameters, realized `fat_count` and output SHA-256;
save it with experiment logs. Same seed/configuration and Python environment
reproduce the same bytes. These inputs are new synthetic data, not the original
paper data.

| Parameter | Default | Meaning |
| --- | --- | --- |
| `--dist` | `uniform` | `uniform`, `diagonal`, `mixed_fat` |
| `--num`, `--seed` | 10000, 42 | Positive count and nonnegative seed |
| `--xmin --ymin --xmax --ymax` | -180 -90 180 90 | Coordinate domain |
| `--min_width --max_width` | 0.0001 0.001 | Small rectangle width range |
| `--min_height --max_height` | 0.0001 0.001 | Small rectangle height range |
| `--fat_fraction` | 0.01 | Large-object probability in `mixed_fat` |
| `--fat_min_width --fat_max_width` | 30 120 | Large width range |
| `--fat_min_height --fat_max_height` | 15 60 | Large height range |
| `--diagonal_noise` | 0.01 | Gaussian noise in normalized diagonal position |

Positions are sampled within the size-adjusted domain, retaining object sizes
instead of clipping at boundaries. Diagonal placement shares a normalized
position between axes and adds Gaussian noise to Y; positions are clamped to
the admissible domain. Zero noise produces a thin diagonal band (varying sizes
leave small center variations). Mixed-size population counts fluctuate around
`num * fat_fraction`. Sizes must be finite, positive, smaller than the domain,
and representable at the chosen coordinate precision. Ring-closing coordinates
are included. Custom coordinate domains require matching grid parameters in
DELI and the statistics tool; no tool converts CRS.

## Generate queries, select and validate calibration

Build C++ as in the README. This complete small workflow uses `results/mixed.wkt`
generated above. Build Java with Maven and locate JTS 1.20.0:

```bash
mvn -q -f java/jts-query-generator/pom.xml -DskipTests package
DELI_JTS_JAR="$HOME/.m2/repository/org/locationtech/jts/jts-core/1.20.0/jts-core-1.20.0.jar"

java -cp "java/jts-query-generator/target/classes:$DELI_JTS_JAR" \
  org.glin.repro.JtsKnnQueryGenerator \
  --data_file results/mixed.wkt --limit 1000 --query_count 8 \
  --selectivities 1% --seed 42 --output_prefix results/evaluation

java -cp "java/jts-query-generator/target/classes:$DELI_JTS_JAR" \
  org.glin.repro.JtsKnnQueryGenerator \
  --data_file results/mixed.wkt --limit 1000 --query_count 64 \
  --selectivities 1% --seed 2026 --output_prefix results/candidates

python3 scripts/prepare_query_pool.py select \
  --candidates results/candidates_1pct.csv \
  --evaluation results/evaluation_1pct.csv \
  --output results/calibration.csv --count 8 --evaluation-count 8 \
  --object-count 1000 --selectivity 1%

python3 scripts/prepare_query_pool.py check \
  --training results/calibration.csv --training-count 8 \
  --evaluation results/evaluation_1pct.csv --evaluation-count 8 \
  --object-count 1000 --selectivity 1%

./build/deli_bench \
  --data_file results/mixed.wkt --query_file results/evaluation_1pct.csv \
  --partition_training_query_file results/calibration.csv \
  --initial_count 500 --insert_fraction 0.25 --delete_fraction 0.25 \
  --block_size 64 --cost_partition_min_block_size 32 \
  --cost_partition_max_block_size 128 --cost_partition_step 32 \
  --output_prefix results/heldout
```

The DELI run checks 24 queries, inserts 250 objects and deletes 250, ending
with 500 live objects. With system GCC and older Conda runtimes, prefix C++
commands with `env LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu` as in VALIDATION.md.

The pool tool requires the Java CSV schema:

```text
query_id,xmin,ymin,xmax,ymax,source_geometry_id,selectivity,k,mode
```

All rows, including candidates beyond the selected prefix, are validated:
finite positive-area rectangles, unique nonnegative query IDs, source IDs in
`[0,object_count)`, expected nominal label and K, and complete CSV fields.
UTF-8 BOM and CRLF are accepted. Extra named metadata columns are preserved.
Candidate fields are read by name; output always uses the nine canonical Java
columns first, then extra metadata, for compatibility with the C++ loader.
Evaluation files and files given to `check` are consumed directly by C++, so
their first nine columns must already have canonical order and their numeric
fields must have no surrounding whitespace. Candidate numeric whitespace is
stripped on output. Underflowing/subnormal nonzero coordinates, Python-only
numeric forms such as underscores, and multiline CSV fields are rejected to
match the C++ loader's supported input formats.
Counts describe the **entire file**, not an implicit prefix. `--object-count`
means the complete pool used by Java (including future inserts), not DELI's
initial live count. The tool trusts this supplied count; preserve the dataset
hash, record order and generator configuration to establish source provenance.
Counts are limited to Java's positive signed-int range.

`--selectivity` accepts fractions (`0.01`) and percentages (`1%`). Labels are
compared numerically with relative tolerance `1e-12`, no absolute tolerance.
K follows the preserved Java double arithmetic:
`min(N, max(1, ceil(double(selectivity) * N)))`. This is nominal selectivity,
not measured answer cardinality; the bounding window may hit additional objects.

`select` traverses candidates in order, excludes windows found in evaluation
and duplicate candidate windows, then takes exactly `--count`. Selected IDs
are reassigned `0..count-1`; source IDs, labels, K and metadata are preserved.
Equality uses the four parsed double bounds: `1`, `1.0` and `1e0` are equivalent.
Different but spatially overlapping windows are allowed. Different seeds alone
do not guarantee disjointness. Evaluation windows may repeat as in Java;
both row count and distinct-window count are reported. Calibration windows
must be distinct. `check` verifies counts, metadata and disjointness without
writing output.

Insufficient candidates fail explicitly: enlarge the pool or change its seed.
Outputs are written only after complete validation; existing files require
`--overwrite`. Input aliases including symlinks/hardlinks are rejected.
Both modes print JSON summaries and return nonzero on errors.

## Dataset characterization

```bash
./build/deli_characterize \
  --data_file results/mixed.wkt --output_csv results/mixed_features.csv
```

`--limit N` characterizes exactly the first N records and fails on a short
file; default 0 reads all. The strict evaluator loader rejects malformed,
empty, invalid and out-of-grid objects. The default Morton grid matches DELI;
use matching `--cell_xmin`, `--cell_ymin`, `--cell_size` for custom coordinates.
The output parent must exist. Existing metrics CSVs are replaced; input aliases
are rejected. Output is `metric,value` CSV:

| Metrics | Definition |
| --- | --- |
| `object_count`, `geometry_type.TYPE` | Object count and GEOS geometry-type counts |
| `coordinate_count`, `mean_vertices`, `max_vertices` | Coordinate counts, including ring-closing coordinates |
| `mean_mbr_area`, `max_mbr_area` | Bounding rectangle area in coordinate units squared |
| `mean_sfc_span`, `max_sfc_span` | `zmax-zmin` from DELI's stored double Morton keys |
| `overlap_pairs` | Unordered intersecting pairs of closed Morton intervals |
| `mean_interval_overlaps`, `p95_interval_overlaps`, `max_interval_overlaps` | Other overlapping intervals per object, excluding self; nearest-rank P95 |
| `pair_overlap_fraction` | Overlap pairs divided by `N*(N-1)/2`; 0 for N=1 |
| `mean_normalized_mbr_area` | Mean MBR area / dataset bounding rectangle area |
| `mean_normalized_sfc_span` | Mean span / dataset `max(zmax)-min(zmin)` |
| `bbox_*`, `zmin`, `zmax`, `cell_*` | Bounds and grid parameters |

Normalized metrics are empty when their denominator is zero, e.g. a single
point. Raw zero values remain zero. Endpoint contact counts as overlap,
including equal point keys. This is **SFC interval overlap**, not MBR overlap
area or exact geometric intersection probability. Double rounding follows the
core. Overlap calculation costs O(N log N); geometries and arrays are held in
memory. A limited prefix describes that prefix, not a random sample/full data.

## Tests

If Python 3.8+ is available at CMake configuration time, CTest registers
`deli_data_tools`: pool filtering/validation and file protection, all synthetic
distributions and repeatability, generated-data ingestion and GEOS correctness,
hand-computed statistics, and a single-point degenerate domain.

Enabling the optional Java tests also registers `deli_data_tools_java`:
1,000 synthetic objects → Java evaluation/candidate queries → held-out
calibration → DELI, with 24 answer-set comparisons against exhaustive GEOS.
No private inputs are used.
