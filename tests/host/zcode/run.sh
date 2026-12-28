#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
mkdir -p build/zcode
python3 apps/zcode/rope_build.py build/zcode
${ZCODE_TEST_RUNNER:-} build/zcode/editor-tests
