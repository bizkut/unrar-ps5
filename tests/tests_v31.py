# v3.1 regression tests (one or more per bug fixed in the v3 review).
# Executed from run_tests.py after tests_v3.py (shares its helpers).
USB = os.path.join(RUN, 'usb')

def putfx(*names):
    for n in names:
        shutil.copy(os.path.join(FX, n), os.path.join(ARC, n))

def putglob(prefix):
    for n in os.listdir(FX):
        if n.startswith(prefix):
            shutil.copy(os.path.join(FX, n), os.path.join(ARC, n))

def run_raw(cfg_text, env_extra=None, args=(), cfg_path=None):
    path = cfg_path or os.path.join(DATA, 'config.ini')
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, 'wb').write(cfg_text)
    env = dict(os.environ)
    if env_extra: env.update(env_extra)
    p = subprocess.run([BIN, *args], capture_output=True, env=env, timeout=300)
    log = open(os.path.join(DATA, 'unrar.log'), 'rb').read().decode('utf-8', 'replace') if os.path.exists(os.path.join(DATA, 'unrar.log')) else ''
    return p.returncode, p.stdout.decode('utf-8', 'replace'), log

def installed_id(tid):
    return os.path.exists(os.path.join(HB, tid + '-app', 'sce_sys', 'param.json'))

# ---- R1 config: USB config with only new keys, BOM, CRLF, case, inline comments ----
reset(); putfx('ok.rar')
os.makedirs(os.path.join(USB, 'unrar'))
open(os.path.join(DATA, 'config.ini'), 'w').write(f'archive_location={ARC}\nextract_location={HB}\nfilename=ok.rar\nweb_port=0\n')
open(os.path.join(USB, 'unrar', 'config.ini'), 'w').write('test_only=1\n')
p = subprocess.run([BIN], capture_output=True, text=True, env=dict(os.environ, PS5_TEST_USB_ROOT=USB), timeout=120)
log = open(os.path.join(DATA, 'unrar.log')).read()
check('config: USB config with only test_only=1 is selected', os.path.join(USB, 'unrar', 'config.ini') in log and not installed(), log)
for k in ['resume=0', 'web_port=0', 'space_check=0', 'cleanup_on_error=1', 'resume_verify=1', 'web_linger=0']:
    reset()
    os.makedirs(os.path.join(USB, 'unrar'))
    open(os.path.join(USB, 'unrar', 'config.ini'), 'w').write(k + '\n')
    p = subprocess.run([BIN], capture_output=True, text=True, env=dict(os.environ, PS5_TEST_USB_ROOT=USB), timeout=120)
    log = open(os.path.join(DATA, 'unrar.log')).read() if os.path.exists(os.path.join(DATA, 'unrar.log')) else ''
    check(f'config: USB config with only {k} is selected', os.path.join(USB, 'unrar', 'config.ini') in log, log)

reset(); putfx('ok.rar')
cfg = ('\ufeffFILENAME = ok.rar\r\n' + f'Archive_Location = {ARC}\r\n' + f'extract_location={HB}\r\n'
       + 'web_port=0 ; no page\r\n' + '  Test_Only = 1   # verify only\r\n').encode('utf-8')
rc, out, log = run_raw(cfg)
check('config: BOM + CRLF + mixed-case keys + inline comments', rc == 0 and 'result=test_ok' in log and 'test_only=1' in log
      and 'web result=disabled' in log, log)
reset(); putfx('pw.rar')
rc, out, log = run_raw(f'archive_location={ARC}\nextract_location={HB}\nfilename=pw.rar\nweb_port=0\narchive_password=secret\n'.encode())
check('config: password value kept verbatim', rc == 0 and installed(), log)
reset(); putfx('ok.rar')
rc, out, log = run_raw(f'\ufeffarchive_location={ARC}\nextract_location={HB}\nfilename=ok.rar\nweb_port=0\ndelete_after=TRUE\n'.encode('utf-8'))
check('config: BOM on first key, delete_after=TRUE', rc == 0 and installed() and not os.path.exists(os.path.join(ARC, 'ok.rar')), log)

