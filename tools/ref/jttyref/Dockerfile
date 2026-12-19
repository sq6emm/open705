# open705: build / run environment of the WSJT-X JTTY reference tools (tools/ref/jttyref/build.sh). Not part of any build.
FROM debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      gfortran gcc make libfftw3-dev && rm -rf /var/lib/apt/lists/*
