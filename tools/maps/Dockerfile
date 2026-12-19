# open705 tools/maps: the map pack maker's container (tools/maps/mkmap.sh). osmium-tool (BSL-1.0) cuts the Geofabrik .osm.pbf to the
# area and the features the style draws and writes OSM XML; tools/maps/mkmap.py (pure Python) renders the tiles and writes the pack.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends osmium-tool python3 ca-certificates curl && rm -rf /var/lib/apt/lists/*
LABEL owner=claude
