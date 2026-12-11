#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

bash "$DIR/build_adreno830.sh"
bash "$DIR/build_haotianbuttons.sh"
bash "$DIR/build_haotiansoc.sh"
bash "$DIR/build_haotiantouch.sh"
bash "$DIR/build_haotianufs.sh"
bash "$DIR/build_haotianwifi.sh"
