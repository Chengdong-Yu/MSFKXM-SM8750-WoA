#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

bash "$DIR/build_haotiangpu.sh"
bash "$DIR/build_haotiand3d11.sh"
bash "$DIR/build_haotiand3d12.sh"
