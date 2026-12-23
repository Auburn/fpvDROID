#!/usr/bin/env bash
# Desktop tools: kp_replay (recordings), kp_live (adapter plugged into this PC), kp_sim, kp_gen, and the native
# unit tests (run here: no adapter needed). Run inside nix-shell.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cmake -S "$ROOT/native" -B "$ROOT/build/desktop" -G Ninja -DFPVDROID_RADIO=ON >/dev/null
ninja -C "$ROOT/build/desktop"  # all of it: ctest below runs every test there is
# (side by side, as many as there are cores: the long programs' cases are a ctest entry each)
ctest --test-dir "$ROOT/build/desktop" --output-on-failure -j "$(nproc)"
