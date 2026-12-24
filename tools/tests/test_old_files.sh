#!/bin/bash
# sw-wine restarts a wineserver that was started before the patched files changed, and leaves one with the
# right files alone. Runs that part out of bin/sw-wine with a process in its own mount namespace as the server
# (needs bwrap, not Wine).
set -e
cd "$(dirname "$0")/../.."
D=$(mktemp -d); trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$D"' EXIT
echo wine > "$D/dll"; echo old > "$D/old"; echo new > "$D/new"; echo other > "$D/dll2"; ln -s dll "$D/link"
serve() { # binds...
    bwrap --dev-bind / / "$@" -- sleep 60 & local b=$!
    sleep 0.5; SRV=$(pgrep -P $b -x sleep || pgrep -f "^sleep 60" | tail -1)
}
source <(sed -n '/^old_files() {/,/^}/p' bin/sw-wine)
is() { [ "$2" = "$3" ] || { echo "FAILED: $1 ($2, expected $3)"; exit 1; }; }
old() { old_files && echo old || echo current; }
serve --ro-bind "$D/old" "$D/dll"
BINDS=(--dev-bind /dev/null /dev/zero --ro-bind "$D/old" "$D/dll"); is "same files" "$(old)" current
BINDS=(--ro-bind "$D/old" "$D/link"); is "through a link" "$(old)" current
cp "$D/old" "$D/again"; BINDS=(--ro-bind "$D/again" "$D/dll"); is "written anew, same content" "$(old)" current
BINDS=(--ro-bind "$D/new" "$D/dll"); is "file changed" "$(old)" old
BINDS=(--ro-bind "$D/old" "$D/dll" --ro-bind "$D/new" "$D/dll2"); is "file added" "$(old)" old
BINDS=(--ro-bind "$D/new" "$D/dll" --ro-bind "$D/old" "$D/dll"); is "the last one counts" "$(old)" current
BINDS=(); is "none" "$(old)" current
SRV=999999999; BINDS=(--ro-bind "$D/new" "$D/dll"); is "server gone" "$(old)" current
echo ok
