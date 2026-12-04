# QNX SDP 8.0 host toolchain (x86-64 Linux). QNX SDP 8.0 supports x86-64
# glibc Linux hosts, so a Ubuntu 22.04 container works as the build host.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential make file ca-certificates curl \
        python3 xz-utils bzip2 unzip rsync \
        default-jre-headless \
    && rm -rf /var/lib/apt/lists/*

# QNX Software Center installs under $HOME, so work as a normal user.
RUN useradd -m -s /bin/bash dev
USER dev
WORKDIR /workspace
