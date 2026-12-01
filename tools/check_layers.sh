#!/bin/sh
# The layers stay apart (README.md, "Layers"):
#  - the Windows side and the disk layer name no card type and no chip;
#  - a card protocol (sdcard.c, mscard.c) touches no register: only a
#    controller's file (sdhci.c, r592.c) calls hal_r* / hal_w*.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
bad=0
if grep -n -i -E 'ricoh|r5c|r592|sdhci|sdcard|mscard|sd\.h|ms\.h|memory stick|\bSD\b' \
        "$root/win98/miniport.c" "$root/win98/rwslice.h" "$root/disk/card.h" "$root/disk/scsidisk.c" \
        "$root/disk/scsidisk.h" | grep -v -E 'card\.h:.*(sd_glue|ms_glue|sdcard\.c over|mscard\.c over|sdhci\.c, r592\.c)'; then
    echo "check_layers: the Windows side or the disk layer names a card or chip (above)" >&2
    bad=1
fi
if grep -n -E 'hal_(r|w)[0-9]+' "$root/sd/src/sdcard.c" "$root/memstick/src/mscard.c"; then
    echo "check_layers: a card protocol touches registers (above): that belongs in its controller's file" >&2
    bad=1
fi
exit $bad
