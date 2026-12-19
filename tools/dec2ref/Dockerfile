# open705: reference decoders (fldigi, multimon-ng, direwolf, minimodem) to cross-check
# our own C decoders on WAV files (not part of any build).
# Build: docker build --label owner=claude -t o705-dec2ref:1 tools/dec2ref
FROM debian:bookworm
LABEL owner=claude
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      fldigi xvfb xauth pulseaudio pulseaudio-utils python3 python3-numpy sox libsox-fmt-all \
      multimon-ng direwolf minimodem procps ca-certificates fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/*
COPY fldigi_common.sh fldigi_decode.sh fldigi_encode.sh fldigi_rpc.py /opt/dec2ref/
RUN chmod 755 /opt/dec2ref/*.sh /opt/dec2ref/fldigi_rpc.py \
    && ln -s /opt/dec2ref/fldigi_decode.sh /usr/local/bin/fldigi_decode \
    && ln -s /opt/dec2ref/fldigi_encode.sh /usr/local/bin/fldigi_encode \
    && ln -s /opt/dec2ref/fldigi_rpc.py /usr/local/bin/fldigi_rpc
WORKDIR /work
