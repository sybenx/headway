# Running Headway

What runs where:
- **The watchface** is in the Pebble store. Nothing of it runs on a server of ours except live bus times, from `live.cacherider.com`.
- **Stop data** is on GitHub Pages. A GitHub job rebuilds it every night from the bus agencies' timetables.

What you can do:
- **Rebuild the stop data now:** `gh workflow run transit.yml -R sybenx/headway`. Its log: `gh run list -R sybenx/headway`.
- **Check what the watch is told at real stops:** `sh tools/data.sh && node tools/test-phone.js`
- **Fix a place name or destination:** edit `tools/hints/cvtd.json` (Connect) or `tools/hints/uta.json`, push, then rebuild the stop data. Watches pick it up within a day; no store release needed.
- **Try it on an emulator:** `pebble build && pebble install --emulator emery`
- **Release:** raise the version in `package.json`, add its notes to `store-listing.md`, then `pebble build && pebble publish`. It goes live at once.
- **Update the store page's text:** paste the Description from `store-listing.md` at https://appstore-api.repebble.com/dashboard. (`tools/store.py push` did this until the store began refusing it, error 1010, seen 2026-12-26.)
- **Undo a release:** check out the older version, raise the version number, and release it again. The store has no undo.
