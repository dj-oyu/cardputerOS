#!/usr/bin/env bash
# Formal verification runner (Quint state-machine checks, CBMC C bounded model checks, Lean proofs).
# Runs identically in local WSL Ubuntu and GitHub Actions CI.  The parts do not depend on each other and run at the same
# time; what they say comes in order.
set -euo pipefail

# The TypeScript backend runs offline. The default Rust backend downloads its evaluator
# from GitHub on every fresh machine, which fails in CI when the API rate limit is hit.
QUINT_BACKEND="${QUINT_BACKEND:-typescript}"

DIR="$(cd "$(dirname "$0")" && pwd)"

OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
QUINT=(--verbosity=1 --backend="$QUINT_BACKEND")
CBMC=(--bounds-check --pointer-check --signed-overflow-check --unsigned-overflow-check)
WHAT=() PID=()

part() {                        # what it is, the command
    local n=${#WHAT[@]} what="$1"
    shift
    WHAT+=("$what")
    (SECONDS=0; rc=0; "$@" > "$OUT/$n" 2>&1 || rc=$?; echo "$SECONDS s" > "$OUT/$n.time"; exit $rc) &
    PID+=($!)
}

navigation() {
    python3 "$DIR/check_navigation.py"
}

lean() {                        # skipped without lean, unless LEAN names it (CI)
    sh "$DIR/side/check.sh" || [ $? = 77 ]
}

part "Quint: A/B slot + tryboot + M4 Linux multiboot power-loss model" \
    quint run "$DIR/ab_boot.qnt" --main=ab_boot --invariant=inv_never_bricked --max-steps=30 --max-samples=2000 "${QUINT[@]}"
part "Quint: VCHIQ slot-queue ring & doorbell wakeup model" \
    quint run "$DIR/vchiq_ring.qnt" --main=vchiq_ring --invariant=inv_all --max-steps=40 --max-samples=2000 "${QUINT[@]}"
part "Quint: MMAL generic pipeline, tunnel & DMA buffer ownership model" \
    quint run "$DIR/mmal_pipeline.qnt" --main=mmal_pipeline --invariant=inv_all --max-steps=40 --max-samples=2000 "${QUINT[@]}"
part "CBMC: ARM/GPU memory map & bus-address safety harness" \
    cbmc "$DIR/cbmc_addr_harness.c" "${CBMC[@]}"
part "CBMC: VCHIQ slot framing, PADDING & wrap-around arithmetic harness" \
    cbmc "$DIR/cbmc_vc_framing.c" "${CBMC[@]}"
part "CBMC: 320x170 RGB565 video letterbox & fill-crop geometry harness" \
    cbmc "$DIR/cbmc_video_frame.c" "${CBMC[@]}"
part "CBMC: V3D control-list framing, tile arithmetic & bus-address invariants" \
    cbmc "$DIR/cbmc_v3d_cl.c" "${CBMC[@]}"
part "ZClaw navigation: modal returns, background work and launcher selection" \
    navigation
part "Quint: ZClaw navigation model" \
    quint run "$DIR/zclaw.qnt" --main=zclaw --invariant=inv_all --max-steps=64 --max-samples=1000 "${QUINT[@]}"
part "Quint: ZClaw navigation model, from a page of the Web app" \
    quint run "$DIR/zclaw.qnt" --main=zclaw --init=initWeb --invariant=inv_all --max-steps=16 --max-samples=3000 "${QUINT[@]}"
part "Lean: a page's scripts on a core of their own" \
    lean

failed=0
for n in "${!WHAT[@]}"; do
    rc=0
    wait "${PID[$n]}" || rc=$?
    echo "==> [$((n + 1))/${#WHAT[@]}] ${WHAT[$n]} ($(cat "$OUT/$n.time"))"
    cat "$OUT/$n"
    [ $rc = 0 ] || { echo "FAILED (exit $rc)"; failed=1; }
done
[ $failed = 0 ] || { echo "FORMAL VERIFICATION FAILED"; exit 1; }
echo "FORMAL_VERIFICATION_OK"
