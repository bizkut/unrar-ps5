#!/bin/bash
# Builds a Linux host version of the payload for testing (not for PS5).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/.."
TREE="$HERE/tree"
DATA="$HERE/run/data/unrar"
rm -rf "$TREE"
mkdir -p "$TREE"
(cd "$SRC" && tar cf - --exclude=./tests --exclude=./.git --exclude="*.o" --exclude="*.elf" .) | tar xf - -C "$TREE"
find "$TREE" -name '*.o' -delete
rm -f "$TREE/unrar_ps5.elf"
clang-18 -c "$TREE/src/ps5_host_notify.c" -o "$HERE/ps5_host_notify.o"
cd "$TREE"
EXTRA=()
if [ "$SAN" = "1" ]; then
  EXTRA=(CXXFLAGS="-O1 -g -fsanitize=address,undefined -std=c++11 -Wno-logical-op-parentheses -Wno-switch -Wno-dangling-else -Wno-unused-parameter -Wno-reorder" CFLAGS="-O1 -g -fsanitize=address,undefined")
  SANLD="-fsanitize=address,undefined"
fi
if [ "$SAN" = "tsan" ]; then
  EXTRA=(CXXFLAGS="-O1 -g -fsanitize=thread -std=c++11 -Wno-logical-op-parentheses -Wno-switch -Wno-dangling-else -Wno-unused-parameter -Wno-reorder" CFLAGS="-O1 -g -fsanitize=thread")
  SANLD="-fsanitize=thread"
fi
OUTBIN="${OUTBIN:-unrar_host}"
make PS5_PAYLOAD_SDK="$HERE/fakesdk" "${EXTRA[@]}" \
  DEFINES="-D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -D_UNIX -DRAR_SMP -DPS5_PAYLOAD -DSILENT -DPS5_HOST_TEST -DUNRAR_DATA_DIR=\\\"$DATA\\\" -DDEFAULT_EXTRACT_LOCATION=\\\"$HERE/run/homebrew\\\"" \
  LDFLAGS="$HERE/ps5_host_notify.o -pthread $SANLD" -j8 all
cp unrar_ps5.elf "$HERE/$OUTBIN"
echo "built $HERE/$OUTBIN"
