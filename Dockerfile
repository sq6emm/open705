# svc705 build + emulation tools (remote host only; see dk.sh)
FROM debian:12-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
      gcc-arm-none-eabi binutils-arm-none-eabi gdb-multiarch make \
      python3 python3-pip python3-serial mtools dosfstools ca-certificates curl unzip \
    && rm -rf /var/lib/apt/lists/*
RUN pip3 install --break-system-packages --no-cache-dir unicorn==2.0.1.post1 capstone==5.0.1 keystone-engine==0.9.2
