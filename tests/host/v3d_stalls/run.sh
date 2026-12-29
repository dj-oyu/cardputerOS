#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
python3 -B tests/host/v3d_stalls/test_stalls.py
