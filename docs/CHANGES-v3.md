# unrar-ps5 v3 (based on v2 / bizkut PR #6 b6f570f, pacbrew ps5-payload-sdk v0.41.1)

Build:  make PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk clean all
        (0 warnings in new/changed code; the 18 remaining warnings are upstream UnRAR, same as v2)

## New config keys (all optional, backward compatible)
resume=1          continue an interrupted extraction (0 = v2 behaviour)
resume_verify=0   1 = also CRC32-check already finished files on resume
web_port=8080     browser progress page port, 0 = off
web_linger=60     seconds the page stays up after the queue (0-3600)

## A) Resume
- State file <extract_location>/.unrar-resume.state (archive path, identity = type + size/mtime of every
  volume, one line per finished file: size, CRC32, name). Files are journaled only after engine CRC OK + fsync.
- Next run: same archive + unchanged volumes -> done files verified (size / CRC32) and skipped; the
  partial file is re-extracted. Changed/other archive -> state discarded.
- RAR: hook in extract.cpp (non-solid: skipped; solid: decoded to memory, not written).
  7z: only remaining indices are extracted (solid blocks with done items are still decoded from block start).
  ZIP: done entries skipped.
- Resumable failures keep staging + state even with cleanup_on_error=1; non-resumable ones follow cleanup_on_error.
- Interrupted archive moved to the front of the queue.
- Changed files: src/extract.cpp, src/rdwrfn.cpp, src/ps5_payload.cpp, src/ps5_7z.cpp, src/ps5_zip.cpp, src/ps5_common.hpp

## B) Browser progress page
- src/ps5_web.cpp/.hpp (new): HTTP server thread on 0.0.0.0:web_port, GET/HEAD only.
  /  (HTML, JS polling 1 s, noscript refresh 3 s), /status.json, /log (last 200 lines).
- Per-client detached threads (max 8, else 503), 3 s socket timeouts, SIGPIPE ignored, Connection: close.
- URL from route lookup (UDP connect + getsockname, no packet sent); logged + notified.
- Lingers web_linger s after the queue (lock file released first), then joins and exits.
- Imports: socket/bind/listen/accept/poll/setsockopt/getsockname/connect/recv/send/shutdown/__inet_ntop
  from libkernel_web; all 167 imports resolve against the SDK stubs (imports_check.txt).

## Tests
host_test_results.txt: 100/100 (59 v2 checks, one adjusted + one added for the new NO_SPACE policy, 40 new)
host_test_results_asan.txt: 100/100 under ASan/UBSan
Tested on a real PS5 (firmware 13.40) as part of the v3.1 release.
