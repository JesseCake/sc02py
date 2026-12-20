#!/bin/sh
# Refresh csrc/ from a checkout of the C library (default: ../sc02lib next to this repo).
#   tools/update_vendor.sh [path/to/sc02lib]
# Copies the library sources and its licence files, and records where they came from in csrc/VENDORED.
set -e
HERE=$(cd "$(dirname "$0")/.." && pwd)
LIB=$(cd "${1:-$HERE/../sc02lib}" && pwd)
[ -f "$LIB/src/sc02.c" ] || { echo "not an sc02lib checkout: $LIB" >&2; exit 1; }
cp "$LIB"/include/sc02.h "$LIB"/include/sc02_seq.h "$LIB"/include/sc02_text.h \
   "$LIB"/src/sc02.c "$LIB"/src/sc02_seq.c "$LIB"/src/sc02_text.c "$LIB"/src/sc02_tables.h "$LIB"/src/sc02_text_tables.h \
   "$HERE/csrc/"
cp "$LIB"/LICENSE "$LIB"/NOTICE "$LIB"/CMUDICT_LICENSE "$LIB"/MAME_LICENSE "$HERE/csrc/"
REV=$(git -C "$LIB" describe --always --dirty --tags 2>/dev/null || echo "unknown (not a git checkout)")
printf 'Copied from sc02lib (https://github.com/JesseCake/sc02lib)\nrevision: %s\ndate: %s\n' \
    "$REV" "$(date -u +%Y-%m-%d)" > "$HERE/csrc/VENDORED"
echo "csrc/ updated from $LIB at $REV"
