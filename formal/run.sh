#!/usr/bin/env bash
# Formal verification runner (Quint state-machine checks + CBMC C bounded model checks).
# Runs identically in local WSL Ubuntu and GitHub Actions CI.
set -euo pipefail

# The TypeScript backend runs offline. The default Rust backend downloads its evaluator
# from GitHub on every fresh machine, which fails in CI when the API rate limit is hit.
QUINT_BACKEND="${QUINT_BACKEND:-typescript}"

DIR="$(cd "$(dirname "$0")" && pwd)"

echo "==> [1/7] Quint: A/B slot + tryboot + M4 Linux multiboot power-loss model"
quint run "$DIR/ab_boot.qnt" --main=ab_boot --invariant=inv_never_bricked --max-steps=30 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [2/7] Quint: VCHIQ slot-queue ring & doorbell wakeup model"
quint run "$DIR/vchiq_ring.qnt" --main=vchiq_ring --invariant=inv_all --max-steps=40 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [3/7] Quint: MMAL generic pipeline, tunnel & DMA buffer ownership model"
quint run "$DIR/mmal_pipeline.qnt" --main=mmal_pipeline --invariant=inv_all --max-steps=40 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [4/7] CBMC: ARM/GPU memory map & bus-address safety harness"
cbmc "$DIR/cbmc_addr_harness.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [5/7] CBMC: VCHIQ slot framing, PADDING & wrap-around arithmetic harness"
cbmc "$DIR/cbmc_vc_framing.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [6/7] CBMC: 320x170 RGB565 video letterbox & fill-crop geometry harness"
cbmc "$DIR/cbmc_video_frame.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [7/7] CBMC: V3D control-list framing, tile arithmetic & bus-address invariants"
cbmc "$DIR/cbmc_v3d_cl.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "FORMAL_VERIFICATION_OK"
