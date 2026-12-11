#!/usr/bin/env bash
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib_build.sh"

build_umd_dll \
  "adreno830/haotiand3d11" \
  "haotiand3d11" \
  "haotiand3d11.c htn11_swrast.c" \
  "-fno-math-errno -fno-trapping-math" \
  "-lkernel32"
