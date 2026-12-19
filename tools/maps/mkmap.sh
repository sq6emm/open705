#!/bin/sh
# open705 - make the radio's offline map pack for your area in ONE command (Docker only; docs/APRS.md 5):
#
#   tools/maps/mkmap.sh poland-latest.osm.pbf --center 51.10,17.03 --radius 50            -> out/maps/MAP.PAK (zoom 6..14)
#   tools/maps/mkmap.sh poland-latest.osm.pbf --center 51.10,17.03 --radius 20 --zoom 8-15
#   tools/maps/mkmap.sh --estimate --center 51.10,17.03 --radius 50                        (tiles and card space only)
#
# The extract: download it ONCE yourself from https://download.geofabrik.de/ (e.g. europe/poland-latest.osm.pbf, ~1.8 GB; a smaller
# region such as europe/poland/dolnoslaskie-latest.osm.pbf is enough). Nothing is fetched from tile.openstreetmap.org (OSMF tile usage
# policy: no bulk downloads) - the tiles are rendered here from the OSM data. Then copy out/maps/MAP.PAK to the card as
# \OPEN705\MAPS\MAP.PAK. Map data (C) OpenStreetMap contributors, ODbL 1.0 - the radio shows the attribution on the map.
set -e
cd "$(dirname "$0")/../.."
IMG=o705-maps:1
docker image inspect $IMG >/dev/null 2>&1 || docker build -q -t $IMG --label owner=claude tools/maps >/dev/null
P="${DK_PREFIX:-o705}-maps-$$"
run() { docker run --rm --name "$P" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:/work" -w /work $IMG "$@"; }
case "$1" in --estimate|"") shift 2>/dev/null; run python3 tools/maps/mkmap.py --estimate "$@"; exit 0 ;; esac
SRC="$1"; shift
[ -f "$SRC" ] || { echo "no such extract: $SRC"; exit 2; }
# the bounding box of --center / --radius (or --bbox) for osmium: asked from mkmap.py itself
BBOX=$(run python3 -c "import sys; sys.path.insert(0,'tools/maps'); import mkmap
a=sys.argv[1:]; d=dict(zip(a[::2],a[1::2]))
b=tuple(float(v) for v in d['--bbox'].split(',')) if '--bbox' in d else mkmap.bbox_of(tuple(float(v) for v in d['--center'].split(',')), float(d.get('--radius','30')))
print('%.5f,%.5f,%.5f,%.5f' % (b[1],b[0],b[3],b[2]))" "$@")
mkdir -p out/maps
echo "mkmap.sh: cutting $SRC to $BBOX (osmium extract + tags-filter) ..."
docker run --rm --name "$P-x" --label owner=claude --user "$(id -u):$(id -g)" -v "$PWD:/work" -v "$(cd "$(dirname "$SRC")" && pwd):/src:ro" -w /work $IMG sh -c \
  "osmium extract -b $BBOX -s smart --overwrite -o out/maps/area.osm.pbf /src/$(basename "$SRC") && \
   osmium tags-filter --overwrite -o out/maps/area_f.osm.pbf out/maps/area.osm.pbf w/highway w/railway w/waterway w/natural=water,wood,coastline w/landuse w/leisure=park,nature_reserve n/place && \
   osmium cat --overwrite -o out/maps/area.osm out/maps/area_f.osm.pbf"
run python3 tools/maps/mkmap.py out/maps/area.osm "$@"
