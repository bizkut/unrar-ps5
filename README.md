# unrar-ps5

PS5 ELF payload for extracting RAR, 7z and ZIP archives on a jailbroken PS5 and installing extracted apps into a configurable `<extract_location>/<TitleID>-app` layout.

## Firmware & Loader Compatibility

- **Supported PS5 Firmwares**: `1.00` – `14.22` (including `13.40`, `13.42`, `13.60`, and `14.xx`).
- **Supported Loaders**: `ps5-payload-elfldr` (`v0.27+`), `pldmgr` (Payload Manager), `etaHEN` ELF loader (port `9021`).
- **SDK Toolchain**: Built against [`ps5-payload-dev/pacbrew-repo`](https://github.com/ps5-payload-dev/pacbrew-repo) (`v0.41.1+`), fixing the `SIGILL` (`ud2`) CRT startup crash (`__kernel_init` returning `-ENOSYS`) that occurred on newer firmwares such as `13.40` with older SDK images.

It is meant for archives that contain a PS5 app folder with:

```text
sce_sys/param.json
```

The payload reads the TitleID from `param.json` and installs to:

```text
<extract_location>/<TitleID>-app/
```

Default example:

```text
/data/homebrew/PPSA06465-app/sce_sys/param.json
```

## Quick Start

1. Copy `unrar_ps5.elf` to your computer.
2. Put your `.rar`, `.7z`, `.7z.001`, or `.zip` archive somewhere the PS5 can read it.
   - Default archive location: `/data/unrar`
   - USB archive locations are supported through `archive_location=`
3. Optional: create a `config.ini`.
4. Inject the payload:

```sh
nc -w 10 ps5ip 9021 < unrar_ps5.elf
```

Or use the Makefile:

```sh
make send PS5_HOST=ps5ip PS5_PORT=9021
```

If no config exists, the payload creates:

```text
/data/unrar/config.ini
```

## Config Location

The payload looks for a valid `config.ini` on USB first, then falls back to internal storage.

Search priority:

```text
<USB>/unrar/config.ini
<USB>/config.ini
/data/unrar/config.ini
```

`<USB>/unrar/config.ini` is preferred because it avoids accidentally using an unrelated root-level config file. A USB config is accepted only if it contains at least one known unrar-ps5 key. Every option listed under Config Options counts, old and new (`test_only=1` alone is enough). The selected file is logged as `config_selected path=...`.

Parsing rules (all config and sidecar files): a UTF-8 BOM is ignored, CRLF line endings are fine, keys are case-insensitive and may have spaces around `=`, lines starting with `#`, `;` or `[` are comments. For numeric/boolean options an inline comment after a space (`web_port=0 ; off`, `test_only=1 # check`) is ignored. Text values (`filename`, `archive_location`, `extract_location`, passwords) are taken verbatim to the end of the line (only leading/trailing spaces are removed), so a password may contain `#` or `;`. Passwords and file names may contain non-ASCII characters (UTF-8).

Logs and the lock file stay under:

```text
/data/unrar/
```

Temporary extraction staging is created under the effective install location:

```text
<extract_location>/.unrar-staging/
```

Because sidecar `.ini` files are applied before staging is created, a sidecar such as `extract_location=/mnt/usb1/homebrew` stages on the USB drive instead of extracting to internal storage first.

## Per-Archive Config

You can put an `.ini` file next to a RAR or 7z archive to override the main config for that archive only. The preferred sidecar `.ini` uses the same base name as the archive set:

```text
/mnt/usb1/unrar/PPSA17221.rar
/mnt/usb1/unrar/PPSA17221.ini
```

For multipart archives, use the archive set name:

```text
/mnt/usb1/unrar/PPSA17221.part1.rar
/mnt/usb1/unrar/PPSA17221.ini
/mnt/usb1/unrar/PPSA17221.7z.001
/mnt/usb1/unrar/PPSA17221.ini
```

If the archive path contains a TitleID, a matching TitleID `.ini` in the same folder is also valid:

```text
/mnt/usb1/unrar/My_Game_PPSA17221.part1.rar
/mnt/usb1/unrar/PPSA17221.ini
```

When the archive path contains a TitleID, the payload can also use `PPSA17221.ini` from the normal config locations:

```text
<USB>/unrar/PPSA17221.ini
<USB>/PPSA17221.ini
/data/unrar/PPSA17221.ini
```

Archive-local `.ini` files are checked first. The normal config locations are a fallback for TitleID `.ini` files only when the archive path contains that TitleID.

The payload reads `config.ini` first, builds the archive queue, then applies the sidecar `.ini` before extracting that archive. This lets sidecar files set archive-specific values such as `archive_password=`, `archive_location=`, `extract_location=`, `delete_after=`, `threads=`, `nice=`, `cpu_mask=`, or `progress=`.

`rar_password=` and `rar_location=` remain supported aliases for older configs. `filename=` entries in a sidecar `.ini` are ignored.

## Config Example

Default config:

```ini
filename=
archive_location=/data/unrar
archive_password=
delete_after=0
extract_location=/data/homebrew
threads=0
nice=-20
cpu_mask=0
progress=10
test_only=0
space_check=1
cleanup_on_error=1
resume=1
resume_verify=0
web_port=8080
web_linger=60
```

`test_only`, `space_check` and `cleanup_on_error` are new in v2; `resume`, `resume_verify`, `web_port` and `web_linger` are new in v3. Older configs without them keep working; the defaults shown above apply. To get exactly the v2 behaviour, set `resume=0` and `web_port=0`.

Test an archive without installing anything:

```ini
filename=PPSA12345.rar
archive_password=
test_only=1
```

USB archive example:

```ini
filename=
archive_location=/mnt/usb0/unrar
archive_password=
delete_after=0
extract_location=/data/homebrew
threads=0
nice=-20
cpu_mask=0
progress=10
```

Password example:

```ini
filename=
archive_location=/data/unrar
archive_password=your_password
delete_after=0
extract_location=/data/homebrew
threads=0
nice=-20
cpu_mask=0
progress=10
```

## Config Options

| Key | Default | Description |
| --- | --- | --- |
| `filename` | empty | Archive to extract. Can be repeated in the main `config.ini`. If no `filename=` is set, the payload scans `.rar`, `.7z`, `.7z.001`, and `.zip` archive starts recursively under `archive_location`, skips already installed TitleIDs, and stops after the first archive that installs. Relative paths resolve under `archive_location`; absolute paths are used as-is. Ignored in sidecar `.ini` files. |
| `archive_location` | `/data/unrar` | Base directory for archive search and relative `filename=` values. Set this to a USB path to extract archives from external storage. |
| `archive_password` | empty | RAR or 7z password. Empty means no password is used. Encrypted ZIP entries are not supported. |
| `rar_location` | `/data/unrar` | Backward-compatible alias for `archive_location`. |
| `rar_password` | empty | Backward-compatible alias for `archive_password`. |
| `delete_after` | `0` | Set to `1`, `true`, `yes`, or `on` to delete archive volumes after a successful install. RAR deletes detected multipart volumes; single-file 7z deletes the `.7z`; multipart 7z deletes sibling `name.7z.001`, `.002`, etc. |
| `extract_location` | `/data/homebrew` | Base install directory. Final path becomes `<extract_location>/<TitleID>-app`. |
| `threads` | `0` | Archive engine thread count. `0` lets UnRAR or 7-Zip choose its default. Explicit 7z values are clamped to `1`-`8`. |
| `nice` | `-20` | Process priority from `-20` to `20`. Invalid values are ignored. |
| `cpu_mask` | `0` | Optional CPU affinity mask, for example `0xff`. `0` disables affinity pinning. Some kernels may reject affinity changes; check the log. |
| `progress` | `10` | Notification interval in percent. For example, `10` notifies every 10%; `5` notifies every 5%. Values are clamped to `1`-`100`. |
| `test_only` | `0` | Set to `1` to verify the whole archive (RAR test mode / 7z test / ZIP CRC check) without writing anything: no staging directory, no install, no delete. Every queued archive is tested (auto-discovery does not stop after the first one). The result is logged as `test_result ...` and notified as `Archive test OK` or `Archive test FAILED`. |
| `space_check` | `1` | Before extracting, the payload reads the archive headers, sums the unpacked size and compares it with the free space (`statvfs`) of `<extract_location>/.unrar-staging`. Needed space is unpacked size + 1% + 64 MiB. If space is short the archive is not extracted (`error=NO_SPACE`). Set to `0` to skip the check. If the size cannot be read (e.g. encrypted headers without password, or an entry stored with unknown size) or `statvfs` fails, the check is skipped and logged. Absurd header sizes saturate instead of wrapping around, so they fail the check. |
| `cleanup_on_error` | `1` | When extraction or normalization fails, remove the partially extracted `<extract_location>/.unrar-staging` directory (and the resume state). The archive and existing `<TitleID>-app` folders are never touched. Set to `0` to keep the staging directory for debugging. With `resume=1`, *resumable* failures keep the staging directory regardless of this key; see [Resume](#resume-after-interruption). |
| `resume` | `1` | Continue an interrupted extraction (payload killed, console turned off, out of space, missing volume, I/O error) instead of starting over. Files that were completely written are skipped on the next run. `0` restores the v2 behaviour (staging is always wiped before extracting). |
| `resume_verify` | `0` | On resume, files already done are checked by size. Set to `1` to also re-read them and compare their CRC32 with the archive (slower, reads every finished file once). |
| `web_port` | `8080` | TCP port of the read-only browser progress page (`http://<console-ip>:8080/`). `0` disables the page. If the port cannot be bound, the payload logs it and extracts without the page. |
| `web_linger` | `60` | Seconds the progress page stays up after the queue has finished, so the final result can still be read. `0`-`3600`. |

## Resume After Interruption

With `resume=1` (default) the payload journals its progress in
`<extract_location>/.unrar-resume.state` while it extracts into
`<extract_location>/.unrar-staging`:

```text
UNRAR_PS5_RESUME 1
archive=/data/unrar/PPSA12345.rar
identity=rar|PPSA12345.part1.rar:4294967296:1733512345|PPSA12345.part2.rar:...
F	1048576	1f6b9ec6	PPSA12345/eboot.bin
F	...
```

- A file is journaled only after it is completely written, its CRC was verified by the engine, and it was `fsync`ed. The journal line itself is `fsync`ed too. A torn last line (power loss while writing it) is ignored; at worst that one file is extracted again.
- On the next run the state is used only if it belongs to the same archive **and** every volume recorded in `identity=` still has the same size and mtime (new volumes, e.g. a missing part copied later, are allowed). The same archive at a different path (e.g. the USB drive came back as `/mnt/usb1` instead of `/mnt/usb0`) is accepted when the file name and the complete identity are identical. Otherwise the state is discarded and extraction starts fresh.
- Member names that occur more than once in an archive are never skipped (the last copy must win), they are counted in `duplicate_names=`.
- If the title was installed in the meantime (the `already_installed` precheck skips the archive), the stale staging and state are removed (`reason=already_installed`).
- If `fsync` fails for a file it is not journaled (logged once as `resume fsync_failed`); if a journal write fails, journaling stops for this run (`resume journal_write_failed`). Both only make a later resume redo more work.
- Every journaled file is checked in the staging dir (size; with `resume_verify=1` also CRC32). Files that fail the check are extracted again. The file that was being written when the payload died is never in the journal and is extracted again (overwritten).
- If the interrupted archive is in the queue, it is moved to the front so it is finished first.
- After a successful install the state file is deleted. `test_only=1` never reads or changes staging or state.

Engines:

- **RAR (non-solid)**: done files are skipped without decompressing them.
- **RAR solid**: UnRAR must still decode the solid stream from the start, but done files are decoded in memory only (no writes, no CRC work for skipped files). So a resume saves the write time, not the decode time.
- **7z non-solid**: only the remaining items are requested from the 7-Zip engine.
- **7z solid**: 7-Zip decodes each solid block from its start; done items in a block are decoded but not written. Blocks that are complete are skipped entirely.
- **ZIP**: done entries are skipped (ZIP entries are independent).

### Resume and `cleanup_on_error`

| Failure | `resume=1` | `resume=0` |
| --- | --- | --- |
| Resumable: killed/power loss, `NO_SPACE` (precheck or during write), `ERAR_EWRITE`, `ERAR_ECREATE`, `ERAR_EREAD`, `ERAR_EOPEN` (missing volume), `ERAR_NO_MEMORY`, unknown/user break | staging + state are **kept** (`cleanup ... result=kept reason=resumable`), whatever `cleanup_on_error` says | `cleanup_on_error` decides (v2) |
| Not resumable: `ERAR_BAD_DATA`, `ERAR_BAD_ARCHIVE`, `ERAR_UNKNOWN_FORMAT`, `ERAR_BAD_PASSWORD`, `ERAR_MISSING_PASSWORD`, layout errors | `cleanup_on_error=1` removes staging + state; `0` keeps both | `cleanup_on_error` decides (v2) |

Errors that are detected before anything is written (missing volume / missing password in the header pass) leave an existing staging directory alone. Fix the cause (free space, copy the missing part, set the password) and run the payload again; it continues where it stopped. To force a fresh start, delete `.unrar-resume.state` or set `resume=0` once.

Log lines:

```text
resume archive=/data/unrar/PPSA12345.rar state=found action=resume skipped_files=812 skipped_bytes=20132659200 skipped="18.75 GiB" rejected_files=0 journal_entries=812 verify=size state_path=/data/homebrew/.unrar-resume.state duplicate_names=0
resume archive=... state=stale reason=archive_changed previous_archive=... action=discard skipped_files=0 skipped_bytes=0
resume archive=... state=none action=fresh skipped_files=0 skipped_bytes=0
resume archive=... action=all_files_done skipped_files=... skipped_bytes=...
resume archive=... action=completed skipped_files=... skipped_bytes=... extracted_bytes=...
resume queue_priority archive=... previous_position=3
cleanup stage_path=... result=kept reason=resumable error=NO_SPACE why=extract_failed state_path=...
resume archive=... state=stale reason=already_installed action=discard ...
resume fsync_failed errno=5 file="PPSA12345/eboot.bin" action=not_journaled
resume journal_write_failed errno=28 action=stop_journaling
```

`reason=` for a stale state is `different_archive`, `archive_changed`, `staging_missing`, `unreadable_state` or `already_installed`. A notification `Resume: <archive> | <n> file(s), <size> already done` is shown when a resume starts.

## Browser Progress Page

With `web_port=8080` (default) the payload starts a small HTTP server in its own thread, listening on all interfaces (`0.0.0.0`). Open `http://<console-ip>:8080/` on a phone or PC in the same network. The URL is logged and sent as a notification (`UnRAR status page: http://192.168.1.50:8080/`) when the console IP can be determined; otherwise the notification only shows the port.

The page polls every second (JavaScript `fetch`; without JavaScript it refreshes itself every 3 s) and shows the current archive, archive type, mode (extract/test), phase, queue position, percent, bytes done/total, speed (10 s window), ETA, current file, elapsed time, resume info, the results of finished archives and the last 50 log lines.

Endpoints (GET/HEAD only, everything else is `405`; unknown paths `404`):

| Path | Content |
| --- | --- |
| `/` or `/index.html` | HTML page |
| `/status.json` | `{"state":"running","archive":"...","archive_type":"rar","mode":"extract","phase":"extracting","queue_index":1,"queue_total":2,"percent":37,"bytes_done":...,"bytes_total":...,"speed_bps":...,"eta_s":...,"current_file":"...","archive_elapsed_s":...,"queue_elapsed_s":...,"resume":{"skipped_files":0,"skipped_bytes":0},"final_code":null,"linger_remaining_s":null,"url":"...","results":[...]}` |
| `/log` | last 200 log lines, `text/plain` |

`state` is `starting`, `running` or `finished`; `phase` is `starting`, `reading_headers`, `testing`, `extracting`, `installing` or `done`.

Design: the server is read-only and has no way to change anything. Extraction never waits on the network: the extraction thread only updates counters/strings under a short mutex. Each client gets its own short-lived thread (max 8 at once, then `503`). A client must send its request line within 5 s in total (otherwise `408`; a request line over the buffer size gets `414`) and the response is abandoned after 10 s, so slow, idle or trickling clients cannot occupy the page. JSON is always valid UTF-8 (invalid bytes in file names are shown as U+FFFD). On exit the server closes all client connections and waits for their threads before the payload ends. After the queue ends the page keeps answering for `web_linger` seconds (`state=finished`, final exit code and results), then the server is closed and the payload exits. The lock file is released before the linger, so a new payload run is not blocked; it just won't get the port until the old page has stopped (it then logs `web result=fail` and works without the page).

Log lines:

```text
web result=listening bind=0.0.0.0 port=8080 url=http://192.168.1.50:8080/ ip_known=1
web result=disabled web_port=0
web result=fail port=8080 error="bind failed: Address already in use"
web linger_s=60
web result=stopped
```

There is no authentication: anyone in your network can read the page (archive names, paths and log lines). Set `web_port=0` if that is a concern.

## Multiple Archives

You can repeat `filename=` to extract more than one archive sequentially:

```ini
filename=game.rar
filename=game2.7z
filename=game3.7z.001
```

Multipart duplicates are collapsed automatically. For example:

```ini
filename=game.rar
filename=game.r00
filename=game2.7z.001
filename=game2.7z.002
```

Only `game.rar` and `game2.7z.001` are processed. RAR continuation volumes and `.7z.002+` files are treated as dependent volumes, not separate archives.

The same applies to part-style RAR archives:

```ini
filename=game.part1.rar
filename=game.part2.rar
```

Only `game.part1.rar` is processed.

Archives are extracted one at a time. Parallel extraction is intentionally not used because it would compete for CPU, disk I/O, memory, and install-path state on the PS5.

When `filename=` is empty, auto-discovery scans all `.rar`, `.7z`, `.7z.001`, and `.zip` archive starts under `archive_location`. A `.zip` found by auto-discovery is only extracted when it contains `sce_sys/param.json`; other ZIP files are skipped (`reason=zip_without_sce_sys_param_json`) so unrelated ZIPs in the folder do not stop the queue. If an archive path contains a TitleID and `<extract_location>/<TitleID>-app` already exists, that archive is skipped before extraction and the payload continues to the next archive. Auto-discovery stops after the first archive that successfully installs.

## ZIP Support

`.zip` archives (detected by `PK` magic or the `.zip` extension) are extracted with the bundled [miniz](https://github.com/richgel999/miniz) 3.0.2 inflater (MIT license, `miniz/`). Supported: Store and Deflate entries, ZIP64 (files and archives over 4 GiB). Not supported: encrypted entries (ZipCrypto/AES), other methods (Deflate64, LZMA, BZip2 inside ZIP) and split `.z01`/`.zip.001` sets; these fail with `error=ERAR_UNKNOWN_FORMAT`. Unsafe paths (`../`, absolute) are rejected. `delete_after=1` deletes the `.zip` after a successful install. `filename=`, sidecar `.ini` files (`name.zip` -> `name.ini`), and auto-discovery all work as for RAR/7z.

## Notifications And Logs

The payload sends PS5 notifications for:

- Extraction start.
- Progress at the configured `progress=` interval, defaulting to every 10%.
- A final summary for every archive: archive name, result, elapsed time, unpacked size and final install path, for example `Archive done: PPSA12345.rar installed | 4m12s | 41.37 GiB | /data/homebrew/PPSA12345-app`, `Archive test OK: PPSA12345.rar | 1m03s | 41.37 GiB verified`, or `Archive FAILED: PPSA12345.rar | checksum error (corrupt data) [ERAR_BAD_DATA] | file: PPSA12345/eboot.bin | 2m10s`.

Detailed logs are appended to:

```text
/data/unrar/unrar.log
```

Every archive ends with one `summary` log line:

```text
summary archive=/data/unrar/PPSA12345.rar archive_type=rar mode=extract result=installed error=none code=0 elapsed_ms=252113 elapsed=4m12s unpacked_bytes=44420120000 unpacked="41.37 GiB" final_path=/data/homebrew/PPSA12345-app
```

`result=` is `installed`, `skipped`, `test_ok` or `failed`. Failed summaries add `reason="..."` and, when known, `failed_file="..."`.

Other new log lines: `archive_info` (header pass: unpacked size, file count, early errors), `space_check` (needed vs available bytes), `space_error`, `test_result`, `cleanup` (staging removal after a failure), `rar_message` (raw UnRAR error messages, max 20 per archive), and `queue_done` (installed/tested/failed counts). v3 adds `resume` and `web` lines (see above); the `start` line gains `resume=` and `resume_verify=`, the `queue` line gains `resume=` and `web_port=`.

Useful log fields include selected config path, selected archive, `archive_type=rar|7z`, archive location, extract location, `stage_path=`, delete-after state, thread count, progress interval, priority result, CPU mask result, extraction time, normalization time, TitleID, and final path. Multipart 7z failures include `missing_volume=` when the missing part is known.

## Error Codes

`extract_result` / `test_result` lines carry four fields: `code=` (UnRAR-style exit code, also returned by the payload), `error=` (symbolic name), `erar=` (UnRAR library `ERAR_*` number) and `reason=`. When known they also carry `failed_file=` (inner file that failed), `missing_volume=` (missing part) and `encrypted=1`.

| `error=` | `erar=` | `code=` | Meaning |
| --- | --- | --- | --- |
| `none` | `0` | `0` | Success. |
| `ERAR_BAD_DATA` | `12` | `3` | CRC/checksum mismatch or corrupt compressed data. The archive is damaged or incompletely downloaded. With `encrypted=1` the reason says `wrong password or corrupt data`, because RAR4 and 7z AES archives cannot tell the two apart. |
| `ERAR_BAD_PASSWORD` | `24` | `11` | `archive_password=` is set but wrong (RAR5 password check, or encrypted 7z/RAR headers that fail to decrypt). |
| `ERAR_MISSING_PASSWORD` | `22` | `11` | The archive (or a file in it) is encrypted and no `archive_password=` is set. |
| `ERAR_EOPEN` | `15` | `6` | A volume of a multipart archive is missing; `missing_volume=` names it. Detected before anything is written. |
| `ERAR_BAD_ARCHIVE` | `13` | `13` | Not an archive, broken headers, truncated file, or unsafe paths in a ZIP. |
| `ERAR_UNKNOWN_FORMAT` | `14` | `2` | Unsupported compression/encryption method (e.g. encrypted ZIP, Deflate64). |
| `ERAR_NO_MEMORY` | `11` | `8` | Out of memory. |
| `ERAR_ECREATE` | `16` | `9` | Cannot create an output file or folder. |
| `ERAR_EWRITE` | `19` | `5` | Write error. |
| `ERAR_EREAD` | `18` | `12` | Cannot read/open the archive file. |
| `NO_SPACE` | `0` | `5` | Not enough free space (precheck or `ENOSPC` while writing). |
| `NO_FILES` | `0` | `10` | Nothing to extract (e.g. empty ZIP). |
| `ERAR_UNKNOWN` | `21` | `2` | Other fatal error. |

The summary may also show the payload errors `LAYOUT_ERROR` (no `sce_sys/param.json` / TitleID after extraction), `STAGING_ERROR` and `BAD_CONFIG`.

Before v2, CRC errors and wrong passwords were both reported as `code=3 reason=checksum or password error`.

## Troubleshooting

- `no .rar, .7z or .zip file found`: upload an archive under `archive_location`, set `archive_location=`, or set `filename=`.
- `ERAR_BAD_DATA`: the archive is damaged. Re-download it or test it on a PC; `failed_file=` shows which file is broken. Use `test_only=1` to check an archive on the PS5 without installing.
- `ERAR_BAD_PASSWORD` / `ERAR_MISSING_PASSWORD`: set `archive_password=` correctly.
- `NO_SPACE`: free space on the `extract_location` drive; the log shows `needed_bytes=` and `available_bytes=`.
- `missing 7z volume or open error`: make sure all `name.7z.001`, `.002`, etc. files are present next to each other.
- `unsupported 7z method`: the archive uses a 7z method outside the bundled extract-only method set.
- `sce_sys/param.json not found after extraction`: the archive does not contain the expected PS5 app folder structure.
- `TitleID not found`: `param.json` exists but does not contain a supported TitleID key.
- `already installed`: `<extract_location>/<TitleID>-app` already exists, so that archive is skipped and the existing folder is left untouched.
- `extraction already running`: another payload instance is active.
- `cpu_mask ... result=fail`: CPU affinity was rejected; leave `cpu_mask=0`.

## Technical Details

On injection, the payload:

1. Creates `/data/unrar/config.ini` if no valid USB config or internal config exists.
2. Reads config from USB first when a valid USB config is present.
3. Builds an archive queue from repeated `filename=` entries, or auto-discovers archives recursively under `archive_location`.
4. Detects archive type by magic bytes first, then extension fallback.
5. Collapses duplicate multipart entries so each archive set extracts once.
6. Applies optional scheduling settings.
7. Reads the archive headers (`archive_info`) for the unpacked size, missing volumes and missing passwords, then checks free space (`space_check`). With `test_only=1` it only tests the archive and goes to the next one.
8. Extracts each archive into `<extract_location>/.unrar-staging`; on failure the staging folder is removed (`cleanup_on_error=1`).
9. Finds `sce_sys/param.json`, reads the TitleID, and moves the extracted app into `<extract_location>/<TitleID>-app` when that folder does not already exist.
10. Optionally deletes archive volumes after a successful extraction.
11. Writes progress, errors and a final summary to notifications and `/data/unrar/unrar.log`.

A lock file at `/data/unrar/unrar.lock` prevents overlapping injections. The lock uses an OS file lock, so stale lock files from a crash should not block later runs.

## Performance Notes

Development testing found the fastest stable defaults were:

```ini
threads=0
nice=-20
cpu_mask=0
progress=10
```

`threads=0` lets the archive engine choose its internal threading. Explicit values from `1` to `8` are accepted for both engines; 7z values are passed to the 7-Zip handler as `mt`.

## Build

Build with the official [`ps5-payload-dev/pacbrew-repo`](https://github.com/ps5-payload-dev/pacbrew-repo) SDK bundle (`v0.41.1+`):

```sh
curl -fL -o ps5-payload-dev.tar.gz \
  https://github.com/ps5-payload-dev/pacbrew-repo/releases/download/v0.41.1/ps5-payload-dev.tar.gz
mkdir -p ps5-pacbrew
tar -xzf ps5-payload-dev.tar.gz -C ps5-pacbrew
make PS5_PAYLOAD_SDK="$PWD/ps5-pacbrew/opt/ps5-payload-sdk" clean all
```

Or build with the legacy Docker SDK image:

```sh
docker run --rm \
  -v "$PWD:/work" \
  -w /work \
  -e PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
  ps5-payload-sdk:libcxx \
  make clean all
```

The output ELF is:

```text
unrar_ps5.elf
```

## Host Tests

`hosttest/`, `hosttest-v3/` and `hosttest-v3.1/` (outside this source tree, in the build workspace) contain a Linux build of the payload logic (`-DPS5_HOST_TEST`, `src/ps5_host_shim.hpp`, `src/ps5_host_notify.c`) and integration tests that run it against real RAR5, 7z and ZIP archives (good, corrupt, password-protected, encrypted headers, missing volumes, unsafe paths). These files are not used by the PS5 build.

## Third-Party Code

- UnRAR source (RARLAB UnRAR license, `src/`).
- 7-Zip / LZMA SDK 26.01 (`lzma2601/`).
- miniz 3.0.2 (MIT, `miniz/`), used for ZIP.
