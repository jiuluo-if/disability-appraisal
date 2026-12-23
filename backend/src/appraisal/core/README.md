# 伤情评估核心

本目录由 `reference-27b-t7b` 整合而来。核心代码供 C++ API 和离线评测共用。

| 文件 | 职责 |
|---|---|
| `service.py` | 接收请求，调用本地模型，通过标准输出返回结果 |
| `engine.py` | 加载核心数据，执行 R9 及历史模式 |
| `ab_think_ref.py` | 构造提示词、定义输出结构、校验模型结果，保留原命令行接口 |
| `clause_retriever_ref.py` | 加载并核验标准与原子表，检索候选条款 |
| `t7b_router_ref.py` | 根据已校验的结果选择来源或转人工 |
| `injury.json`、`injury_compact.txt` | 伤情标准目录及提示词文本 |
| `injury_atomic_v2.json` | 待人工审核的原子表草稿 |
| `test_abstract.py` | 抽象路由、格式、目录加载及检索测试 |

R9 默认由 `assessment.cpp` 为伤情和伤残执行同一流程。全文事实核验、标准检索、条件树和模型确认共用 C++ 实现，各自加载对应标准及条件数据。模型仅能确认已核验的候选条款。`INJURY_ASSESSMENT_MODE=legacy-r9` 可显式启用历史伤情桥进行对照，`A`、`R8`、`T7b` 也仅用于历史对照。

历史桥的 `service.py` 通过标准输入和输出交换 JSON，模型端点仅允许本机 HTTP。共享流程的 API 结果包含 `executionMetrics` 和 `retrievalDiagnostics`。调用次数数组依次对应转录、提取、复核和模型确认。

标准文件的实际 SHA-256 为 `4e0381bc20de7e4d94f62428204d1439470d11bf1b902ee708a6a4dea36c0263`，原子表中的历史源哈希仍保留。加载器同时检查历史元数据、文件哈希和条款一致性。原子表及模型结果需要专业复核，格式正确不保证结论正确。

从项目根目录运行 `python -I -B backend/src/appraisal/core/test_abstract.py`，或通过根 CMake 的 CTest 运行测试。历史命令行参数可用 `python -I -B backend/src/appraisal/core/ab_think_ref.py --help` 查看。
