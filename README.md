# DELI core implementation / DELI 核心实现

This package contains the core SingleStore implementation accompanying the
manuscript in `pvldbstyle-master` (2026.11.26). It extracts the algorithmic path
used by `DELI_ALEX_HYBRID_SINGLE_STORE_COST` from the research implementation, rather than
shipping the full research repository. The source correspondence and deliberate
adaptations are recorded in [docs/SOURCE_MAP.md](docs/SOURCE_MAP.md).

本目录是提供给论文读者和评审的 DELI 核心代码补充材料。保留单份 ID 存储、
有序块目录、局部增量缓存、墓碑删除、保守摘要维护、局部压实与分裂、
代价驱动分块和精确空间相交查询。现已补充独立评估入口 `deli_bench`，支持
WKT/CSV 文件读取、分阶段/混合/回放负载、正确性检查与性能结果导出。
[评估使用指南](docs/EVALUATION.md)包含可直接运行的命令和文件格式。
[Java 查询生成器](java/jts-query-generator/README.md)提供 JTS STRtree/KNN 查询构造源码与运行方法。发布边界见
[RELEASE_SCOPE.md](RELEASE_SCOPE.md)，核验记录见
[docs/VALIDATION.md](docs/VALIDATION.md)。

[数据准备与特征统计指南](docs/DATA_TOOLS.md)提供均匀/对角线/大小对象混合 WKT
生成、Java 候选查询的校准集筛选与数量/选择率校验，以及几何类型、顶点数、
MBR 面积、Morton 区间跨度与重叠统计，并给出完整独立运行流程。

## Contents

| File | Purpose |
| --- | --- |
| `include/deli/index.hpp` | SingleStore layout, query, updates, bounded cleanup, constrained DP partitioning |
| `include/deli/types.hpp` | Configuration, stable IDs, shared metadata and query counters |
| `include/deli/projection.hpp` | MBR-to-Morton interval encoding and metadata preparation |
| `include/deli/predicate.hpp` | Exact-safe rectangle shortcuts and GEOS refinement |
| `java/jts-query-generator/` | Optional original Java/JTS query-window generation source and Maven configuration |
| `tools/` | Standalone CLI, file loading, workload replay, correctness checks and CSV metrics |
| `scripts/prepare_query_pool.py` | Held-out selection and count/label/K/source-ID validation |
| `scripts/generate_synthetic.py` | Seeded uniform, diagonal and mixed-size rectangle WKT |
| `tools/deli_characterize.cpp` | Geometry, MBR, Morton span and interval-overlap statistics |
| `examples/input/` | Author-created synthetic data, queries, calibration and operation trace |
| `examples/core_example.cpp` | Minimal build, insert, delete and query example |
| `tests/core_test.cpp` | Synthetic correctness checks against exhaustive GEOS predicates |
| `tests/directory_regression.cpp` | Empty-block routing and interval-first filtering regressions |
| `tests/evaluation_test.cpp`, `tests/cli_test.cmake` | File/CLI/trace validation and end-to-end export tests |

## Build and verify

Requirements: a C++14 compiler, CMake 3.18 or later, and matching GEOS C++
headers/library. This extraction was verified with GCC 11.4.0, CMake 3.22.1,
and GEOS 3.9.1 on Linux. GEOS is an external dependency and is not bundled.
The C++ targets have no Boost, ALEX, Python, Java, network or original-repository
build dependency. The optional Java query generator requires a JDK, Maven and
JTS 1.20.0; see its [README](java/jts-query-generator/README.md).
The optional data-preparation scripts require Python 3.8+ and only its standard
library. CMake registers their integration tests when Python is available.

From this directory:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/deli_example
./build/deli_bench --help
```

For GEOS installed under a custom prefix, add
`-DCMAKE_PREFIX_PATH=/path/to/geos` to the configure command. Match the runtime
C++ standard library to the compiler, especially when combining system GCC
with an older Conda installation. The GEOS C++ headers may emit an API stability
warning; this package uses the same C++ API as the research implementation.

Example output:

```text
answer_ids: 2
live_objects: 2
blocks: 1
```

To embed the headers in another CMake project:

```cmake
add_subdirectory(path/to/deliCode)
target_link_libraries(your_target PRIVATE deli_core)
```

## Run on files

The independent evaluator accepts object WKT/CSV and rectangle CSV or WKT
queries. For the included synthetic example:

```bash
mkdir -p results
./build/deli_bench \
  --data_file examples/input/objects.wkt \
  --query_file examples/input/queries.csv \
  --initial_count 4 --insert_fraction 0.25 --delete_fraction 0.25 \
  --block_size 2 --local_delta_bound 1 --export_answers 1 \
  --output_prefix results/staged
