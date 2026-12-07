#!/usr/bin/env bash
# Cross-compile FleetGuard with the SDP installed by docker/install-sdp.sh.
#   bash docker/build.sh                          # aarch64 (Pi 4)
#   ARCH=gcc_ntox86_64 bash docker/build.sh       # x86_64 QEMU
set -euo pipefail

# Git Bash/MSYS rewrites container paths (/workspace -> C:/Program Files/Git/workspace).
# Suppress that, and hand Docker host bind paths in Windows form instead.
case "${OSTYPE:-}" in msys*|cygwin*)
    export MSYS_NO_PATHCONV=1
    winpath() { cygpath -m "$1"; }
    ;;
*) winpath() { printf '%s' "$1"; } ;;
esac

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/.." && pwd)"
IMAGE="${IMAGE:-fleetguard-qnx}"
VOLUME="${VOLUME:-fleetguard-qnx-home}"
ARCH="${ARCH:-gcc_ntoaarch64le}"
export ARCH

if ! docker volume inspect "$VOLUME" >/dev/null 2>&1; then
    echo "error: volume '$VOLUME' not found; run docker/install-sdp.sh first" >&2
    exit 1
fi

docker build -q -t "$IMAGE" -f "$(winpath "$here")/Dockerfile" "$(winpath "$here")"
docker run --rm \
    -v "$(winpath "$repo")":/workspace \
    -v "$VOLUME":/home/dev \
    -e ARCH \
    -w /workspace \
    "$IMAGE" bash -lc '
        set -euo pipefail
        source /home/dev/qnx800/qnxsdp-env.sh
        make clean
        make ARCH="$ARCH"
        file bin/sensord bin/safetyd bin/uplink
    '
