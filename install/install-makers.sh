#!/bin/bash
# Install SOLIDWORKS for Makers in one go, after install/setup-prefix.sh and install/install-webview2.sh:
#   install/install-makers.sh <bootstrap media .zip> <platform ID, e.g. OI000123456>
# Runs every step of docs/INSTALL.md 3-8 in order. Dassault's installer window opens twice: click
# through it. Its first pass is expected to fail on the SOLIDWORKS MSI (Wine's MSI can't install it
# unmodified, and the MSI only exists once that pass has unpacked it); this script then patches and
# installs the MSIs itself and runs the second pass. The release, product line and archive folder are
# read from the media's own 1.txt, so the same command works for R2026x HF5.9 and R2027x HF0.6/0.7.
# Extra arguments go to make-install-json.py (e.g. --region eu1).
set -euo pipefail
ZIP=$(readlink -f "${1:?usage: install-makers.sh <media .zip> <platform ID> [make-install-json options]}")
TENANT=${2:?platform ID missing}
shift 2
SW_ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
I="$SW_ROOT/install"
export WINEPREFIX="${WINEPREFIX:-$SW_ROOT/prefix}"
D="$WINEPREFIX/drive_c/DSInstall"
step() { printf '\n== %s\n' "$*"; }

# 1.txt: MTB_DELIVERY_RELEASESHORTNAME=R2027x, REL_DELIVERY_PRODUCTLINE=R429. The HotFix name uses the
# MTB_* indexes (R2026x HF5.9 = 5/9), the archive folder and package the REL_* ones (6/9: 428.6.9, T6PP9).
INFO=$(unzip -p "$ZIP" '*/1/1.txt' | tr -d '\r')
val() { printf '%s\n' "$INFO" | sed -n "s/^$1=\"\(.*\)\"/\1/p" | head -1; }
REL=$(val MTB_DELIVERY_RELEASESHORTNAME); LINE=$(val REL_DELIVERY_PRODUCTLINE)
HF_A=$(val MTB_DELIVERY_INDEX); HF_B=$(val MTB_SUBDELIVERY_INDEX)
T_A=$(val REL_DELIVERY_INDEX); T_B=$(val REL_SUBDELIVERY_INDEX)
[ -n "$REL" ] && [ -n "$LINE" ] && [ -n "$HF_A" ] && [ -n "$HF_B" ] && [ -n "$T_A" ] && [ -n "$T_B" ] || { echo "can't read the release from $ZIP" >&2; exit 1; }
TSV="$I/cafs-$REL-HF$HF_A.$HF_B.tsv"
[ -e "$TSV" ] || { echo "no archive list $TSV for this media; see docs/INSTALL.md step 3" >&2; exit 1; }
PKG="T${T_A}PP${T_B}"
CAFS="$WINEPREFIX/drive_c/ProgramData/DassaultSystemes/3DEXPERIENCELauncher/defaultDataStore/Cafs/$LINE/${LINE#R}.$T_A.$T_B/FULL/CODE/win_b64"
export SW_REL="$REL"
echo "media: $REL HotFix $HF_A.$HF_B (line $LINE, package $PKG), prefix $WINEPREFIX"

step "staging the media"
[ -e "$D" ] && [ ! -e "$D/$(basename "$ZIP" .zip).staged" ] && mv "$D" "$D-old-$(date +%s)"
"$I/stage-media.sh" "$ZIP"
touch "$D/$(basename "$ZIP" .zip).staged"

step "downloading the installer archives (resumes; skips complete files)"
CAFS_DEST="$CAFS" "$I/download-cafs.sh" "$TSV"

step "answer file"
"$I/make-install-json.py" --tenant "$TENANT" --release "$REL" --line "$LINE" \
    --download "https://3ds-software-us-east-1.s3-external-1.amazonaws.com/V6/$LINE/PINPOINT/$PKG/SOLIDWORKS_3DEXP_Desktop.Full.Windows64_package/OIF/CAFS/" "$@"

step "Dassault's installer, first pass (expected to fail on the SOLIDWORKS MSI)"
"$I/run-installer.sh"

step "patching and installing the SOLIDWORKS and Visualize MSIs"
"$I/patch-msis.sh"
"$I/install-msis.sh"

step "Dassault's installer, second pass (\"incomplete installation\": choose Restart installation)"
"$I/run-installer.sh"

step "launchers"
"$I/fix-desktop-entries.sh"
echo
echo "done. Start: bin/sw-wine wine 'C:\\users\\Public\\Desktop\\SOLIDWORKS Design.lnk'"
echo "then turn off Tools > Options > Performance > Enhanced graphics performance."
