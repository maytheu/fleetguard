#!/usr/bin/env bash
# Cross-compile FleetGuard with the SDP installed by docker/install-sdp.sh.
#   bash docker/build.sh                          # aarch64 (Pi 4)
#   ARCH=gcc_ntox86_64 bash docker/build.sh       # x86_64 QEMU
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/.." && pwd)"
IMAGE="${IMAGE:-fleetguard-qnx}"
VOLUME="${VOLUME:-fleetguard-qnx-home}"
ARCH="${ARCH:-gcc_ntoaarch64le}"

if ! docker volume inspect "$VOLUME" >/dev/null 2>&1; then
    echo "error: volume '$VOLUME' not found; run docker/install-sdp.sh first" >&2
    exit 1
fi

docker build -q -t "$IMAGE" -f "$here/Dockerfile" "$here"
docker run --rm \
    -v "$repo":/workspace \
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
