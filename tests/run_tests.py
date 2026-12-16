#!/usr/bin/env python3
"""Host integration tests for the unrar-ps5 v2/v3 payload logic (Linux build)."""
import os, shutil, subprocess, sys, re, hashlib, time, signal, socket, threading, json, urllib.request, urllib.error

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, os.environ.get('UNRAR_BIN', 'unrar_host'))
FX = os.path.join(HERE, 'fixtures')
RUN = os.path.join(HERE, 'run')
DATA = os.path.join(RUN, 'data', 'unrar')
HB = os.path.join(RUN, 'homebrew')
ARC = os.path.join(RUN, 'archives')

results = []

def reset():
    shutil.rmtree(RUN, ignore_errors=True)
    os.makedirs(DATA); os.makedirs(HB); os.makedirs(ARC)

def put(*names):
    for n in names:
        shutil.copy(os.path.join(FX, n), os.path.join(ARC, n))

def run(cfg, env_extra=None, args=()):
    base = {'archive_location': ARC, 'extract_location': HB, 'web_port': 0}
    base.update(cfg)
    with open(os.path.join(DATA, 'config.ini'), 'w') as f:
        for k, v in base.items():
            if isinstance(v, list):
                for x in v: f.write(f'{k}={x}\n')
            else:
                f.write(f'{k}={v}\n')
    env = dict(os.environ)
    if env_extra: env.update(env_extra)
    p = subprocess.run([BIN, *args], capture_output=True, text=True, env=env, timeout=120)
    log = open(os.path.join(DATA, 'unrar.log')).read() if os.path.exists(os.path.join(DATA, 'unrar.log')) else ''
    return p.returncode, p.stdout, log

def check(name, cond, detail=''):
    results.append((name, bool(cond)))
    print(('PASS ' if cond else 'FAIL ') + name + ('' if cond else '\n   ' + detail.replace('\n', '\n   ')))

def stage_exists():
    return os.path.exists(os.path.join(HB, '.unrar-staging'))

def installed():
    return os.path.exists(os.path.join(HB, 'PPSA99999-app', 'sce_sys', 'param.json'))

def logline(log, tag):
    return [l for l in log.splitlines() if l.startswith(tag + ' ')]

src_hash = hashlib.sha256(open(os.path.join(FX, 'app/PPSA99999/data/big.bin'), 'rb').read()).hexdigest()

# ---- successful installs, all formats ----
for arc in ['ok.rar', 'ok.7z', 'ok.zip', 'volok.part1.rar', 'volok.7z.001']:
    reset(); put(*[f for f in os.listdir(FX) if f.startswith(arc.split('.')[0] + '.') and not f.startswith(arc.split('.')[0]+'.x')]) if arc.startswith('volok') else put(arc)
    rc, out, log = run({'filename': arc})
    summ = logline(log, 'summary')
    ok = rc == 0 and installed()
    if ok:
        h = hashlib.sha256(open(os.path.join(HB, 'PPSA99999-app/data/big.bin'), 'rb').read()).hexdigest()
        ok = h == src_hash
    check(f'install {arc}', ok and summ and 'result=installed' in summ[0] and 'unpacked_bytes=2300' in summ[0]
          and not stage_exists() and 'Archive done:' in out, out + log)
    info = logline(log, 'archive_info')
    check(f'info size {arc}', info and 'result=ok' in info[0] and 'unpacked_bytes=2300' in info[0], log)
    sc = logline(log, 'space_check')
    check(f'space_check ok {arc}', sc and 'result=ok' in sc[0], log)

