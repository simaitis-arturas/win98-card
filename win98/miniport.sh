#!/bin/sh
# Builds one driver: the shared Windows side (miniport.c) and disk layer
# (scsidisk.c) linked with one card type's sources.
#
#   win98/miniport.sh NAME.MPD OUTDIR INCLUDEDIR card-sources...
#
# The result is a freestanding i386 PE that imports only from SCSIPORT.SYS.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
name=$1 out=$2 inc=$3
shift 3
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

CC=i686-w64-mingw32-gcc
CFLAGS="-Os -march=i486 -mno-sse -mno-mmx -ffreestanding -fno-builtin
        -fno-stack-protector -fno-asynchronous-unwind-tables -fno-ident
        -fno-jump-tables -fno-zero-initialized-in-bss -Wall -Wextra -Wno-unused-parameter
        -I$inc -I$root/disk -I$here"
objs=
for f in "$here/miniport.c" "$root/disk/scsidisk.c" "$@"; do
    o="$work/$(basename "$f" .c).o"
    $CC $CFLAGS -c "$f" -o "$o"
    objs="$objs $o"
done
# shellcheck disable=SC2086
$CC -nostdlib -nostartfiles -shared \
    -Wl,--subsystem,native -Wl,--entry,_DriverEntry@8 \
    -Wl,--image-base,0x10000 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
    -Wl,--no-insert-timestamp -Wl,--disable-auto-import -Wl,--exclude-all-symbols \
    -o "$work/$name" $objs -lscsiport -lgcc

# make it look like an NT driver image (not a DLL), fix the checksum, and
# refuse anything that imports from somewhere other than SCSIPORT.SYS
python3 -I "$root/tools/pefix.py" "$work/$name" --only-import SCSIPORT.SYS
# no .bss section: these drivers have never had one (everything is in .data)
if i686-w64-mingw32-objdump -h "$work/$name" | grep -q ' \.bss '; then
    echo "$name has a .bss section: give the variable __attribute__((section(\".data\")))" >&2
    exit 1
fi
cp "$work/$name" "$out/"
