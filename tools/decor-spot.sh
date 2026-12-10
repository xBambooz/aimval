#!/bin/sh
# Dev aid: decor-spot.sh <map> <x> <z> <radius> <step> <outdir> [dev-rules.json]
# Scans floor points around (x,z), walks 40 ticks on 4 headings with the compiled in decor
# rules (after) and with the rules file (before), writes <out>/<map>-<x>_<z>-{points,before,after}.txt.
T=${AIMVAL_TESTS:-build/release/apps/tests/aimval_tests.exe}
M=${AIMVAL_MAPS:-C:/Users/Ryan/source/repos/AimVal/.upstream/open-aim/app/site/aim-maps}
map=$1; x=$2; z=$3; r=$4; step=$5; out=$6; dev=${7:-$out/dev-rules.json}
mkdir -p "$out"; tag=$map-${x}_$z
x0=$(awk "BEGIN{print $x-$r}"); x1=$(awk "BEGIN{print $x+$r}")
z0=$(awk "BEGIN{print $z-$r}"); z1=$(awk "BEGIN{print $z+$r}")
$T --scan-floor $M/$map.collision.json $x0 $z0 $x1 $z1 $step > "$out/$tag-points.txt"
AIMVAL_DECOR_COLLISION_FILE=$dev $T --walk-points $M/$map.collision.json "$out/$tag-points.txt" 40 > "$out/$tag-before.txt"
$T --walk-points $M/$map.collision.json "$out/$tag-points.txt" 40 > "$out/$tag-after.txt"
wc -l "$out/$tag-points.txt"
python "$out/cmp.py" "$out/$tag-before.txt" "$out/$tag-after.txt" 5
