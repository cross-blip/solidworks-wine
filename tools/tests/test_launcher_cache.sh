#!/bin/bash
# sw-wine's remembered hashes (.known): same answers as hashing afresh, and a changed file is noticed.
# Runs the functions out of bin/sw-wine itself; needs no Wine.
set -e
cd "$(dirname "$0")/../.."
BUILD=$(mktemp -d) TOOLS=$BUILD/t WINEPREFIX=$BUILD/p WINE_PE=$BUILD/w WINE_UNIX=$BUILD/u
trap 'rm -rf "$BUILD"' EXIT
mkdir "$TOOLS"
CODE=$(sed -n '/^KNOWN_FILE=/,/^sigs "/p' bin/sw-wine | sed '$d; s/declare -A/declare -gA/')
load() { unset SIG KNOWN; eval "$CODE"; }
fresh() { cat "$@" | sha256sum | cut -c1-16; }
is() { [ "$2" = "$3" ] || { echo "FAILED: $1 ($2, expected $3)"; exit 1; }; }
echo one > "$BUILD/a b"; echo two > "$BUILD/c"
load; hash16 "$BUILD/a b" "$BUILD/c"; is first "$H" "$(fresh "$BUILD/a b" "$BUILD/c")"; first=$H
load; is remembered "${#KNOWN[@]}" 1; hash16 "$BUILD/a b" "$BUILD/c"; is again "$H" "$first"
touch -r "$BUILD/c" "$BUILD/ref"; echo TWO > "$BUILD/c"; touch -r "$BUILD/ref" "$BUILD/c"     # same size, same mtime
load; hash16 "$BUILD/a b" "$BUILD/c"; is changed "$H" "$(fresh "$BUILD/a b" "$BUILD/c")"; [ "$H" != "$first" ]
cp "$BUILD/c" "$BUILD/d"; load; same "$BUILD/c" "$BUILD/d"; load; same "$BUILD/c" "$BUILD/d"
echo x > "$BUILD/d"; load; ! same "$BUILD/c" "$BUILD/d" || { echo "FAILED: same after a change"; exit 1; }
! same "$BUILD/c" "$BUILD/missing" || { echo "FAILED: same with a missing file"; exit 1; }
printf 'import sys\nopen(sys.argv[1]+".tried","a").write("x")\nsys.exit("no fit")\n' > "$TOOLS/bad.py"
for i in 1 2 3; do ! patch_file bad.py "$BUILD/c" "$BUILD/out" 2>/dev/null || exit 1; done
is "a script that doesn't fit is tried once" "$(cat "$BUILD/c.tried")" x
printf 'import sys,shutil\nshutil.copy(*sys.argv[1:])\n' > "$TOOLS/good.py"
patch_file good.py "$BUILD/c" "$BUILD/out2"; cmp "$BUILD/c" "$BUILD/out2"
echo ok
