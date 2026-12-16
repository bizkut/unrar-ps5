# Host tests

These tests build a Linux (non-PS5) version of the payload logic and run it against generated archives. They do not replace testing on a console.

Requirements: `clang-18`, `make`, `python3`, the `rar` command line tool and `7zz` (7-Zip).

```sh
cd tests
RAR=/path/to/rar SZ=/path/to/7zz ./make_fixtures.sh      # ~100+ MB of test archives, not committed
RAR=/path/to/rar SZ=/path/to/7zz ./make_fixtures_v3.sh
RAR=/path/to/rar SZ=/path/to/7zz ./make_fixtures_v31.sh
./build_host.sh                                           # builds ./unrar_host (SAN=1 for ASan/UBSan, SAN=tsan for TSan; set OUTBIN= for another name)
python3 run_tests.py                                      # UNRAR_BIN=<name> to test another binary
```

`last_results.txt` is the output of a full run (136/136 passed; the suite also passed with the ASan/UBSan and TSan builds). The fixtures use made-up title IDs and random data.
