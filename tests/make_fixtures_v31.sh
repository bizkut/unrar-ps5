#!/bin/bash
# Extra fixtures for the v3.1 regression tests.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
RAR="${RAR:-rar}"
SZ="${SZ:-7zz}"
FX="$HERE/fixtures"
cd "$FX/app"
rm -f "$FX"/u.rar "$FX"/u.7z "$FX"/uh.7z "$FX"/evil.7z
"$RAR" a -ma5 -pčž1 -idq "$FX/u.rar" PPSA99999 >/dev/null
"$SZ" a -t7z -pčž1 "$FX/u.7z" PPSA99999 >/dev/null
"$SZ" a -t7z -pčž1 -mhe=on "$FX/uh.7z" PPSA99999 >/dev/null
"$SZ" a -t7z -spf "$FX/evil.7z" "$FX/app/PPSA99999/sce_sys/param.json" >/dev/null
# non-ASCII names
rm -rf "$FX/app3" && mkdir -p "$FX/app3/PPSA77777/sce_sys" "$FX/app3/PPSA77777/dätä"
echo '{"titleId":"PPSA77777"}' > "$FX/app3/PPSA77777/sce_sys/param.json"
echo 'čćžšđ' > "$FX/app3/PPSA77777/dätä/čćž šđ.txt"
cd "$FX/app3" && rm -f "$FX/n.rar" && "$RAR" a -ma5 -idq "$FX/n.rar" PPSA77777 >/dev/null
# multi-volume resume fixtures from app2 (8 MB)
cd "$FX/app2"
rm -f "$FX"/rvs.part*.rar "$FX"/rvn.part*.rar "$FX"/v7.7z.*
"$RAR" a -ma5 -s -m1 -v1m -idq "$FX/rvs.rar" PPSA88888 >/dev/null
"$RAR" a -ma5 -m1 -v1m -idq "$FX/rvn.rar" PPSA88888 >/dev/null
"$SZ" a -t7z -mx=1 -v1m "$FX/v7.7z" PPSA88888 >/dev/null
python3 - "$FX" <<'PY'
import sys, os, zipfile, struct
FX = sys.argv[1]
app = os.path.join(FX, 'app', 'PPSA99999')
param = open(os.path.join(app, 'sce_sys', 'param.json'), 'rb').read()
# duplicate member names (last copy wins)
with zipfile.ZipFile(os.path.join(FX, 'dup.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
    import warnings; warnings.simplefilter('ignore')
    z.writestr('PPSA66666/sce_sys/param.json', b'{"titleId":"PPSA66666"}')
    z.writestr('PPSA66666/dup.bin', b'A' * 1000)
    z.writestr('PPSA66666/x.bin', os.urandom(5000))
    z.writestr('PPSA66666/dup.bin', b'B' * 1000)
# huge declared sizes (sum wraps 2^64)
z = zipfile.ZipFile(os.path.join(FX, 'huge.zip'), 'w', zipfile.ZIP_STORED, allowZip64=True)
z.writestr('PPSA44444/sce_sys/param.json', b'{"titleId":"PPSA44444"}')
z.writestr('PPSA44444/a.bin', b'a')
z.writestr('PPSA44444/b.bin', b'b')
for zi in z.infolist():
    if zi.filename.endswith('.bin'):
        zi.file_size = 2**63
z.close()
# zip-slip variants
for name, member in [('abs.zip', '/tmp/evil_abs.txt'), ('drive.zip', 'C:\\evil.txt'),
                     ('back.zip', 'PPSA99999\\..\\..\\evil.txt'), ('mid.zip', 'PPSA99999/a/../../../evil.txt')]:
    with zipfile.ZipFile(os.path.join(FX, name), 'w') as z:
        z.writestr('PPSA99999/sce_sys/param.json', param)
        z.writestr(zipfile.ZipInfo(member), b'evil')
# ZIP64 records on small entries
with zipfile.ZipFile(os.path.join(FX, 'z64.zip'), 'w', zipfile.ZIP_DEFLATED) as z:
    for d, _, files in os.walk(app):
        for f in files:
            p = os.path.join(d, f)
            rel = os.path.relpath(p, os.path.join(FX, 'app'))
            with open(p, 'rb') as src, z.open(rel, 'w', force_zip64=True) as dst:
                dst.write(src.read())
# > 4 GiB entry (zeros) + small files
big = 4 * 1024**3 + 300 * 1024**2
with zipfile.ZipFile(os.path.join(FX, 'big.zip'), 'w', zipfile.ZIP_DEFLATED, compresslevel=1) as z:
    z.writestr('PPSA55555/sce_sys/param.json', b'{"titleId":"PPSA55555"}')
    with z.open('PPSA55555/big.bin', 'w', force_zip64=True) as dst:
        chunk = b'\0' * (16 * 1024**2)
        left = big
        while left:
            n = min(left, len(chunk)); dst.write(chunk[:n]); left -= n
    for i in range(20):
        z.writestr(f'PPSA55555/s{i:02d}.bin', os.urandom(100000))
PY
ls -la "$FX"/u.rar "$FX"/u.7z "$FX"/uh.7z "$FX"/evil.7z "$FX"/n.rar "$FX"/dup.zip "$FX"/huge.zip "$FX"/z64.zip "$FX"/big.zip "$FX"/rvs.part1.rar "$FX"/v7.7z.001
