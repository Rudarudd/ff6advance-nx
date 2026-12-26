#!/bin/bash
# cap.sh NAME SCRIPT FROM TO [state.sav]: plays SCRIPT in the Mac build and saves the frames
# FROM..TO as pictures in $OUT/NAME/out (log in log.txt). The state is loaded by "loadstate 1".
# ROM= the ROM (required)  BIN= another build  OUT= output folder  SIZE=640x360  INI= qol.ini lines, with \n
P="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
: "${ROM:?set ROM to the path of the ROM}"
OUT="${OUT:-$P/build/visual}"; d="$OUT/$1"
case "$1" in ''|*/*|.*) echo "bad name: $1" >&2; exit 1;; esac
rm -rf "$d"; mkdir -p "$d/app/saves" "$d/app/lang" "$d/out" "$d/dump"
cp "${BIN:-$P/build/FinalFantasyViSNESRecomp}" "$d/app/FinalFantasyViSNESRecomp"
sed '/^Renderer/d;s/^OutputMethod.*/OutputMethod = OpenGL/' "$P/switch/config.ini" > "$d/app/config.ini"
[ -f "$P/lang/ptbr.bin" ] && cp "$P/lang/ptbr.bin" "$d/app/lang/"
printf "[QoL]\nPanels = off\nAutoSave = off\n$INI" > "$d/app/qol.ini"
[ -n "$5" ] && cp "$5" "$d/app/saves/save1.sav"
cp "$2" "$d/script.txt"; cd "$d/app" || exit 1
HOME="$d" SDL_AUDIODRIVER=dummy FF6_VOXEL_WAIT=1 SNESRECOMP_DUMP_DIR="$d/dump" perl -e 'alarm 100; exec @ARGV' \
  ./FinalFantasyViSNESRecomp --no-launcher --rom "$ROM" --script "$d/script.txt" --capture-out "$d/out" \
  --capture-size "${SIZE:-640x360}" --capture-from "$3" --capture-to "$4" > "$d/log.txt" 2>&1
echo "$1 rc=$? frames=$(ls "$d/out" | wc -l)"
