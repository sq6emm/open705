#!/bin/sh
# open705 - the radio's map pack MAP.PAK for big areas in ONE command, the fast pipeline (Docker only; docs/APRS.md 5.2):
#
#   tools/maps/mkmap-pm.sh                                           (the default: Europe z6-11 + Poland z12-14)
#   tools/maps/mkmap-pm.sh --region europe:-25,34,45,72:6-11 --region poland:14.07,49.0,24.15,54.84:12-14 [--out out/maps/MAP.PAK]
#   tools/maps/mkmap-pm.sh --region wroclaw:16.8,51.0,17.3,51.2:10-14 --out out/maps/WRO.PAK
#
# Region = NAME:W,S,E,N:ZMIN-ZMAX (degrees). Steps, each in its own container:
#   1. the latest Protomaps daily planet build (https://build-metadata.protomaps.dev/builds.json; --build YYYYMMDD picks one) is cut per
#      region with protomaps/go-pmtiles `extract` over HTTP range requests (only the bbox and the zooms needed: a 256 px raster tile at
#      zoom z is drawn by tileserver-gl from the vector tiles of zoom z - 1),
#   2. N renderers (maptiler/tileserver-gl, --renderers, default 4) draw 256 px PNG tiles in the open705 style tools/maps/o705-pm.json
#      (own work, the palette of tools/maps/mkmap.py),
#   3. tools/maps/pmpack.py (container tools/maps/Dockerfile.pm) maps the pixels to the 4-bit palette, deflates, leaves out land-only
#      tiles, stores identical tiles once and writes the pack (format: main/firmware/app/map.c),
#   4. tools/maps/test/test_pmpack.py checks the pack with the rules of map.c (--no-check skips it).
# The extracts and the renderer config live in --work (default out/maps/work) and are deleted at the end (--keep keeps them; an
# extract already there is reused). --out and --work must be inside this repository (it is the one directory mounted).
# Map data (C) OpenStreetMap contributors, ODbL 1.0; the Protomaps basemap tiles are a Produced Work of it. The radio shows the
# attribution on the map. Copy the pack to the card as \OPEN705\MAPS\MAP.PAK.
set -e
cd "$(dirname "$0")/../.."
ROOT="$PWD"
REGIONS=""; OUT=out/maps/MAP.PAK; WORK=out/maps/work; NR=4; POOL=32; BUILD=""; KEEP=0; CHECK=1
while [ $# -gt 0 ]; do
  case "$1" in
    --region) REGIONS="$REGIONS $2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --work) WORK="$2"; shift 2 ;;
    --renderers) NR="$2"; shift 2 ;;
    --pool) POOL="$2"; shift 2 ;;
    --build) BUILD="$2"; shift 2 ;;
    --keep) KEEP=1; shift ;;
    --no-check) CHECK=0; shift ;;
    -h|--help) sed -n '2,23p' "$0"; exit 0 ;;
    *) echo "mkmap-pm.sh: unknown option $1 (--help)"; exit 2 ;;
  esac
