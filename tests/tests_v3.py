# v3 tests: resume after a simulated kill, and the web status page.
# Executed from run_tests.py (shares its helpers).
APP2 = os.path.join(FX, 'app2', 'PPSA88888')
STATE = os.path.join(HB, '.unrar-resume.state')
STAGE = os.path.join(HB, '.unrar-staging')

def tree_hashes(root):
    out = {}
    for d, _, files in os.walk(root):
        for f in files:
            p = os.path.join(d, f)
            out[os.path.relpath(p, root)] = hashlib.sha256(open(p, 'rb').read()).hexdigest()
    return out

APP2_HASHES = tree_hashes(APP2)

def installed2():
    return os.path.exists(os.path.join(HB, 'PPSA88888-app', 'sce_sys', 'param.json'))

def app2_ok():
    return installed2() and tree_hashes(os.path.join(HB, 'PPSA88888-app')) == APP2_HASHES

def write_cfg(cfg):
    base = {'archive_location': ARC, 'extract_location': HB, 'web_port': 0}
    base.update(cfg)
    with open(os.path.join(DATA, 'config.ini'), 'w') as f:
        for k, v in base.items():
            if isinstance(v, list):
                for x in v: f.write(f'{k}={x}\n')
            else:
                f.write(f'{k}={v}\n')

def journal_entries():
    if not os.path.exists(STATE): return []
    return [l.split('\t') for l in open(STATE).read().split('\n') if l.startswith('F\t')]

