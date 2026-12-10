#!/bin/sh
# Runs focus-repro.py for menu and Solo Duel, borderless and windowed (the client has no exclusive
# fullscreen path), 10 cycles each. Usage: focus-repro-matrix.sh <out dir> [idle seconds]
out=$1; idle=${2:-15}
for mode in menu solo; do
  for win in borderless windowed; do
    rm -rf "$out/$mode-$win"
    PYTHONIOENCODING=utf-8 python -I tools/focus-repro.py --exe build/release/apps/client/aimval.exe \
      --mode $mode --window $win --cycles 10 --idle $idle --out "$out/$mode-$win" > "$out-$mode-$win.log" 2>&1
    tail -1 "$out-$mode-$win.log"
  done
done
