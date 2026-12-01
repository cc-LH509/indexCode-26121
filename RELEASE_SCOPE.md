# Release scope / 发布范围

## 中文

本补充材料提供 DELI 的核心实现代码及支持独立评估的必要程序。完整实现及相关工件涉及可用于商业化的
海洋 GIS 与海洋信息处理平台，因此不在本次发布范围内。本文描述了支持独立评估的
算法、系统设计、数据处理流程、实验配置及评估方法。我们计划在知识产权和商业化
条件允许的情况下，发布更多非敏感代码和文档。

本包包含核心算法、必要的几何接口、文件读取、可配置的查询/更新评估入口、
正确性检查、性能统计与 CSV 导出、可选的 Java/JTS 查询生成器、最小示例和合成数据测试。
还包含独立的合成 WKT 生成、候选查询筛选与校准/评估集校验、数据特征统计工具。
不包含平台业务模块、服务接口、部署配置、生产数据、研究数据集、研究用预生成查询池、
基线索引、完整实验驱动及结果工件。代码来源和为独立构建所作的适配见
`docs/SOURCE_MAP.md`。

本次整理未替权利人新增开源许可证；后续对外发布的许可条款由权利人确定。
GEOS 和 JTS 为外部依赖，其权利与许可由相应权利人保留。

## English

This supplementary material provides the core implementation of DELI and the
necessary programs for its independent evaluation.
The complete implementation and associated artifacts are outside the scope of
this release because they may be used in commercial marine GIS and marine
information-processing platforms. The paper describes the algorithms, system
design, data-processing pipeline, experimental configurations, and evaluation
methodology needed to support independent evaluation. We plan to release
additional non-sensitive code and documentation when intellectual-property and
commercialization conditions permit.

The package includes the core algorithms, necessary geometry interfaces, file
loaders, a configurable query/update evaluator, correctness checks, performance
statistics and CSV exports, an optional Java/JTS query generator, a minimal
example, and synthetic tests. Public support tools additionally generate synthetic
WKT, select and validate disjoint calibration/evaluation query pools, and
characterize geometry/MBR/Morton-interval properties. It excludes platform business
modules, service interfaces, deployment configurations, production data,
research datasets, research query pools, baseline indexes, the full
experimental driver, and result artifacts. Source correspondence and standalone
adaptations are documented in `docs/SOURCE_MAP.md`.

This extraction does not assign a new open-source license on behalf of the
rights holders. Distribution terms remain for the rights holders to determine.
GEOS and JTS are external dependencies subject to their respective rights and
license terms.
