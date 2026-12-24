#!/bin/bash
# sw-wine's screen check runs swmonitors.exe through sw-wine: that inner run must not check again, also when the
# repo is in a folder called solidworks-wine. Runs the check out of bin/sw-wine itself; needs no Wine.
set -e
cd "$(dirname "$0")/../.."
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
R=$D/solidworks-wine; mkdir -p "$R/bin" "$R/build"; : > "$R/build/swmonitors.exe"
{
    cat <<'S'
#!/bin/bash
echo x >> "$D/runs"; [ "$(wc -l < "$D/runs")" -lt 6 ] || exit 1
SRV=1 BUILD=$D/solidworks-wine/build WINEPREFIX=$D
xrandr() { printf 'Monitors: 1\n 0: +*DP-1 1920/500x1080/300+0+0  DP-1\n'; }
pgrep() { return 1; }
S
    sed -n '/^LAYOUT=/,/^if \[ -n "\${STALE/p' bin/sw-wine | sed '$d'
    echo 'case "$2" in *swmonitors.exe) echo "$MONS" ;; *) echo "stale=$STALE" ;; esac'
} > "$R/bin/sw-wine"
chmod +x "$R/bin/sw-wine"
export D
is() { [ "$2" = "$3" ] || { echo "FAILED: $1 ($2, expected $3)"; exit 1; }; }
is "same screens" "$(MONS=1920x1080+0+0 "$R/bin/sw-wine" wine 'C:\SLDWORKS.exe')" "stale="
is "one check" "$(wc -l < "$D/runs")" 2
rm "$D/runs"
is "other screens" "$(MONS=3440x1440+0+0 "$R/bin/sw-wine" wine 'C:\SLDWORKS.exe')" "stale=1"
echo ok
