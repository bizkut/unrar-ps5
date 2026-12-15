# unrar-ps5 v2 (based on bizkut/unrar-ps5 PR #6, commit b6f570f, pacbrew SDK v0.41.1)


New config keys (all optional, old configs unchanged): test_only=0, space_check=1, cleanup_on_error=1

1. Distinct errors: error=/erar=/code= (ERAR_BAD_DATA 12/3, ERAR_BAD_PASSWORD 24/11,
   ERAR_MISSING_PASSWORD 22/11, ERAR_EOPEN 15/6, ERAR_BAD_ARCHIVE 13/13, ERAR_UNKNOWN_FORMAT 14/2,
   NO_SPACE 0/5, ...), failed_file=, missing_volume=, encrypted=1; rar_message lines.
2. test_only=1: RAR 'T' command / 7z test / ZIP CRC check, nothing written; test_result + summary.
3. Free-space precheck: archive_info (header pass) + statvfs on <extract_location>/.unrar-staging;
   needed = unpacked + 1% + 64 MiB; space_check / space_error lines; NO_SPACE.
4. Cleanup: staging dir removed after extraction/normalize failure (cleanup line).
   Archive and existing <TitleID>-app folders are never touched.
5. ZIP: miniz 3.0.2 (Store/Deflate/ZIP64), filename=, sidecar .ini, auto-scan (zip without
   sce_sys/param.json is skipped in auto-scan), delete_after.
6. summary log line + final notification (name, result, elapsed, unpacked size, final path).

Tested on a real PS5 (firmware 13.40) as part of the v3.1 release.
