#!/usr/bin/env bash
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib_build.sh"

build_kmd_driver \
  "adreno830/haotiangpu" \
  "haotiangpu" \
  "ntoskrnl" \
  "a830_hw.c haotian_disp.c haotiangpu.c" \
  "-mgeneral-regs-only" \
  "haotiangpu.rc"
