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

`<USB>/unrar/config.ini` is preferred because it avoids accidentally using an unrelated root-level config file. A USB config is accepted only if it contains at least one known unrar-ps5 key, such as `filename=`, `archive_location=`, `extract_location=`, or `archive_password=`.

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
```

The last three keys are new in v2. Older configs without them keep working; the defaults shown above apply.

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
| `space_check` | `1` | Before extracting, the payload reads the archive headers, sums the unpacked size and compares it with the free space (`statvfs`) of `<extract_location>/.unrar-staging`. Needed space is unpacked size + 1% + 64 MiB. If space is short the archive is not extracted (`error=NO_SPACE`). Set to `0` to skip the check. If the size cannot be read (e.g. encrypted headers without password) or `statvfs` fails, the check is skipped and logged. |
| `cleanup_on_error` | `1` | When extraction or normalization fails, remove the partially extracted `<extract_location>/.unrar-staging` directory. The archive and existing `<TitleID>-app` folders are never touched. Set to `0` to keep the staging directory for debugging. |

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

Other new log lines: `archive_info` (header pass: unpacked size, file count, early errors), `space_check` (needed vs available bytes), `space_error`, `test_result`, `cleanup` (staging removal after a failure), `rar_message` (raw UnRAR error messages, max 20 per archive), and `queue_done` (installed/tested/failed counts).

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

`hosttest/` (outside this source tree, in the build workspace) contains a Linux build of the payload logic (`-DPS5_HOST_TEST`, `src/ps5_host_shim.hpp`, `src/ps5_host_notify.c`) and integration tests that run it against real RAR5, 7z and ZIP archives (good, corrupt, password-protected, encrypted headers, missing volumes, unsafe paths). These files are not used by the PS5 build.

## Third-Party Code

- UnRAR source (RARLAB UnRAR license, `src/`).
- 7-Zip / LZMA SDK 26.01 (`lzma2601/`).
- miniz 3.0.2 (MIT, `miniz/`), used for ZIP.
