# open705 build image for CI and release builds: the same Debian 12 packages as the development image (/Dockerfile)
# - arm-none-eabi-gcc 12.2.rel1-1, binutils 2.40 - without the emulator tools (unicorn / capstone / keystone).
# The base is pinned by digest so that the compiler, and with it every image byte, stays the same.
FROM debian@sha256:734a72b3d6142a71993b4bc580ca01d8ca687f77a2c422d96a961d3376b179bc
RUN apt-get update && apt-get install -y --no-install-recommends \
      gcc-arm-none-eabi binutils-arm-none-eabi make python3 ca-certificates \
    && rm -rf /var/lib/apt/lists/*
