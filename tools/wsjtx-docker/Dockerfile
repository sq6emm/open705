# open705: WSJT-X + hamlib (rigctl) on a virtual display, to check CAT with the radio's CI-V USB port (not part of any build)
FROM wsjtx-test:1
USER root
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libhamlib-utils xvfb x11-utils xdotool imagemagick fonts-dejavu-core && rm -rf /var/lib/apt/lists/*
