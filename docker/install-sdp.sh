#!/usr/bin/env bash
# Install QNX Software Center + QNX SDP 8.0 into a persistent Docker volume.
#
# Requires (all credential-gated by QNX):
#   * a free myQNX account with QNX 8.0 access
#     https://qnx.software/en/developers/get-started/qnx-everywhere
#   * "QNX Software Center for Linux Hosts" saved as
#     docker/qnx-setup-<version>-linux.run
#   * QNX_USER / QNX_PASSWORD / QNX_LICENSE_KEY, either exported or in
#     docker/qnx.env (gitignored; see qnx.env.example)
#
# Run from an interactive terminal: the installer asks you to accept the EULA.
#   bash docker/install-sdp.sh
set -euo pipefail

# Git Bash/MSYS rewrites container paths (/home/dev -> C:/Program Files/Git/home/dev).
# Suppress that, and hand Docker host bind paths in Windows form instead.
case "${OSTYPE:-}" in msys*|cygwin*)
    export MSYS_NO_PATHCONV=1
    winpath() { cygpath -m "$1"; }
    ;;
*) winpath() { printf '%s' "$1"; } ;;
esac

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IMAGE="${IMAGE:-fleetguard-qnx}"
VOLUME="${VOLUME:-fleetguard-qnx-home}"

if [ -f "$here/qnx.env" ]; then
    set -a; . "$here/qnx.env"; set +a
fi
: "${QNX_USER:?set QNX_USER in docker/qnx.env}"
: "${QNX_PASSWORD:?set QNX_PASSWORD in docker/qnx.env}"
: "${QNX_LICENSE_KEY:?set QNX_LICENSE_KEY in docker/qnx.env}"

installer="$(ls "$here"/qnx-setup-*-linux.run 2>/dev/null | head -n1 || true)"
if [ -z "$installer" ]; then
    cat >&2 <<'EOF'
error: no QNX Software Center installer in docker/.
Download "QNX Software Center for Linux Hosts" from your QNX account and save it as
  docker/qnx-setup-<version>-linux.run
EOF
    exit 1
fi

echo "==> building toolchain image ($IMAGE)"
docker build -q -t "$IMAGE" -f "$(winpath "$here")/Dockerfile" "$(winpath "$here")"

echo "==> preparing volume ($VOLUME)"
docker volume create "$VOLUME" >/dev/null
docker run --rm --user root -v "$VOLUME":/home/dev "$IMAGE" chown dev:dev /home/dev

echo "==> installing QNX Software Center + SDP 8.0 (downloads several GB)"
docker run --rm -it \
    -v "$VOLUME":/home/dev \
    -v "$(winpath "$here")":/installer:ro \
    -e QNX_USER -e QNX_PASSWORD -e QNX_LICENSE_KEY \
    "$IMAGE" bash -lc '
        set -euo pipefail
        cd /home/dev
        cp /installer/qnx-setup-*-linux.run qnx-setup.run
        chmod +x qnx-setup.run
        ./qnx-setup.run
        ./qnx/qnxsoftwarecenter/qnxsoftwarecenter_clt \
            -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" \
            -addLicenseKey "$QNX_LICENSE_KEY"
        ./qnx/qnxsoftwarecenter/qnxsoftwarecenter_clt \
            -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" \
            -cleanInstall -mirrorBaseline qnx800 \
            -installBaseline com.qnx.qnx800 -destination /home/dev/qnx800
        rm -f qnx-setup.run
        test -f /home/dev/qnx800/qnxsdp-env.sh
        echo "QNX SDP 8.0 installed at /home/dev/qnx800"
    '

echo "==> done. build FleetGuard with: bash docker/build.sh"
