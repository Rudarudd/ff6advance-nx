#!/bin/bash
# same.sh A B: compares two captures of cap.sh, frame by frame.
OUT="${OUT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/build/visual}"; a=0; d=0
for f in "$OUT/$1"/out/*.png; do a=$((a+1)); cmp -s "$f" "$OUT/$2/out/$(basename "$f")" || d=$((d+1)); done
echo "$1 vs $2: $a frames, $d different"
