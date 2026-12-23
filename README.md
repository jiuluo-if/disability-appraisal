# Disability Appraisal

伤残与伤情辅助鉴定应用，包含 C++ API、Python 鉴定核心、标准数据及 React 前端。模型负责医学语义分析和初步判级，最终意见须由专业人员复核。

## 构建

需要 C++17、CMake、ICU、OpenSSL、Python 3.9 及以上和 Node.js 20.19 及以上。使用 vcpkg 时可通过 CMake 工具链参数指定其路径。

```sh
npm ci
npm run build
cmake -S . -B build
cmake --build build --config Release
```

## 运行

自行运行本地兼容 `/v1/models` 和 `/v1/chat/completions` 的模型服务。默认地址为 `http://127.0.0.1:8080`，可通过 `LLAMA_BASE_URL` 修改。启动构建出的 `appraisal-server` 后访问 `http://127.0.0.1:3000/`。可通过 `PORT` 修改端口，使用 `T7B_PYTHON` 指定 Python。

仓库不包含模型权重、推理运行时、密钥授权模块及病例数据。

## 评估与测试

伤情默认使用 R9，伤残使用独立标准。算法仍需独立专业标注与真实模型验证，当前输出仅供辅助参考。

```sh
python -I -B backend/src/appraisal/core/test_abstract.py
python -B backend/tests/test_t7b.py
```

## 证据驱动流程

设置 `APPRAISAL_WORKFLOW=EVIDENCE` 可启用伤情与伤残共用的实验流程。默认仍使用 R9，待同数据、同模型的完整验证证明收益后再切换。

流程扫描原文并提取可溯源事实，分别检索全文、各段及已核实事实，合并候选后向模型提供条款条件和定向原文。模型选择条款并逐项引用证据。程序核验引文、事件归属、明确矛盾及数值条件，最终等级取自所选标准条款。未提取、语义待核与材料缺失保留不同状态，均不能直接视为满足。

候选检索仍依赖词项与现有事实，可能遗漏医学同义表达。标记为 opaque 的条款尚无可执行条件树，不能自动定级。原文引文存在也不能证明医学语义等价，须由专业人员复核。伤残需要独立数据验证。

本地评测可使用 `run_eval.py`，默认每例运行一次。通过 `--pipeline` 标明服务实际流程，并用 `--data` 指定原始数据、`--output` 指定本地结果。可选的 `referenceEvidence` 引文标注用于测量事实覆盖率，缺少标注时该指标为空。病例、权重和实验结果不得提交。
