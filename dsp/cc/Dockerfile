# Build host for g21k (GCC 2.3.3, 1992 host code): 32-bit userland (i386/debian: the plain
# debian tag resolves to the amd64 image already on this host), GCC 12 in gnu89 mode.
# Only the toolchain lives in the image; sources and build output are in the mounted tree.
FROM i386/debian:bookworm-slim
LABEL owner=claude
RUN apt-get update \
 && apt-get install -y --no-install-recommends gcc libc6-dev make bison flex gperf patch diffutils \
 && rm -rf /var/lib/apt/lists/* /usr/share/doc/* /usr/share/man/* /usr/share/locale/*
