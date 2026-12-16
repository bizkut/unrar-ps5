#!/bin/bash
# Extra fixtures for v3 resume/web tests: app PPSA88888 with 40 x 200 KB files.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
RAR="${RAR:-rar}"
SZ="${SZ:-7zz}"
FX="$HERE/fixtures"
APP="$FX/app2/PPSA88888"
rm -rf "$FX/app2" "$FX"/rs.rar "$FX"/rn.rar "$FX"/s.7z "$FX"/n.7z "$FX"/r.zip
mkdir -p "$APP/sce_sys" "$APP/data"
echo '{"titleId":"PPSA88888","contentId":"UP0000-PPSA88888_00-TESTAPP000000000"}' > "$APP/sce_sys/param.json"
head -c 100000 /dev/urandom > "$APP/eboot.bin"
for i in $(seq -w 1 40); do head -c 204800 /dev/urandom > "$APP/data/f$i.bin"; done
cd "$FX/app2"
"$RAR" a -ma5 -s -m1 -idq "$FX/rs.rar" PPSA88888 >/dev/null
"$RAR" a -ma5 -m1 -idq "$FX/rn.rar" PPSA88888 >/dev/null
"$SZ" a -t7z -mx=1 -ms=on "$FX/s.7z" PPSA88888 >/dev/null
"$SZ" a -t7z -mx=1 -ms=off "$FX/n.7z" PPSA88888 >/dev/null
"$SZ" a -tzip -mx=1 "$FX/r.zip" PPSA88888 >/dev/null
ls -la "$FX"/rs.rar "$FX"/rn.rar "$FX"/s.7z "$FX"/n.7z "$FX"/r.zip
