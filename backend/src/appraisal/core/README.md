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

`service.py` 通过标准输入和输出交换 JSON。模型端点仅允许本机 HTTP，禁用代理和重定向。C++ 管理进程生命周期与请求截止时间。默认 R9 先提取伤情，再检索候选并由模型判级。判级校验失败时请求一次深度复核。C++ 复用事实解析和条件树检查可识别的矛盾。历史模式 `A`、`R8`、`T7b` 仍可用于对照。

标准文件的实际 SHA-256 为 `4e0381bc20de7e4d94f62428204d1439470d11bf1b902ee708a6a4dea36c0263`，原子表中的历史源哈希仍保留。加载器同时检查历史元数据、文件哈希和条款一致性。原子表及模型结果需要专业复核，格式正确不保证结论正确。

从项目根目录运行 `python -I -B backend/src/appraisal/core/test_abstract.py`，或通过根 CMake 的 CTest 运行测试。历史命令行参数可用 `python -I -B backend/src/appraisal/core/ab_think_ref.py --help` 查看。