# ---- 1. distinct errors ----
cases = [
    ('corrupt.rar', {}, 'ERAR_BAD_DATA', 'erar=12', 'code=3', 'failed_file='),
    ('pw.rar', {}, 'ERAR_MISSING_PASSWORD', 'erar=22', 'code=11', 'failed_file='),
    ('pw.rar', {'archive_password': 'wrong'}, 'ERAR_BAD_PASSWORD', 'erar=24', 'code=11', 'failed_file='),
    ('hp.rar', {}, 'ERAR_MISSING_PASSWORD', 'erar=22', 'code=11', ''),
    ('hp.rar', {'archive_password': 'wrong'}, 'ERAR_BAD_PASSWORD', 'erar=24', 'code=11', ''),
    ('vol.part1.rar', {}, 'ERAR_EOPEN', 'erar=15', 'code=6', 'missing_volume='),
    ('corrupt.7z', {}, 'ERAR_BAD_DATA', 'erar=12', 'code=3', 'failed_file='),
    ('pw.7z', {}, 'ERAR_MISSING_PASSWORD', 'erar=22', 'code=11', ''),
    ('pw.7z', {'archive_password': 'wrong'}, 'ERAR_BAD_DATA', 'erar=12', 'code=3', 'encrypted=1'),
    ('hpw.7z', {}, 'ERAR_MISSING_PASSWORD', 'erar=22', 'code=11', ''),
    ('hpw.7z', {'archive_password': 'wrong'}, 'ERAR_BAD_PASSWORD', 'erar=24', 'code=11', ''),
    ('vol.7z.001', {}, 'ERAR_EOPEN', 'erar=15', 'code=6', 'missing_volume='),
    ('corrupt.zip', {}, 'ERAR_BAD_DATA', 'erar=12', 'code=3', 'failed_file='),
    ('enc.zip', {}, 'ERAR_UNKNOWN_FORMAT', 'erar=14', 'code=2', 'failed_file='),
    ('evil.zip', {}, 'ERAR_BAD_ARCHIVE', 'erar=13', 'code=13', 'failed_file='),
]
for arc, extra, err, erar, code, field in cases:
    reset()
    if arc.startswith('vol.'):
        put(*[f for f in os.listdir(FX) if f.startswith('vol.')])
    else:
        put(arc)
    cfg = {'filename': arc}; cfg.update(extra)
    rc, out, log = run(cfg)
    res = logline(log, 'extract_result')
    line = res[0] if res else ''
    check(f'error {arc} {extra} -> {err}', f'error={err}' in line and erar in line and code in line
          and (field in line) and f'error={err}' in ''.join(logline(log, 'summary'))
          and 'FAILED' in out and not stage_exists() and not installed(), out + log)
    if arc in ('pw.rar', 'pw.7z') and not extra:
        reset(); put(arc)
        rc, out, log = run({'filename': arc, 'archive_password': 'secret'})
        check(f'password ok {arc}', rc == 0 and installed(), out + log)
    if arc == 'hp.rar' and not extra:
        reset(); put(arc)
        rc, out, log = run({'filename': arc, 'archive_password': 'secret'})
        check(f'password ok {arc}', rc == 0 and installed(), out + log)

# missing volume name reported
reset(); put(*[f for f in os.listdir(FX) if f.startswith('vol.')])
rc, out, log = run({'filename': 'vol.part1.rar'})
check('rar missing volume name', 'missing_volume=' in log and 'vol.part3.rar' in log and 'vol.part3.rar' in out, log)
reset(); put(*[f for f in os.listdir(FX) if f.startswith('vol.')])
rc, out, log = run({'filename': 'vol.7z.001'})
check('7z missing volume name', 'vol.7z.002' in log and 'vol.7z.002' in out, log)
# corrupt file name reported
reset(); put('corrupt.rar')
rc, out, log = run({'filename': 'corrupt.rar'})
check('rar failed file name', 'big.bin' in ''.join(logline(log, 'extract_result')) and 'big.bin' in out, log)

# ---- 2. test_only ----
for arc in ['ok.rar', 'ok.7z', 'ok.zip', 'volok.part1.rar']:
    reset()
    put(*[f for f in os.listdir(FX) if f.startswith('volok.')]) if arc.startswith('volok') else put(arc)
    before = sorted(os.listdir(HB))
    rc, out, log = run({'filename': arc, 'test_only': 1})
    tr = logline(log, 'test_result')
    check(f'test_only ok {arc}', rc == 0 and tr and 'error=none' in tr[0] and sorted(os.listdir(HB)) == before
          and 'result=test_ok' in log and 'test OK' in out and not logline(log, 'extract_result'), out + log)
for arc, err in [('corrupt.rar', 'ERAR_BAD_DATA'), ('corrupt.7z', 'ERAR_BAD_DATA'), ('corrupt.zip', 'ERAR_BAD_DATA'), ('pw.rar', 'ERAR_MISSING_PASSWORD')]:
    reset(); put(arc)
    rc, out, log = run({'filename': arc, 'test_only': 1})
    check(f'test_only fail {arc}', rc != 0 and f'error={err}' in ''.join(logline(log, 'test_result'))
          and os.listdir(HB) == [] and 'test FAILED' in out, out + log)
# test_only tests all queued archives
reset(); put('ok.rar', 'corrupt.7z', 'ok.zip')
rc, out, log = run({'filename': ['ok.rar', 'corrupt.7z', 'ok.zip'], 'test_only': 1})
check('test_only whole queue', len(logline(log, 'test_result')) == 3 and 'tested=3 failed=1' in log and rc == 3, out + log)

# ---- 3. free space ----
reset(); put('ok.7z')
rc, out, log = run({'filename': 'ok.7z'}, {'PS5_TEST_FREE_BYTES': '1000000'})
check('space insufficient (resume=1 keeps staging)', rc == 5 and 'space_check' in log and 'result=insufficient' in log and 'error=NO_SPACE' in log
      and 'need' in out and 'free' in out and stage_exists() and 'reason=resumable' in log and not installed(), out + log)
