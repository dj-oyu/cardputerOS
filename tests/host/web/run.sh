#!/bin/sh
# The page renderer of the Web app on the host (Linux x86-64; downloads the pinned Blood compiler).
cd "$(dirname "$0")/../../.." && exec python3 tools/web_engine.py test "$@"
