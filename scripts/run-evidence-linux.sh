#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
llama="${LLAMA_SERVER:-$root/inference/llama-build/bin/llama-server}"
model="${MODEL_PATH:-$root/inference/models/Qwen3.8-9B-BF16.gguf}"
llama_port="${LLAMA_PORT:-18080}"
api_port="${API_PORT:-15300}"
threads="${LLAMA_THREADS:-12}"
api="$root/build/backend/appraisal-server"

[[ -x "$llama" && -f "$model" && -x "$api" ]] || { echo "Missing runtime, model or API binary" >&2; exit 1; }
for port in "$llama_port" "$api_port"; do
  if (echo >"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
    echo "Port $port is already in use" >&2
    exit 1
  fi
done
llama_pid=
api_pid=
cleanup() {
  [[ -z "$api_pid" ]] || kill "$api_pid" 2>/dev/null || true
  [[ -z "$llama_pid" ]] || kill "$llama_pid" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 130' INT TERM
"$llama" --model "$model" --ctx-size "${LLAMA_CONTEXT:-16384}" --parallel 1 \
  --threads "$threads" --threads-batch "$threads" --n-gpu-layers 0 \
  --host 127.0.0.1 --port "$llama_port" --reasoning off --no-ui --log-disable &
llama_pid=$!
ready=0
for ((i=0; i<600; i++)); do
  kill -0 "$llama_pid" 2>/dev/null || { echo "Model server exited" >&2; exit 1; }
  if curl -fsS "http://127.0.0.1:$llama_port/health" >/dev/null 2>&1; then ready=1; break; fi
  sleep 1
done
[[ "$ready" == 1 ]] || { echo "Model startup timed out" >&2; exit 1; }
cd "$root"
HOST=127.0.0.1 PORT="$api_port" LLAMA_BASE_URL="http://127.0.0.1:$llama_port" \
  APPRAISAL_WORKFLOW=EVIDENCE MODEL_CHUNK_CHARS=0 REQUEST_TIMEOUT_MS="${REQUEST_TIMEOUT_MS:-1800000}" \
  "$api" &
api_pid=$!
wait -n "$llama_pid" "$api_pid"
