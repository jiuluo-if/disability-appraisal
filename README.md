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
