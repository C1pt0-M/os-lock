# Ubuntu 22.04 build & QEMU/KVM verification environment for proj63 (Linux 5.10.274 PI locks)
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    bash \
    bc \
    bison \
    build-essential \
    busybox-static \
    ca-certificates \
    cpio \
    curl \
    flex \
    git \
    gzip \
    kmod \
    libelf-dev \
    libncurses-dev \
    libssl-dev \
    patch \
    python3 \
    qemu-system-x86 \
    rsync \
    xz-utils \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
CMD ["/bin/bash"]
