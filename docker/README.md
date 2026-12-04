# Building FleetGuard in Docker

QNX SDP 8.0 hosts on x86-64 Linux (glibc), so a Ubuntu 22.04 container can run
the `qcc` cross-compiler. The SDP is installed once into a Docker volume and
reused for every build; the installer and credentials are never baked into an
image.

## Prerequisites

- Docker with Linux containers.
- A free myQNX account with QNX 8.0 access:
  <https://qnx.software/en/developers/get-started/qnx-everywhere>
- **QNX Software Center for Linux Hosts** downloaded from your QNX account,
  saved as `docker/qnx-setup-<version>-linux.run`.

## 1. Install the SDP

```sh
cp docker/qnx.env.example docker/qnx.env   # fill in QNX_USER/PASSWORD/LICENSE_KEY
bash docker/install-sdp.sh
```

`install-sdp.sh` builds the toolchain image, creates the `fleetguard-qnx-home`
volume, then runs, in the container:

1. the QNX Software Center installer (accept the EULA in the terminal), and
2. `qnxsoftwarecenter_clt ... -cleanInstall -mirrorBaseline qnx800
   -installBaseline com.qnx.qnx800 -destination ~/qnx800`.

The SDP itself downloads several GB and lands in the volume at
`/home/dev/qnx800`. `docker/qnx.env` is gitignored; credentials are passed as
container environment variables, not image layers.

## 2. Build

```sh
bash docker/build.sh                          # aarch64 (Pi 4)
ARCH=gcc_ntox86_64 bash docker/build.sh       # x86_64 QEMU VM
```

Binaries are written to `bin/` in the repo. This step only cross-compiles; run
the daemons on a QNX 8.0 target or QEMU VM.

## Notes

- Reset the installation with `docker volume rm fleetguard-qnx-home`.
- The exact install commands come from QNX's WSL guide:
  <https://qnx.software/en/blog/2026/using-qnx-sdp-with-wsl2-on-windows>.
- If your installer is GUI-only, it still runs in the container's terminal
  (console) mode; no X server is needed.