reset(); put('ok.7z')
rc, out, log = run({'filename': 'ok.7z', 'resume': 0}, {'PS5_TEST_FREE_BYTES': '1000000'})
check('space insufficient (resume=0: v2 cleanup)', rc == 5 and 'error=NO_SPACE' in log and not stage_exists()
      and not os.path.exists(os.path.join(HB, '.unrar-resume.state')) and not installed(), out + log)
reset(); put('ok.7z')
rc, out, log = run({'filename': 'ok.7z', 'space_check': 0}, {'PS5_TEST_FREE_BYTES': '1000000'})
check('space_check=0 disables', rc == 0 and installed() and not logline(log, 'space_check'), out + log)

# ---- 4. cleanup on failure, keep archive + installed app ----
reset(); put('corrupt.7z')
arc_hash = hashlib.sha256(open(os.path.join(ARC, 'corrupt.7z'), 'rb').read()).hexdigest()
os.makedirs(os.path.join(HB, 'PPSA11111-app', 'sce_sys'))
open(os.path.join(HB, 'PPSA11111-app', 'sce_sys', 'param.json'), 'w').write('{"titleId":"PPSA11111"}')
rc, out, log = run({'filename': 'corrupt.7z', 'delete_after': 1})
check('cleanup removes staging', not stage_exists() and 'cleanup stage_path=' in log and 'result=ok' in ''.join(logline(log, 'cleanup')), log)
check('archive untouched on failure', os.path.exists(os.path.join(ARC, 'corrupt.7z')) and
      hashlib.sha256(open(os.path.join(ARC, 'corrupt.7z'), 'rb').read()).hexdigest() == arc_hash, log)
check('other installed app untouched', os.path.exists(os.path.join(HB, 'PPSA11111-app', 'sce_sys', 'param.json')), log)
reset(); put('corrupt.7z')
rc, out, log = run({'filename': 'corrupt.7z', 'cleanup_on_error': 0})
check('cleanup_on_error=0 keeps staging', stage_exists() and 'result=kept' in log, log)
# already installed same TitleID is left untouched when a different-named archive extracts it
reset(); put('ok.zip')
os.makedirs(os.path.join(HB, 'PPSA99999-app', 'sce_sys'))
open(os.path.join(HB, 'PPSA99999-app', 'marker'), 'w').write('keep')
rc, out, log = run({'filename': 'ok.zip'})
check('existing install untouched (skip)', open(os.path.join(HB, 'PPSA99999-app', 'marker')).read() == 'keep'
      and 'result=skipped' in log and not stage_exists(), out + log)

# ---- 5. ZIP auto-scan ----
reset(); put('notapp.zip', 'ok.zip')
rc, out, log = run({})
check('zip auto-scan skips non-app zip and installs app zip', rc == 0 and installed()
      and 'zip_without_sce_sys_param_json' in log and 'notapp.zip' in log, out + log)
reset(); put('ok.zip')
rc, out, log = run({'delete_after': 1})
check('zip delete_after removes zip', installed() and not os.path.exists(os.path.join(ARC, 'ok.zip')), log)

# ---- 6. summary ----
reset(); put('ok.rar')
rc, out, log = run({'filename': 'ok.rar'})
s = logline(log, 'summary')
check('summary fields', s and all(k in s[0] for k in ['archive=', 'result=installed', 'elapsed_ms=', 'elapsed=', 'unpacked_bytes=', 'unpacked="2.19 MiB"', 'final_path=' + os.path.join(HB, 'PPSA99999-app')]), log)
check('summary notification', re.search(r'Archive done: ok\.rar installed \| [0-9.]+s \| 2\.19 MiB \| .*PPSA99999-app', out) is not None, out)

# ---- backward compatibility ----
reset(); put('ok.rar')
rc, out, log = run({'rar_password': '', 'rar_location': ARC, 'filename': 'ok.rar'})
check('legacy keys still work', rc == 0 and installed(), log)
reset(); put('ok.rar')
os.makedirs(os.path.join(HB, 'PPSA99999-app'))
rc, out, log = run({})
check('auto mode no new archives', 'no_new_archives' in log or 'result=skipped' in log, out + log)
# default config generation contains new keys
reset()
os.remove(os.path.join(DATA, 'config.ini')) if os.path.exists(os.path.join(DATA, 'config.ini')) else None
p = subprocess.run([BIN], capture_output=True, text=True)
cfgtxt = open(os.path.join(DATA, 'config.ini')).read()
check('default config has new keys', 'test_only=0' in cfgtxt and 'space_check=1' in cfgtxt and 'cleanup_on_error=1' in cfgtxt
      and 'resume=1' in cfgtxt and 'resume_verify=0' in cfgtxt and 'web_port=8080' in cfgtxt and 'web_linger=60' in cfgtxt, cfgtxt)

exec(open(os.path.join(HERE, 'tests_v3.py')).read())

passed = sum(1 for _, ok in results if ok)
print(f'\n{passed}/{len(results)} passed')
sys.exit(0 if passed == len(results) else 1)
