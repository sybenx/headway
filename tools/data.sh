#!/bin/sh
# Build the stop data from the agencies' own timetables, as the nightly job
# does: the job runs this same script. Files go to site/data, and
# src/pkjs/transit.json is updated.
#
#   sh tools/data.sh
set -e
cd "$(dirname "$0")/.."
PAGES=${PAGES:-https://sybenx.github.io/headway/data}
FEEDS=$(mktemp -d); trap 'rm -rf "$FEEDS"' EXIT
curl -fsSL -o "$FEEDS/cvtd.zip" https://mycvtdbus.org/gtfs
curl -fsSL -o "$FEEDS/uta.zip" https://gtfsfeed.rideuta.com/GTFS.zip
# Connect keeps its day-type files at data/cvtd for phones on 1.13.0
# and before; everything else reads data/v2/<agency>.
python3 tools/transit.py "$FEEDS/cvtd.zip" --agency CVTD --hub 41.7406,-111.8309 --routes G,B --name "TRANSIT CTR" --base 41.7851,-111.8420,250 \
  --hints tools/hints/cvtd.json --landmarks --live-url https://live.cacherider.com/ --alerts-url https://mycvtdbus.org/gtfs-rt/alerts \
  --data-url "$PAGES/v2/cvtd/" --stops-out site/data/v2/cvtd --legacy-out site/data/cvtd
python3 tools/transit.py "$FEEDS/uta.zip" --agency UTA --hints tools/hints/uta.json --live-url https://apps.rideuta.com/tms/gtfs/TripUpdate --live-by feed \
  --data-url "$PAGES/v2/uta/" --stops-out site/data/v2/uta
touch site/.nojekyll
