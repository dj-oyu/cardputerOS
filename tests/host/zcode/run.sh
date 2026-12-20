#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
mkdir -p build/zcode
rustc --edition=2021 --test -Dwarnings apps/zcode/editor.rs -o build/zcode/editor-tests
build/zcode/editor-tests
