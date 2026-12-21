# open705 tools/maps: the packer of the fast map pipeline (tools/maps/mkmap-pm.sh, tools/maps/pmpack.py): Python 3 + numpy + Pillow.
# The extract (protomaps/go-pmtiles) and the renderers (maptiler/tileserver-gl) run in their own official images.
FROM python:3.12-slim
RUN pip install --no-cache-dir numpy==2.1.3 pillow==11.0.0
LABEL owner=claude
