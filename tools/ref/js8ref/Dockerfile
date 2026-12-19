# open705: build / run environment of the JS8Call reference tool js8ref (tools/ref/js8ref/build.sh). Not part of any build.
FROM debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      g++ make pkg-config qt6-base-dev qt6-base-dev-tools libfftw3-dev libboost-dev && rm -rf /var/lib/apt/lists/*
