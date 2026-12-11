#!/usr/bin/env bash
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib_build.sh"

build_kmd_driver "haotianbuttons" "haotianbuttons" "hidclass ntoskrnl" "haotianbuttons.c"
