# unrar-ps5 v3.1 - bug-fix release (review of v2/v3 changes)

No new features. Every fix has a regression test in `tests/tests_v31.py`.
Tested on a real PS5 (firmware 13.40): the hardware test of this build reported everything working. Host tests: 136 pass, also under ASan/UBSan/TSan.

## High
- **Web server use-after-free / hang on exit**: detached client threads could outlive `Ps5WebStop()` and static destruction; a client that never finished its request kept the payload from exiting cleanly. Now the status object is never destroyed, client sockets are tracked, shut down on stop, and the stop waits for all client threads (max 5 s).
- **Slowloris**: 8 clients trickling bytes kept all slots busy forever (3 s per-recv timeout was reset by every byte). Now there is an overall 5 s request deadline (408 / 414) and a 10 s response deadline.
- **Blocking accept on PS5 (FreeBSD)**: accepted sockets inherit `O_NONBLOCK` on FreeBSD; the listener is now non-blocking and accepted sockets are set blocking explicitly. The `503` path no longer blocks the accept loop and a failed `pthread_create` refuses the client instead of serving it on the accept thread.
- **Non-ASCII passwords** never worked for 7z (ASCII-only conversion) and failed for RAR in the PS5's C locale. Both now decode UTF-8.
- **Non-ASCII file names in RAR** failed with `ERAR_ECREATE` in the C locale. UnRAR's char/wide conversion uses UTF-8 under `PS5_PAYLOAD`.
- **Resume with duplicate member names** could keep an older copy instead of the last one. Duplicate names are never skipped (`duplicate_names=` in the resume line).

## Medium
- **USB/sidecar config ignored** when it had a UTF-8 BOM, upper-case keys or inline comments (e.g. a USB config with only `TEST_ONLY=1`, or with a BOM before `test_only=1`). One key table for all known keys (old and new) and one parser (BOM, CRLF, case-insensitive keys, `#`/`;`/`[` comment lines, inline comments for numeric/bool keys). `config_selected path=` is logged.
- **7z unsafe member path** was mapped to an unknown (resumable) error, so staging was kept and every retry failed the same way. Now `ERAR_BAD_ARCHIVE`.
- **Space check overflow**: summed sizes could wrap 2^64 and pass the check; RAR entries with unknown size made it fail falsely. Sums saturate, unknown sizes skip the check, `f_bavail > f_blocks` is clamped.
- **Resume state not found after USB remount** (path changed, same archive). Accepted when file name and full identity match.
- **Stale staging kept forever** when the title got installed meanwhile. Now discarded (`reason=already_installed`).
- **Invalid JSON** for file names with invalid UTF-8 bytes (and raw DEL). Now replaced by U+FFFD / escaped.

## Low
- 7z extraction `fsync`ed every file even with `resume=0` (slow); now only with resume. `close()` errors on 7z files were ignored; now a write error.
- A short/torn journal write could glue two journal lines; journaling now stops for that run (`resume journal_write_failed`). `fsync` failures are logged (`resume fsync_failed`) and the file is not journaled.
- State header rename is made durable (directory `fsync`).
- RAR journal records the on-disk size.
- `Resume.active` read from 7-Zip threads is now atomic.
- Console IP detection falls back to `getifaddrs` when there is no default route.

## Imports
New: `getifaddrs`, `freeifaddrs` (libSceLibcInternal). Dropped: `wcsrtombs`. All 168 undefined symbols resolve against the SDK stubs of the 4 NEEDED libraries.