```

This exports summary, per-operation latency and configuration CSVs, plus answer
IDs when requested. Correctness checking uses exhaustive GEOS outside index
operation timing. See [docs/EVALUATION.md](docs/EVALUATION.md) for seeded mixed
workloads, exact operation replay, calibration and measurement definitions.
To construct queries rather than supply existing query files, use the optional
[Java/JTS generator](java/jts-query-generator/README.md).

## API and input contract

See the complete example for GEOS object creation. The core calls are:

```cpp
// options, objects, metadata and calibration must outlive index.
deli::DeliIndex index(options, objects, metadata, true, &calibration);
index.bulk_load(initial_ids);
index.insert(fresh_id);
index.erase(live_id);
auto result = index.query(query);
```

- `objects` owns the shared GEOS geometries. `metadata[id]` contains the same
  object's immutable Morton endpoints and MBR; use `deli::make_metadata` to
  construct it. The array index is the stable object ID.
- Prepare the complete object pool, including future inserts, before creating
  the index. The visibility and locator arrays are sized once from that pool.
  Do not resize, reorder or modify the stores or configuration while the index
  exists. Geometry lifetimes also extend through deletion and compaction.
- Call `bulk_load` once on a new index, using unique valid IDs. Inserts use
  IDs never previously indexed; a replacement deletes the old ID and inserts a
  fresh one. Reusing deleted IDs is outside the API contract because physical
  tombstone slots may remain. Duplicate live inserts and invalid/dead deletes
  return `false`.
- Use valid, nonempty geometries and a common coordinate system. X/Y grid
  coordinates `(coordinate - origin) / cell_size` must lie in `[0, 2^32)`;
  cell size is positive and finite. There is no geographic wraparound or CRS
  conversion in this core. Out-of-grid and empty geometries are rejected by
  metadata/query projection.
- Keys retain the original `double` representation. Rounding can create equal
  keys; ID tie-breaking and exact refinement preserve correctness. This package
  does not change the paper implementation to integer-key storage.
- The paper workload uses axis-aligned rectangles. The standalone core verifies
  rectangular shape before positive rectangle shortcuts; other nonempty query
  geometries use the same conservative filters followed by GEOS refinement.
- Pass separate calibration queries for cost-guided initial partitioning.
  Do not use held-out evaluation queries as calibration data. Without calibration,
  or when no admissible DP solution exists, bulk loading uses fixed-size blocks.
- This is a single-threaded implementation. All triggered local maintenance
  completes in the foreground. `query_probe` returns the same answers without
  updating workload counters; it still executes refinement.

## Configuration

The `cost_driven` constructor argument enables the cost policy. Passing `false`
keeps fixed cleanup thresholds. With cost policy enabled, the following options
control the main mechanisms; all retained fields are visible in `types.hpp`.

| Option | Default | Meaning |
| --- | --- | --- |
| `block_size` | 512 | Target IDs per block |
| `local_delta_bound` | 0 | 0 selects `max(64, block_size/4)` |
| `delete_compact_fraction` | 0.25 | Tombstone cleanup fraction |
| `cost_beta_min`, `cost_beta_max` | 0.25, 0.50 | Delta budget bounds |
| `cost_tau_min`, `cost_tau_max` | 0.25, 0.50 | Tombstone budget bounds |
| `cost_adaptive_partition` | true | Enable DP when calibration is available |
| `cost_partition_query_sample` | 128 | Maximum sampled calibration queries |
| `defer_delete_summary_refresh` | true | Preserve conservative summaries until cleanup |
| `predicate_shortcuts` | true | Enable exact-safe rectangle PRL |
| `representative_point_shortcuts` | true | Enable an object-coordinate witness |
| `runtime_budget` | false | Optional recent-operation budget adjustment |
| `cost_compaction_horizon` | 0 | Optional early cleanup; 0 disables it |
| `cell_xmin`, `cell_ymin`, `cell_size` | -180, -90, 5e-7 | Common Morton grid |

Use valid nonnegative costs and workload shares, ordered nonnegative budget
bounds, and positive block/window sizes. The default configuration follows the
research source; it is not a claim that every optional policy was enabled in
every paper experiment. In particular, the recent-operation and early-cleanup
policies are optional. The small example need not trigger adaptive partitioning.

## Evaluation scope

The synthetic tests compare answer ID sets, rather than only result counts,
after mixed inserts and deletes. They cover compact and Delta scans, duplicate
start keys, conservative summaries, local reconstruction, splits, empty blocks,
fixed/cost policies, optional runtime budgets, rectangle shortcuts, and general
query refinement. The core tests generate their data in memory; the evaluator also ships small
author-created input fixtures. No research datasets are included.

This package supports inspection and independent evaluation of the core
algorithms. It does not reproduce the paper's complete performance matrix or
figure-generation workflow: the original datasets, query pools, baseline
implementations, full private research driver and measured results are outside
this release. A smaller standalone workload executor is included for independent
evaluation of DELI with user-supplied data. Use the manuscript's data-processing, configuration and evaluation
protocol when building an independent experiment. The extraction's synthetic
checks are correctness evidence, not paper performance measurements.
