# JTS STRtree query-window generator

此模块补充 DELI 评估所需的 Java 查询构造代码。源码及 `pom.xml` 从研究仓库的
`java/jts-query-generator` 原样复制，未改变查询生成算法。JTS 为外部依赖，
本包不附带 JTS JAR、预生成研究查询池或研究数据集。

The generator loads an object pool, builds a JTS STRtree, selects random source
geometries, retrieves nearest neighbours using JTS `GeometryItemDistance`, and
unions the source/neighbor envelopes to form rectangular queries. It sets
`k = min(N, max(1, ceil(selectivity * N)))`. This is a **nominal** selectivity:
the envelope can intersect additional objects, so actual answer cardinality
need not equal `k`. The generator builds each selectivity's source sequence
from the supplied seed, as in the original research code.

## Dependencies and build

Java 11 or newer, Maven, and `org.locationtech.jts:jts-core:1.20.0` as declared
in `pom.xml`. Verified with Java 17.0.19 and Maven 3.6.3. Maven resolves JTS and
its build/exec plugins on the first run; use a populated Maven cache offline.
The C++ DELI targets do not require Java or Maven.

From `deliCode`:

```bash
cd java/jts-query-generator
mvn -q -DskipTests package
mvn -q exec:java -Dexec.args="--data_file ../../examples/input/generator_objects.wkt --limit 16 --query_count 8 --selectivities 25%,50% --output_prefix ../../results/generated/queries --seed 42"
cd ../..
```

The generator creates output parent directories and writes:

```text
results/generated/queries_25pct.csv
results/generated/queries_50pct.csv
```

Now evaluate these queries using the C++ build from the package README:

```bash
./build/deli_bench \
  --data_file examples/input/generator_objects.wkt \
  --query_file results/generated/queries_25pct.csv \
  --initial_count 8 --insert_fraction 0.25 --delete_fraction 0.25 \
  --validate_every 1 --output_prefix results/generated/deli
```

There are 24 query executions (eight at each stage), four inserts and four
deletes. All queries are checked against exhaustive GEOS by default.

## Options and file format

| Option | Meaning |
| --- | --- |
| `--data_file` | Input object WKT file |
| `--limit` | Positive maximum number of loaded geometries; default 10000 |
| `--query_count` | Positive queries per selectivity; default 100 |
| `--selectivities` | Comma-separated fractions or percentages; defaults `1%,0.1%,0.01%,0.001%` |
| `--seed` | Random seed; default 42 |
| `--output_prefix` | Prefix followed by a selectivity tag and `.csv` |
| `--output_file` | Alternative single file for one selectivity |

For example, `0.1%` and `0.001` represent the same fraction. The 0.1% output
tag is `_0p1pct.csv`. Use `--output_prefix` for multiple selectivities.
Generated columns are:

```text
query_id,xmin,ymin,xmax,ymax,source_geometry_id,selectivity,k,mode
```

`mode` is `jts_strtree_knn`. The standalone C++ loader accepts all nine columns.
Source IDs are zero-based positions in the generator's loaded pool. Use the
same clean pool and object order for generation and evaluation.

The preserved Java loader is more permissive than the new C++ evaluator: it
can skip parse failures and empty geometries and reports `parse_errors`.
Prefer plain, one-geometry-per-line WKT with no header/comments for this tool;
the included generator example follows that format. Do not rely on permissive
skipping to establish a common object pool. Clean malformed/empty/invalid data
before both steps. The C++ evaluator rejects malformed or invalid input.

For small point/line pools, very small `k` can produce a zero-width or
zero-height window. The preserved Java code does not expand such bounds;
`deli_bench` rejects degenerate rectangle rows. The supplied polygon example
has positive extents. Use an appropriate nondegenerate workload when matching
the paper's rectangle-query setting.

Different seeds alone do **not** guarantee disjoint calibration/evaluation
queries. Generate and verify separate pools if enabling cost-guided training;
the evaluator rejects geometrically identical calibration/evaluation queries.
The complete private query-pool preparation workflow remains outside this
release.

## Optional automatic pipeline test

After obtaining the JTS JAR, enable the source-build and integration test:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DDELI_TEST_JAVA_GENERATOR=ON \
  -DDELI_JTS_JAR="$HOME/.m2/repository/org/locationtech/jts/jts-core/1.20.0/jts-core-1.20.0.jar"
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

Add `-DCMAKE_PREFIX_PATH=/path/to/geos` for a custom GEOS installation. This
optional test compiles the distributed Java source into the build directory,
checks repeated generation with the same seed, and evaluates its generated
queries with DELI and exhaustive GEOS. It does not download dependencies.
