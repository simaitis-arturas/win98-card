#!/bin/sh
# Build RICOHSD.MPD (Win98 SCSI miniport for the Ricoh R5C822 SD host) and run
# the host-side tests.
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
src="$here/src/sdcard.c $here/src/sdhci.c $here/src/sd_glue.c"

# 1. host tests first: the SD protocol, SDHCI and the disk layer against a
#    simulated SDHCI controller and card
# shellcheck disable=SC2086
clang -O1 -Wall -Wno-unused-function -I"$here/src" -I"$root/disk" -o "$work/test_sd" \
      "$here/tests/test_sd.c" "$here/tests/sim.c" $src "$root/disk/scsidisk.c"
"$work/test_sd"

# 2. the driver: the shared miniport with SD over SDHCI
# shellcheck disable=SC2086
"$root/win98/miniport.sh" RICOHSD.MPD "$out" "$here/src" $src
perl -pe 's/\r?\n/\r\n/' "$here/win98/RICOHSD.INF" > "$out/RICOHSD.INF"   # Win98 wants CRLF
echo "built $out/RICOHSD.MPD"
