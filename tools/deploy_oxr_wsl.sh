#!/usr/bin/env bash
# Deploys the OXR-1.0 service that camss-ocr talks to. Run inside WSL2 (or any
# Linux host) with Docker, the NVIDIA container runtime, git and uv installed:
#
#   wsl -d Ubuntu-24.04 -- bash -l /mnt/c/.../camss-ocr/scripts/deploy_oxr_wsl.sh
#
# Clones SoMarkAI/OXR, downloads the weights (about 3.2 GB), builds the
# all-in-one image and starts it on 127.0.0.1:8000, which Windows reaches as
# http://127.0.0.1:8000/v1. Re-running skips whatever is already in place and
# restarts the container.
#
#   OXR_ROOT          where the checkout and weights live   (default ~/oxr)
#   OXR_GPU_FRACTION  share of GPU memory vLLM reserves     (default 0.20)
#
# vLLM pre-allocates its whole share: about 3.5 GB goes to the weights and the
# rest becomes KV cache. On a 32 GB card 0.20 leaves a 28,000-token cache and
# the service occupies 8-10 GB in total; upstream's 0.70 occupies about 26 GB.
# The cache must hold one full 16,384-token request, so vLLM refuses to start
# much below 0.17 on that card. A smaller card needs a larger fraction.
set -euo pipefail
export PATH="$HOME/.local/bin:$PATH"

ROOT="${OXR_ROOT:-$HOME/oxr}"
GPU_FRACTION="${OXR_GPU_FRACTION:-0.20}"

mkdir -p "$ROOT"
cd "$ROOT"

if [ ! -d OXR/.git ]; then
  git clone --depth 1 https://github.com/SoMarkAI/OXR.git
fi
cd OXR

if [ ! -f models/OXR-1.0/model.safetensors ]; then
  uvx --from huggingface_hub hf download SoMarkAI/OXR-1.0 --local-dir ./models/OXR-1.0
fi

if ! docker image inspect oxr-1.0 >/dev/null 2>&1; then
  docker build -f docker/Dockerfile.allinone -t oxr-1.0 .
fi

docker rm -f oxr >/dev/null 2>&1 || true
# VLLM_USE_V2_MODEL_RUNNER=0: vLLM 0.25.1 picks its V2 model runner for this
# model, and that runner aborts under WSL2 with "UVA is not available".
docker run -d --name oxr --gpus all --ipc=host \
  -e VLLM_USE_V2_MODEL_RUNNER=0 \
  -e VLLM_GPU_MEMORY_UTILIZATION="$GPU_FRACTION" \
  -p 127.0.0.1:8000:8000 \
  -v "$PWD/models/OXR-1.0:/models/oxr-model:ro" \
  oxr-1.0

echo "waiting for the service (first start takes a couple of minutes)..."
for _ in $(seq 1 180); do
  if curl -fsS -o /dev/null --max-time 5 http://127.0.0.1:8000/docs 2>/dev/null; then
    echo "OXR is ready at http://127.0.0.1:8000/v1"
    exit 0
  fi
  if [ "$(docker inspect -f '{{.State.Running}}' oxr 2>/dev/null)" != "true" ]; then
    echo "the container exited during startup; last errors:" >&2
    docker logs oxr 2>&1 | grep -E "Error|ERROR" | tail -20 >&2
    exit 1
  fi
  sleep 5
done
echo "timed out waiting for the service; see: docker logs oxr" >&2
exit 1
