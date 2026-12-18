# 32-bit armhf (Debian 10 Buster, glibc 2.28) cross-build and test environment
# Targeting 32-bit ARM Linux armhf (glibc >= 2.28, e.g. ArkOS/PortMaster handhelds)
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

# Compiler cache for wrapper/port builds. Kept in its own layer so the base
# toolchain layer above stays cached when only this changes.
RUN apt-get update && \
    apt-get install -y --no-install-recommends -o Acquire::Retries=3 ccache && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
