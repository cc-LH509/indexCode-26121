# Extraction validation

Validation date: 2026-12-01 (Asia/Shanghai).

## Environment and standalone build

Linux, GCC 11.4.0, CMake 3.22.1, GEOS 3.9.1. The package was copied to a
temporary directory outside the research repository and built from that copy.
No original source, dataset or query-pool path is required by the package.
GEOS was selected through `CMAKE_PREFIX_PATH`.

Equivalent portable commands, with `GEOS_PREFIX` set to the installed GEOS
prefix:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_STANDARD=14 -DCMAKE_PREFIX_PATH="$GEOS_PREFIX"
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/deli_core_tests
./build/deli_example
```

The local GEOS installation resides in an older Conda prefix. Tests used
`LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu` to select the system GCC runtime;
without this adjustment that environment selected an older libstdc++ and failed
to load the GCC 11 executable. This is an environment-specific runtime-library
selection issue, not a required hardcoded package path.

## Distributed tests

All three CTest targets pass:

| Target | Evidence |
| --- | --- |
| `deli_core_correctness` | 5,160 dynamic query answer-set comparisons with exhaustive GEOS, plus Morton and boundary checks |
| `deli_directory_regression` | Original empty-middle-block routing regression and interval-first filtering regression |
| `deli_example` | Build/insert/delete/query example returns ID 2 and validates the index |

The dynamic oracle uses 600 synthetic point, line and polygon objects, eight
query geometries, three seeds (7, 42, 2026), and five policy combinations per
seed. Calibration geometries are separate from evaluation queries. It exercises
fixed cleanup, cost cleanup, adaptive initial partitioning, recent-operation
budgets, deferred/eager summary maintenance and disabled/enabled PRL. Queries
include rectangles, an empty-result rectangle, a triangle, a polygon with a
hole, a point and a line. Repeated deletes and duplicate live inserts are also
checked. The output is:

```text
PASS: 5160 dynamic query/oracle comparisons; Morton, splits, empty blocks and input guards
```

A separate bit-by-bit reference checks 10,000 random Morton coordinate pairs
and grid edge cases. A two-translation-unit include/link check also passed,
including repeated header inclusion.

## One-time correspondence check against private research source

An additional local harness built both the original
`BasicLocalBoundedCompactQueryOverlay` (`fusion_policy=false`) and this package
in one executable. It used identical shared geometries, separately computed
metadata, calibration queries, updates and rectangular queries under five
policy settings. It compared:

- original versus extracted Morton interval endpoints;
- query answer ID sets, block checks, visited blocks, physical compact/Delta
  scans, MBR candidates, PRL decisions and exact-call counts;
- block counts, local-compaction counts, split counts and dead-slot counts.

The harness reported:

```text
PASS: 840 original/extracted rectangle query comparisons; answers, counters, partitions, compactions and splits match
```

This check used the source files identified in `source_manifest.json`. The
harness depends on the full private research tree and is not included in this
core-only release. The distributed GEOS-oracle tests can be rerun independently.

## Limits

These checks validate the extracted core on the tested inputs. They do not
reproduce the complete paper experiments, validate the full commercial
platform, guarantee compatibility with untested GEOS C++ versions, or establish
published latency, throughput and memory results. The extraction removes
experimental Fusion state and ALEX replicas and adds standalone input/shape
checks; it should not be treated as a binary-identical benchmark artifact.

## Standalone evaluator extension — 2026-12-02

The original core headers remain byte-for-byte identical to the extracted core.
All source fingerprints in `source_manifest.json`, including the manuscript,
still match. New support code lives in `tools/` and does not include the private
benchmark translation unit.

The extended CTest suite contains six passing tests:

- the three original core correctness/regression/example tests;
- `deli_evaluation`, covering strict WKT/CSV loading, BOM/CRLF, query-ID
  preservation, original query CSV trailing metadata, invalid arguments,
  staged/mixed/replay execution, fresh-ID lifecycle, seeded reproducibility,
  GEOS-oracle coverage, all/sampled/unchecked statuses, answer exports,
  calibration separation, and input/output symlink/hardlink protection;
- `deli_cli_help` and `deli_cli_integration`, exercising the actual executable,
  all three modes, general WKT queries, an empty-to-full-to-empty index, CSV
  results and invalid-argument exit codes.

The new oracle's set comparison is separately checked with deliberately
incorrect answer sets to verify both missing-ID and extra-ID detection.
A fresh-context read-only review found no Critical or Important defects.
Its partial-coverage status observation was addressed with a failing regression
and a `sampled_matched` status for incomplete oracle coverage.

A repository-format smoke run loaded the first 2,000 objects from an existing
synthetic WKT pool and 20 queries from an existing rectangle CSV with trailing
metadata. It bulk-loaded 1,000 objects, executed 500 inserts, 200 deletes and
60 queries, ending with 1,300 live objects. All 60 query answer sets matched
exhaustive GEOS (`missing_ids=0`, `extra_ids=0`). Those input pools and generated
measurements are not included in this release.

The standalone copy is configured with C++14 and GEOS selected via
`CMAKE_PREFIX_PATH`; verification uses the matching system GCC runtime as
described above. The user-facing commands and exact measurement/export
semantics are documented in `EVALUATION.md`. The six-test suite also reruns
the original 5,160 dynamic GEOS comparisons.

## Java query-generation support — 2026-12-02

The original Java source and Maven POM are distributed unchanged. Their hashes
are included in `source_manifest.json`. The copied Maven module built and ran
successfully with Java 17.0.19, Maven 3.6.3 and JTS 1.20.0, using an offline
copy of the local dependency cache.

With `DELI_TEST_JAVA_GENERATOR=ON` and `DELI_JTS_JAR` pointing to JTS 1.20.0,
all seven CTest targets pass. The new `deli_java_query_pipeline` compiles the
included Java source using `javac --release 11`, loads 16 newly authored
polygon objects, generates eight queries for each of 25% and 50% nominal
selectivity (K=4 and K=8), and verifies that repeated seed-42 output files
are byte-identical. The 25% file is then read directly by `deli_bench`.

The staged DELI run bulk-loads eight objects, inserts four, deletes four,
and executes 24 queries. All 24 queries are checked and match exhaustive
GEOS, with no missing or extra IDs. Maven's `exec:java` entry was also verified
separately. Third-party JARs, compiled classes, generated query pools and
Maven `target/` artifacts are excluded from the distributed directory.

## Public data tools — 2026-12-02

The package was copied outside the research repository, configured and built
from scratch with GCC 11.4.0, CMake 3.22.1, GEOS 3.9.1, Python 3.9 and Java
17.0.19. With optional Java/JTS tests enabled, all nine CTest targets passed:
the six existing C++ tests, `deli_data_tools`, `deli_java_query_pipeline`, and
`deli_data_tools_java`. System libstdc++ selection was the same as documented
above. The new C++ target only emits the existing GEOS API stability warnings.

Data-tool tests exercise numeric window identity, candidate duplicate exclusion,
exact counts, nominal selectivity/K/source IDs, complete-file validation,
input aliases and existing-output protection. Integration regressions verify
canonical column order, quoted numeric whitespace normalization, rejection of
Python-only/underflowing coordinate forms and multiline CSV fields. They also
cover evaluation windows sampled repeatedly by Java without allowing duplicate
or identical-to-evaluation calibration windows. Raw CSV quote syntax is also
checked so that bare quotes inside unquoted metadata cannot pass validation
and fail later in the C++ loader.

Synthetic tests cover uniform, diagonal and mixed-size rectangles, same-seed
byte reproducibility, positive in-domain extents and rejection of invalid or
sub-precision sizes. All three generated distributions are ingested by the
public evaluator and checked against exhaustive GEOS.

The statistics fixture has four hand-authored objects with Morton intervals
`[0,0]`, `[0,1]`, `[0,3]`, `[4,4]`. It checks type/coordinate counts, mean MBR
area 0.25, mean SFC span 1, three overlapping unordered pairs, mean overlap
count 1.5, P95 count 2 and pair fraction 0.5. A single-point fixture checks
empty normalized metrics for zero denominators and input/output alias rejection.

Every bash block in `DATA_TOOLS.md` was executed from the copied package,
including the Maven build. The documented run generated three 1,000-object
datasets, generated eight evaluation and 64 candidate queries, selected eight
distinct calibration windows with zero shared evaluation windows, and executed
24 checked DELI queries, 250 inserts and 250 deletes. Missing and extra ID
counts were both zero. Characterization of the generated mixed dataset also
completed. The optional automatic Java pipeline separately checks the same
generation/selection/evaluation sequence with its own temporary inputs.

All four public core headers remain byte-identical to the pre-extension
package, and all nine reference-source fingerprints in `source_manifest.json`
still match. These are correctness and independent-operation checks, not a
reproduction of the paper's measured performance matrix.
