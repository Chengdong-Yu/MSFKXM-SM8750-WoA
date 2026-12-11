#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

bash "$DIR/haotiangpu/build_driver.sh"
bash "$DIR/haotiand3d11/build_umd11.sh"
bash "$DIR/haotiand3d12/build_umd.sh"
