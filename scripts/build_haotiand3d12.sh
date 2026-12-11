#!/usr/bin/env bash
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib_build.sh"

build_umd_dll \
  "adreno830/haotiand3d12" \
  "haotiand3d12" \
  "haotiand3d12.c" \
  "" \
  "-lkernel32 -lgdi32"
