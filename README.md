# Shangcan

本版本无需输入密钥或激活。后端调用本机已运行的模型接口，项目不启动或管理模型服务。

## 目录

- `backend/` 包含 C++ API、Python 评估核心和标准数据。
- `web/` 与 `shared/` 包含前端及接口契约。

## 运行

先在本机启动兼容 `/v1/models` 和 `/v1/chat/completions` 的模型服务。服务须允许本机无鉴权访问，支持结构化输出及所选模式的思考参数。默认地址为 `http://127.0.0.1:8080`，可通过 `LLAMA_BASE_URL` 修改。

源码构建需要 C++17、CMake、ICU、OpenSSL、Python 3.9 及以上，以及 Node.js。执行以下命令构建前端和后端。

```sh
npm ci
npm run build
cmake -S . -B build
cmake --build build --config Release
```

Windows 可运行 `start.cmd`。默认页面地址为 `http://127.0.0.1:3000/`。也可直接启动 `appraisal-server`，通过 `PORT` 修改端口，通过 `T7B_PYTHON` 指定 Python。

伤情默认使用 R9，依次提取伤情、检索候选条款、由模型判级并校验。判级校验失败时按需请求一次深度复核。通过 `INJURY_ASSESSMENT_MODE` 可选择历史模式 `A`、`R8`、`T7b` 或 `legacy`。伤残使用独立标准，条件核验后由模型确认适用条款。模型输出仅供专业人员复核。

## 本机保留内容

`inference/`、`legacy/` 及旧授权模块仅保留在本机，不参与当前业务服务构建，也不纳入无密钥交付包。模型权重和模型服务由使用者自行准备。