# ---- R2 non-ASCII passwords (C locale like the PS5 libc) ----
for arc in ['u.rar', 'u.7z', 'uh.7z']:
    reset(); putfx(arc)
    rc, out, log = run_raw(f'archive_location={ARC}\nextract_location={HB}\nfilename={arc}\nweb_port=0\narchive_password=čž1\n'.encode('utf-8'),
                           {'LC_ALL': 'C', 'LANG': 'C'})
    h = hashlib.sha256(open(os.path.join(HB, 'PPSA99999-app/data/big.bin'), 'rb').read()).hexdigest() if installed() else ''
    check(f'non-ASCII password {arc}', rc == 0 and h == src_hash, log)

# ---- R3 non-ASCII file names in RAR (C locale) ----
reset(); putfx('n.rar')
rc, out, log = run_raw(f'archive_location={ARC}\nextract_location={HB}\nfilename=n.rar\nweb_port=0\n'.encode(), {'LC_ALL': 'C', 'LANG': 'C'})
p = os.path.join(HB, 'PPSA77777-app', 'dätä', 'čćž šđ.txt')
check('RAR non-ASCII file names under C locale', rc == 0 and os.path.exists(p) and open(p, encoding='utf-8').read() == 'čćžšđ\n', log)

# ---- R4 7z unsafe (absolute) path -> ERAR_BAD_ARCHIVE, not resumable ----
reset(); putfx('evil.7z')
rc, out, log = run({'filename': 'evil.7z'})
check('7z absolute member path -> ERAR_BAD_ARCHIVE, staging+state removed', 'error=ERAR_BAD_ARCHIVE' in ''.join(logline(log, 'extract_result'))
      and not stage_exists() and not os.path.exists(STATE) and 'reason=resumable' not in log, log)

# ---- R5 duplicate member names: resume must not keep an older copy ----
reset(); putfx('dup.zip')
os.makedirs(os.path.join(STAGE, 'PPSA66666'))
open(os.path.join(STAGE, 'PPSA66666', 'dup.bin'), 'wb').write(b'A' * 1000)
st = os.stat(os.path.join(ARC, 'dup.zip'))
open(STATE, 'w').write('UNRAR_PS5_RESUME 1\narchive=' + os.path.join(ARC, 'dup.zip') +
                       f'\nidentity=zip|dup.zip:{st.st_size}:{int(st.st_mtime)}\nF\t1000\t-\tPPSA66666/dup.bin\n')
rc, out, log = run({'filename': 'dup.zip'})
p = os.path.join(HB, 'PPSA66666-app', 'dup.bin')
check('resume: duplicate member name re-extracted, last copy wins', rc == 0 and os.path.exists(p)
      and open(p, 'rb').read() == b'B' * 1000 and 'duplicate_names=1' in log, log)

# ---- R6 space check: sizes that wrap 2^64 must not pass ----
reset(); putfx('huge.zip')
rc, out, log = run({'filename': 'huge.zip'})
check('space check: wrapped unpacked size -> insufficient', 'result=insufficient' in log and 'error=NO_SPACE' in log
      and not installed_id('PPSA44444'), log)

# ---- R7 resume accepted after the archive moved to another mount point ----
reset(); shutil.copy2(os.path.join(FX, 'rn.rar'), os.path.join(ARC, 'rn.rar'))
run_and_kill({'filename': 'rn.rar'})
ARC2 = os.path.join(RUN, 'usb1')
os.makedirs(ARC2); shutil.move(os.path.join(ARC, 'rn.rar'), os.path.join(ARC2, 'rn.rar'))
rc, out, log = run({'filename': 'rn.rar', 'archive_location': ARC2})
check('resume: same archive at a new path (USB remount) resumes', rc == 0 and app2_ok() and 'state=found' in log, log)

# ---- R8 interrupted archive whose app is installed meanwhile: staging discarded ----
reset(); shutil.copy(os.path.join(FX, 'rs.rar'), os.path.join(ARC, 'PPSA88888.rar'))
run_and_kill({'filename': 'PPSA88888.rar'})
os.makedirs(os.path.join(HB, 'PPSA88888-app', 'sce_sys'))
open(os.path.join(HB, 'PPSA88888-app', 'sce_sys', 'param.json'), 'w').write('{"titleId":"PPSA88888"}')
rc, out, log = run({'filename': 'PPSA88888.rar'})
check('resume: app installed meanwhile -> stale state and staging removed', rc == 0 and 'reason=already_installed' in log
      and not stage_exists() and not os.path.exists(STATE), log)

