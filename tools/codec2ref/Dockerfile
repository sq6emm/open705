# open705 - the FreeDV reference container (docs/FREEDV.md): host gcc 13 + cmake to build upstream codec2 (freedv_tx, freedv_rx, ch)
# and the host build of our port (main/codec2) side by side. Nothing of it goes into the firmware image.
FROM gcc:13
RUN apt-get update && apt-get install -y --no-install-recommends cmake && rm -rf /var/lib/apt/lists/*