def run_and_kill(cfg, min_entries=5, throttle='100'):
    write_cfg(cfg)
    env = dict(os.environ, PS5_TEST_THROTTLE_MS=throttle)
    p = subprocess.Popen([BIN], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t = time.time()
    while time.time() - t < 60 and p.poll() is None:
        if len(journal_entries()) >= min_entries: break
        time.sleep(0.02)
    alive = p.poll() is None
    p.send_signal(signal.SIGKILL); p.wait()
    return alive

def stat_sig(rel):
    st = os.stat(os.path.join(STAGE, rel))
    return (st.st_ino, st.st_mtime_ns, st.st_size)

# ---- 7. resume after SIGKILL mid-archive ----
for arc, label in [('rs.rar', 'RAR5 solid'), ('rn.rar', 'RAR5 non-solid'), ('s.7z', '7z solid'),
                   ('n.7z', '7z non-solid'), ('r.zip', 'ZIP')]:
    reset(); shutil.copy(os.path.join(FX, arc), os.path.join(ARC, arc))
    alive = run_and_kill({'filename': arc})
    entries = journal_entries()
    check(f'resume {label}: killed mid-archive, staging+state kept', alive and len(entries) >= 5 and len(entries) < 42
          and os.path.isdir(STAGE) and not installed2(), f'alive={alive} entries={len(entries)}')
    rc, out, log = run({'filename': arc})
    r = [l for l in logline(log, 'resume') if 'state=found' in l]
    m = re.search(r'skipped_files=(\d+) skipped_bytes=(\d+)', r[0]) if r else None
    check(f'resume {label}: resumed and skipped done files', rc == 0 and m and int(m.group(1)) >= 5
          and int(m.group(2)) > 0 and 'Resume:' in out, out + log)
    check(f'resume {label}: installed, all hashes match, state removed', app2_ok() and not os.path.exists(STATE)
          and not os.path.isdir(STAGE) and 'action=completed' in log, log)

# skipped files really are not rewritten (inode+mtime preserved before install move)
reset(); shutil.copy(os.path.join(FX, 'rn.rar'), os.path.join(ARC, 'rn.rar'))
run_and_kill({'filename': 'rn.rar'})
first = journal_entries()[0][3]
sig = stat_sig(first)
time.sleep(0.05)
# second run killed again right after it resumed (no throttle-free finish), to inspect staging
alive = run_and_kill({'filename': 'rn.rar'}, min_entries=len(journal_entries()) + 3)
check('resume: journaled file not rewritten on resume', os.path.exists(os.path.join(STAGE, first)) and stat_sig(first) == sig,
      f'{sig} vs {stat_sig(first) if os.path.exists(os.path.join(STAGE, first)) else None}')
rc, out, log = run({'filename': 'rn.rar'})
check('resume: second interruption also resumes', rc == 0 and app2_ok() and 'state=found' in log, log)

# archive changed -> stale state discarded
reset(); shutil.copy(os.path.join(FX, 's.7z'), os.path.join(ARC, 's.7z'))
run_and_kill({'filename': 's.7z'})
os.utime(os.path.join(ARC, 's.7z'), (time.time() + 100, time.time() + 100))
rc, out, log = run({'filename': 's.7z'})
check('resume: changed archive -> state=stale reason=archive_changed, fresh extract',
      rc == 0 and app2_ok() and 'state=stale reason=archive_changed' in log and 'action=discard' in log
      and 'state=found' not in log, log)

# different archive -> stale state discarded
reset(); shutil.copy(os.path.join(FX, 'rs.rar'), os.path.join(ARC, 'rs.rar')); put('ok.rar')
run_and_kill({'filename': 'rs.rar'})
rc, out, log = run({'filename': 'ok.rar'})
check('resume: other archive -> state=stale reason=different_archive', rc == 0 and installed()
      and 'reason=different_archive' in log, log)

# resume=0 ignores the state
reset(); shutil.copy(os.path.join(FX, 'r.zip'), os.path.join(ARC, 'r.zip'))
run_and_kill({'filename': 'r.zip'})
rc, out, log = run({'filename': 'r.zip', 'resume': 0})
check('resume=0: no resume, fresh extract, state removed', rc == 0 and app2_ok() and 'state=found' not in log
      and not os.path.exists(STATE), log)

# damaged journaled file is rejected and re-extracted (size check)
reset(); shutil.copy(os.path.join(FX, 'rn.rar'), os.path.join(ARC, 'rn.rar'))
run_and_kill({'filename': 'rn.rar'})
victim = journal_entries()[1][3]
with open(os.path.join(STAGE, victim), 'r+b') as f: f.truncate(1000)
rc, out, log = run({'filename': 'rn.rar'})
check('resume: truncated done file rejected and re-extracted', rc == 0 and app2_ok() and 'rejected_files=1' in log, log)

# resume_verify=1: CRC mismatch with same size is caught
reset(); shutil.copy(os.path.join(FX, 'n.7z'), os.path.join(ARC, 'n.7z'))
run_and_kill({'filename': 'n.7z'})
victim = journal_entries()[1][3]
with open(os.path.join(STAGE, victim), 'r+b') as f: f.seek(10); f.write(b'XXXX')
rc, out, log = run({'filename': 'n.7z', 'resume_verify': 1})
check('resume_verify=1: corrupted done file (same size) rejected', rc == 0 and app2_ok() and 'rejected_files=1' in log
      and 'verify=crc32' in log, log)

# torn last journal line is ignored
reset(); shutil.copy(os.path.join(FX, 'r.zip'), os.path.join(ARC, 'r.zip'))
run_and_kill({'filename': 'r.zip'})
open(STATE, 'a').write('F\t204800\tdeadbeef\tPPSA88888/da')
rc, out, log = run({'filename': 'r.zip'})
check('resume: torn last journal line ignored', rc == 0 and app2_ok() and 'state=found' in log, log)

# all files done before the kill -> engine skipped
reset(); shutil.copy(os.path.join(FX, 'n.7z'), os.path.join(ARC, 'n.7z'))
write_cfg({'filename': 'n.7z'})
# simulate: full extract into staging + complete journal by killing right before normalize is not
# possible; instead build the state by hand from a complete extraction
os.makedirs(STAGE)
subprocess.run([os.path.join(HERE, '..', 'tools', '7zz'), 'x', '-y', '-o' + STAGE, os.path.join(ARC, 'n.7z')], capture_output=True)
st = os.stat(os.path.join(ARC, 'n.7z'))
lines = ['UNRAR_PS5_RESUME 1', 'archive=' + os.path.join(ARC, 'n.7z'), f'identity=7z|n.7z:{st.st_size}:{int(st.st_mtime)}']
for d, _, files in os.walk(STAGE):
    for f in files:
        p = os.path.join(d, f); rel = os.path.relpath(p, STAGE)
        lines.append(f'F\t{os.path.getsize(p)}\t-\t{rel}')
open(STATE, 'w').write('\n'.join(lines) + '\n')
rc, out, log = run({'filename': 'n.7z'})
check('resume: all files already done -> action=all_files_done', rc == 0 and app2_ok() and 'action=all_files_done' in log, log)

# non-resumable error with resume=1 + cleanup_on_error=1 still cleans up (v2 behaviour)
reset(); put('corrupt.7z')
rc, out, log = run({'filename': 'corrupt.7z'})
check('resume: non-resumable error (BAD_DATA) removes staging and state', rc != 0 and not stage_exists()
      and not os.path.exists(STATE), log)

# queue priority: the interrupted archive is processed first
reset(); shutil.copy(os.path.join(FX, 'rs.rar'), os.path.join(ARC, 'rs.rar')); put('ok.rar')
run_and_kill({'filename': 'rs.rar'})
rc, out, log = run({'filename': ['ok.rar', 'rs.rar']})
check('resume: interrupted archive moved to the front of the queue', rc == 0 and app2_ok() and installed()
      and 'resume queue_priority archive=' in log and 'state=found' in log, log)

# test_only never touches staging/state
reset(); shutil.copy(os.path.join(FX, 'rs.rar'), os.path.join(ARC, 'rs.rar'))
run_and_kill({'filename': 'rs.rar'})
before = open(STATE).read()
rc, out, log = run({'filename': 'rs.rar', 'test_only': 1})
check('test_only leaves resume state alone', rc == 0 and open(STATE).read() == before and os.path.isdir(STAGE), log)

# ---- 8. web status page ----
def free_port():
    s = socket.socket(); s.bind(('127.0.0.1', 0)); p = s.getsockname()[1]; s.close(); return p

def http(port, path, method='GET'):
    req = urllib.request.Request(f'http://127.0.0.1:{port}{path}', method=method)
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, r.headers, r.read().decode('utf-8', 'replace')
    except urllib.error.HTTPError as e:
        return e.code, e.headers, e.read().decode('utf-8', 'replace')
    except Exception as e:
        return None, None, str(e)

reset(); shutil.copy(os.path.join(FX, 'rn.rar'), os.path.join(ARC, 'rn.rar'))
port = free_port()
write_cfg({'filename': 'rn.rar', 'web_port': port, 'web_linger': 3})
env = dict(os.environ, PS5_TEST_THROTTLE_MS='60')
p = subprocess.Popen([BIN], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
mid = None
t = time.time()
while time.time() - t < 30:
    code, hdr, body = http(port, '/status.json')
    if code == 200:
        j = json.loads(body)
        if j['state'] == 'running' and j['phase'] == 'extracting' and 0 < j['bytes_done'] < (j['bytes_total'] or 0):
            mid = j; break
    time.sleep(0.1)
check('web: /status.json answers during extraction', mid is not None and mid['archive'].endswith('rn.rar')
      and mid['mode'] == 'extract' and mid['queue_index'] == 1 and mid['queue_total'] == 1 and mid['archive_type'] == 'rar'
      and isinstance(mid['current_file'], str) and 'speed_bps' in mid and 'eta_s' in mid and 0 <= mid['percent'] <= 100,
      json.dumps(mid))
code, hdr, body = http(port, '/')
check('web: / serves the HTML page', code == 200 and 'unrar-ps5 status' in body and '/status.json' in body
      and hdr.get('Content-Type', '').startswith('text/html'), str(code))
code, hdr, body = http(port, '/log')
check('web: /log returns recent log lines', code == 200 and 'start archive=' in body and hdr.get('Content-Type', '').startswith('text/plain'), body[:300])
code, _, _ = http(port, '/nope')
check('web: unknown path -> 404', code == 404, str(code))
code, _, _ = http(port, '/status.json', 'POST')
check('web: POST -> 405 (read-only)', code == 405, str(code))
# a few concurrent clients, plus one idle client that never sends anything
idle = socket.create_connection(('127.0.0.1', port))
res = []
def worker():
    c, _, b = http(port, '/status.json'); res.append(c == 200 and b.startswith('{'))
ths = [threading.Thread(target=worker) for _ in range(6)]
[x.start() for x in ths]; [x.join() for x in ths]
check('web: 6 concurrent clients + 1 idle client served', len(res) == 6 and all(res), str(res))
# speed/ETA become available
time.sleep(2.5)
code, _, body = http(port, '/status.json')
j = json.loads(body) if code == 200 else {}
check('web: speed and ETA reported', j.get('speed_bps', 0) > 0 and (j.get('eta_s') is not None or j.get('state') == 'finished'), body)
idle.close()
# wait for the end of the queue: page lingers, reports finished, then exits
fin = None
t = time.time()
while time.time() - t < 60 and p.poll() is None:
    code, _, body = http(port, '/status.json')
    if code == 200 and json.loads(body)['state'] == 'finished':
        fin = json.loads(body); break
    time.sleep(0.2)
check('web: lingers after queue with state=finished and results', fin is not None and fin['final_code'] == 0
      and fin['results'] and fin['results'][0]['result'] == 'installed' and fin['percent'] == 100, json.dumps(fin))
try:
    out, _ = p.communicate(timeout=15)
    exited = True
except subprocess.TimeoutExpired:
    p.kill(); out, _ = p.communicate(); exited = False
log = open(os.path.join(DATA, 'unrar.log')).read()
check('web: process exits after web_linger, log lines present', exited and p.returncode == 0 and app2_ok()
      and re.search(r'^web result=listening bind=0\.0\.0\.0 port=%d url=http://[0-9.]+:%d/ ip_known=1$' % (port, port), log, re.M)
      and 'web linger_s=3' in log and 'web result=stopped' in log, out + log)
check('web: URL notified', re.search(r'\[NOTIFY\] UnRAR status page: http://[0-9.]+:%d/' % port, out) is not None, out)
code, _, _ = http(port, '/status.json')
check('web: server gone after exit', code is None, str(code))

# web_port=0 disables
reset(); put('ok.zip')
rc, out, log = run({'filename': 'ok.zip', 'web_port': 0})
check('web_port=0 disables the server', rc == 0 and 'web result=disabled' in log and 'status page' not in out, log)

# port busy -> extraction continues without the page
busy = socket.socket(); busy.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 0)
busy.bind(('0.0.0.0', 0)); busy.listen(1); bport = busy.getsockname()[1]
reset(); put('ok.zip')
rc, out, log = run({'filename': 'ok.zip', 'web_port': bport, 'web_linger': 0})
busy.close()
check('web: bind failure logged, extraction still succeeds', rc == 0 and installed() and 'web result=fail' in log, log)

exec(open(os.path.join(HERE, 'tests_v31.py')).read())
