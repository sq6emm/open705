# open705: build / run environment of the dumphfdl reference harness (tools/ref/hfdl/build.sh). Not part of any build.
# Debian packages only: liquid-dsp 1.7.0, fftw3, glib. libacars (dumphfdl's PDU layer) is not packaged in Debian / Ubuntu,
# so the harness builds dumphfdl's physical layer only (hfdlref.c).
FROM debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      gcc make pkg-config libliquid-dev libfftw3-dev libglib2.0-dev && rm -rf /var/lib/apt/lists/*