done
[ -n "$REGIONS" ] || REGIONS="europe:-25,34,45,72:6-11 poland:14.07,49.0,24.15,54.84:12-14"
case "$OUT$WORK" in /*|*..*) echo "mkmap-pm.sh: --out / --work: a path inside the repository, relative to it"; exit 2 ;; esac
IMG=o705-mappk:1
PMT=${PMTILES_IMAGE:-protomaps/go-pmtiles:latest}
TSGL=${TSGL_IMAGE:-maptiler/tileserver-gl:latest}
P="${DK_PREFIX:-open705}-mappk-$$"
NET="$P-net"
docker image inspect $IMG >/dev/null 2>&1 || docker build -q -t $IMG --label owner=claude -f tools/maps/Dockerfile.pm tools/maps >/dev/null
py() { n=$1; shift; docker run --rm --name "$P-py$n" --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp --network "$NET" -v "$ROOT:/work" -w /work $IMG "$@"; }
cleanup() {
  docker ps -aq --filter "name=^$P-" | xargs -r docker rm -f >/dev/null 2>&1 || true     # (only this run's renderers / helpers)
  docker network rm "$NET" >/dev/null 2>&1 || true
  [ "$KEEP" = 1 ] || rm -rf "$WORK"
}
trap cleanup EXIT INT TERM
T0=$(date +%s)
mkdir -p "$WORK/styles" "$(dirname "$OUT")"
docker network create --label owner=claude "$NET" >/dev/null

# 1. the build and the extracts
if [ -z "$BUILD" ]; then
  BUILD=$(py b python3 -I -c "import json, urllib.request
r = urllib.request.Request('https://build-metadata.protomaps.dev/builds.json', headers={'User-Agent': 'open705-mkmap-pm'})
print(max(b['key'] for b in json.load(urllib.request.urlopen(r)) if b['key'].endswith('.pmtiles'))[:-8])")
fi
echo "mkmap-pm.sh: Protomaps build $BUILD; regions:$REGIONS"
CFG_DATA=""; CFG_STY=""
for R in $REGIONS; do
  NAME=${R%%:*}; REST=${R#*:}; BBOX=${REST%%:*}; ZR=${REST#*:}; Z0=${ZR%-*}; Z1=${ZR#*-}
  case "$NAME" in *[!a-z0-9_]*|"") echo "mkmap-pm.sh: region name $NAME: a-z 0-9 _ only"; exit 2 ;; esac
  VZ0=$((Z0 > 0 ? Z0 - 1 : 0)); VZ1=$((Z1 > 0 ? Z1 - 1 : 0))
  if [ ! -s "$WORK/$NAME.pmtiles" ]; then
    echo "mkmap-pm.sh: $NAME: extract bbox $BBOX vector zoom $VZ0..$VZ1"
    docker run --rm --name "$P-x$NAME" --label owner=claude --user "$(id -u):$(id -g)" -v "$ROOT/$WORK:/out" $PMT \
      extract "https://build.protomaps.com/$BUILD.pmtiles" "/out/$NAME.pmtiles.part" --bbox="$BBOX" --minzoom=$VZ0 --maxzoom=$VZ1 --download-threads=8 -q
    mv "$WORK/$NAME.pmtiles.part" "$WORK/$NAME.pmtiles"
  fi
  ls -l "$WORK/$NAME.pmtiles" | awk '{printf "mkmap-pm.sh: %s %.0f MiB\n", $NF, $5 / 1048576}'
  sed "s/{pm}/{$NAME}/" tools/maps/o705-pm.json > "$WORK/styles/$NAME.json"
  CFG_DATA="$CFG_DATA${CFG_DATA:+, }\"$NAME\": { \"pmtiles\": \"$NAME.pmtiles\" }"
  CFG_STY="$CFG_STY${CFG_STY:+, }\"$NAME\": { \"style\": \"$NAME.json\" }"
done
T1=$(date +%s)
cat > "$WORK/config.json" <<EOF
{ "options": { "minRendererPoolSizes": [$POOL, 1, 1], "maxRendererPoolSizes": [$POOL, 1, 1],
    "paths": { "root": "/data", "styles": "styles", "fonts": "/usr/src/app/node_modules/tileserver-gl-styles/fonts", "pmtiles": "/data" } },
  "styles": { $CFG_STY },
  "data": { $CFG_DATA } }
EOF

# 2. the renderers
SERVERS=""
for i in $(seq 0 $((NR - 1))); do
  docker run -d --name "$P-r$i" --label owner=claude --user "$(id -u):$(id -g)" --network "$NET" -v "$ROOT/$WORK:/data:ro" $TSGL \
    --config /data/config.json --port 8080 >/dev/null
  SERVERS="$SERVERS --server http://$P-r$i:8080"
done
py w python3 -I -c "import sys, time, urllib.request
for s in sys.argv[1:]:
    for t in range(240):
        try: urllib.request.urlopen(s + '/health', timeout=5).read(); break
        except Exception: time.sleep(1)
    else: sys.exit('renderer %s did not start' % s)" $(echo $SERVERS | sed 's/--server //g')

# 3. the pack
PR=""; for R in $REGIONS; do PR="$PR --region $R"; done
py p python3 -I tools/maps/pmpack.py pack $PR $SERVERS --out "$OUT"
T2=$(date +%s)
for i in $(seq 0 $((NR - 1))); do docker rm -f "$P-r$i" >/dev/null 2>&1 || true; done

# 4. the check
[ "$CHECK" = 0 ] || py c python3 -I tools/maps/test/test_pmpack.py --pack "$OUT"
T3=$(date +%s)
echo "mkmap-pm.sh: $OUT: $(md5sum "$OUT" | cut -d' ' -f1)  $(ls -l "$OUT" | awk '{print $5}') bytes"
echo "mkmap-pm.sh: wall clock $((T3 - T0)) s (extracts $((T1 - T0)) s, render + pack $((T2 - T1)) s, check $((T3 - T2)) s)"
