#!/bin/sh
# Build RICOHMS.MPD (Win98 SCSI miniport for the Ricoh R5C592 Memory Stick
# host) and run the host-side tests.
#
#   ./build.sh [outdir]      default outdir: ./build
#
# Needs: i686-w64-mingw32-gcc (brew install mingw-w64), clang, python3, perl.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
out=${1:-$here/build}
mkdir -p "$out"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
src="$here/src/mscard.c $here/src/r592.c $here/src/ms_glue.c"

# 1. host tests first: the Memory Stick protocol, the R5C592 and the disk
#    layer against a simulated R5C592 with a legacy or PRO card
# shellcheck disable=SC2086
clang -O1 -Wall -Wextra -DMS_PRO_WRITES=1 -I"$here/src" -I"$root/disk" -I"$here/tests" -o "$work/test_ms" \
      "$here/tests/test_ms.c" "$here/tests/sim.c" $src "$root/disk/scsidisk.c"
"$work/test_ms"

# 2. the driver: the shared miniport with Memory Stick over the R5C592
# shellcheck disable=SC2086
"$root/win98/miniport.sh" RICOHMS.MPD "$out" "$here/src" $src
perl -pe 's/\r?\n/\r\n/' "$here/win98/RICOHMS.INF" > "$out/RICOHMS.INF"   # Win98 wants CRLF
echo "built $out/RICOHMS.MPD"