# ---- coverage: resume of multi-volume archives (split files across volumes) ----
for first, prefix, label in [('rvs.part01.rar', 'rvs.', 'RAR5 solid volumes'), ('rvn.part01.rar', 'rvn.', 'RAR5 volumes'),
                             ('v7.7z.001', 'v7.', '7z volumes')]:
    reset(); putglob(prefix)
    alive = run_and_kill({'filename': first})
    rc, out, log = run({'filename': first})
    check(f'resume {label}: kill + resume installs identical files', alive and rc == 0 and app2_ok() and 'state=found' in log, log)

# ---- coverage: ZIP slip variants and ZIP64 ----
for z in ['abs.zip', 'drive.zip', 'back.zip', 'mid.zip']:
    reset(); putfx(z)
    rc, out, log = run({'filename': z})
    check(f'zip-slip {z} rejected (ERAR_BAD_ARCHIVE), nothing outside staging', 'error=ERAR_BAD_ARCHIVE' in log and not installed()
          and not os.path.exists('/tmp/evil_abs.txt') and not os.path.exists(os.path.join(RUN, 'evil.txt'))
          and not os.path.exists(os.path.join(HB, 'evil.txt')), log)
reset(); putfx('z64.zip')
rc, out, log = run({'filename': 'z64.zip'})
check('ZIP64 records', rc == 0 and installed() and hashlib.sha256(open(os.path.join(HB, 'PPSA99999-app/data/big.bin'), 'rb').read()).hexdigest() == src_hash, log)
if os.environ.get('SKIP_BIG') != '1':
    reset(); putfx('big.zip')
    write_cfg({'filename': 'big.zip'})
    pr = subprocess.Popen([BIN], env=dict(os.environ, PS5_TEST_THROTTLE_MS='300'), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t = time.time()
    while time.time() - t < 300 and pr.poll() is None:
        if any(e[3].endswith('big.bin') for e in journal_entries()): break
        time.sleep(0.05)
    pr.send_signal(signal.SIGKILL); pr.wait()
    ent = [e for e in journal_entries() if e[3].endswith('big.bin')]
    rc, out, log = run({'filename': 'big.zip'})
    m = re.search(r'state=found.*?skipped_bytes=(\d+)', log)
    bigp = os.path.join(HB, 'PPSA55555-app', 'big.bin')
    check('>4 GiB entry: journal size, resume skips it, install complete', ent and int(ent[0][1]) == 4 * 1024**3 + 300 * 1024**2
          and rc == 0 and m and int(m.group(1)) >= 4 * 1024**3 and os.path.getsize(bigp) == 4 * 1024**3 + 300 * 1024**2, log)
    shutil.rmtree(RUN, ignore_errors=True)

# ---- W1 web: slowloris clients must not occupy the page ----
reset(); shutil.copy(os.path.join(FX, 'rn.rar'), os.path.join(ARC, 'rn.rar'))
port = free_port()
write_cfg({'filename': 'rn.rar', 'web_port': port, 'web_linger': 2})
pr = subprocess.Popen([BIN], env=dict(os.environ, PS5_TEST_THROTTLE_MS='150'), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
t = time.time()
while time.time() - t < 10 and http(port, '/status.json')[0] != 200: time.sleep(0.1)
slow = []
for i in range(8):
    s_ = socket.create_connection(('127.0.0.1', port)); s_.send(b'G'); slow.append(s_)
stop_trickle = [False]
def trickle():
    while not stop_trickle[0]:
        for s_ in slow:
            try: s_.send(b'E')
            except Exception: pass
        time.sleep(1.0)
tt = threading.Thread(target=trickle); tt.start()
time.sleep(7)
code, _, _ = http(port, '/status.json')
closed = 0
for s_ in slow:
    s_.settimeout(0.5)
    try:
        d = s_.recv(100)
        if d == b'' or d.startswith(b'HTTP/1.1 408'): closed += 1
    except (ConnectionResetError, BrokenPipeError): closed += 1
    except Exception: pass
check('web: slowloris clients are cut off after the request deadline', code == 200 and closed == 8, f'code={code} closed={closed}')
# ---- W1b shutdown: a client still connected at exit does not delay/crash the exit ----
hang = socket.create_connection(('127.0.0.1', port))
hang.send(b'GET /log HTTP/1.1\r\n')  # incomplete request, keeps a client thread busy
t0 = None
try:
    out, _ = pr.communicate(timeout=60); exited = True
except subprocess.TimeoutExpired:
    pr.kill(); out, _ = pr.communicate(); exited = False
stop_trickle[0] = True; tt.join()
log = open(os.path.join(DATA, 'unrar.log')).read()
check('web: exits cleanly with clients still connected', exited and pr.returncode == 0 and 'web result=stopped' in log, out + log)
for s_ in slow + [hang]:
    s_.close()

# ---- W2 web: JSON stays valid for quotes, backslashes, control chars, invalid UTF-8 ----
reset()
weird = os.path.join(ARC.encode(), b'PPSA99999 we"ird\\\x01\xff.zip')
shutil.copy(os.path.join(FX, 'ok.zip'), weird)
port = free_port()
open(os.path.join(DATA, 'config.ini'), 'wb').write(b'archive_location=' + ARC.encode() + b'\nextract_location=' + HB.encode()
    + b'\nfilename=' + weird + b'\nweb_port=' + str(port).encode() + b'\nweb_linger=3\n')
pr = subprocess.Popen([BIN], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
ok_json = False; body_raw = b''
t = time.time()
while time.time() - t < 20:
    try:
        with urllib.request.urlopen(f'http://127.0.0.1:{port}/status.json', timeout=3) as r:
            body_raw = r.read()
        j = json.loads(body_raw.decode('utf-8'))  # strict UTF-8 + strict JSON
        if j['state'] == 'finished':
            ok_json = 'we"ird\\\x01\ufffd.zip' in j['archive'] and j['results'][0]['archive'] == j['archive']; break
    except Exception as e:
        body_raw = repr(e).encode()
    time.sleep(0.2)
pr.wait(timeout=30)
check('web: /status.json valid JSON for weird file names', ok_json, body_raw[:400].decode('utf-8', 'replace'))

# ---- W3 web: oversized request line and bad requests ----
reset(); putfx('ok.zip')
port = free_port()
write_cfg({'filename': 'ok.zip', 'web_port': port, 'web_linger': 12})
pr = subprocess.Popen([BIN], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
t = time.time()
while time.time() - t < 10 and http(port, '/status.json')[0] != 200: time.sleep(0.1)
def raw(req):
    s_ = socket.create_connection(('127.0.0.1', port)); s_.settimeout(8)
    try:
        s_.sendall(req); d = b''
        while True:
            c = s_.recv(65536)
            if not c: break
            d += c
        return d
    except Exception as e:
        return repr(e).encode()
    finally:
        s_.close()
r1 = raw(b'GET /' + b'A' * 5000 + b' HTTP/1.1\r\n\r\n')
r2 = raw(b'\x00\x01\x02 garbage\r\n\r\n')
r3 = raw(b'GET\r\n\r\n')
r4 = raw(b'GET /status.json?x=1 HTTP/1.0\r\n\r\n')
r5 = raw(b'GET /../../etc/passwd HTTP/1.1\r\n\r\n')
r6 = raw(b'DELETE /status.json HTTP/1.1\r\n\r\n')
check('web: oversized request line -> 414', r1.startswith(b'HTTP/1.1 414'), r1[:80].decode('latin-1'))
check('web: garbage / truncated requests -> 4xx, no crash', r2[:10] in (b'HTTP/1.1 4', ) or r2.startswith(b'HTTP/1.1 4'), r2[:80].decode('latin-1'))
check('web: request without path -> 400', r3.startswith(b'HTTP/1.1 400'), r3[:80].decode('latin-1'))
check('web: query string ignored, traversal path -> 404, DELETE -> 405', r4.startswith(b'HTTP/1.1 200') and r5.startswith(b'HTTP/1.1 404')
      and r6.startswith(b'HTTP/1.1 405'), (r4[:40] + r5[:40] + r6[:40]).decode('latin-1'))
pr.wait(timeout=30)
check('web: server still exits normally after bad requests', pr.returncode == 0, str(pr.returncode))
