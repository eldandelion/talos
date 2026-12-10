# 32-bit armhf (Debian 10 Buster, glibc 2.28) cross-build and test environment
# Targeting Anbernic RG351P / ArkOS (Ubuntu 19.10 armhf multilib, glibc 2.30 ceiling)
FROM --platform=linux/arm/v7 debian:buster-slim

ENV DEBIAN_FRONTEND=noninteractive

# Debian 10 Buster is archived; route apt to archive.debian.org
RUN printf '%s\n' \
      'deb http://archive.debian.org/debian buster main contrib non-free' \
      'deb http://archive.debian.org/debian-security buster/updates main contrib non-free' \
      > /etc/apt/sources.list && \
    printf 'Acquire::Check-Valid-Until "false";\n' > /etc/apt/apt.conf.d/99no-check-valid-until && \
    apt-get update && \
    apt-get install -y --no-install-recommends \
      build-essential \
      ca-certificates \
      cmake \
      git \
      gdb \
      pkg-config \
      libegl1-mesa-dev \
      libgles2-mesa-dev \
      libsdl2-dev \
      zlib1g-dev \
      file \
      binutils && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
