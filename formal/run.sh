#!/usr/bin/env bash
# Formal verification runner (Quint state-machine checks, CBMC C bounded model checks, Lean proofs).
# Runs identically in local WSL Ubuntu and GitHub Actions CI.
set -euo pipefail

# The TypeScript backend runs offline. The default Rust backend downloads its evaluator
# from GitHub on every fresh machine, which fails in CI when the API rate limit is hit.
QUINT_BACKEND="${QUINT_BACKEND:-typescript}"

DIR="$(cd "$(dirname "$0")" && pwd)"

echo "==> [1/9] Quint: A/B slot + tryboot + M4 Linux multiboot power-loss model"
quint run "$DIR/ab_boot.qnt" --main=ab_boot --invariant=inv_never_bricked --max-steps=30 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [2/9] Quint: VCHIQ slot-queue ring & doorbell wakeup model"
quint run "$DIR/vchiq_ring.qnt" --main=vchiq_ring --invariant=inv_all --max-steps=40 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [3/9] Quint: MMAL generic pipeline, tunnel & DMA buffer ownership model"
quint run "$DIR/mmal_pipeline.qnt" --main=mmal_pipeline --invariant=inv_all --max-steps=40 --max-samples=2000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [4/9] CBMC: ARM/GPU memory map & bus-address safety harness"
cbmc "$DIR/cbmc_addr_harness.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [5/9] CBMC: VCHIQ slot framing, PADDING & wrap-around arithmetic harness"
cbmc "$DIR/cbmc_vc_framing.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [6/9] CBMC: 320x170 RGB565 video letterbox & fill-crop geometry harness"
cbmc "$DIR/cbmc_video_frame.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [7/9] CBMC: V3D control-list framing, tile arithmetic & bus-address invariants"
cbmc "$DIR/cbmc_v3d_cl.c" --bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check

echo "==> [8/9] ZClaw navigation: modal returns, background work and launcher selection"
python3 "$DIR/check_navigation.py"
quint run "$DIR/zclaw.qnt" --main=zclaw --invariant=inv_all --max-steps=64 --max-samples=1000 --verbosity=1 --backend="$QUINT_BACKEND"
quint run "$DIR/zclaw.qnt" --main=zclaw --init=initWeb --invariant=inv_all --max-steps=16 --max-samples=3000 --verbosity=1 --backend="$QUINT_BACKEND"

echo "==> [9/9] Lean: a page's scripts on a core of their own (skipped without lean)"
sh "$DIR/side/check.sh" || [ $? = 77 ]

echo "FORMAL_VERIFICATION_OK"
