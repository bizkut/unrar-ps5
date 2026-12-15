#!/bin/bash
# Creates test archives with the real rar/7zz tools and python zipfile.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
RAR="${RAR:-rar}"
SZ="${SZ:-7zz}"
FX="$HERE/fixtures"
rm -rf "$FX"; mkdir -p "$FX/app/PPSA99999/sce_sys" "$FX/app/PPSA99999/data"
cd "$FX/app"
echo '{"titleId":"PPSA99999","contentId":"TEST"}' > PPSA99999/sce_sys/param.json
head -c 300000 /dev/urandom > PPSA99999/eboot.bin
head -c 2000000 /dev/urandom > PPSA99999/data/big.bin
cd "$FX"
R() { (cd app && "$RAR" a -idq -ep1 -r "$@" PPSA99999 >/dev/null); }
R -ma5 ../ok.rar
R -ma5 -psecret ../pw.rar
R -ma5 -hpsecret ../hp.rar
R -ma5 -m0 -v500k ../vol.rar
R -ma5 -m0 -v500k ../volok.rar
# corrupt: flip bytes in the stored data of big.bin
cp ok.rar corrupt.rar
python3 - <<'PY'
import os
p='corrupt.rar'; d=bytearray(open(p,'rb').read())
for i in range(len(d)//2, len(d)//2+64): d[i]^=0xFF
open(p,'wb').write(d)
PY
rm vol.part3.rar
(cd app && "$SZ" a -bd -bso0 ../ok.7z PPSA99999 && "$SZ" a -bd -bso0 -psecret ../pw.7z PPSA99999 && "$SZ" a -bd -bso0 -psecret -mhe=on ../hpw.7z PPSA99999 && "$SZ" a -bd -bso0 -v600k ../vol.7z PPSA99999 && "$SZ" a -bd -bso0 -v600k ../volok.7z PPSA99999)
rm vol.7z.002
cp ok.7z corrupt.7z
python3 - <<'PY'
p='corrupt.7z'; d=bytearray(open(p,'rb').read())
for i in range(len(d)//2, len(d)//2+64): d[i]^=0xFF
open(p,'wb').write(d)
PY
python3 - <<'PY'
import zipfile, os
def mk(name, root='app', only=None):
    with zipfile.ZipFile(name,'w',zipfile.ZIP_DEFLATED) as z:
        for dp,dn,fn in os.walk(root):
            for f in fn:
                full=os.path.join(dp,f); rel=os.path.relpath(full,root)
                z.write(full,rel)
mk('ok.zip')
# corrupt ZIP: flip bytes inside big.bin data (stored data is random so deflate ~ stored)
d=bytearray(open('ok.zip','rb').read())
mid=len(d)//2
for i in range(mid, mid+64): d[i]^=0xFF
open('corrupt.zip','wb').write(d)
with zipfile.ZipFile('notapp.zip','w') as z: z.writestr('readme.txt','hello')
with zipfile.ZipFile('evil.zip','w') as z:
    z.writestr('../evil.txt','x')
PY
(cd app && "$SZ" a -bd -bso0 -tzip -psecret ../enc.zip PPSA99999)
ls -la "$FX"
